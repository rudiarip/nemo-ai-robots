#include "ws_client_v2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio_i2s_v2.h"
#include "cJSON.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nemo_portal.h"
#include "nemo_store.h"
#include "nemo_v2_config.h"

#define WS_HEARTBEAT_INTERVAL_MS 25000 /* Backend read deadline = 90s */

static const char *TAG = "ws_v2";
static esp_websocket_client_handle_t s_client;
static SemaphoreHandle_t s_send_mu = NULL;
static volatile bool s_ws_started = false;
static volatile bool s_sntp_started = false;
static volatile bool s_connected = false;
static volatile bool s_authed = false;
static volatile bool s_audio_busy = false;
static bool s_got_ip_once = false;
static int s_wifi_retries = 0;
static nemo_net_cfg_t s_net_cfg;
static ws_v2_callbacks_t s_cbs;

static void start_sntp_wib(void)
{
    if (s_sntp_started) return;
    s_sntp_started = true;
    /* Zona waktu Indonesia Barat (UTC+7 / Asia/Jakarta) */
    setenv("TZ", "WIB-7", 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started (TZ=WIB-7)");
}

static void send_json_str(const char *payload)
{
    if (!s_client || !s_connected || !payload || !s_send_mu) return;
    if (xSemaphoreTake(s_send_mu, pdMS_TO_TICKS(500)) != pdTRUE) {
        return;
    }
    if (s_connected) {
        esp_websocket_client_send_text(s_client, payload, strlen(payload), pdMS_TO_TICKS(2000));
    }
    xSemaphoreGive(s_send_mu);
}

static void heartbeat_task(void *arg)
{
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(WS_HEARTBEAT_INTERVAL_MS));
        /* Skip heartbeat saat streaming audio agar tidak berebut lock WS (sama seperti v1) */
        if (s_client && s_connected && s_authed && !s_audio_busy) {
            send_json_str("{\"type\":\"heartbeat\"}");
        }
    }
}

static void dispatch_config_obj(const cJSON *cfg_obj, bool from_auth)
{
    if (!cJSON_IsObject(cfg_obj) || !s_cbs.on_config) return;
    ws_device_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    const cJSON *v;
    v = cJSON_GetObjectItem(cfg_obj, "vad_threshold_rms");
    if (cJSON_IsNumber(v)) cfg.vad_threshold_rms = v->valueint;
    v = cJSON_GetObjectItem(cfg_obj, "sleep_timeout_sec");
    if (cJSON_IsNumber(v)) cfg.sleep_timeout_sec = v->valueint;
    v = cJSON_GetObjectItem(cfg_obj, "idle_min_sec");
    if (cJSON_IsNumber(v)) cfg.idle_min_sec = v->valueint;
    v = cJSON_GetObjectItem(cfg_obj, "idle_max_sec");
    if (cJSON_IsNumber(v)) cfg.idle_max_sec = v->valueint;
    v = cJSON_GetObjectItem(cfg_obj, "speaker_gain");
    if (cJSON_IsNumber(v)) cfg.speaker_gain = (float)v->valuedouble;
    v = cJSON_GetObjectItem(cfg_obj, "motor_speed");
    if (cJSON_IsNumber(v)) cfg.motor_speed = v->valueint;
    v = cJSON_GetObjectItem(cfg_obj, "display_rotation");
    if (cJSON_IsNumber(v)) cfg.display_rotation = v->valueint;
    v = cJSON_GetObjectItem(cfg_obj, "boot_mode");
    if (cJSON_IsString(v) && v->valuestring) {
        strncpy(cfg.boot_mode, v->valuestring, sizeof(cfg.boot_mode) - 1);
    }
    s_cbs.on_config(&cfg, from_auth);
}

