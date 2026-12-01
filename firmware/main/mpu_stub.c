#include "mpu_stub.h"

#include "esp_log.h"
#include "pins.h"

static const char *TAG = "mpu";

void mpu_init(void)
{
    ESP_LOGI(TAG, "MPU6050 stub on I2C addr=0x%02X SDA=%d SCL=%d",
             MPU6050_I2C_ADDR, PIN_I2C_SDA, PIN_I2C_SCL);
}

bool mpu_shake_detected(void)
{
    /* Replace with real accel magnitude threshold. */
    return false;
}

void mpu_get_tilt(float *pitch_deg, float *roll_deg)
{
    if (pitch_deg) {
        *pitch_deg = 0;
    }
    if (roll_deg) {
        *roll_deg = 0;
    }
}
