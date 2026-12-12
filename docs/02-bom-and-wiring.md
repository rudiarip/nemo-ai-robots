# 02 — BOM & Wiring

Tahap awal **tanpa IR blaster**.
Board referensi: [`images/esp32-s3-mini-board.jpg`](images/esp32-s3-mini-board.jpg).

## Cicil hardware (disarankan)

Boleh dirakit bertahap. **Tahap A pakai USB saja** — baterai / TC4056 / switch belakangan.
Speaker **belum bunyi** sampai MAX98357 datang.

| Tahap | Komponen | Tujuan |
|-------|----------|--------|
| A | ESP32-S3 + OLED + INMP441 (power USB) | Flash, Wi-Fi, display, mic |
| B | + MAX98357 + speaker | Audio out |
| C | + TTP223 + MPU6050 | Touch + tilt |
| D | + Battery + TC4056 + ON/OFF switch | Portable (pin BAT / 5V) |

**Sumber kebenaran pin:** tabel di bawah / `firmware/main/pins.h` / [pinout.md](pinout.md).

| Modul | Signal | GPIO | Catatan board |
|-------|--------|------|---------------|
| OLED | SDA / SCL | **8 / 9** | kanan, bawah (I2C0) |
| MPU6050 | SDA / SCL | **8 / 9** | kanan, bawah (satu bus dengan OLED; GPIO1 di board ini tertahan low, jangan dipakai) |
| INMP441 | WS / SCK / SD | **4 / 5 / 6** | kiri |
| MAX98357 | BCLK / LRC / DIN | **10 / 11 / 12** | kanan (bukan 15–17) |
| TTP223 | OUT | **13** | kanan (bukan 18) |

![Board asli ESP32-S3 Mini](images/esp32-s3-mini-board.jpg)

![Pin map akurat (SVG)](images/wiring-pin-map.svg)

![Cicil 4 tahap](images/hardware-build-phases.jpg)

![Wiring Phase A — pin map SVG (akurat)](images/wiring-phase-a.svg)

![Wiring Phase A — chart](images/wiring-phase-a-have-now.jpg)

![Wiring Phase B — amp + speaker + MPU6050 (SVG)](images/wiring-phase-b.svg)

### Phase B — sambungan (di atas Phase A)

| Modul | Pin modul | Ke board |
|-------|-----------|----------|
| MAX98357A | BCLK | GPIO **10** |
| MAX98357A | LRC | GPIO **11** |
| MAX98357A | DIN | GPIO **12** |
| MAX98357A | VIN | **5V** |
| MAX98357A | GND | GND |
| MAX98357A | SD / GAIN | dibiarkan kosong |
| Speaker | kabel 1 / 2 | SPK+ / SPK- (bukan GND) |
| MPU6050 | VCC | **3V3** |
| MPU6050 | GND | GND |
| MPU6050 | SDA | GPIO **8** (sama dengan OLED SDA) |
| MPU6050 | SCL | GPIO **9** (sama dengan OLED SCL) |
| MPU6050 | AD0 | GND (alamat 0x68) |

Verifikasi serial setelah flash: `MPU OK @0x68` dan `I2S ready`.
Modul "MPU6050" murah sering sebenarnya MPU6500 (`WHO_AM_I=0x70`); itu normal dan didukung.
Tes cepat: miringkan robot (pupil ikut), kocok (dizzy lalu angry); suara keluar saat sesi listening.

![Wiring penuh — chart GPIO pasti](images/wiring-full-complete.jpg)

## Bill of materials

| Part | Qty | Notes |
|------|-----|-------|
| ESP32-S3 Mini | 1 | Header: 48/TX/RX/1–7 + BAT/5V/GND/3V3/13–8 |
| OLED 0.96" (SSD1306 I2C) | 1 | Eyes + jam |
| INMP441 I2S mic | 1 | 3.3V |
| MAX98357 I2S amp | 1 | 3W class-D |
| Speaker 3W 4Ω | 1 | |
| MPU6050 | 1 | tilt + shake |
| TTP223 touch | 1 | wake / interact |
| Li-ion 3.7V 1000mAh | 1 | tahap D |
| TC4056 charging module | 1 | USB charge + protection |
| ON/OFF switch | 1 | cut battery path |

## Power notes

- Logika ESP32/OLED/MPU/mic: **3V3**
- MAX98357: **5V** (bukan 3V3 ESP) + common GND
- Tahap A–C: power dari **USB-C**
- Tahap D: TC4056 OUT → switch → **BAT** atau **5V** board + common **GND**

## Default pin map

| Function | GPIO |
|----------|------|
| I2C0 SDA (OLED) | 8 |
| I2C0 SCL (OLED) | 9 |
| MPU6050 SDA (satu bus dengan OLED) | 8 |
| MPU6050 SCL (satu bus dengan OLED) | 9 |
| I2S Mic WS (LRCL) | 4 |
| I2S Mic SCK (BCLK) | 5 |
| I2S Mic SD (DOUT) | 6 |
| I2S Amp BCLK | 10 |
| I2S Amp LRC (WS) | 11 |
| I2S Amp DIN | 12 |
| TTP223 DOUT | 13 |

## Wiring checklist

1. Semua **GND** common
2. OLED VCC → 3V3, SDA/SCL → GPIO8/9, alamat I2C biasanya `0x3C`
3. MPU6050 VCC → 3V3, SDA/SCL share bus I2C, alamat `0x68`
4. INMP441: VDD 3V3, L/R ke GND (left) atau 3V3 (right) untuk mono
5. MAX98357: BCLK/LRC/DIN → 10/11/12; VIN → 5V; SD_MODE sesuai datasheet
6. TTP223: VCC 3V3, OUT → GPIO13 (active-high tipikal)
7. USB-C untuk flash/debug; baterai tahap D lewat TC4056 + switch

## Tips anti-noise

- Kabel I2S mic pendek
- Pisahkan jalur speaker dari mic sejauh mungkin
- Cap decoupling dekat modul amp
