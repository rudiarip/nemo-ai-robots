#include "mpu.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>

#include "board_i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nemo_config.h"
#include "pins.h"

static const char *TAG = "mpu";
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static int16_t s_last_ax, s_last_ay, s_last_az;
static bool s_have_last;
static int64_t s_last_shake_us;
static bool s_shake_latched;

/* Shake = NEMO_SHAKE_JERKS strong jerks, each reversing direction, within NEMO_SHAKE_WINDOW_MS.
 * Raise NEMO_SHAKE_JERKS (or NEMO_SHAKE_THRESHOLD in nemo_config.h) to make it less sensitive. */
#ifndef NEMO_SHAKE_JERKS
#define NEMO_SHAKE_JERKS 5
#endif
#ifndef NEMO_SHAKE_WINDOW_MS
#define NEMO_SHAKE_WINDOW_MS 1500
#endif
static int s_shake_jerks;
static int s_shake_dir;
static int64_t s_shake_first_us;

/* gravity "up" at rest — learned after first stable samples */
static float s_up_x, s_up_y, s_up_z;
static bool s_have_up;
static int s_up_learn_n;
static float s_up_acc_x, s_up_acc_y, s_up_acc_z;
static int s_upside_hold;
static int64_t s_last_sway_us;
static float s_last_roll;
static bool s_have_roll;
static int s_sway_flips;
static int64_t s_sway_window_us;

static esp_err_t mpu_write_reg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return board_i2c_write(s_dev, buf, 2);
}

static esp_err_t mpu_read_regs(uint8_t reg, uint8_t *out, size_t len)
{
    return board_i2c_write_read(s_dev, &reg, 1, out, len);
}

static bool mpu_read_accel(int16_t *ax, int16_t *ay, int16_t *az);

