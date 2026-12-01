# 02 — BOM & Wiring

Tahap awal **tanpa IR blaster**.

## Bill of materials

| Part | Qty | Notes |
|------|-----|-------|
| ESP32-S3 Mini | 1 | Wi-Fi + cukup RAM untuk I2S |
| OLED 0.96" (SSD1306 I2C) | 1 | Eyes + jam |
| INMP441 I2S mic | 1 | 3.3V |
| MAX98357 I2S amp | 1 | 3W class-D |
| Speaker 3W 4Ω | 1 | |
| MPU6050 | 1 | tilt + shake |
| TTP223 touch | 1 | wake / interact |
| Li-ion 3.7V 1000mAh | 1 | |
| TC4056 charging module | 1 | USB charge + protection |
| ON/OFF switch | 1 | cut battery path |

## Power notes

- Logika ESP32/OLED/MPU/mic: **3.3V**
- MAX98357 sering butuh **2.5–5.5V** pada VIN — banyak board Mini pakai 5V dari booster/USB; pastikan ground common
- Jangan supply speaker amp dari pin 3.3V ESP bila arus tidak cukup
- TC4056: OUT ke switch → ESP 5V/VIN (ikut skema board) + common GND

## Default pin map (ESP32-S3 Mini)

Lihat juga [pinout.md](pinout.md). Sesuaikan di `firmware/main/pins.h` bila silkscreen beda.

| Function | GPIO |
|----------|------|
| I2C SDA (OLED + MPU6050) | 8 |
| I2C SCL | 9 |
| I2S Mic WS (LRCL) | 4 |
| I2S Mic SCK (BCLK) | 5 |
| I2S Mic SD (DOUT) | 6 |
| I2S Amp BCLK | 15 |
| I2S Amp LRC (WS) | 16 |
| I2S Amp DIN | 17 |
| TTP223 DOUT | 18 |

## Wiring checklist

1. Semua **GND** common
2. OLED VCC → 3.3V, SDA/SCL → GPIO8/9, alamat I2C biasanya `0x3C`
3. MPU6050 VCC → 3.3V, SDA/SCL share bus I2C, alamat `0x68`
4. INMP441: VDD 3.3V, L/R ke GND (left) atau 3.3V (right) sesuai preferensi mono
5. MAX98357: BCLK/LRC/DIN sesuai tabel; SD_MODE sesuai datasheet (sering pull-up untuk unmute)
6. TTP223: VCC 3.3V, OUT → GPIO18 (mode active-high tipikal)
7. USB-C ESP untuk flash/debug; baterai lewat TC4056 + switch untuk portable

## Tips anti-noise

- Kabel I2S mic pendek
- Pisahkan jalur speaker dari mic sejauh mungkin
- Cap decoupling dekat modul amp
