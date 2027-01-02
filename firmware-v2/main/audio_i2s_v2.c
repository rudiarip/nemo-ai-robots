#include "audio_i2s_v2.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nemo_v2_config.h"
#include "pins_v2.h"

static const char *TAG = "audio_v2";
static i2s_chan_handle_t s_rx;
static i2s_chan_handle_t s_tx;
static bool s_ok;
static bool s_capture;
static QueueHandle_t s_play_q;
static QueueHandle_t s_free_q;
static uint8_t *s_play_pool;
static float s_dc_prev_x, s_dc_prev_y;

#define PLAY_QUEUE_SLOTS      28    /* 28 x 40 ms ≈ 1.1 s */
#define PLAY_SLOT_BYTES       1280  /* 40 ms @ 16 kHz PCM16 mono */
#define PLAY_PREBUFFER_FRAMES 3     /* ~120 ms */
#define PLAY_PREBUFFER_MAX_MS 200
#define PLAY_TAIL_MS          150

typedef struct {
    uint8_t slot;
    uint16_t len;
} play_msg_t;

static volatile uint32_t s_last_play_tick;
static volatile bool s_playing;
static volatile float s_gain = 1.0f;

void audio_v2_set_gain(float gain)
{
    if (gain < 0.2f) gain = 0.2f;
    if (gain > 2.0f) gain = 2.0f;
    s_gain = gain;
    ESP_LOGI(TAG, "Speaker gain set to %.2f", s_gain);
}

static void play_task(void *arg)
{
    (void)arg;
    play_msg_t msg;
    bool playing = false;
    TickType_t first = 0;
    static int32_t tx32[PLAY_SLOT_BYTES / 2];

    while (1) {
        UBaseType_t queued = uxQueueMessagesWaiting(s_play_q);
        if (!playing) {
            if (queued == 0) {
                first = 0;
                s_playing = false;
                vTaskDelay(1);
                continue;
            }
            if (first == 0) {
                first = xTaskGetTickCount();
            }
            if (queued >= PLAY_PREBUFFER_FRAMES ||
                (xTaskGetTickCount() - first) >= pdMS_TO_TICKS(PLAY_PREBUFFER_MAX_MS)) {
                playing = true;
            } else {
                vTaskDelay(1);
                continue;
            }
        }
        if (xQueueReceive(s_play_q, &msg, pdMS_TO_TICKS(160)) != pdTRUE) {
            playing = false;
            s_playing = false;
            first = 0;
            continue;
        }
        if (!s_tx || !s_play_pool || msg.slot >= PLAY_QUEUE_SLOTS || !msg.len) {
            if (msg.slot < PLAY_QUEUE_SLOTS) {
                xQueueSend(s_free_q, &msg.slot, 0);
            }
            continue;
        }
        s_playing = true;
        s_last_play_tick = xTaskGetTickCount();
        size_t written = 0;
        const int16_t *pcm16 = (const int16_t *)(s_play_pool + ((size_t)msg.slot * PLAY_SLOT_BYTES));
        int samples = (int)(msg.len / sizeof(int16_t));
        if (samples > (PLAY_SLOT_BYTES / 2)) samples = PLAY_SLOT_BYTES / 2;
        for (int i = 0; i < samples; i++) {
            float v = (float)pcm16[i] * s_gain;
            if (v > 32767.0f) v = 32767.0f;
            else if (v < -32768.0f) v = -32768.0f;
            tx32[i] = ((int32_t)(int16_t)v) << 16;
        }
        esp_err_t werr = i2s_channel_write(s_tx, tx32, (size_t)samples * sizeof(int32_t), &written, pdMS_TO_TICKS(500));
        static bool s_logged_first_tx = false;
        if (werr != ESP_OK) {
            ESP_LOGW(TAG, "i2s TX write err=%s (samples=%d)", esp_err_to_name(werr), samples);
        } else if (!s_logged_first_tx) {
            s_logged_first_tx = true;
            ESP_LOGI(TAG, "First speaker TX frame OK: samples=%d written=%uB", samples, (unsigned)written);
        }
        s_last_play_tick = xTaskGetTickCount();
        xQueueSend(s_free_q, &msg.slot, 0);
    }
}

