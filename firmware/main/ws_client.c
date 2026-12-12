#include "ws_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_i2s.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nemo_config.h"
#include "oled.h"

static const char *TAG = "ws";
static esp_websocket_client_handle_t s_client;
static SemaphoreHandle_t s_send_mu; /* esp_websocket send APIs are not thread-safe */
static bool s_authed;
static bool s_session;
static bool s_mic_tx = true; /* server/voice_state can gate uplink (avoid TX vs speaker RX) */
static int64_t s_last_hb_ms;
static int64_t s_mic_backoff_until_ms; /* after a slow TX, pause mic uplink so RX/audio can breathe */
static ws_emotion_cb_t s_on_emotion;
static ws_mode_cb_t s_on_mode;
static ws_weather_cb_t s_on_weather;
static ws_pcm_cb_t s_on_pcm;
static ws_weather_data_cb_t s_on_weather_data;

void ws_client_set_weather_data_cb(ws_weather_data_cb_t cb)
{
    s_on_weather_data = cb;
}

static int64_t now_ms(void)
{
    return (int64_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void send_text(const char *json)
{
    if (!s_client || !esp_websocket_client_is_connected(s_client) || !s_send_mu) {
        return;
    }
    if (xSemaphoreTake(s_send_mu, pdMS_TO_TICKS(500)) != pdTRUE) {
        return;
    }
    esp_websocket_client_send_text(s_client, json, strlen(json), pdMS_TO_TICKS(2000));
    xSemaphoreGive(s_send_mu);
}

static void handle_json(const char *text, int len)
{
    char *tmp = malloc((size_t)len + 1);
    if (!tmp) {
        return;
    }
    memcpy(tmp, text, (size_t)len);
    tmp[len] = '\0';
    cJSON *root = cJSON_Parse(tmp);
    free(tmp);
    if (!root) {
        return;
    }
    const cJSON *type = cJSON_GetObjectItem(root, "type");
    if (!cJSON_IsString(type)) {
        cJSON_Delete(root);
        return;
    }

    if (strcmp(type->valuestring, "auth_ok") == 0) {
        s_authed = true;
        ESP_LOGI(TAG, "auth_ok");
    } else if (strcmp(type->valuestring, "auth_error") == 0) {
        s_authed = false;
        const cJSON *msg = cJSON_GetObjectItem(root, "message");
        ESP_LOGE(TAG, "auth_error: %s", cJSON_IsString(msg) ? msg->valuestring : "?");
    } else if (strcmp(type->valuestring, "heartbeat_ack") == 0) {
        /* ok */
    } else if (strcmp(type->valuestring, "set_emotion") == 0) {
        const cJSON *e = cJSON_GetObjectItem(root, "emotion");
        if (cJSON_IsString(e) && s_on_emotion) {
            s_on_emotion(e->valuestring);
        }
    } else if (strcmp(type->valuestring, "set_display_mode") == 0) {
        const cJSON *m = cJSON_GetObjectItem(root, "mode");
        if (!m) {
            m = cJSON_GetObjectItem(root, "display_mode");
        }
        if (cJSON_IsString(m) && s_on_mode) {
            s_on_mode(m->valuestring);
        }
    } else if (strcmp(type->valuestring, "tool_result") == 0) {
        const cJSON *line = cJSON_GetObjectItem(root, "summary");
        if (!line) {
            line = cJSON_GetObjectItem(root, "text");
        }
        if (cJSON_IsString(line) && s_on_weather) {
            s_on_weather(line->valuestring);
        }
    } else if (strcmp(type->valuestring, "weather") == 0) {
        const cJSON *t = cJSON_GetObjectItem(root, "temp");
        const cJSON *c = cJSON_GetObjectItem(root, "code");
        const cJSON *w = cJSON_GetObjectItem(root, "wind");
        if (cJSON_IsNumber(t) && cJSON_IsNumber(c) && s_on_weather_data) {
            s_on_weather_data((float)t->valuedouble, c->valueint,
                              cJSON_IsNumber(w) ? (float)w->valuedouble : 0.0f);
        }
    } else if (strcmp(type->valuestring, "session_start_ack") == 0) {
        s_session = true;
        s_mic_tx = true;
        ESP_LOGI(TAG, "session_start_ack");
    } else if (strcmp(type->valuestring, "session_end_ack") == 0) {
        s_session = false;
        s_mic_tx = false;
        audio_set_capture_enabled(false);
        audio_flush();
        ESP_LOGI(TAG, "session_end_ack");
    } else if (strcmp(type->valuestring, "mic_tx") == 0) {
        const cJSON *en = cJSON_GetObjectItem(root, "enable");
        if (cJSON_IsBool(en)) {
            s_mic_tx = cJSON_IsTrue(en);
            ESP_LOGI(TAG, "mic_tx %s", s_mic_tx ? "on" : "off");
        }
    } else if (strcmp(type->valuestring, "audio_flush") == 0) {
        audio_flush();
        ESP_LOGI(TAG, "audio_flush (barge-in)");
    } else if (strcmp(type->valuestring, "voice_state") == 0) {
        const cJSON *st = cJSON_GetObjectItem(root, "state");
        if (cJSON_IsString(st)) {
            /* OLED only — server owns uplink via mic_tx messages. Forcing mic_tx
             * from voice_state starved Gemini (thinking) or fought downlink. */
            if (strcmp(st->valuestring, "listening") == 0) {
                oled_set_voice_state(OLED_VOICE_LISTEN);
            } else if (strcmp(st->valuestring, "thinking") == 0) {
                oled_set_voice_state(OLED_VOICE_THINK);
            } else if (strcmp(st->valuestring, "speaking") == 0) {
                oled_set_voice_state(OLED_VOICE_SPEAK);
            } else if (strcmp(st->valuestring, "settle") == 0) {
                oled_set_voice_state(OLED_VOICE_SETTLE);
            } else if (strcmp(st->valuestring, "idle") == 0) {
                oled_set_voice_state(OLED_VOICE_OFF);
            }
        }
    } else if (strcmp(type->valuestring, "error") == 0) {
        const cJSON *msg = cJSON_GetObjectItem(root, "message");
        ESP_LOGW(TAG, "server error: %s", cJSON_IsString(msg) ? msg->valuestring : "?");
    }

    cJSON_Delete(root);
}

static void ws_event(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected — sending auth");
        s_authed = false;
        {
            char buf[160];
            snprintf(buf, sizeof(buf), "{\"type\":\"auth\",\"token\":\"%s\"}", NEMO_DEVICE_TOKEN);
            send_text(buf);
        }
        s_last_hb_ms = now_ms();
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "disconnected");
        s_authed = false;
        s_session = false;
        s_mic_tx = false;
        audio_set_capture_enabled(false);
        audio_flush();
        break;
    case WEBSOCKET_EVENT_DATA:
        if (data->op_code == 0x1 && data->data_ptr && data->data_len > 0) {
            handle_json(data->data_ptr, data->data_len);
        } else if (data->op_code == 0x2 && data->data_ptr && data->data_len > 0) {
            if (s_on_pcm) {
                s_on_pcm((const uint8_t *)data->data_ptr, data->data_len);
            }
        }
        break;
    case WEBSOCKET_EVENT_ERROR:
        ESP_LOGW(TAG, "websocket error");
        break;
    default:
        break;
    }
}

