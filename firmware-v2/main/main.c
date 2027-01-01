#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_i2s_v2.h"
#include "display_tft.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "motor_controller.h"
#include "nemo_v2_config.h"
#include "nvs_flash.h"
#include "touch_v2.h"
#include "ws_client_v2.h"

static const char *TAG = "nemo_v2";

typedef enum {
    ROBOT_IDLE_AWAKE = 0,
    ROBOT_SLEEPING,
    ROBOT_ACTIVE,
} robot_state_t;

#define WEATHER_AUTO_RETURN_MS (30 * 1000) /* kembali ke wajah terakhir setelah 30 detik di mode cuaca */

static volatile robot_state_t s_state = ROBOT_IDLE_AWAKE;
static int s_display_mode = 0; /* 0=face, 1=clock, 2=weather */
static volatile int64_t s_last_activity_ms = 0;
static int64_t s_next_idle_move_ms = 0;
static int64_t s_temp_emo_until_ms = 0;
static int64_t s_weather_entered_ms = 0;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void schedule_next_idle_move(int64_t now)
{
    uint32_t span = NEMO_IDLE_RANDOM_MAX_MS - NEMO_IDLE_RANDOM_MIN_MS;
    s_next_idle_move_ms = now + NEMO_IDLE_RANDOM_MIN_MS + (esp_random() % span);
}

static void cycle_display_mode(void)
{
    s_display_mode = (s_display_mode + 1) % 3;
    const char *modes[3] = {"face", "clock", "weather"};
    display_tft_set_mode(modes[s_display_mode]);
    if (s_display_mode == 2) {
        s_weather_entered_ms = now_ms();
        /* Otomatis refresh cuaca (aman jika BE offline: tetap pakai latest / tampil MENUNGGU) */
        ws_v2_send_weather_request();
    }
}

static void play_pet_reaction(int64_t now)
{
    s_display_mode = 0;
    display_tft_set_mode("face");
    display_tft_set_sleeping(false);
    uint32_t pick = esp_random() % 3;
    if (pick == 0) {
        display_tft_set_emotion("love");
        motor_enqueue_action("wiggle", 0, 0);
    } else if (pick == 1) {
        display_tft_set_emotion("laugh");
        motor_enqueue_action("happy_dance", 0, 0);
    } else {
        display_tft_set_emotion("wink");
        motor_enqueue_action("curious_peek", 0, 0);
    }
    s_temp_emo_until_ms = now + 3500;
    ESP_LOGI(TAG, "Pet reaction triggered (%u)", (unsigned)pick);
}

/* --- WebSocket Callbacks --- */
static void on_ws_emotion(const char *emotion)
{
    s_last_activity_ms = now_ms();
    s_temp_emo_until_ms = 0;
    display_tft_set_emotion(emotion);
}

static void on_ws_display_mode(const char *mode)
{
    s_last_activity_ms = now_ms();
    if (!mode || strcmp(mode, "face") == 0) s_display_mode = 0;
    else if (strcmp(mode, "clock") == 0) s_display_mode = 1;
    else if (strcmp(mode, "weather") == 0) {
        s_display_mode = 2;
        s_weather_entered_ms = now_ms();
    }
    display_tft_set_mode(mode);
}

static void on_ws_voice_state(const char *state)
{
    s_last_activity_ms = now_ms();
    display_tft_set_voice_state(state);
    if (!state) return;

    if (strcmp(state, "listening") == 0 ||
        strcmp(state, "thinking") == 0 ||
        strcmp(state, "speaking") == 0) {
        /* Otomatis balik ke mode face saat sesi suara Gemini aktif */
        s_state = ROBOT_ACTIVE;
        s_display_mode = 0;
        s_temp_emo_until_ms = 0;
        display_tft_set_mode("face");
        display_tft_set_sleeping(false);
        if (strcmp(state, "listening") == 0) {
            motor_stop();
        }
    } else if (strcmp(state, "sleep") == 0) {
        s_state = ROBOT_SLEEPING;
        motor_stop();
        display_tft_set_sleeping(true);
    }
}

static void on_ws_motor(const char *action, int speed, int duration_ms)
{
    s_last_activity_ms = now_ms();
    motor_enqueue_action(action, speed, duration_ms);
}

static void on_ws_session_end(const char *mode)
{
    s_last_activity_ms = now_ms();
    s_temp_emo_until_ms = 0;
    if (mode && strcmp(mode, "sleep") == 0) {
        s_state = ROBOT_SLEEPING;
        motor_stop();
        display_tft_set_sleeping(true);
    } else {
        s_state = ROBOT_IDLE_AWAKE;
        display_tft_set_sleeping(false);
        display_tft_set_emotion("happy");
        schedule_next_idle_move(s_last_activity_ms);
    }
}

