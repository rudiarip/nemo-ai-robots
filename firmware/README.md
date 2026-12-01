# Firmware (ESP-IDF) — Nemo DeskBuddy

Target: **ESP32-S3 Mini**. Stage-1 scaffold: pins, OLED/MPU/touch stubs, Wi-Fi, WS client stub.  
**No IR.** Audio I2S pins are defined; full Gemini Live PCM duplex comes next.

## Build / flash

```bat
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

## Configure Wi-Fi / server

Edit defines in `main/main.c` and `main/ws_client_stub.c`, or add compile flags:

```text
-DNEMO_WIFI_SSID=\"myssid\"
-DNEMO_WIFI_PASS=\"secret\"
-DNEMO_SERVER_URL=\"ws://192.168.1.10:8080/ws/device\"
-DNEMO_DEVICE_TOKEN=\"token-from-cms\"
```

Pin map: `main/pins.h` — see `/docs/pinout.md`.

## Runtime expectations

1. Boot log + Wi-Fi connect
2. OLED/MPU/touch init logs
3. WS stub logs target URL (full client in next batch)
4. Touch cycles emotions; shake will set `dizzy` when MPU driver is completed
