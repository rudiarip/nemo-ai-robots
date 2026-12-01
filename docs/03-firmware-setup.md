# 03 — Firmware setup (ESP-IDF)

## Prasyarat

- ESP-IDF **v5.x** terinstall ([Espressif getting started](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/))
- USB driver board ESP32-S3
- Cable data USB (bukan charge-only)

## Build & flash (Windows)

Buka **ESP-IDF PowerShell** / CMD environment, lalu:

```bat
cd D:\IOT\nemo-ai-robots\firmware
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Ganti `COMx` dengan port yang muncul di Device Manager (mis. `COM5`).

Keluar monitor: `Ctrl+]`.

## Apa yang di-flash (scaffold tahap ini)

Binary bring-up di `firmware/`:

- Pin map (`main/pins.h`)
- OLED stub (emosi + jam placeholder)
- MPU stub (shake → dizzy)
- Touch stub
- Wi-Fi + NVS config
- WebSocket client stub ke backend
- I2S pin/driver skeleton (audio streaming penuh menyusul)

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
