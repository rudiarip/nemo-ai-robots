#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

/* Visual boot proof for ESP32-S3 Mini (WS2812 often on GPIO48). */
#define LED_GPIO 48

static void ws_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        if (b & (1 << i)) {
            gpio_set_level(LED_GPIO, 1);
            esp_rom_delay_us(1);
            gpio_set_level(LED_GPIO, 0);
            esp_rom_delay_us(1);
        } else {
            gpio_set_level(LED_GPIO, 1);
            for (volatile int n = 0; n < 6; n++) {
            }
            gpio_set_level(LED_GPIO, 0);
            esp_rom_delay_us(1);
        }
    }
}

static void led_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    portDISABLE_INTERRUPTS();
    ws_byte(g);
    ws_byte(r);
    ws_byte(b);
    portENABLE_INTERRUPTS();
    esp_rom_delay_us(80);
}

void app_main(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);

    while (1) {
        led_rgb(20, 0, 0); /* MERAH 500ms */
        vTaskDelay(pdMS_TO_TICKS(500));
        led_rgb(0, 20, 0); /* HIJAU 500ms */
        vTaskDelay(pdMS_TO_TICKS(500));
        led_rgb(0, 0, 0); /* mati 500ms */
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
