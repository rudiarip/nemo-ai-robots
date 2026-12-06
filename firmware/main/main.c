#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/apps/sntp.h"
#include "nvs_flash.h"
#include <sys/time.h>

#include "audio_i2s.h"
#include "mpu.h"
#include "nemo_config.h"
#include "oled.h"
#include "pins.h"
#include "status_led.h"
#include "touch.h"
#include "ws_client.h"

static const char *TAG = "nemo";
static EventGroupHandle_t s_wifi_eg;
#define WIFI_OK_BIT BIT0
static int64_t s_last_activity_ms;

static int64_t now_ms(void)
{
    return (int64_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void mark_activity(void)
{
    s_last_activity_ms = now_ms();
}

static void on_emotion(const char *emotion)
{
    oled_set_emotion(emotion);
    mark_activity();
}

static void on_mode(const char *mode)
{
    oled_set_display_mode(mode);
    mark_activity();
}

static void on_weather(const char *line)
{
    oled_set_weather_line(line);
    oled_set_display_mode("weather");
    mark_activity();
}

static void on_pcm(const uint8_t *data, int len)
{
    audio_play_pcm(data, (size_t)len);
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "wifi disconnected — retry");
        oled_set_emotion("suspicious");
        status_led_error();
        xEventGroupClearBits(s_wifi_eg, WIFI_OK_BIT);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&event->ip_info.ip));

        /* Force public DNS — local AdGuard/router DNS often breaks device TLS/WSS */
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif) {
            esp_netif_dns_info_t dns = {0};
            dns.ip.type = ESP_IPADDR_TYPE_V4;
            esp_netif_str_to_ip4("1.1.1.1", &dns.ip.u_addr.ip4);
            esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
            esp_netif_str_to_ip4("8.8.8.8", &dns.ip.u_addr.ip4);
            esp_netif_set_dns_info(netif, ESP_NETIF_DNS_BACKUP, &dns);
        }

        status_led_wifi_ok();
        xEventGroupSetBits(s_wifi_eg, WIFI_OK_BIT);
        mark_activity();
    }
}

static void wifi_init_sta(void)
{
    s_wifi_eg = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));

    wifi_config_t wifi_config = {0};
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", NEMO_WIFI_SSID);
    snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", NEMO_WIFI_PASS);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_LOGI(TAG, "wifi connecting to %s", NEMO_WIFI_SSID);
}

static bool wait_for_time_sync(int timeout_ms)
{
    const int step = 500;
    int waited = 0;
    while (waited < timeout_ms) {
        time_t now = 0;
        time(&now);
        if (now > 1700000000) { /* ~2023+ */
            ESP_LOGI(TAG, "time ok: %lld", (long long)now);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(step));
        waited += step;
    }
    ESP_LOGW(TAG, "SNTP timeout — TLS/WSS may fail");
    return false;
}

static void init_sntp(void)
{
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, "pool.ntp.org");
    sntp_init();
    setenv("TZ", "WIB-7", 1);
    tzset();
    ESP_LOGI(TAG, "SNTP started");
}

static void update_clock_from_sntp(void)
{
    time_t now = 0;
    time(&now);
    if (now < 1700000000) {
        return; /* not synced yet */
    }
    struct tm t;
    localtime_r(&now, &t);
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
    oled_set_clock(buf);
}

