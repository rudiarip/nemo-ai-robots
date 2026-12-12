#include "board_i2c.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pins.h"

static const char *TAG = "i2c";
static i2c_master_bus_handle_t s_bus;
static bool s_ready;
static i2c_master_bus_handle_t s_mpu_bus;
static bool s_mpu_ready;

esp_err_t board_i2c_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "ready SDA=%d SCL=%d", PIN_I2C_SDA, PIN_I2C_SCL);
    return ESP_OK;
}

bool board_i2c_ready(void)
{
    return s_ready;
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_bus;
}

esp_err_t board_i2c_add_device(uint8_t addr_7bit, i2c_master_dev_handle_t *dev_out)
{
    if (!s_ready || !dev_out) {
        return ESP_ERR_INVALID_STATE;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr_7bit,
        /* 100 kHz is more tolerant of shared OLED+MPU wiring than 400 kHz. */
        .scl_speed_hz = 100000,
    };
    return i2c_master_bus_add_device(s_bus, &dev_cfg, dev_out);
}

/* Standard I2C bus recovery: a slave interrupted mid-transfer (e.g. the ESP32 was reset)
 * can hold SDA low forever. Clock SCL up to 16 times until SDA is released, then send STOP.
 * Returns true if SDA is high afterwards. Requires SCL to be high/free. */
static bool i2c_bus_recover(gpio_num_t sda, gpio_num_t scl)
{
    gpio_set_direction(scl, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_direction(sda, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_level(scl, 1);
    gpio_set_level(sda, 1);
    esp_rom_delay_us(10);

    for (int i = 0; i < 16 && !gpio_get_level(sda); i++) {
        gpio_set_level(scl, 0);
        esp_rom_delay_us(10);
        gpio_set_level(scl, 1);
        esp_rom_delay_us(10);
    }
    if (!gpio_get_level(sda)) {
        return false;
    }
    /* STOP condition: SDA low -> high while SCL is high */
    gpio_set_level(sda, 0);
    esp_rom_delay_us(10);
    gpio_set_level(scl, 1);
    esp_rom_delay_us(10);
    gpio_set_level(sda, 1);
    esp_rom_delay_us(10);
    return gpio_get_level(sda) != 0;
}

esp_err_t board_i2c_mpu_init(void)
{
    if (s_mpu_ready) {
        return ESP_OK;
    }

    /* Wiring check: with pull-ups on and nothing driving, both lines must read HIGH.
     * A LOW line = short to GND, or an unpowered module clamping the bus. */
    const gpio_num_t pins[2] = {PIN_MPU_I2C_SDA, PIN_MPU_I2C_SCL};
    for (int i = 0; i < 2; i++) {
        gpio_reset_pin(pins[i]);
        gpio_set_direction(pins[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(pins[i], GPIO_PULLUP_ONLY);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    int sda = gpio_get_level(PIN_MPU_I2C_SDA);
    int scl = gpio_get_level(PIN_MPU_I2C_SCL);
    if (sda && scl) {
        ESP_LOGI(TAG, "MPU bus idle levels OK (SDA=1 SCL=1)");
    } else {
        ESP_LOGW(TAG, "MPU bus line stuck LOW: SDA(GPIO%d)=%d SCL(GPIO%d)=%d", PIN_MPU_I2C_SDA, sda,
                 PIN_MPU_I2C_SCL, scl);
        if (scl && !sda) {
            /* Most common cause: the MPU is holding SDA after an interrupted transfer. */
            if (i2c_bus_recover(PIN_MPU_I2C_SDA, PIN_MPU_I2C_SCL)) {
                ESP_LOGI(TAG, "MPU bus recovered: SDA released after SCL clocking");
            } else {
                ESP_LOGW(TAG,
                         "SDA still LOW after recovery -> SDA shorted to GND / wrong pin, or MPU "
                         "module damaged/unpowered. Unplug the SDA wire: if GPIO%d then reads HIGH, "
                         "the module is the culprit; power-cycle (unplug USB) and re-check VCC/GND.",
                         PIN_MPU_I2C_SDA);
            }
        } else {
            ESP_LOGW(TAG, "SCL is LOW: short to GND or wrong pin on GPIO%d", PIN_MPU_I2C_SCL);
        }
    }

    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = PIN_MPU_I2C_SDA,
        .scl_io_num = PIN_MPU_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&cfg, &s_mpu_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MPU bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    s_mpu_ready = true;
    ESP_LOGI(TAG, "MPU I2C ready SDA=%d SCL=%d", PIN_MPU_I2C_SDA, PIN_MPU_I2C_SCL);
    return ESP_OK;
}

esp_err_t board_i2c_probe(uint8_t addr_7bit)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_probe(s_bus, addr_7bit, 50);
}

esp_err_t board_i2c_mpu_probe(uint8_t addr_7bit)
{
    if (!s_mpu_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_probe(s_mpu_bus, addr_7bit, 50);
}

esp_err_t board_i2c_mpu_add_device(uint8_t addr_7bit, i2c_master_dev_handle_t *dev_out)
{
    if (!s_mpu_ready || !dev_out) {
        return ESP_ERR_INVALID_STATE;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr_7bit,
        .scl_speed_hz = 400000,
    };
    return i2c_master_bus_add_device(s_mpu_bus, &dev_cfg, dev_out);
}

esp_err_t board_i2c_write(i2c_master_dev_handle_t dev, const uint8_t *data, size_t len)
{
    return i2c_master_transmit(dev, data, len, 80);
}

esp_err_t board_i2c_write_read(i2c_master_dev_handle_t dev, const uint8_t *w, size_t wlen,
                               uint8_t *r, size_t rlen)
{
    return i2c_master_transmit_receive(dev, w, wlen, r, rlen, 80);
}

void board_i2c_bus_recover(void)
{
    if (!s_ready || !s_bus) {
        return;
    }
    /* Prefer driver reset — don't steal pins from the I2C peripheral via bitbang. */
    esp_err_t err = i2c_master_bus_reset(s_bus);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "shared I2C bus reset OK");
    } else {
        ESP_LOGW(TAG, "shared I2C bus reset: %s", esp_err_to_name(err));
    }
    vTaskDelay(pdMS_TO_TICKS(5));
}