static void handle_text_msg(const char *data, int len)
{
    cJSON *root = cJSON_ParseWithLength(data, len);
    if (!root) return;
    const cJSON *t = cJSON_GetObjectItem(root, "type");
    if (!cJSON_IsString(t) || !t->valuestring) {
        cJSON_Delete(root);
        return;
    }
    const char *typ = t->valuestring;

    if (strcmp(typ, "auth_ok") == 0) {
        s_authed = true;
        ESP_LOGI(TAG, "Authenticated with backend (v2)");
        dispatch_config_obj(cJSON_GetObjectItem(root, "config"), true);
        send_json_str("{\"type\":\"heartbeat\"}");
    } else if (strcmp(typ, "device_config") == 0) {
        dispatch_config_obj(cJSON_GetObjectItem(root, "config"), false);
    } else if (strcmp(typ, "heartbeat_ack") == 0) {
        /* Alive */
    } else if (strcmp(typ, "set_emotion") == 0) {
        const cJSON *e = cJSON_GetObjectItem(root, "emotion");
        if (cJSON_IsString(e) && s_cbs.on_emotion) s_cbs.on_emotion(e->valuestring);
    } else if (strcmp(typ, "set_display_mode") == 0) {
        const cJSON *m = cJSON_GetObjectItem(root, "mode");
        if (cJSON_IsString(m) && s_cbs.on_display_mode) s_cbs.on_display_mode(m->valuestring);
    } else if (strcmp(typ, "voice_state") == 0) {
        const cJSON *s = cJSON_GetObjectItem(root, "state");
        if (cJSON_IsString(s) && s_cbs.on_voice_state) s_cbs.on_voice_state(s->valuestring);
    } else if (strcmp(typ, "mic_tx") == 0) {
        const cJSON *en = cJSON_GetObjectItem(root, "enable");
        if (cJSON_IsBool(en)) audio_v2_set_capture_enabled(cJSON_IsTrue(en));
    } else if (strcmp(typ, "audio_flush") == 0) {
        audio_v2_flush();
    } else if (strcmp(typ, "motor") == 0) {
        const cJSON *a = cJSON_GetObjectItem(root, "action");
        const cJSON *sp = cJSON_GetObjectItem(root, "speed");
        const cJSON *dur = cJSON_GetObjectItem(root, "duration_ms");
        if (cJSON_IsString(a) && s_cbs.on_motor) {
            s_cbs.on_motor(a->valuestring,
                           cJSON_IsNumber(sp) ? sp->valueint : 0,
                           cJSON_IsNumber(dur) ? dur->valueint : 0);
        }
    } else if (strcmp(typ, "session_start_ack") == 0) {
        audio_v2_set_capture_enabled(true);
        ESP_LOGI(TAG, "session_start_ack -> mic capture ON");
        if (s_cbs.on_voice_state) s_cbs.on_voice_state("listening");
    } else if (strcmp(typ, "session_end_ack") == 0) {
        const cJSON *mode = cJSON_GetObjectItem(root, "mode");
        audio_v2_set_capture_enabled(false);
        if (s_cbs.on_session_end) {
            s_cbs.on_session_end(cJSON_IsString(mode) ? mode->valuestring : "idle");
        }
    } else if (strcmp(typ, "weather") == 0) {
        const cJSON *temp = cJSON_GetObjectItem(root, "temp");
        const cJSON *desc = cJSON_GetObjectItem(root, "desc");
        const cJSON *wind = cJSON_GetObjectItem(root, "wind");
        if (s_cbs.on_weather) {
            s_cbs.on_weather(cJSON_IsNumber(temp) ? (float)temp->valuedouble : 0.0f,
                             cJSON_IsString(desc) ? desc->valuestring : "",
                             cJSON_IsNumber(wind) ? (float)wind->valuedouble : 0.0f);
        }
    }
    cJSON_Delete(root);
}

static void ws_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_websocket_event_data_t *ev = (esp_websocket_event_data_t *)data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED: {
        s_connected = true;
        s_authed = false;
        char auth_buf[192];
        snprintf(auth_buf, sizeof(auth_buf), "{\"type\":\"auth\",\"token\":\"%s\"}", s_net_cfg.device_token);
        send_json_str(auth_buf);
        ESP_LOGI(TAG, "WS connected, auth sent");
        break;
    }
    case WEBSOCKET_EVENT_DISCONNECTED:
        s_connected = false;
        s_authed = false;
        s_audio_busy = false;
        audio_v2_set_capture_enabled(false);
        if (s_cbs.on_session_end) {
            s_cbs.on_session_end("idle");
        }
        break;
    case WEBSOCKET_EVENT_DATA:
        if (ev->op_code == 0x2 && ev->data_ptr && ev->data_len > 0) {
            audio_v2_play_pcm((const uint8_t *)ev->data_ptr, (size_t)ev->data_len);
        } else if (ev->op_code == 0x1 && ev->data_ptr && ev->data_len > 0) {
            handle_text_msg(ev->data_ptr, ev->data_len);
        }
        break;
    default:
        break;
    }
}

