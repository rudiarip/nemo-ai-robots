#include <math.h>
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
static int64_t s_last_presence_ms;
static int64_t s_last_love_ms;

#ifndef NEMO_PRESENCE_MS
#define NEMO_PRESENCE_MS (28 * 1000)
#endif
#ifndef NEMO_LOVE_COOLDOWN_MS
#define NEMO_LOVE_COOLDOWN_MS 8000
#endif

static int64_t now_ms(void)
{
    return (int64_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void mark_activity(void)
{
    s_last_activity_ms = now_ms();
}

/* Any intentional touch should wake Nemo from the idle sleepy face. */
static void wake_if_sleepy(void)
{
    if (strcmp(oled_get_emotion(), "sleepy") == 0) {
        oled_set_emotion("happy");
        ws_client_send_state("happy", oled_get_display_mode());
        ESP_LOGI(TAG, "wake from sleepy -> happy");
    }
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

static void on_weather_data(float temp_c, int code, float wind_kmh)
{
    oled_set_weather(temp_c, code, wind_kmh); /* does not switch screens */
}

static void on_pcm(const uint8_t *data, int len)
{
    if (ws_client_session_active()) {
        oled_set_voice_state(OLED_VOICE_SPEAK);
    }
    audio_play_pcm(data, (size_t)len);
    mark_activity();
}

static void end_voice_session(void)
{
    ws_client_session_end();
    audio_set_capture_enabled(false);
    audio_flush();
    oled_set_talking(false);
    oled_set_voice_state(OLED_VOICE_OFF);
    oled_set_display_mode("face");
}

static void start_voice_session(void)
{
    oled_set_display_mode("face");
    oled_set_emotion("surprised");
    oled_set_voice_state(OLED_VOICE_LISTEN);
    ws_client_session_start();
    audio_set_capture_enabled(true);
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

    static const char *const wd[] = {"MIN", "SEN", "SEL", "RAB", "KAM", "JUM", "SAB"};
    static const char *const mo[] = {"JAN", "FEB", "MAR", "APR", "MEI", "JUN",
                                     "JUL", "AGU", "SEP", "OKT", "NOV", "DES"};
    char date[32];
    snprintf(date, sizeof(date), "%s %d %s", wd[t.tm_wday % 7], t.tm_mday, mo[t.tm_mon % 12]);
    oled_set_date(date);
}

static void mic_stream_task(void *arg)
{
    (void)arg;
    /* Upload in 3 x 20 ms = 60 ms packets (~17 sends/s): fewer TLS records through
     * Cloudflare/Caddy than 40 ms framing, at a small latency cost. */
    const int samples = ((NEMO_MIC_RATE_HZ * NEMO_PCM_CHUNK_MS) / 1000) * 3;
    int16_t *buf = calloc((size_t)samples, sizeof(int16_t));
    if (!buf) {
        vTaskDelete(NULL);
        return;
    }
    /* Diagnostics: one serial line every 2 s while a voice session is active. */
    int read_ok = 0, read_empty = 0, send_ok = 0, send_fail = 0, peak = 0;
    int max_send_ms = 0; /* slowest esp_websocket send: >100 ms means the network is the bottleneck */
    int64_t last_log = now_ms();

    int filled = 0; /* samples collected toward the next full 20 ms frame */

    while (1) {
        if (audio_capture_enabled() && ws_client_session_active()) {
            /* NOTE: FreeRTOS tick is 10 ms here (CONFIG_FREERTOS_HZ=100), so any
             * pdMS_TO_TICKS(<10) is 0 ticks = no sleep at all. Always yield >= 1 tick. */
            int n = audio_read_mic(buf + filled, samples - filled);
            if (n > 0) {
                read_ok++;
                for (int i = filled; i < filled + n; i++) {
                    int a = buf[i] < 0 ? -buf[i] : buf[i];
                    if (a > peak) {
                        peak = a;
                    }
                }
                filled += n;
                if (!ws_client_mic_tx_allowed()) {
                    /* Half-duplex / server gate / backoff: never call send_bin
                     * (failed/slow TX was killing the websocket). */
                    filled = 0;
                } else if (filled >= samples) {
                    /* Local peak gate: room tone must not hit the wire while we await. */
                    int frame_peak = 0;
                    for (int i = 0; i < filled; i++) {
                        int a = buf[i] < 0 ? -buf[i] : buf[i];
                        if (a > frame_peak) {
                            frame_peak = a;
                        }
                    }
                    if (frame_peak < 5500) {
                        filled = 0;
                    } else {
                        int64_t t0 = now_ms();
                        int sent = ws_client_send_pcm((const uint8_t *)buf, filled * (int)sizeof(int16_t));
                        int dt = (int)(now_ms() - t0);
                        if (dt > max_send_ms) {
                            max_send_ms = dt;
                        }
                        if (sent >= 0) {
                            send_ok++;
                        } else {
                            send_fail++;
                            vTaskDelay(1);
                        }
                        filled = 0;
                    }
                }
            } else {
                read_empty++;
                vTaskDelay(1);
            }
            if (now_ms() - last_log >= 2000) {
                ESP_LOGI(TAG, "mic: ready=%d read_ok=%d empty=%d i2s_err=0x%x sent=%d send_fail=%d peak=%d max_send_ms=%d",
                         (int)audio_mic_ready(), read_ok, read_empty,
                         (unsigned int)audio_last_mic_error(), send_ok, send_fail, peak,
                         max_send_ms);
                read_ok = read_empty = send_ok = send_fail = peak = max_send_ms = 0;
                last_log = now_ms();
            }
        } else {
            filled = 0;
            vTaskDelay(pdMS_TO_TICKS(50));
            last_log = now_ms();
        }
    }
}

static void app_loop(void *arg)
{
    (void)arg;
    int clock_div = 0;

    /* Sensor reactions (priority: shake > timed love/suspicious > upside sad) */
    enum {
        RX_IDLE = 0,
        RX_DIZZY,
        RX_ANGRY,
        RX_LOVE,
        RX_SUSPICIOUS,
        RX_SAD
    };
    int rx = RX_IDLE;
    int64_t rx_until = 0;
    char emotion_before[16] = "happy";
    bool was_upside = false;

    /* double-tap → love; single tap (after wait) → acknowledge / weather / stop */
    int64_t tap_ms = 0;
    bool tap_pending = false;

    while (1) {
        if (touch_was_pressed() && rx != RX_DIZZY && rx != RX_ANGRY) {
            int64_t t = now_ms();
            if (tap_pending && (t - tap_ms) < 400) {
                tap_pending = false;
                wake_if_sleepy();
                if (t - s_last_love_ms < NEMO_LOVE_COOLDOWN_MS) {
                    /* Affection cooldown — soft acknowledge instead of spam love. */
                    oled_nudge_presence();
                    mark_activity();
                    ESP_LOGI(TAG, "double-tap -> presence (love cooldown)");
                } else {
                    snprintf(emotion_before, sizeof(emotion_before), "%s", oled_get_emotion());
                    rx = RX_LOVE;
                    rx_until = t + 3500;
                    s_last_love_ms = t;
                    oled_set_emotion("love");
                    ws_client_send_state("love", oled_get_display_mode());
                    mark_activity();
                    ESP_LOGI(TAG, "double-tap -> love");
                }
            } else {
                tap_pending = true;
                tap_ms = t;
            }
        }
        if (tap_pending && (now_ms() - tap_ms) >= 400) {
            tap_pending = false;
            if (ws_client_session_active()) {
                /* Short tap while listening = easy stop (clearer than long-press only). */
                end_voice_session();
                mark_activity();
                ESP_LOGI(TAG, "touch short -> session_end");
            } else if (rx == RX_IDLE || rx == RX_SAD) {
                wake_if_sleepy();
                const char *mode = oled_get_display_mode();
                if (strcmp(mode, "face") == 0) {
                    /* First tap on face = acknowledge (glance), stays on face.
                     * Weather is still one more tap away after acknowledge? Keep toggle:
                     * face → weather stays; but nudge presence so tap feels noticed. */
                    oled_nudge_presence();
                    oled_set_display_mode("weather");
                    ws_client_request_weather(); /* refresh in the background */
                } else {
                    oled_set_display_mode("face");
                    oled_nudge_presence();
                }
                ws_client_send_state(oled_get_emotion(), oled_get_display_mode());
                mark_activity();
                ESP_LOGI(TAG, "touch short -> mode %s", oled_get_display_mode());
            }
        }

        /* long tap: start / stop listening */
        if (touch_long_pressed()) {
            tap_pending = false;
            wake_if_sleepy();
            if (ws_client_session_active()) {
                end_voice_session();
                ESP_LOGI(TAG, "touch long -> session_end");
            } else {
                start_voice_session();
                ESP_LOGI(TAG, "touch long -> session_start");
            }
            mark_activity();
        }

        /* Voice face ritual: respect THINK/SETTLE from hub; local playback as backup. */
        if (ws_client_session_active()) {
            oled_voice_state_t vs = oled_get_voice_state();
            if (audio_playback_active()) {
                if (vs != OLED_VOICE_SPEAK) {
                    oled_set_voice_state(OLED_VOICE_SPEAK);
                }
            } else if (vs == OLED_VOICE_SPEAK) {
                /* Soft settle after amp goes quiet (hub may also send settle). */
                oled_set_voice_state(OLED_VOICE_SETTLE);
            } else if (vs == OLED_VOICE_OFF) {
                oled_set_voice_state(OLED_VOICE_LISTEN);
            }
            /* THINK / SETTLE / LISTEN from server are left alone until playback. */
        } else if (oled_get_voice_state() != OLED_VOICE_OFF) {
            oled_set_voice_state(OLED_VOICE_OFF);
        }

        /* pupil look-around from tilt when idle-ish — snappy vs desk motion */
        if ((rx == RX_IDLE || rx == RX_SAD) && mpu_ok()) {
            float pitch = 0, roll = 0;
            mpu_get_tilt(&pitch, &roll);
            /* Small dead zone so resting desk noise doesn't jitter, but tiny tilts still move. */
            const float dz = 1.2f;
            float roll_d = fabsf(roll) < dz ? 0.0f : (roll > 0 ? roll - dz : roll + dz);
            float pitch_d = fabsf(pitch) < dz ? 0.0f : (pitch > 0 ? pitch - dz : pitch + dz);
            oled_set_pupil(roll_d / 3.5f, pitch_d / 3.5f);
        }

        /* shake → dizzy → angry (highest priority) */
        if (rx == RX_IDLE && mpu_shake_detected()) {
            snprintf(emotion_before, sizeof(emotion_before), "%s", oled_get_emotion());
            rx = RX_DIZZY;
            rx_until = now_ms() + 1500;
            oled_set_emotion("dizzy");
            ws_client_send_state("dizzy", oled_get_display_mode());
            mark_activity();
            ESP_LOGI(TAG, "shake -> dizzy");
        } else if (rx == RX_DIZZY && now_ms() >= rx_until) {
            rx = RX_ANGRY;
            rx_until = now_ms() + 2000;
            oled_set_emotion("angry");
            ws_client_send_state("angry", oled_get_display_mode());
            ESP_LOGI(TAG, "dizzy -> angry");
        } else if (rx == RX_ANGRY && now_ms() >= rx_until) {
            rx = RX_IDLE;
            oled_set_emotion(emotion_before[0] ? emotion_before : "happy");
            ws_client_send_state(oled_get_emotion(), oled_get_display_mode());
            ESP_LOGI(TAG, "angry -> restore %s", oled_get_emotion());
        }

        /* gentle sway → notice the user (wake from sleepy, else curious) */
        if (rx == RX_IDLE && mpu_gentle_sway_detected() && !ws_client_session_active()) {
            snprintf(emotion_before, sizeof(emotion_before), "%s", oled_get_emotion());
            if (strcmp(oled_get_emotion(), "sleepy") == 0) {
                snprintf(emotion_before, sizeof(emotion_before), "happy");
                rx = RX_LOVE; /* timed restore stays happy after wake */
                rx_until = now_ms() + 2800;
                oled_set_emotion("happy");
                ws_client_send_state("happy", oled_get_display_mode());
                ESP_LOGI(TAG, "sway -> wake happy");
            } else {
                rx = RX_SUSPICIOUS;
                rx_until = now_ms() + 2500;
                oled_set_emotion("suspicious");
                ws_client_send_state("suspicious", oled_get_display_mode());
                ESP_LOGI(TAG, "sway -> suspicious");
            }
            mark_activity();
        } else if (rx == RX_SUSPICIOUS && now_ms() >= rx_until) {
            rx = RX_IDLE;
            oled_set_emotion(emotion_before[0] ? emotion_before : "happy");
            ws_client_send_state(oled_get_emotion(), oled_get_display_mode());
        }

        /* timed love end */
        if (rx == RX_LOVE && now_ms() >= rx_until) {
            rx = RX_IDLE;
            oled_set_emotion(emotion_before[0] ? emotion_before : "happy");
            ws_client_send_state(oled_get_emotion(), oled_get_display_mode());
            ESP_LOGI(TAG, "love -> restore %s", oled_get_emotion());
        }

        /* upside-down → sad (hold while flipped) */
        if (mpu_ok() && rx != RX_DIZZY && rx != RX_ANGRY && rx != RX_LOVE) {
            bool upside = mpu_is_upside_down();
            if (upside && !was_upside) {
                if (rx == RX_IDLE || rx == RX_SUSPICIOUS) {
                    if (rx == RX_IDLE) {
                        snprintf(emotion_before, sizeof(emotion_before), "%s", oled_get_emotion());
                    }
                    rx = RX_SAD;
                    oled_set_emotion("sad");
                    ws_client_send_state("sad", oled_get_display_mode());
                    mark_activity();
                    ESP_LOGI(TAG, "upside-down -> sad");
                }
            } else if (!upside && was_upside && rx == RX_SAD) {
                rx = RX_IDLE;
                oled_set_emotion(emotion_before[0] ? emotion_before : "happy");
                ws_client_send_state(oled_get_emotion(), oled_get_display_mode());
                ESP_LOGI(TAG, "upright -> restore %s", oled_get_emotion());
            }
            was_upside = upside;
        }

        /* Presence: soft glance while idle so Nemo feels aware before sleepy. */
        if (rx == RX_IDLE && !ws_client_session_active() &&
            strcmp(oled_get_emotion(), "sleepy") != 0 &&
            strcmp(oled_get_display_mode(), "face") == 0) {
            int64_t idle = now_ms() - s_last_activity_ms;
            if (idle > NEMO_PRESENCE_MS && idle < NEMO_IDLE_SLEEPY_MS &&
                (now_ms() - s_last_presence_ms) > NEMO_PRESENCE_MS) {
                oled_nudge_presence();
                s_last_presence_ms = now_ms();
                ESP_LOGI(TAG, "presence nudge");
            }
        }

        if (rx == RX_IDLE &&
            (now_ms() - s_last_activity_ms) > NEMO_IDLE_SLEEPY_MS) {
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

static void soft_delay_ms(int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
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

    /* Soft-start: let USB/3V3 rail settle before loading peripherals (breadboard-friendly) */
    ESP_LOGI(TAG, "soft-start: rail settle");
    soft_delay_ms(500);

    ESP_LOGI(TAG, "soft-start: OLED");
    oled_init();
    oled_show_boot_splash(); /* WELCOME → animated NEMO (self-timed) */
    oled_set_emotion("happy");
    soft_delay_ms(150);

    ESP_LOGI(TAG, "soft-start: MPU");
    mpu_init();
    soft_delay_ms(150);

    ESP_LOGI(TAG, "soft-start: touch");
    touch_init();
    soft_delay_ms(200);

    ESP_LOGI(TAG, "soft-start: audio (mic then amp)");
    audio_init();
    soft_delay_ms(300);

    status_led_wifi_wait();
    ESP_LOGI(TAG, "soft-start: Wi-Fi");
    wifi_init_sta();
    init_sntp();

    ws_client_set_callbacks(on_emotion, on_mode, on_weather, on_pcm);
    ws_client_set_weather_data_cb(on_weather_data);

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

    /* Priority 4: must stay BELOW the websocket task (5) or it starves Wi-Fi/WS. */
    xTaskCreate(mic_stream_task, "mic", 6144, NULL, 4, NULL);
    xTaskCreate(app_loop, "app_loop", 6144, NULL, 5, NULL);
}
