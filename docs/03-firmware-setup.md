# 03 — Firmware setup (ESP-IDF)

## Prasyarat

- ESP-IDF **v5.x** terinstall ([Espressif getting started](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/))
- USB driver board ESP32-S3
- Cable data USB (bukan charge-only)

## Build & flash (Windows)

Buka **ESP-IDF PowerShell** / CMD environment, lalu:

```bat
cd E:\Python\nemo-ai-robots\firmware
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Ganti `COMx` dengan port yang muncul di Device Manager (mis. `COM5`).

Keluar monitor: `Ctrl+]`.

## Apa yang di-flash (FULL)

Binary production di `firmware/`:

- Pin map board asli (`main/pins.h`)
- OLED SSD1306 nyata (wajah 8 emosi + jam SNTP)
- MPU6050 shake → `dizzy` (aman jika belum dipasang)
- TTP223: tap singkat = mode cuaca/wajah (atau stop voice jika sesi aktif); double-tap = love; tahan lama = start/stop voice
- Wi-Fi + SNTP + NVS
- WebSocket: auth, heartbeat, `set_emotion`, PCM duplex
- I2S mic 16 kHz + amp 24 kHz (aman jika amp/mic belum lengkap)

Konfigurasi: edit `firmware/main/nemo_config.h` (Wi-Fi, `SERVER_URL`, `DEVICE_TOKEN`).

## Provision Wi-Fi & token

Setelah flash, set via menuconfig defaults atau NVS (lihat `firmware/README.md`):

| Key | Contoh |
|-----|--------|
| `WIFI_SSID` | rumah-wifi |
| `WIFI_PASS` | secret |
| `SERVER_URL` | `ws://192.168.1.10:8080/ws/device` (local) atau `wss://nemo.example.com/ws/device` |
| `DEVICE_TOKEN` | token dari CMS → Devices |

Local tanpa TLS: pakai `ws://`. VPS production: `wss://` lewat Caddy.

## Verifikasi

Serial monitor harus menampilkan:

1. Boot + chip info
2. Wi-Fi got IP
3. WS `auth_ok` atau error yang jelas
4. Heartbeat berkala

CMS → Devices harus menandai device **online** bila heartbeat diterima.
