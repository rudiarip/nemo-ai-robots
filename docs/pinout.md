# Pinout (default)

Target: **ESP32-S3 Mini**. Ubah di `firmware/main/pins.h` bila board berbeda.

| Signal | GPIO | Bus |
|--------|------|-----|
| OLED/MPU SDA | 8 | I2C |
| OLED/MPU SCL | 9 | I2C |
| INMP441 WS | 4 | I2S RX |
| INMP441 SCK | 5 | I2S RX |
| INMP441 SD | 6 | I2S RX |
| MAX98357 BCLK | 15 | I2S TX |
| MAX98357 LRC | 16 | I2S TX |
| MAX98357 DIN | 17 | I2S TX |
| TTP223 | 18 | GPIO in |

Tidak ada pin IR pada tahap ini.
