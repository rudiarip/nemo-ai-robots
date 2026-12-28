#pragma once

/* Pin map FINAL Nemo v2.0 — ESP32-S3 SuperMini
 * 100% outer edge pins, tanpa back pads, tanpa GPIO1 (pull-low), tanpa GPIO3 (strapping).
 * TX (GPIO43) & RX (GPIO44) bebas dipakai karena console menggunakan USB Serial JTAG. */

/* --- DRV8833 Motor Driver (Modul Merah: AIN2, AIN1, STBY, BIN1, BIN2) ---
 * Wajib sambungkan STBY -> 3V3 agar driver aktif.
 * VM -> 5V_SYS dengan elco 220-470uF 16V + keramik 100nF (104) di VM-GND. */
#define PIN_MOTOR_AIN1        4
#define PIN_MOTOR_AIN2        5
#define PIN_MOTOR_BIN1        6
#define PIN_MOTOR_BIN2        7

/* Set ke 1 jika arah putaran roda kiri/kanan terbalik saat uji jalan */
#define MOTOR_INVERT_LEFT     0
#define MOTOR_INVERT_RIGHT    0

/* --- I2S Full-Duplex Shared Clock @ 16 kHz (INMP441 + MAX98357) --- */
#define PIN_I2S_BCLK          8   /* INMP441 SCK + MAX98357 BCLK */
#define PIN_I2S_WS            9   /* INMP441 WS  + MAX98357 LRC  */
#define PIN_I2S_MIC_SD        43  /* TX header edge -> INMP441 SD */
#define PIN_I2S_AMP_DIN       44  /* RX header edge -> MAX98357 DIN */

/* --- TTP223 Touch Sensor (pindah dari GPIO1 ke GPIO10) --- */
#define PIN_TOUCH             10

/* --- IPS TFT 1.3" ST7789 240x240 7-pin SPI (tanpa CS, BLK -> 3V3) --- */
#define PIN_TFT_MOSI          11  /* SDA */
#define PIN_TFT_SCK           12  /* SCL */
#define PIN_TFT_DC            13  /* DC  */
#define PIN_TFT_RST           2   /* RES */
#define TFT_WIDTH             240
#define TFT_HEIGHT            240

/* --- Onboard RGB LED (status) --- */
#define PIN_STATUS_LED        48
