# Pinout (ESP32-S3 Mini — board foto)

Target: board di `docs/images/esp32-s3-mini-board.jpg`.
Ubah di `firmware/main/pins.h` bila silkscreen beda.

## Header fisik (USB di atas)

| Kiri (atas→bawah) | Kanan (atas→bawah) |
|-------------------|--------------------|
| 48 | BAT |
| TX | 5V |
| RX | GND |
| 1 | 3V3 |
| 2 | 13 |
| 3 | 12 |
| 4 | 11 |
| 5 | 10 |
| 6 | 9 |
| 7 | 8 |

## Wiring firmware

| Signal | GPIO | Bus | Sisi board |
|--------|------|-----|------------|
| OLED SDA | 8 | I2C0 | kanan |
| OLED SCL | 9 | I2C0 | kanan |
| MPU6050 SDA | 8 | I2C0 (bersama OLED) | kanan |
| MPU6050 SCL | 9 | I2C0 (bersama OLED) | kanan |
| INMP441 WS | 4 | I2S RX | kiri |
| INMP441 SCK | 5 | I2S RX | kiri |
| INMP441 SD | 6 | I2S RX | kiri |
| MAX98357 BCLK | 10 | I2S TX | kanan |
| MAX98357 LRC | 11 | I2S TX | kanan |
| MAX98357 DIN | 12 | I2S TX | kanan |
| TTP223 | 13 | GPIO in | kanan |

Power: USB-C (tahap A–C). Tahap D: baterai ke **BAT** / lewat TC4056 + switch → **5V**, common **GND**.

Tidak ada pin IR pada tahap ini.
