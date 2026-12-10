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

typedef struct {
    uint8_t *data;
    size_t len;
} play_msg_t;

static void play_task(void *arg)
{
    (void)arg;
    play_msg_t msg;
    while (1) {
        if (xQueueReceive(s_play_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (!s_tx || !msg.data || !msg.len) {
            free(msg.data);
            continue;
        }
        size_t written = 0;
        i2s_channel_write(s_tx, msg.data, msg.len, &written, pdMS_TO_TICKS(500));
        free(msg.data);
    }
}

void audio_init(void)
{
    s_play_q = xQueueCreate(8, sizeof(play_msg_t));

    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_chan_config_t tx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);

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
        i2s_channel_enable(s_rx);
    }

    /* Soft-start: let 3V3 settle before clocking the amp (largest inrush) */
    vTaskDelay(pdMS_TO_TICKS(250));

    err = i2s_channel_init_std_mode(s_tx, &tx_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "amp init failed: %s (OK if MAX98357 not wired yet)", esp_err_to_name(err));
    } else {
        i2s_channel_enable(s_tx);
    }

    xTaskCreate(play_task, "spk", 4096, NULL, 5, NULL);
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
    if (xQueueSend(s_play_q, &msg, 0) != pdTRUE) {
        free(msg.data);
    }
}

int audio_read_mic(int16_t *buf, int max_samples)
{
    if (!s_ok || !s_rx || !buf || max_samples <= 0) {
        return 0;
    }

    /* INMP441: 32-bit slots, take upper 16 bits */
    int32_t raw[320];
    int n = max_samples;
    if (n > 320) {
        n = 320;
    }
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(s_rx, raw, n * sizeof(int32_t), &bytes_read, pdMS_TO_TICKS(40));
    if (err != ESP_OK || bytes_read == 0) {
        return 0;
    }
    int samples = (int)(bytes_read / sizeof(int32_t));
    for (int i = 0; i < samples; i++) {
        buf[i] = (int16_t)(raw[i] >> 16);
    }
    return samples;
}