void mpu_init(void)
{
    uint8_t addr = 0;
    bool shared = false;

    /* 1) MPU wired to the OLED bus (GPIO8/9)? AD0 low = 0x68, high = 0x69. */
    if (board_i2c_probe(0x68) == ESP_OK) {
        addr = 0x68;
        shared = true;
    } else if (board_i2c_probe(0x69) == ESP_OK) {
        addr = 0x69;
        shared = true;
    }

    if (shared) {
        ESP_LOGI(TAG, "MPU found on the shared OLED bus (SDA=GPIO%d SCL=GPIO%d) @0x%02X", PIN_I2C_SDA,
                 PIN_I2C_SCL, addr);
        if (board_i2c_add_device(addr, &s_dev) != ESP_OK) {
            return;
        }
    } else {
        /* 2) fallback: dedicated bus on PIN_MPU_I2C_SDA/SCL (see pins.h) */
        if (board_i2c_mpu_init() != ESP_OK) {
            ESP_LOGW(TAG, "MPU I2C missing — MPU disabled");
            return;
        }
        esp_err_t p68 = board_i2c_mpu_probe(0x68);
        esp_err_t p69 = ESP_FAIL;
        if (p68 == ESP_OK) {
            addr = 0x68;
        } else {
            p69 = board_i2c_mpu_probe(0x69);
            if (p69 == ESP_OK) {
                addr = 0x69;
            }
        }
        if (addr == 0) {
            ESP_LOGW(TAG,
                     "MPU not found: no ACK at 0x68/0x69 on the OLED bus (GPIO%d/%d) nor on "
                     "GPIO%d/%d (%s / %s). Check VCC=3V3, GND, SDA/SCL — continuing without it",
                     PIN_I2C_SDA, PIN_I2C_SCL, PIN_MPU_I2C_SDA, PIN_MPU_I2C_SCL, esp_err_to_name(p68),
                     esp_err_to_name(p69));
            return;
        }
        ESP_LOGI(TAG, "MPU found on dedicated bus (SDA=GPIO%d SCL=GPIO%d) @0x%02X", PIN_MPU_I2C_SDA,
                 PIN_MPU_I2C_SCL, addr);
        if (board_i2c_mpu_add_device(addr, &s_dev) != ESP_OK) {
            return;
        }
    }

    uint8_t who = 0;
    esp_err_t rerr = mpu_read_regs(0x75, &who, 1);
    if (rerr != ESP_OK || who == 0x00 || who == 0xFF) {
        ESP_LOGW(TAG, "MPU @0x%02X ACKs but WHO_AM_I read gave %s who=0x%02X — continuing without it",
                 addr, esp_err_to_name(rerr), who);
        return;
    }
    if (who != 0x68 && who != 0x98) {
        /* Clones/variants (MPU6500, 0x70, ...) report other IDs but use the same registers. */
        ESP_LOGW(TAG, "unexpected WHO_AM_I=0x%02X (clone/variant?) — validating with accelerometer", who);
    }

    mpu_write_reg(0x6B, 0x00); /* wake */
    vTaskDelay(pdMS_TO_TICKS(50));
    mpu_write_reg(0x1C, 0x00); /* accel ±2g */
    mpu_write_reg(0x1B, 0x00); /* gyro ±250 */

    /* Sanity check: at rest the accelerometer must read about 1 g (16384 LSB at ±2 g). */
    int16_t ax = 0, ay = 0, az = 0;
    bool plausible = false;
    for (int i = 0; i < 5 && !plausible; i++) {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (mpu_read_accel(&ax, &ay, &az)) {
            float g = sqrtf((float)ax * (float)ax + (float)ay * (float)ay + (float)az * (float)az) / 16384.0f;
            plausible = g > 0.5f && g < 1.8f;
        }
    }
    if (!plausible) {
        ESP_LOGW(TAG, "MPU @0x%02X who=0x%02X but accel looks wrong (ax=%d ay=%d az=%d) — disabled", addr,
                 who, ax, ay, az);
        return;
    }
    s_ok = true;
    ESP_LOGI(TAG, "MPU OK @0x%02X who=0x%02X accel=(%d,%d,%d)", addr, who, ax, ay, az);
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

        /* A real shake is a burst of strong jerks that keep REVERSING direction.
         * One bump, tap or lift gives a single spike and must not count. */
        if (s_shake_jerks > 0 && (now - s_shake_first_us) > (int64_t)NEMO_SHAKE_WINDOW_MS * 1000) {
            s_shake_jerks = 0;
            s_shake_dir = 0;
        }
        if (mag > NEMO_SHAKE_THRESHOLD) {
            int32_t d = dx;
            if (abs(dy) > abs(d)) {
                d = dy;
            }
            if (abs(dz) > abs(d)) {
                d = dz;
            }
            int dir = d > 0 ? 1 : -1;
            if (dir != s_shake_dir) {
                if (s_shake_jerks == 0) {
                    s_shake_first_us = now;
                }
                s_shake_jerks++;
                s_shake_dir = dir;
            }
            if (s_shake_jerks >= NEMO_SHAKE_JERKS && (now - s_last_shake_us) > 800000) {
                s_last_shake_us = now;
                s_shake_jerks = 0;
                s_shake_dir = 0;
                s_last_ax = ax;
                s_last_ay = ay;
                s_last_az = az;
                return true;
            }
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
    /* Low-pass the accelerometer VECTOR (not angles — those wrap at ±180°).
     * Keep it light: pupils should track desk tilts in near-realtime (~70–90 ms),
     * not lag half a second behind the IMU. */
    static float fx, fy, fz;
    static bool have_f;
    if (!have_f) {
        fx = (float)ax;
        fy = (float)ay;
        fz = (float)az;
        have_f = true;
    } else {
        const float alpha = 0.55f; /* was 0.18 (~300 ms); ~80 ms at 20 Hz app loop */
        fx += alpha * ((float)ax - fx);
        fy += alpha * ((float)ay - fy);
        fz += alpha * ((float)az - fz);
    }
    float fax = fx / 16384.0f;
    float fay = fy / 16384.0f;
    float faz = fz / 16384.0f;
    if (pitch_deg) {
        *pitch_deg = atan2f(-fax, sqrtf(fay * fay + faz * faz)) * 57.2958f;
    }
    if (roll_deg) {
        *roll_deg = atan2f(fay, faz) * 57.2958f;
    }
}

static void mpu_learn_up(float fax, float fay, float faz)
{
    if (s_have_up) {
        return;
    }
    float mag = sqrtf(fax * fax + fay * fay + faz * faz);
    if (mag < 0.75f || mag > 1.35f) {
        return; /* moving / free-fall — skip */
    }
    s_up_acc_x += fax;
    s_up_acc_y += fay;
    s_up_acc_z += faz;
    s_up_learn_n++;
    if (s_up_learn_n >= 12) {
        float sx = s_up_acc_x / (float)s_up_learn_n;
        float sy = s_up_acc_y / (float)s_up_learn_n;
        float sz = s_up_acc_z / (float)s_up_learn_n;
        float n = sqrtf(sx * sx + sy * sy + sz * sz);
        if (n > 0.1f) {
            s_up_x = sx / n;
            s_up_y = sy / n;
            s_up_z = sz / n;
            s_have_up = true;
            ESP_LOGI(TAG, "up vector learned (%.2f,%.2f,%.2f)", s_up_x, s_up_y, s_up_z);
        }
    }
}

bool mpu_is_upside_down(void)
{
    if (!s_ok) {
        return false;
    }
    int16_t ax, ay, az;
    if (!mpu_read_accel(&ax, &ay, &az)) {
        return false;
    }
    float fax = ax / 16384.0f;
    float fay = ay / 16384.0f;
    float faz = az / 16384.0f;
    mpu_learn_up(fax, fay, faz);
    if (!s_have_up) {
        return false;
    }
    float mag = sqrtf(fax * fax + fay * fay + faz * faz);
    if (mag < 0.55f) {
        return false;
    }
    float nx = fax / mag, ny = fay / mag, nz = faz / mag;
    float dot = nx * s_up_x + ny * s_up_y + nz * s_up_z;
    if (dot < -0.55f) {
        if (s_upside_hold < 8) {
            s_upside_hold++;
        }
    } else if (dot > 0.35f) {
        s_upside_hold = 0;
    } else if (s_upside_hold > 0) {
        s_upside_hold--;
    }
    return s_upside_hold >= 6; /* ~300ms at 50ms poll */
}

bool mpu_gentle_sway_detected(void)
{
    if (!s_ok) {
        return false;
    }
    float pitch = 0, roll = 0;
    mpu_get_tilt(&pitch, &roll);
    (void)pitch;

    int64_t now = esp_timer_get_time();
    if (now - s_last_sway_us < 2500000) {
        return false; /* cooldown after fire */
    }

    /* ignore near-flat / violent — only mid roll wiggle */
    if (fabsf(roll) < 18.0f || fabsf(roll) > 70.0f) {
        if (s_have_roll && ((roll >= 0) != (s_last_roll >= 0)) && fabsf(s_last_roll) > 18.0f) {
            /* still count a crossing when returning through center */
        } else {
            s_last_roll = roll;
            s_have_roll = true;
            return false;
        }
    }

    if (!s_have_roll) {
        s_last_roll = roll;
        s_have_roll = true;
        s_sway_window_us = now;
        s_sway_flips = 0;
        return false;
    }

    if (now - s_sway_window_us > 1600000) {
        s_sway_flips = 0;
        s_sway_window_us = now;
    }

    bool crossed = (roll >= 0.0f) != (s_last_roll >= 0.0f);
    float amp = fabsf(roll - s_last_roll);
    s_last_roll = roll;
    if (crossed && amp > 22.0f) {
        s_sway_flips++;
        if (s_sway_flips >= 3) {
            s_sway_flips = 0;
            s_last_sway_us = now;
            return true;
        }
    }
    return false;
}

bool mpu_sudden_jolt_detected(void)
{
    if (!s_ok) {
        return false;
    }
    static int64_t s_last_jolt_us;
    int64_t now = esp_timer_get_time();
    if (now - s_last_jolt_us < 4000000) {
        return false; /* 4s cooldown */
    }
    int16_t ax, ay, az;
    if (!mpu_read_accel(&ax, &ay, &az)) {
        return false;
    }
    float g = sqrtf((float)ax * (float)ax + (float)ay * (float)ay + (float)az * (float)az) / 16384.0f;
    /* Free-fall (<0.45g) or sharp sudden pickup/drop (>1.85g), while not mid-shake */
    if ((g < 0.45f || g > 1.85f) && s_shake_jerks < 2) {
        s_last_jolt_us = now;
        return true;
    }
    return false;
}
