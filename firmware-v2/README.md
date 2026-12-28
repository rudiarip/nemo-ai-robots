# Nemo v2.0 Firmware (Wheeled AI Desk Robot)

Starter firmware **ESP-IDF v6.1.1** untuk **ESP32-S3 SuperMini** dengan:
- **DRV8833 (modul merah)** + 2× **N20 gear motor (5V 100 RPM)**
- **IPS TFT 1.3" ST7789 (7-pin SPI, 240×240 full color, tanpa CS)**
- **INMP441** I2S mic + **MAX98357** I2S amp (shared full-duplex clock @ **16 kHz**)
- **TTP223** touch sensor di **`GPIO10`** (tap 1×, tap 2×, tahan 4 detik)
- Tanpa MPU6050 gyroscope

## Wiring Singkat

| Modul | Pin Modul | ESP32-S3 |
| --- | --- | --- |
| DRV8833 | `AIN1` / `AIN2` | `GPIO4` / `GPIO5` |
| DRV8833 | `BIN1` / `BIN2` | `GPIO6` / `GPIO7` |
| DRV8833 | `STBY` | `3V3` (**wajib**) |
| DRV8833 | `VM` / `GND` | `5V_SYS` / `GND` (+ elco `220–470 µF 16V` + keramik `100 nF`) |
| INMP441 + MAX98357 | `SCK`/`BCLK` | `GPIO8` |
| INMP441 + MAX98357 | `WS`/`LRC` | `GPIO9` |
| INMP441 | `SD` | `GPIO43` (`TX`) |
| MAX98357 | `DIN` | `GPIO44` (`RX`) |
| TTP223 | `I/O` | `GPIO10` |
| ST7789 TFT | `SDA` / `SCL` | `GPIO11` / `GPIO12` |
| ST7789 TFT | `DC` / `RES` | `GPIO13` / `GPIO2` |
| ST7789 TFT | `BLK` | `3V3` |

## Setup & Flash

1. Salin `main/nemo_v2_config.example.h` menjadi `main/nemo_v2_config.h`, lalu isi Wi-Fi, `NEMO_SERVER_URL`, dan `NEMO_DEVICE_TOKEN` (daftarkan device dengan `device_type: "v2"`).
2. Build & flash:
   ```powershell
   idf.py set-target esp32s3
   idf.py build flash monitor
   ```
3. Jika arah salah satu roda terbalik, ubah `MOTOR_INVERT_LEFT` / `MOTOR_INVERT_RIGHT` di `main/pins_v2.h`.
