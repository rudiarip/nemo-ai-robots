#include "audio_i2s_v2.h"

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
            tx32[i] = ((int32_t)pcm16[i]) << 16;
        }
        i2s_channel_write(s_tx, tx32, (size_t)samples * sizeof(int32_t), &written, pdMS_TO_TICKS(500));
        s_last_play_tick = xTaskGetTickCount();
        xQueueSend(s_free_q, &msg.slot, 0);
    }
}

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

    if (i2s_channel_init_std_mode(s_tx, &std_cfg) == ESP_OK) {
        i2s_channel_enable(s_tx);
    }
    if (i2s_channel_init_std_mode(s_rx, &std_cfg) == ESP_OK) {
        i2s_channel_enable(s_rx);
    }

    xTaskCreate(play_task, "spk_v2", 4096, NULL, 6, NULL);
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