/* Set ke 1 untuk mode tes speaker berulang (880Hz + 1320Hz tiap ~1.7 dtk), 0 untuk normal */
#define AUDIO_SPEAKER_TEST_MODE 0

#if AUDIO_SPEAKER_TEST_MODE
static void write_tone(float freq_hz, int duration_ms, float amp)
{
    static int32_t buf32[320];
    const int sr = NEMO_MIC_RATE_HZ;
    const int total = (sr * duration_ms) / 1000;
    const int fade = sr / 100; /* 10 ms fade-in/out */
    for (int pos = 0; pos < total; pos += 320) {
        int n = total - pos;
        if (n > 320) n = 320;
        for (int i = 0; i < n; i++) {
            int idx = pos + i;
            float env = 1.0f;
            if (idx < fade) env = (float)idx / (float)fade;
            else if (idx > total - fade) env = (float)(total - idx) / (float)fade;
            float s = sinf(2.0f * 3.14159265f * freq_hz * (float)idx / (float)sr);
            int16_t pcm = (int16_t)(s * amp * env);
            buf32[i] = ((int32_t)pcm) << 16;
        }
        size_t w = 0;
        esp_err_t err = i2s_channel_write(s_tx, buf32, (size_t)n * sizeof(int32_t), &w, pdMS_TO_TICKS(500));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "[SPK TEST] write err=%s", esp_err_to_name(err));
            return;
        }
    }
}

static void speaker_test_task(void *arg)
{
    (void)arg;
    int cycle = 0;
    while (1) {
        cycle++;
        write_tone(880.0f, 250, 22000.0f);
        write_tone(1320.0f, 250, 22000.0f);
        ESP_LOGI(TAG, "[SPK TEST] beep-boop #%d OK (BCLK=%d WS=%d DOUT=%d)",
                 cycle, PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_AMP_DIN);
        vTaskDelay(pdMS_TO_TICKS(1200));
    }
}
#endif

void audio_v2_init(void)
{
    s_play_q = xQueueCreate(PLAY_QUEUE_SLOTS, sizeof(play_msg_t));
    s_free_q = xQueueCreate(PLAY_QUEUE_SLOTS, sizeof(uint8_t));
    s_play_pool = calloc(PLAY_QUEUE_SLOTS, PLAY_SLOT_BYTES);
    if (s_free_q && s_play_pool) {
        for (uint8_t i = 0; i < PLAY_QUEUE_SLOTS; i++) {
            xQueueSend(s_free_q, &i, 0);
        }
    }

    /* Full-duplex 1 port I2S_NUM_0: INMP441 & MAX98357 share BCLK (GPIO8) and WS (GPIO9) @ 16 kHz, 32-bit slot */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 320;
    chan_cfg.auto_clear = true;

    if (i2s_new_channel(&chan_cfg, &s_tx, &s_rx) != ESP_OK) {
        ESP_LOGW(TAG, "I2S full-duplex channel creation failed");
        return;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(NEMO_MIC_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCLK,
            .ws = PIN_I2S_WS,
            .dout = PIN_I2S_AMP_DIN,
            .din = PIN_I2S_MIC_SD,
            .invert_flags = {false, false, false},
        },
    };
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    i2s_std_config_t tx_cfg = std_cfg;
    tx_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH; /* MAX98357 always plays mono on L+R regardless of SD pin */

    esp_err_t err = i2s_channel_init_std_mode(s_tx, &tx_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TX init failed: %s", esp_err_to_name(err));
    } else {
        err = i2s_channel_enable(s_tx);
        ESP_LOGI(TAG, "TX channel enable (BCLK=%d WS=%d DOUT=%d): %s",
                 PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_AMP_DIN, esp_err_to_name(err));
    }

    err = i2s_channel_init_std_mode(s_rx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RX init failed: %s", esp_err_to_name(err));
    } else {
        err = i2s_channel_enable(s_rx);
        ESP_LOGI(TAG, "RX channel enable (DIN=%d): %s", PIN_I2S_MIC_SD, esp_err_to_name(err));
    }

#if AUDIO_SPEAKER_TEST_MODE
    (void)play_task;
    ESP_LOGW(TAG, "=== SPEAKER TEST MODE AKTIF (loop 880Hz + 1320Hz tiap 1.7 dtk) ===");
    xTaskCreate(speaker_test_task, "spk_test", 4096, NULL, 6, NULL);
#else
    xTaskCreate(play_task, "spk_v2", 4096, NULL, 6, NULL);
#endif
    s_ok = true;
    ESP_LOGI(TAG, "Full-duplex I2S 32-bit ready @ %dHz (BCLK=%d WS=%d MIC_SD=%d AMP_DIN=%d)",
             NEMO_MIC_RATE_HZ, PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_MIC_SD, PIN_I2S_AMP_DIN);
}

