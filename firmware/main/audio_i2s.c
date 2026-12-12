#include "audio_i2s.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nemo_config.h"
#include "pins.h"

static const char *TAG = "audio";
static i2s_chan_handle_t s_rx;
static i2s_chan_handle_t s_tx;
static bool s_ok;
static bool s_capture;
static QueueHandle_t s_play_q;
static QueueHandle_t s_free_q;
static uint8_t *s_play_pool; /* fixed pool: zero per-frame malloc/free fragmentation */
static bool s_mic_ready;
static int s_last_rx_err;
static float s_dc_prev_x, s_dc_prev_y;

/* Jitter buffer for LAN (and mild Wi-Fi jitter). Smaller prebuffer = faster first
 * word; DMA silence (auto_clear) covers brief underruns without buzz. */
#define PLAY_QUEUE_SLOTS 28      /* 28 x 40 ms ≈ 1.1 s */
#define PLAY_SLOT_BYTES 1920     /* 40 ms @ 24 kHz PCM16 mono */
#define PLAY_PREBUFFER_FRAMES 3  /* ~120 ms before first sample */
#define PLAY_PREBUFFER_MAX_MS 200
#define PLAY_TAIL_MS 280         /* keep mic TX off briefly after speech */

typedef struct {
    uint8_t slot;
    uint16_t len;
} play_msg_t;

static volatile uint32_t s_last_play_tick;
static volatile bool s_playing;

static void play_task(void *arg)
{
    (void)arg;
    play_msg_t msg;
    bool playing = false;
    TickType_t first = 0;
    while (1) {
        UBaseType_t queued = uxQueueMessagesWaiting(s_play_q);
        if (!playing) {
            if (queued == 0) {
                first = 0;
                s_playing = false;
                vTaskDelay(1); /* tick = 10 ms */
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
            playing = false; /* underrun / end of reply: refill before resuming */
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
        const uint8_t *buf = s_play_pool + ((size_t)msg.slot * PLAY_SLOT_BYTES);
        i2s_channel_write(s_tx, buf, msg.len, &written, pdMS_TO_TICKS(500));
        s_last_play_tick = xTaskGetTickCount();
        xQueueSend(s_free_q, &msg.slot, 0);
    }
}

bool audio_playback_active(void)
{
    if (s_play_q && uxQueueMessagesWaiting(s_play_q) > 0) {
        return true;
    }
    if (s_playing) {
        return true;
    }
    return (xTaskGetTickCount() - s_last_play_tick) < pdMS_TO_TICKS(PLAY_TAIL_MS) &&
           s_last_play_tick != 0;
}

void audio_flush(void)
{
    if (!s_play_q || !s_free_q) {
        return;
    }
    play_msg_t msg;
    while (xQueueReceive(s_play_q, &msg, 0) == pdTRUE) {
        if (msg.slot < PLAY_QUEUE_SLOTS) {
            xQueueSend(s_free_q, &msg.slot, 0);
        }
    }
    s_playing = false;
    s_last_play_tick = 0;
}

void audio_init(void)
{
    s_play_q = xQueueCreate(PLAY_QUEUE_SLOTS, sizeof(play_msg_t));
    s_free_q = xQueueCreate(PLAY_QUEUE_SLOTS, sizeof(uint8_t));
    s_play_pool = calloc(PLAY_QUEUE_SLOTS, PLAY_SLOT_BYTES);
    if (s_free_q && s_play_pool) {
        for (uint8_t i = 0; i < PLAY_QUEUE_SLOTS; i++) {
            xQueueSend(s_free_q, &i, 0);
        }
    } else {
        ESP_LOGE(TAG, "failed to allocate %d B audio pool", PLAY_QUEUE_SLOTS * PLAY_SLOT_BYTES);
    }

    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    /* Speaker: ~80 ms DMA buffering; emit silence (not a repeated buffer) on underrun. */
    tx_chan_cfg.dma_desc_num = 6;
    tx_chan_cfg.dma_frame_num = 320;
    tx_chan_cfg.auto_clear = true;

    esp_err_t err = i2s_new_channel(&rx_chan_cfg, NULL, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "I2S RX channel failed: %s", esp_err_to_name(err));
        return;
    }
    err = i2s_new_channel(&tx_chan_cfg, &s_tx, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "I2S TX channel failed: %s", esp_err_to_name(err));
        return;
    }

    i2s_std_config_t rx_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(NEMO_MIC_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg =
            {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = PIN_I2S_MIC_SCK,
                .ws = PIN_I2S_MIC_WS,
                .dout = I2S_GPIO_UNUSED,
                .din = PIN_I2S_MIC_SD,
                .invert_flags = {false, false, false},
            },
    };
    rx_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    i2s_std_config_t tx_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(NEMO_SPK_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg =
            {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = PIN_I2S_AMP_BCLK,
                .ws = PIN_I2S_AMP_LRC,
                .dout = PIN_I2S_AMP_DIN,
                .din = I2S_GPIO_UNUSED,
                .invert_flags = {false, false, false},
            },
    };

    err = i2s_channel_init_std_mode(s_rx, &rx_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mic init failed: %s (OK if mic not wired yet)", esp_err_to_name(err));
    } else {
        err = i2s_channel_enable(s_rx);
        s_mic_ready = (err == ESP_OK);
        ESP_LOGI(TAG, "mic channel enable: %s", esp_err_to_name(err));
    }

    /* Soft-start: let 3V3 settle before clocking the amp (largest inrush) */
    vTaskDelay(pdMS_TO_TICKS(250));

    err = i2s_channel_init_std_mode(s_tx, &tx_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "amp init failed: %s (OK if MAX98357 not wired yet)", esp_err_to_name(err));
    } else {
        i2s_channel_enable(s_tx);
    }

    xTaskCreate(play_task, "spk", 4096, NULL, 6, NULL); /* above mic/ws so underruns are rare */
    s_ok = true;
    ESP_LOGI(TAG, "I2S ready mic=%dHz amp=%dHz (hardware may be absent)", NEMO_MIC_RATE_HZ,
             NEMO_SPK_RATE_HZ);
}

