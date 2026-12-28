#pragma once

/* Salin menjadi nemo_v2_config.h lalu isi kredensial (jangan commit secret). */

#ifndef NEMO_WIFI_SSID
#define NEMO_WIFI_SSID "YOUR_WIFI_SSID"
#endif
#ifndef NEMO_WIFI_PASS
#define NEMO_WIFI_PASS "YOUR_WIFI_PASSWORD"
#endif
#ifndef NEMO_SERVER_URL
#define NEMO_SERVER_URL "ws://192.168.1.100:8080/ws/device"
#endif
#ifndef NEMO_DEVICE_TOKEN
#define NEMO_DEVICE_TOKEN "YOUR_V2_DEVICE_TOKEN"
#endif

/* Audio global 16 kHz (mic & speaker shared I2S full-duplex) */
#define NEMO_MIC_RATE_HZ           16000
#define NEMO_SPK_RATE_HZ           16000
#define NEMO_PCM_CHUNK_MS          40

/* State machine timing */
#define NEMO_IDLE_RANDOM_MIN_MS    (15 * 1000)
#define NEMO_IDLE_RANDOM_MAX_MS    (45 * 1000)
#define NEMO_SLEEP_TIMEOUT_MS      (3 * 60 * 1000)

/* Touch gestures (TTP223 di GPIO10) */
#define NEMO_TOUCH_DOUBLE_MS       380
#define NEMO_TOUCH_SLEEP_HOLD_MS   4000

/* Motor defaults */
#define NEMO_MOTOR_DEFAULT_SPEED   180
#define NEMO_MOTOR_PWM_FREQ_HZ     20000