bool audio_v2_ok(void) { return s_ok; }
void audio_v2_set_capture_enabled(bool on) { s_capture = on; }
bool audio_v2_capture_enabled(void) { return s_capture; }

bool audio_v2_playback_active(void)
{
    if (s_play_q && uxQueueMessagesWaiting(s_play_q) > 0) return true;
    if (s_playing) return true;
    return s_last_play_tick != 0 &&
           (xTaskGetTickCount() - s_last_play_tick) < pdMS_TO_TICKS(PLAY_TAIL_MS);
}

void audio_v2_flush(void)
{
    if (!s_play_q || !s_free_q) return;
    play_msg_t msg;
    while (xQueueReceive(s_play_q, &msg, 0) == pdTRUE) {
        if (msg.slot < PLAY_QUEUE_SLOTS) {
            xQueueSend(s_free_q, &msg.slot, 0);
        }
    }
    s_playing = false;
    s_last_play_tick = 0;
}

void audio_v2_play_pcm(const uint8_t *data, size_t len)
{
    if (!s_ok || !data || !len || !s_play_q || !s_free_q || !s_play_pool) return;
    while (len > 0) {
        size_t chunk = len > PLAY_SLOT_BYTES ? PLAY_SLOT_BYTES : len;
        uint8_t slot = 0;
        if (xQueueReceive(s_free_q, &slot, pdMS_TO_TICKS(120)) != pdTRUE) {
            play_msg_t old;
            if (xQueueReceive(s_play_q, &old, 0) != pdTRUE) return;
            slot = old.slot;
        }
        memcpy(s_play_pool + ((size_t)slot * PLAY_SLOT_BYTES), data, chunk);
        play_msg_t msg = {.slot = slot, .len = (uint16_t)chunk};
        if (xQueueSend(s_play_q, &msg, 0) != pdTRUE) {
            xQueueSend(s_free_q, &slot, 0);
            return;
        }
        data += chunk;
        len -= chunk;
    }
}

static void sfx_append_sweep(float f_start, float f_end, int dur_ms, float amp, float am_hz, float am_depth)
{
    static int16_t buf[640]; /* 40 ms @ 16 kHz */
    const int sr = NEMO_MIC_RATE_HZ;
    const int total = (sr * dur_ms) / 1000;
    const int fade = (total < 160) ? (total / 4) : 120;
    float phase = 0.0f;
    for (int pos = 0; pos < total; pos += 640) {
        int n = total - pos;
        if (n > 640) n = 640;
        for (int i = 0; i < n; i++) {
            int idx = pos + i;
            float t = (float)idx / (float)(total > 1 ? total - 1 : 1);
            float f = f_start + (f_end - f_start) * t;
            phase += 2.0f * 3.14159265f * f / (float)sr;
            float env = 1.0f;
            if (idx < fade) env = (float)idx / (float)(fade > 0 ? fade : 1);
            else if (idx > total - fade) env = (float)(total - idx) / (float)(fade > 0 ? fade : 1);
            float am = 1.0f;
            if (am_hz > 0.0f) {
                am = (1.0f - am_depth) + am_depth * (0.5f + 0.5f * sinf(2.0f * 3.14159265f * am_hz * (float)idx / (float)sr));
            }
            float sample = sinf(phase) * amp * env * am;
            if (sample > 30000.0f) sample = 30000.0f;
            if (sample < -30000.0f) sample = -30000.0f;
            buf[i] = (int16_t)sample;
        }
        audio_v2_play_pcm((const uint8_t *)buf, (size_t)n * sizeof(int16_t));
    }
}