static void on_ws_weather(float temp_c, const char *desc, float wind_kmh)
{
    display_tft_set_weather(temp_c, desc, wind_kmh);
}

#define WAKE_RING_SAMPLES (NEMO_MIC_RATE_HZ * 2) /* 2.0 s @ 16 kHz = 64 KB */

static void send_wake_ring_clip(const int16_t *ring, size_t count, size_t write_pos)
{
    if (!ring || count == 0 || !ws_v2_connected()) return;
    ws_v2_send_wake_clip_start(NEMO_MIC_RATE_HZ);

    /* Hitung posisi awal (sampel tertua) di ring buffer sirkular */
    size_t start = (count < WAKE_RING_SAMPLES) ? 0 : write_pos;
    size_t sent = 0;
    static int16_t chunk[640]; /* static agar tidak memakan stack task mic_v2 */
    while (sent < count && ws_v2_connected()) {
        size_t take = count - sent;
        if (take > 640) take = 640;
        for (size_t i = 0; i < take; i++) {
            chunk[i] = ring[(start + sent + i) % WAKE_RING_SAMPLES];
        }
        ws_v2_send_audio(chunk, take);
        sent += take;
        vTaskDelay(pdMS_TO_TICKS(15)); /* pacing lebih halus agar TCP buffer Wi-Fi tidak penuh */
    }
}

