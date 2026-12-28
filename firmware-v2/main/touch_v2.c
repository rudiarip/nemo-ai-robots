#include "touch_v2.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nemo_v2_config.h"
#include "pins_v2.h"

static const char *TAG = "touch_v2";
static bool s_pressed = false;
static bool s_hold_fired = false;
static int64_t s_press_start_ms = 0;
static int64_t s_last_tap_ms = 0;
static int s_tap_count = 0;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void touch_v2_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << PIN_TOUCH),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    ESP_LOGI(TAG, "TTP223 ready on GPIO%d", PIN_TOUCH);
}

touch_evt_t touch_v2_poll(void)
{
    int64_t now = now_ms();
    bool level = gpio_get_level(PIN_TOUCH) == 1;

    if (level && !s_pressed) {
        s_pressed = true;
        s_hold_fired = false;
        s_press_start_ms = now;
    } else if (level && s_pressed) {
        if (!s_hold_fired && (now - s_press_start_ms) >= NEMO_TOUCH_SLEEP_HOLD_MS) {
            s_hold_fired = true;
            s_tap_count = 0;
            return TOUCH_EVT_HOLD_SLEEP;
        }
    } else if (!level && s_pressed) {
        s_pressed = false;
        if (!s_hold_fired) {
            s_tap_count++;
            s_last_tap_ms = now;
        }
    }

    if (s_tap_count > 0 && (now - s_last_tap_ms) >= NEMO_TOUCH_DOUBLE_MS) {
        int n = s_tap_count;
        s_tap_count = 0;
        if (n >= 2) {
            return TOUCH_EVT_DOUBLE_TAP;
        }
        return TOUCH_EVT_SINGLE_TAP;
    }
    return TOUCH_EVT_NONE;
}
