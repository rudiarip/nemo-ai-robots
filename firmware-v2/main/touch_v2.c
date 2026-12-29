#include "touch_v2.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nemo_v2_config.h"
#include "pins_v2.h"

#define TOUCH_DEBOUNCE_MS      120
#define TOUCH_MIN_TAP_MS       30
#define TOUCH_PET_HOLD_MS      1200
#define TOUCH_TICKLE_WINDOW_MS 1100

static const char *TAG = "touch_v2";
static bool s_pressed = false;
static bool s_pet_fired = false;
static bool s_sleep_fired = false;
static int64_t s_press_start_ms = 0;
static int64_t s_last_release_ms = 0;

/* Ring buffer 3 tap terakhir untuk deteksi mode gelitik (3x tap cepat) */
static int64_t s_tap_hist[3] = {0, 0, 0};
static int s_tap_idx = 0;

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
    ESP_LOGI(TAG, "TTP223 ready on GPIO%d (tap/pet/tickle/sleep)", PIN_TOUCH);
}

touch_evt_t touch_v2_poll(void)
{
    int64_t now = now_ms();
    bool level = gpio_get_level(PIN_TOUCH) == 1;

    if (level && !s_pressed) {
        if ((now - s_last_release_ms) >= TOUCH_DEBOUNCE_MS) {
            s_pressed = true;
            s_pet_fired = false;
            s_sleep_fired = false;
            s_press_start_ms = now;
        }
    } else if (level && s_pressed) {
        int64_t held = now - s_press_start_ms;
        if (!s_sleep_fired && held >= NEMO_TOUCH_SLEEP_HOLD_MS) {
            s_sleep_fired = true;
            return TOUCH_EVT_HOLD_SLEEP;
        }
        if (!s_pet_fired && held >= TOUCH_PET_HOLD_MS) {
            s_pet_fired = true;
            return TOUCH_EVT_PET;
        }
    } else if (!level && s_pressed) {
        s_pressed = false;
        s_last_release_ms = now;
        int64_t held = now - s_press_start_ms;
        if (!s_pet_fired && !s_sleep_fired && held >= TOUCH_MIN_TAP_MS) {
            /* Catat timestamp tap untuk cek 3x tap cepat (tickle) */
            s_tap_hist[s_tap_idx] = now;
            int oldest = (s_tap_idx + 1) % 3;
            s_tap_idx = (s_tap_idx + 1) % 3;
            if (s_tap_hist[oldest] > 0 && (now - s_tap_hist[oldest]) <= TOUCH_TICKLE_WINDOW_MS) {
                s_tap_hist[0] = s_tap_hist[1] = s_tap_hist[2] = 0;
                return TOUCH_EVT_TICKLE;
            }
            return TOUCH_EVT_SINGLE_TAP;
        }
    }
    return TOUCH_EVT_NONE;
}
