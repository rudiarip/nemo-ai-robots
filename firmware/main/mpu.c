#include "mpu.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>

#include "board_i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nemo_config.h"
#include "pins.h"

static const char *TAG = "mpu";
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static int16_t s_last_ax, s_last_ay, s_last_az;
static bool s_have_last;
static int64_t s_last_shake_us;
static bool s_shake_latched;

static esp_err_t mpu_write_reg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return board_i2c_write(s_dev, buf, 2);
}

static esp_err_t mpu_read_regs(uint8_t reg, uint8_t *out, size_t len)
{
    return board_i2c_write_read(s_dev, &reg, 1, out, len);
}

void mpu_init(void)
{
    if (board_i2c_init() != ESP_OK) {
        ESP_LOGW(TAG, "I2C missing — MPU disabled");
        return;
    }
    if (board_i2c_add_device(MPU6050_I2C_ADDR, &s_dev) != ESP_OK) {
        return;
    }

    uint8_t who = 0;
    if (mpu_read_regs(0x75, &who, 1) != ESP_OK || (who != 0x68 && who != 0x98)) {
        ESP_LOGW(TAG, "MPU6050 not found @0x%02X (who=0x%02X) — continuing without it",
                 MPU6050_I2C_ADDR, who);
        return;
    }

    mpu_write_reg(0x6B, 0x00); /* wake */
    mpu_write_reg(0x1C, 0x00); /* accel ±2g */
    mpu_write_reg(0x1B, 0x00); /* gyro ±250 */
    s_ok = true;
    ESP_LOGI(TAG, "MPU6050 OK @0x%02X who=0x%02X", MPU6050_I2C_ADDR, who);
}

bool mpu_ok(void)
{
    return s_ok;
}

static bool mpu_read_accel(int16_t *ax, int16_t *ay, int16_t *az)
{
    uint8_t raw[6];
    if (mpu_read_regs(0x3B, raw, 6) != ESP_OK) {
        return false;
    }
    *ax = (int16_t)((raw[0] << 8) | raw[1]);
    *ay = (int16_t)((raw[2] << 8) | raw[3]);
    *az = (int16_t)((raw[4] << 8) | raw[5]);
    return true;
}

bool mpu_shake_detected(void)
{
    if (!s_ok) {
        return false;
    }
    if (s_shake_latched) {
        s_shake_latched = false;
        return true;
    }

    int16_t ax, ay, az;
    if (!mpu_read_accel(&ax, &ay, &az)) {
        return false;
    }

    if (s_have_last) {
        int32_t dx = ax - s_last_ax;
        int32_t dy = ay - s_last_ay;
        int32_t dz = az - s_last_az;
        int32_t mag = abs(dx) + abs(dy) + abs(dz);
        int64_t now = esp_timer_get_time();
        if (mag > NEMO_SHAKE_THRESHOLD && (now - s_last_shake_us) > 800000) {
            s_last_shake_us = now;
            s_last_ax = ax;
            s_last_ay = ay;
            s_last_az = az;
            return true;
        }
    }

    s_last_ax = ax;
    s_last_ay = ay;
    s_last_az = az;
    s_have_last = true;
    return false;
}

void mpu_get_tilt(float *pitch_deg, float *roll_deg)
{
    if (!s_ok) {
        if (pitch_deg) {
            *pitch_deg = 0;
        }
        if (roll_deg) {
            *roll_deg = 0;
        }
        return;
    }
    int16_t ax, ay, az;
    if (!mpu_read_accel(&ax, &ay, &az)) {
        return;
    }
    float fax = ax / 16384.0f;
    float fay = ay / 16384.0f;
    float faz = az / 16384.0f;
    if (pitch_deg) {
        *pitch_deg = atan2f(-fax, sqrtf(fay * fay + faz * faz)) * 57.2958f;
    }
    if (roll_deg) {
        *roll_deg = atan2f(fay, faz) * 57.2958f;
    }
}
