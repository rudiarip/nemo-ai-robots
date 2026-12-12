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
static bool s_mic_ready;
static int s_last_rx_err;
static float s_dc_prev_x, s_dc_prev_y;

typedef struct {
    uint8_t *data;
    size_t len;
} play_msg_t;

/* Jitter buffer: Wi-Fi + Cloudflare deliver audio in bursts. Prefill enough that a
 * brief TLS stall (mic uplink / tunnel) does not underrun into audible chop. */
#define PLAY_QUEUE_SLOTS 36      /* 36 x 40 ms ≈ 1.4 s */
#define PLAY_PREBUFFER_FRAMES 6  /* ~240 ms before first sample */
#define PLAY_PREBUFFER_MAX_MS 350
#define PLAY_TAIL_MS 800         /* keep mic TX off after speech (half-duplex) */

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
        if (xQueueReceive(s_play_q, &msg, pdMS_TO_TICKS(280)) != pdTRUE) {
            playing = false; /* underrun / end of reply: refill before resuming */
            s_playing = false;
            first = 0;
            continue;
        }
        if (!s_tx || !msg.data || !msg.len) {
            free(msg.data);
            continue;
        }
        s_playing = true;
        s_last_play_tick = xTaskGetTickCount();
        size_t written = 0;
        i2s_channel_write(s_tx, msg.data, msg.len, &written, pdMS_TO_TICKS(500));
        s_last_play_tick = xTaskGetTickCount();
        free(msg.data);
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
    if (!s_play_q) {
        return;
    }
    play_msg_t msg;
    while (xQueueReceive(s_play_q, &msg, 0) == pdTRUE) {
        free(msg.data);
    }
    s_playing = false;
    s_last_play_tick = 0;
}

void audio_init(void)
{
    s_play_q = xQueueCreate(PLAY_QUEUE_SLOTS, sizeof(play_msg_t));

    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    /* Speaker: ~160 ms of hardware buffering, and emit silence (not a repeated buffer =
     * buzz/stutter) if the queue ever runs dry. */
    tx_chan_cfg.dma_desc_num = 8;
    tx_chan_cfg.dma_frame_num = 480;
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
    if (!s_ok || !data || !len || !s_play_q) {
        return;
    }
    play_msg_t msg = {
        .data = malloc(len),
        .len = len,
    };
    if (!msg.data) {
        return;
    }
    memcpy(msg.data, data, len);
    /* Prefer waiting over dropping — a dropped frame is an audible hole. */
    if (xQueueSend(s_play_q, &msg, pdMS_TO_TICKS(120)) != pdTRUE) {
        /* Queue still full: drop oldest, then enqueue (keeps latency bounded). */
        play_msg_t old;
        if (xQueueReceive(s_play_q, &old, 0) == pdTRUE) {
            free(old.data);
        }
        if (xQueueSend(s_play_q, &msg, 0) != pdTRUE) {
            free(msg.data);
        }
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