void ws_client_set_callbacks(ws_emotion_cb_t on_emotion, ws_mode_cb_t on_mode,
                            ws_weather_cb_t on_weather, ws_pcm_cb_t on_pcm)
{
    s_on_emotion = on_emotion;
    s_on_mode = on_mode;
    s_on_weather = on_weather;
    s_on_pcm = on_pcm;
}

void ws_client_start(void)
{
    if (!s_send_mu) {
        s_send_mu = xSemaphoreCreateMutex();
    }
    const bool use_tls = (strncmp(NEMO_SERVER_URL, "wss://", 6) == 0);
    esp_websocket_client_config_t cfg = {
        .uri = NEMO_SERVER_URL,
        .reconnect_timeout_ms = 5000,
        /* Short network/send timeouts turn brief Wi-Fi/TLS stalls into fatal
         * transport_poll_write(0) and force reconnect (seen via Cloudflare). */
        .network_timeout_ms = 20000,
        .buffer_size = 16384,
        .task_stack = 8192,
        .crt_bundle_attach = use_tls ? esp_crt_bundle_attach : NULL,
        .disable_auto_reconnect = false,
        .ping_interval_sec = 20,
        .pingpong_timeout_sec = 60,
        .disable_pingpong_discon = true,
        .keep_alive_enable = true,
        .keep_alive_idle = 30,
        .keep_alive_interval = 10,
        .keep_alive_count = 3,
    };
    s_client = esp_websocket_client_init(&cfg);
    if (!s_client) {
        ESP_LOGE(TAG, "init failed");
        return;
    }
    esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event, NULL);
    esp_err_t err = esp_websocket_client_start(s_client);
    ESP_LOGI(TAG, "start %s -> %s", NEMO_SERVER_URL, esp_err_to_name(err));
}

