#include "touch_stub.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "pins.h"

static const char *TAG = "touch";
static bool s_last;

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
    s_last = false;
    ESP_LOGI(TAG, "TTP223 on GPIO%d", PIN_TOUCH);
}

bool touch_was_pressed(void)
{
    bool now = gpio_get_level(PIN_TOUCH) == 1;
    bool edge = now && !s_last;
    s_last = now;
    return edge;
}