static void net_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        s_authed = false;
        if (!s_got_ip_once) {
            s_wifi_retries++;
            if (s_wifi_retries >= 5 && !nemo_portal_active()) {
                ESP_LOGW(TAG, "Wi-Fi failed %d times -> starting SoftAP provisioning portal", s_wifi_retries);
                nemo_portal_start();
            }
        }
        ESP_LOGW(TAG, "Wi-Fi disconnected, reconnecting...");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_got_ip_once = true;
        s_wifi_retries = 0;
        start_sntp_wib();
        if (s_client && !s_ws_started) {
            s_ws_started = true;
            ESP_LOGI(TAG, "Got IP, starting WebSocket client...");
            esp_websocket_client_start(s_client);
        }
    }
}

static void wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &net_event_handler, NULL));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, s_net_cfg.wifi_ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, s_net_cfg.wifi_pass, sizeof(wifi_cfg.sta.password) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE)); /* Matikan modem-sleep agar DHCP & WS stabil */
    ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20)); /* 20 MHz lebih stabil di sinyal lemah */
    esp_wifi_set_max_tx_power(80); /* 20 dBm max TX power */
    ESP_ERROR_CHECK(esp_wifi_connect());
    ESP_LOGI(TAG, "Wi-Fi connecting to %s (PS_NONE, HT20, TX=20dBm)...", s_net_cfg.wifi_ssid);
}

void ws_v2_init(const ws_v2_callbacks_t *cbs)
{
    if (cbs) s_cbs = *cbs;
    if (!s_send_mu) {
        s_send_mu = xSemaphoreCreateMutex();
    }
    nemo_store_load_net(&s_net_cfg);

    esp_websocket_client_config_t ws_cfg = {
        .uri = s_net_cfg.server_url,
        .buffer_size = 16384,
        .task_stack = 8192,
        .reconnect_timeout_ms = 5000,
        .network_timeout_ms = 20000,
        .disable_auto_reconnect = false,
        .ping_interval_sec = 20,
        .pingpong_timeout_sec = 60,
        .disable_pingpong_discon = true,
        .keep_alive_enable = true,
        .keep_alive_idle = 30,
        .keep_alive_interval = 10,
        .keep_alive_count = 3,
    };
    s_client = esp_websocket_client_init(&ws_cfg);
    esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL);

    wifi_init_sta();
    xTaskCreate(heartbeat_task, "ws_hb_v2", 2560, NULL, 3, NULL);
}

bool ws_v2_connected(void) { return s_connected && s_authed; }

void ws_v2_send_session_start(void) { send_json_str("{\"type\":\"session_start\"}"); }
void ws_v2_send_session_end(void) { send_json_str("{\"type\":\"session_end\"}"); }

void ws_v2_send_wake_clip_start(int sample_rate)
{
    if (!s_client || !s_connected || !s_authed) return;
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"type\":\"wake_clip_start\",\"sample_rate\":%d}", sample_rate);
    send_json_str(buf);
}

void ws_v2_send_wake_check(const char *phrase, bool matched, int rms, int duration_ms)
{
    if (!s_client || !s_connected || !s_authed) return;
    char buf[192];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"wake_check\",\"phrase\":\"%s\",\"matched\":%s,\"rms\":%d,\"duration_ms\":%d}",
             phrase ? phrase : "halo nemo", matched ? "true" : "false", rms, duration_ms);
    send_json_str(buf);
}

void ws_v2_send_weather_request(void)
{
    /* Aman saat backend offline: diam tanpa error jika belum terkoneksi/auth */
    if (!s_client || !s_connected || !s_authed) return;
    send_json_str("{\"type\":\"weather_request\"}");
}

void ws_v2_send_audio(const int16_t *pcm, size_t samples)
{
    if (!s_client || !s_connected || !s_authed || !pcm || samples == 0 || !s_send_mu) return;
    if (!esp_websocket_client_is_connected(s_client)) return;
    /* One in-flight send + timeout panjang agar jitter Wi-Fi tidak memicu transport_poll_write(0) (sama seperti v1) */
    if (xSemaphoreTake(s_send_mu, pdMS_TO_TICKS(50)) != pdTRUE) return;
    s_audio_busy = true;
    if (s_connected) {
        esp_websocket_client_send_bin(s_client, (const char *)pcm, samples * sizeof(int16_t), pdMS_TO_TICKS(8000));
    }
    s_audio_busy = false;
    xSemaphoreGive(s_send_mu);
}