void ws_client_loop(void)
{
    if (!s_client || !esp_websocket_client_is_connected(s_client) || !s_authed) {
        return;
    }
    /* During a voice session the mic uplink already keeps the socket busy —
     * skip heartbeat so it cannot contend with PCM sends on the WS lock. */
    if (s_session) {
        s_last_hb_ms = now_ms();
        return;
    }
    int64_t t = now_ms();
    if (t - s_last_hb_ms >= NEMO_HEARTBEAT_MS) {
        send_text("{\"type\":\"heartbeat\"}");
        s_last_hb_ms = t;
    }
}

bool ws_client_online(void)
{
    return s_client && esp_websocket_client_is_connected(s_client) && s_authed;
}

bool ws_client_session_active(void)
{
    return s_session;
}

void ws_client_send_state(const char *emotion, const char *mode)
{
    char buf[192];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"state\",\"emotion\":\"%s\",\"display_mode\":\"%s\"}",
             emotion ? emotion : "happy", mode ? mode : "face");
    send_text(buf);
}

void ws_client_request_weather(void)
{
    send_text("{\"type\":\"weather_request\"}");
}

void ws_client_session_start(void)
{
    send_text("{\"type\":\"session_start\"}");
}

void ws_client_session_end(void)
{
    send_text("{\"type\":\"session_end\"}");
    s_session = false;
}

bool ws_client_mic_tx_allowed(void)
{
    return s_session && s_authed && s_mic_tx && !audio_playback_active() &&
           now_ms() >= s_mic_backoff_until_ms;
}

int ws_client_send_pcm(const uint8_t *data, int len)
{
    if (!s_client || !s_authed || !s_session || !data || len <= 0 || !s_send_mu) {
        return -1;
    }
    if (!esp_websocket_client_is_connected(s_client)) {
        return -1;
    }
    if (!ws_client_mic_tx_allowed()) {
        return -1;
    }
    /* One in-flight send. Keep timeout generous enough that a 2–3s Wi-Fi/TLS
     * jitter spike does not trigger fatal transport_poll_write(0) disconnects. */
    if (xSemaphoreTake(s_send_mu, 0) != pdTRUE) {
        return -1;
    }
    int64_t t0 = now_ms();
    int n = esp_websocket_client_send_bin(s_client, (const char *)data, len, pdMS_TO_TICKS(8000));
    int dt = (int)(now_ms() - t0);
    xSemaphoreGive(s_send_mu);
    if (n < 0) {
        s_mic_backoff_until_ms = now_ms() + 500;
    } else if (dt >= 800) {
        s_mic_backoff_until_ms = now_ms() + 250;
    }
    return n;
}