bool audio_ok(void)
{
    return s_ok;
}

void audio_set_capture_enabled(bool on)
{
    s_capture = on;
    ESP_LOGI(TAG, "capture %s", on ? "ON" : "OFF");
}

bool audio_capture_enabled(void)
{
    return s_capture;
}

void audio_play_pcm(const uint8_t *data, size_t len)
{
    if (!s_ok || !data || !len || !s_play_q || !s_free_q || !s_play_pool) {
        return;
    }
    while (len > 0) {
        size_t chunk = len > PLAY_SLOT_BYTES ? PLAY_SLOT_BYTES : len;
        uint8_t slot = 0;
        /* Prefer waiting over dropping — a dropped frame is an audible hole. */
        if (xQueueReceive(s_free_q, &slot, pdMS_TO_TICKS(120)) != pdTRUE) {
            /* Pool still full: reclaim oldest queued frame (keeps latency bounded). */
            play_msg_t old;
            if (xQueueReceive(s_play_q, &old, 0) != pdTRUE) {
                return;
            }
            slot = old.slot;
        }
        memcpy(s_play_pool + ((size_t)slot * PLAY_SLOT_BYTES), data, chunk);
        play_msg_t msg = {
            .slot = slot,
            .len = (uint16_t)chunk,
        };
        if (xQueueSend(s_play_q, &msg, 0) != pdTRUE) {
            xQueueSend(s_free_q, &slot, 0);
            return;
        }
        data += chunk;
        len -= chunk;
    }
}

int audio_last_mic_error(void)
{
    return s_last_rx_err;
}

bool audio_mic_ready(void)
{
    return s_mic_ready;
}

int audio_read_mic(int16_t *buf, int max_samples)
{
    if (!s_ok || !s_rx || !s_mic_ready || !buf || max_samples <= 0) {
        return 0;
    }

    /* INMP441: 24-bit data in a 32-bit slot */
    int32_t raw[320];
    int n = max_samples;
    if (n > 320) {
        n = 320;
    }
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(s_rx, raw, n * sizeof(int32_t), &bytes_read, pdMS_TO_TICKS(60));
    s_last_rx_err = (int)err;
    /* A timeout can still deliver a partial buffer — use it instead of dropping it. */
    if (bytes_read == 0) {
        return 0;
    }
    int samples = (int)(bytes_read / sizeof(int32_t));

    /* INMP441: 24-bit in 32-bit slot. >>15 ≈ unity; 2.0x helps Gemini VAD without
     * hard-clipping desk speech to ±32767 (was 2.5x). */
    for (int i = 0; i < samples; i++) {
        float x = (float)(raw[i] >> 15);
        float y = x - s_dc_prev_x + 0.995f * s_dc_prev_y;
        s_dc_prev_x = x;
        s_dc_prev_y = y;
        y *= 2.0f;
        if (y > 32767.0f) {
            y = 32767.0f;
        } else if (y < -32768.0f) {
            y = -32768.0f;
        }
        buf[i] = (int16_t)y;
    }
    return samples;
}
