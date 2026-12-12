#pragma once

/* Pin map for THIS ESP32-S3 Mini board (header silk):
 * Left  (USB→ant): 48, TX, RX, 1, 2, 3, 4, 5, 6, 7
 * Right (USB→ant): BAT, 5V, GND, 3V3, 13, 12, 11, 10, 9, 8
 * No IR blaster in this stage. GPIO 15/16/17/18 are NOT broken out. */

#define PIN_I2C_SDA           8
#define PIN_I2C_SCL           9

/* MPU6050 normally shares the OLED bus (SDA 8 / SCL 9) — that is the verified wiring.
 * The pins below are only a FALLBACK dedicated bus, used when no MPU answers on 8/9.
 * NOTE: GPIO1 is held LOW by this board's hardware (even with nothing attached), so it
 * cannot be used as SDA here. 7/2 are an unverified alternative. */
#define PIN_MPU_I2C_SDA       7
#define PIN_MPU_I2C_SCL       2

#define PIN_I2S_MIC_WS        4
#define PIN_I2S_MIC_SCK       5
#define PIN_I2S_MIC_SD        6

#define PIN_I2S_AMP_BCLK      10
#define PIN_I2S_AMP_LRC       11
#define PIN_I2S_AMP_DIN       12

#define PIN_TOUCH             13

/* I2C addresses */
#define OLED_I2C_ADDR         0x3C
#define MPU6050_I2C_ADDR      0x68