/* --- Mic Task: streaming audio 16 kHz saat ACTIVE & ring buffer ~2s untuk wake_check --- */
static void mic_task(void *arg)
{
    (void)arg;
    int16_t buf[640]; /* 40 ms @ 16 kHz */
    int16_t *wake_ring = heap_caps_malloc(WAKE_RING_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wake_ring) {
        wake_ring = malloc(WAKE_RING_SAMPLES * sizeof(int16_t));
    }
    if (!wake_ring) {
        ESP_LOGE(TAG, "Failed to allocate 2s wake ring buffer!");
    } else {
        ESP_LOGI(TAG, "Wake ring buffer ready (%d samples / 2.0s)", WAKE_RING_SAMPLES);
    }
    size_t ring_pos = 0;
    size_t ring_count = 0;

    bool vad_in_speech = false;
    int vad_peak_rms = 0;
    int64_t vad_start_ms = 0;
    int64_t vad_last_loud_ms = 0;
    int64_t wake_cooldown_until_ms = 0;

    while (1) {
        int n = audio_v2_read_mic(buf, 640);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (s_state == ROBOT_ACTIVE) {
            vad_in_speech = false;
            vad_peak_rms = 0;
            ring_pos = 0;
            ring_count = 0;
            if (audio_v2_capture_enabled() && !audio_v2_playback_active()) {
                ws_v2_send_audio(buf, (size_t)n);
            }
            continue;
        }

        /* Standby local VAD + ring buffer ~2s untuk verifikasi "Halo Nemo" / "Hai Nemo" di backend */
        if (audio_v2_playback_active() || !ws_v2_connected()) {
            vad_in_speech = false;
            vad_peak_rms = 0;
            ring_pos = 0;
            ring_count = 0;
            continue;
        }

        /* Simpan frame audio terbaru ke ring buffer sirkular */
        if (wake_ring) {
            for (int i = 0; i < n; i++) {
                wake_ring[ring_pos] = buf[i];
                ring_pos = (ring_pos + 1) % WAKE_RING_SAMPLES;
                if (ring_count < WAKE_RING_SAMPLES) {
                    ring_count++;
                }
            }
        }

        int64_t sum_sq = 0;
        for (int i = 0; i < n; i++) {
            int32_t v = buf[i];
            sum_sq += (int64_t)v * (int64_t)v;
        }
        int rms = (int)sqrt((double)sum_sq / (double)n);
        int64_t now = now_ms();

        if (rms >= NEMO_WAKE_VAD_RMS) {
            if (!vad_in_speech && now >= wake_cooldown_until_ms) {
                vad_in_speech = true;
                vad_start_ms = now;
                vad_peak_rms = rms;
            } else if (vad_in_speech && rms > vad_peak_rms) {
                vad_peak_rms = rms;
            }
            vad_last_loud_ms = now;
        } else if (vad_in_speech && (now - vad_last_loud_ms) >= NEMO_WAKE_END_SILENCE_MS) {
            int64_t dur = vad_last_loud_ms - vad_start_ms;
            int peak = vad_peak_rms;
            vad_in_speech = false;
            vad_peak_rms = 0;
            if (dur >= NEMO_WAKE_MIN_MS && dur <= 3500) {
                ESP_LOGI(TAG, "Standby VAD trigger: dur=%lldms peak_rms=%d -> sending %u samples wake clip",
                         (long long)dur, peak, (unsigned)ring_count);
                send_wake_ring_clip(wake_ring, ring_count, ring_pos);
                ws_v2_send_wake_check("halo nemo", false, peak, (int)dur);
                ring_pos = 0;
                ring_count = 0;
                wake_cooldown_until_ms = now + 2500;
            }
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_LOGI(TAG, "Starting Nemo v2.0 (Wheeled AI Desk Robot)...");

    motor_init();
    display_tft_init();
    touch_v2_init();
    audio_v2_init();

    ws_v2_callbacks_t cbs = {
        .on_emotion = on_ws_emotion,
        .on_display_mode = on_ws_display_mode,
        .on_voice_state = on_ws_voice_state,
        .on_motor = on_ws_motor,
        .on_session_end = on_ws_session_end,
        .on_weather = on_ws_weather,
    };
    ws_v2_init(&cbs);
    xTaskCreate(mic_task, "mic_v2", 8192, NULL, 5, NULL);

    int64_t t0 = now_ms();
    s_last_activity_ms = t0;
    schedule_next_idle_move(t0);
    display_tft_set_emotion("happy");
    motor_enqueue_action("greeting_roll", 0, 0);

    const char *idle_actions[] = {"look_around", "wiggle", "nod_yes", "curious_peek", "sleepy_sway"};

    while (1) {
        touch_evt_t evt = touch_v2_poll();
        int64_t now = now_ms();

        if (evt == TOUCH_EVT_SINGLE_TAP || evt == TOUCH_EVT_DOUBLE_TAP) {
            s_last_activity_ms = now;
            if (s_state == ROBOT_SLEEPING) {
                s_state = ROBOT_IDLE_AWAKE;
                s_display_mode = 0;
                display_tft_set_sleeping(false);
                display_tft_set_mode("face");
                display_tft_set_emotion("surprised");
                motor_enqueue_action("greeting_roll", 0, 0);
                s_temp_emo_until_ms = now + 2200;
                schedule_next_idle_move(now);
                ESP_LOGI(TAG, "Woke up via touch tap");
            } else if (s_state == ROBOT_ACTIVE) {
                motor_stop();
                display_tft_set_emotion("shy");
            } else {
                cycle_display_mode();
                ESP_LOGI(TAG, "Touch tap -> display mode index %d", s_display_mode);
            }
        } else if (evt == TOUCH_EVT_PET) {
            s_last_activity_ms = now;
            if (s_state == ROBOT_SLEEPING) s_state = ROBOT_IDLE_AWAKE;
            if (s_state != ROBOT_ACTIVE) {
                play_pet_reaction(now);
                schedule_next_idle_move(now);
            }
        } else if (evt == TOUCH_EVT_TICKLE) {
            s_last_activity_ms = now;
            if (s_state == ROBOT_SLEEPING) s_state = ROBOT_IDLE_AWAKE;
            if (s_state != ROBOT_ACTIVE) {
                s_display_mode = 0;
                display_tft_set_mode("face");
                display_tft_set_sleeping(false);
                display_tft_set_emotion("laugh");
                motor_enqueue_action("happy_dance", 0, 0);
                s_temp_emo_until_ms = now + 3500;
                schedule_next_idle_move(now);
                ESP_LOGI(TAG, "Tickle mode (3x rapid tap)!");
            }
        } else if (evt == TOUCH_EVT_HOLD_SLEEP) {
            if (s_state == ROBOT_ACTIVE) {
                ws_v2_send_session_end();
                audio_v2_set_capture_enabled(false);
            }
            s_state = ROBOT_SLEEPING;
            s_temp_emo_until_ms = 0;
            motor_stop();
            display_tft_set_sleeping(true);
            ESP_LOGI(TAG, "Forced SLEEPING via 4s touch hold");
        }

        if (s_state == ROBOT_IDLE_AWAKE) {
            if (s_display_mode == 2 && s_weather_entered_ms > 0 &&
                (now - s_weather_entered_ms) >= WEATHER_AUTO_RETURN_MS) {
                /* Otomatis kembali ke wajah terakhir tanpa mereset ekspresi terakhir */
                s_display_mode = 0;
                s_weather_entered_ms = 0;
                display_tft_set_mode("face");
                ESP_LOGI(TAG, "Weather mode idle 30s -> auto-return to last face");
            }
            if (s_temp_emo_until_ms > 0 && now >= s_temp_emo_until_ms) {
                s_temp_emo_until_ms = 0;
                display_tft_set_emotion("happy");
            }
            if ((now - s_last_activity_ms) >= NEMO_SLEEP_TIMEOUT_MS) {
                s_state = ROBOT_SLEEPING;
                motor_stop();
                display_tft_set_sleeping(true);
                ESP_LOGI(TAG, "Auto SLEEPING (idle timeout)");
            } else if (now >= s_next_idle_move_ms) {
                const char *act = idle_actions[esp_random() % 5];
                motor_enqueue_action(act, 145, 0);
                schedule_next_idle_move(now);
            }
        }

        display_tft_tick();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
