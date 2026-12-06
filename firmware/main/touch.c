#include "touch.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nemo_config.h"
#include "pins.h"

static const char *TAG = "touch";
static bool s_down;
static bool s_short_edge;
static bool s_long_edge;
static bool s_long_sent;
static int64_t s_down_us;

void touch_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_TOUCH,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    s_down = false;
    ESP_LOGI(TAG, "TTP223 on GPIO%d (missing sensor = idle low, OK)", PIN_TOUCH);
}

static void touch_poll(void)
{
    bool now = gpio_get_level(PIN_TOUCH) == 1;
    int64_t t = esp_timer_get_time();

    if (now && !s_down) {
        s_down = true;
        s_down_us = t;
        s_long_sent = false;
    } else if (now && s_down && !s_long_sent) {
        if ((t - s_down_us) >= (int64_t)NEMO_TOUCH_LONG_MS * 1000) {
            s_long_edge = true;
            s_long_sent = true;
        }
    } else if (!now && s_down) {
        int64_t held = t - s_down_us;
        s_down = false;
        if (!s_long_sent && held < (int64_t)NEMO_TOUCH_LONG_MS * 1000) {
            s_short_edge = true;
        }
    }
}

bool touch_was_pressed(void)
{
    touch_poll();
    if (s_short_edge) {
        s_short_edge = false;
        return true;
    }
    return false;
}

bool touch_long_pressed(void)
{
    touch_poll();
    if (s_long_edge) {
        s_long_edge = false;
        return true;
    }
    return false;
}

bool touch_is_down(void)
{
    touch_poll();
    return s_down;
}
