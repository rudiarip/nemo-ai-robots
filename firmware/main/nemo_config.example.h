#pragma once

/* Copy to nemo_config.h and fill in secrets. nemo_config.h is gitignored. */

#ifndef NEMO_WIFI_SSID
#define NEMO_WIFI_SSID "YOUR_WIFI_SSID"
#endif
#ifndef NEMO_WIFI_PASS
#define NEMO_WIFI_PASS "YOUR_WIFI_PASSWORD"
#endif
#ifndef NEMO_SERVER_URL
/* Prefer LAN for low latency: ws://<PC-or-Armbian-LAN-IP>:8080/ws/device
 * Production / remote: wss://nemo.rudiap.com/ws/device */
#define NEMO_SERVER_URL "ws://192.168.1.100:8080/ws/device"
#endif
#ifndef NEMO_DEVICE_TOKEN
#define NEMO_DEVICE_TOKEN "YOUR_DEVICE_TOKEN"
#endif

#define NEMO_HEARTBEAT_MS          20000
#define NEMO_IDLE_SLEEPY_MS        (90 * 1000)
#define NEMO_PRESENCE_MS           (28 * 1000) /* soft glance before sleepy */
#define NEMO_LOVE_COOLDOWN_MS      8000
#define NEMO_TOUCH_LONG_MS         900
#define NEMO_SHAKE_THRESHOLD       18000
#define NEMO_MIC_RATE_HZ           16000
#define NEMO_SPK_RATE_HZ           24000
#define NEMO_PCM_CHUNK_MS          20
