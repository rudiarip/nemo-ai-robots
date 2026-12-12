#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

esp_err_t board_i2c_init(void);
bool board_i2c_ready(void);
i2c_master_bus_handle_t board_i2c_bus(void);
esp_err_t board_i2c_add_device(uint8_t addr_7bit, i2c_master_dev_handle_t *dev_out);

esp_err_t board_i2c_mpu_init(void);
/* ESP_OK if a device ACKs this address on the shared (OLED) bus. */
esp_err_t board_i2c_probe(uint8_t addr_7bit);

/* ESP_OK if a device ACKs this address on the MPU bus (used for wiring diagnostics). */
esp_err_t board_i2c_mpu_probe(uint8_t addr_7bit);
esp_err_t board_i2c_mpu_add_device(uint8_t addr_7bit, i2c_master_dev_handle_t *dev_out);
esp_err_t board_i2c_write(i2c_master_dev_handle_t dev, const uint8_t *data, size_t len);
esp_err_t board_i2c_write_read(i2c_master_dev_handle_t dev, const uint8_t *w, size_t wlen,
                               uint8_t *r, size_t rlen);
/* Clock out a stuck shared OLED/MPU bus (SDA held low after a timeout). */
void board_i2c_bus_recover(void);
