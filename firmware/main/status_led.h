#pragma once

#include <stdint.h>

/* Onboard RGB (WS2812) on many ESP32-S3 Mini boards = GPIO48. */
void status_led_init(void);
void status_led_set(uint8_t r, uint8_t g, uint8_t b);
void status_led_boot(void);      /* dim white */
void status_led_wifi_wait(void); /* yellow */
void status_led_wifi_ok(void);   /* blue */
void status_led_online(void);    /* green */
void status_led_error(void);     /* red */
