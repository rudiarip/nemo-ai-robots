#include "board_i2c.h"

#include "esp_log.h"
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
        .scl_speed_hz = 400000,
    };
    return i2c_master_bus_add_device(s_bus, &dev_cfg, dev_out);
}

esp_err_t board_i2c_mpu_init(void)
{
    if (s_mpu_ready) {
        return ESP_OK;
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
    return i2c_master_transmit(dev, data, len, 100);
}

esp_err_t board_i2c_write_read(i2c_master_dev_handle_t dev, const uint8_t *w, size_t wlen,
                               uint8_t *r, size_t rlen)
{
    return i2c_master_transmit_receive(dev, w, wlen, r, rlen, 100);
}
