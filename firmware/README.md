# Firmware (ESP-IDF) — Nemo DeskBuddy FULL

Target: **ESP32-S3 Mini** (pin map di `main/pins.h` / `docs/pinout.md`).

Firmware production-ready: OLED wajah + jam, MPU shake, touch, I2S mic/amp, WebSocket auth/heartbeat/PCM.
**Sensor belum terpasang = aman** — init gagal hanya di-log, device tetap jalan.

## Konfigurasi

Edit `main/nemo_config.h` sebelum build:

- `NEMO_WIFI_SSID` / `NEMO_WIFI_PASS`
- `NEMO_SERVER_URL` — contoh `ws://192.168.1.10:8080/ws/device`
- `NEMO_DEVICE_TOKEN` — token dari CMS → Devices

## Build / flash

```bat
cd E:\Python\nemo-ai-robots\firmware
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Merge 1 file untuk web flasher:

```bat
idf.py merge-bin -o merged-flash.bin --flash-mode dio --flash-freq 80m --flash-size 4MB
```

Flash `merged-flash.bin` di address **`0x0`**.

## Kontrol di device

| Input | Efek |
|-------|------|
| Touch singkat | Cycle emosi + kirim `state` |
| Touch lama (~0.9s) | Toggle voice `session_start` / `session_end` + mic stream |
| Shake MPU | Emosi `dizzy` |
| Idle 5 menit | Emosi `sleepy` |
| Wi-Fi putus | Emosi `suspicious` |
| Server `set_emotion` / `set_display_mode` | Update OLED |
| Binary PCM 24 kHz | Play ke MAX98357 |

## Audio contract

- Mic → server: PCM 16-bit LE, **16 kHz** mono
- Server → speaker: PCM 16-bit LE, **24 kHz** mono

## Graceful missing hardware

| Modul | Jika belum ada |
|-------|----------------|
| OLED | Log warning, lanjut tanpa display |
| MPU | Shake tidak pernah trigger |
| TTP223 | Input idle low |
| INMP441 / MAX98357 | I2S init tetap; audio diam sampai dipasang |
| Backend | Reconnect WS berkala |
