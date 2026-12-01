#pragma once

/* Default pin map for ESP32-S3 Mini — adjust per board silkscreen. */
/* No IR blaster in this stage. */

#define PIN_I2C_SDA           8
#define PIN_I2C_SCL           9

#define PIN_I2S_MIC_WS        4
#define PIN_I2S_MIC_SCK       5
#define PIN_I2S_MIC_SD        6

#define PIN_I2S_AMP_BCLK      15
#define PIN_I2S_AMP_LRC       16
#define PIN_I2S_AMP_DIN       17

#define PIN_TOUCH             18

/* I2C addresses */
#define OLED_I2C_ADDR         0x3C
#define MPU6050_I2C_ADDR      0x68