static void sfx_append_silence(int dur_ms)
{
    static const int16_t zeros[320] = {0}; /* 20 ms */
    int rem = (NEMO_MIC_RATE_HZ * dur_ms) / 1000;
    while (rem > 0) {
        int n = rem > 320 ? 320 : rem;
        audio_v2_play_pcm((const uint8_t *)zeros, (size_t)n * sizeof(int16_t));
        rem -= n;
    }
}

void audio_v2_play_sfx(nemo_sfx_t sfx)
{
#if AUDIO_SPEAKER_TEST_MODE
    (void)sfx;
    return;
#else
    if (!s_ok || audio_v2_playback_active()) return;
    switch (sfx) {
    case SFX_WAKE:
        /* Ceria naik: bip-biiip! */
        sfx_append_sweep(520.0f, 780.0f, 80, 14000.0f, 0.0f, 0.0f);
        sfx_append_silence(20);
        sfx_append_sweep(780.0f, 1240.0f, 120, 16000.0f, 0.0f, 0.0f);
        break;
    case SFX_PURR:
        /* Dengkuran hangat saat dielus */
        sfx_append_sweep(170.0f, 210.0f, 180, 11000.0f, 28.0f, 0.65f);
        sfx_append_silence(30);
        sfx_append_sweep(190.0f, 150.0f, 180, 10000.0f, 26.0f, 0.65f);
        break;
    case SFX_CHUCKLE:
        /* Tawa kecil: hi-hi-hi! */
        sfx_append_sweep(460.0f, 680.0f, 70, 14500.0f, 0.0f, 0.0f);
        sfx_append_silence(25);
        sfx_append_sweep(540.0f, 780.0f, 70, 15000.0f, 0.0f, 0.0f);
        sfx_append_silence(25);
        sfx_append_sweep(640.0f, 920.0f, 85, 15500.0f, 0.0f, 0.0f);
        break;
    case SFX_SLEEP:
        /* Nada turun lembut saat mulai tidur */
        sfx_append_sweep(580.0f, 380.0f, 160, 11000.0f, 0.0f, 0.0f);
        sfx_append_silence(35);
        sfx_append_sweep(380.0f, 220.0f, 260, 9500.0f, 0.0f, 0.0f);
        break;
    case SFX_BLIP:
    default:
        sfx_append_sweep(680.0f, 880.0f, 55, 11500.0f, 0.0f, 0.0f);
        break;
    }
#endif
}

int audio_v2_read_mic(int16_t *buf, int max_samples)
{
    if (!s_ok || !s_rx || !buf || max_samples <= 0) return 0;
    static int32_t rx32[640];
    size_t bytes_read = 0;
    int n = max_samples > 640 ? 640 : max_samples;
    i2s_channel_read(s_rx, rx32, (size_t)n * sizeof(int32_t), &bytes_read, pdMS_TO_TICKS(60));
    int samples = (int)(bytes_read / sizeof(int32_t));
    for (int i = 0; i < samples; i++) {
        /* INMP441 mengirim 24-bit left-aligned pada slot 32-bit; geser >> 15 untuk headroom & gain optimal */
        float x = (float)(rx32[i] >> 15);
        float y = x - s_dc_prev_x + 0.995f * s_dc_prev_y;
        s_dc_prev_x = x;
        s_dc_prev_y = y;
        y *= 2.0f;
        if (y > 32767.0f) y = 32767.0f;
        else if (y < -32768.0f) y = -32768.0f;
        buf[i] = (int16_t)y;
    }
    return samples;
}