static void mic_stream_task(void *arg)
{
    (void)arg;
    const int samples = (NEMO_MIC_RATE_HZ * NEMO_PCM_CHUNK_MS) / 1000;
    int16_t *buf = calloc((size_t)samples, sizeof(int16_t));
    if (!buf) {
        vTaskDelete(NULL);
        return;
    }
    while (1) {
        if (audio_capture_enabled() && ws_client_session_active()) {
            int n = audio_read_mic(buf, samples);
            if (n > 0) {
                ws_client_send_pcm((const uint8_t *)buf, n * (int)sizeof(int16_t));
            } else {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

static void app_loop(void *arg)
{
    (void)arg;
    static const char *emotions[] = {
        "happy", "sad", "surprised", "sleepy", "angry", "love", "suspicious", "dizzy"};
    int emotion_idx = 0;
    int clock_div = 0;

    while (1) {
        if (touch_was_pressed()) {
            emotion_idx = (emotion_idx + 1) % 8;
            oled_set_emotion(emotions[emotion_idx]);
            ws_client_send_state(oled_get_emotion(), oled_get_display_mode());
            mark_activity();
            ESP_LOGI(TAG, "touch short -> emotion %s", emotions[emotion_idx]);
        }

        if (touch_long_pressed()) {
            if (ws_client_session_active()) {
                ws_client_session_end();
                audio_set_capture_enabled(false);
                oled_set_talking(false);
                ESP_LOGI(TAG, "touch long -> session_end");
            } else {
                ws_client_session_start();
                audio_set_capture_enabled(true);
                oled_set_emotion("surprised");
                oled_set_talking(true);
                ESP_LOGI(TAG, "touch long -> session_start");
            }
            mark_activity();
        }

        if (mpu_shake_detected()) {
            oled_set_emotion("dizzy");
            ws_client_send_state("dizzy", oled_get_display_mode());
            mark_activity();
            ESP_LOGI(TAG, "shake -> dizzy");
        }

        if (!ws_client_online() && (xEventGroupGetBits(s_wifi_eg) & WIFI_OK_BIT)) {
            /* waiting auth / reconnect — keep suspicious gently */
        }

        if ((now_ms() - s_last_activity_ms) > NEMO_IDLE_SLEEPY_MS) {
            if (strcmp(oled_get_emotion(), "sleepy") != 0 && !ws_client_session_active()) {
                oled_set_emotion("sleepy");
            }
        }

        if (++clock_div >= 20) { /* ~1s at 50ms loop */
            clock_div = 0;
            update_clock_from_sntp();
            if (ws_client_online()) {
                status_led_online();
            } else if (xEventGroupGetBits(s_wifi_eg) & WIFI_OK_BIT) {
                status_led_wifi_ok();
            } else {
                status_led_wifi_wait();
            }
        }

        oled_tick();
        ws_client_loop();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Nemo DeskBuddy FULL firmware");
    ESP_LOGI(TAG, "I2S mic WS=%d SCK=%d SD=%d | amp BCLK=%d LRC=%d DIN=%d | touch=%d",
             PIN_I2S_MIC_WS, PIN_I2S_MIC_SCK, PIN_I2S_MIC_SD, PIN_I2S_AMP_BCLK, PIN_I2S_AMP_LRC,
             PIN_I2S_AMP_DIN, PIN_TOUCH);
    ESP_LOGI(TAG, "Missing sensors are OK — drivers degrade gracefully");

    status_led_init();
    status_led_boot();

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    status_led_wifi_wait();
    wifi_init_sta();
    init_sntp();

    oled_init();
    mpu_init();
    touch_init();
    audio_init();

    ws_client_set_callbacks(on_emotion, on_mode, on_weather, on_pcm);

    /* Wi-Fi IP first */
    EventBits_t bits =
        xEventGroupWaitBits(s_wifi_eg, WIFI_OK_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(30000));
    if (!(bits & WIFI_OK_BIT)) {
        ESP_LOGE(TAG, "Wi-Fi IP timeout");
        status_led_error();
        oled_set_emotion("sad");
    } else {
        /* TLS needs real clock; without SNTP, wss:// Cloudflare often fails silently */
        status_led_wifi_wait();
        if (!wait_for_time_sync(20000)) {
            status_led_error();
            oled_set_emotion("suspicious");
        } else {
            status_led_wifi_ok();
        }
        ws_client_start();
    }

    oled_set_clock("--:--");
    mark_activity();

    xTaskCreate(mic_stream_task, "mic", 6144, NULL, 6, NULL);
    xTaskCreate(app_loop, "app_loop", 6144, NULL, 5, NULL);
}
