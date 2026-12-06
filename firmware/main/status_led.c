#include "status_led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

/* Many ESP32-S3 Mini / SuperMini boards put WS2812 on GPIO48. */
#define STATUS_LED_GPIO 48

static const char *TAG = "led";
static bool s_ok;

static inline void led_bit(int level_high_ns, int level_low_ns)
{
    gpio_set_level(STATUS_LED_GPIO, 1);
    esp_rom_delay_us((level_high_ns + 500) / 1000);
    gpio_set_level(STATUS_LED_GPIO, 0);
    esp_rom_delay_us((level_low_ns + 500) / 1000);
}

/* Rough WS2812 timing; good enough for status color, not animation. */
static void ws_send_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        if (b & (1 << i)) {
            /* ~0.7us high, ~0.6us low */
            gpio_set_level(STATUS_LED_GPIO, 1);
            esp_rom_delay_us(1);
            gpio_set_level(STATUS_LED_GPIO, 0);
            esp_rom_delay_us(1);
        } else {
            gpio_set_level(STATUS_LED_GPIO, 1);
            esp_rom_delay_us(0); /* very short */
            __asm__ __volatile__("nop;nop;nop;nop;nop;nop;nop;nop;");
            gpio_set_level(STATUS_LED_GPIO, 0);
            esp_rom_delay_us(1);
        }
    }
}

static void ws_show(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_ok) {
        return;
    }
    portDISABLE_INTERRUPTS();
    ws_send_byte(g);
    ws_send_byte(r);
    ws_send_byte(b);
    portENABLE_INTERRUPTS();
    esp_rom_delay_us(80); /* latch */
    (void)led_bit;
}

void status_led_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << STATUS_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d LED init failed", STATUS_LED_GPIO);
        return;
    }
    s_ok = true;
    status_led_set(0, 0, 0);
    ESP_LOGI(TAG, "status RGB on GPIO%d", STATUS_LED_GPIO);
}

void status_led_set(uint8_t r, uint8_t g, uint8_t b)
{
    ws_show(r, g, b);
}

void status_led_boot(void)
{
    status_led_set(8, 8, 8);
}
void status_led_wifi_wait(void)
{
    status_led_set(16, 10, 0);
}
void status_led_wifi_ok(void)
{
    status_led_set(0, 0, 20);
}
void status_led_online(void)
{
    status_led_set(0, 20, 0);
}
void status_led_error(void)
{
    status_led_set(20, 0, 0);
}
