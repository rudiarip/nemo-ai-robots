#pragma once

#include <stdbool.h>

void oled_init(void);
void oled_show_boot_splash(void); /* WELCOME, then animated NEMO */
void oled_set_emotion(const char *emotion);
void oled_set_clock(const char *hhmm);
void oled_set_date(const char *text);                          /* e.g. "KAM 10 DES" */
void oled_set_weather(float temp_c, int code, float wind_kmh); /* WMO weather code */
void oled_set_display_mode(const char *mode); /* face | clock | weather */
void oled_set_weather_line(const char *line);
void oled_set_talking(bool on);
void oled_set_pupil(float x, float y); /* -1..1 from tilt, NIMO-style look */
void oled_tick(void);
const char *oled_get_emotion(void);
const char *oled_get_display_mode(void);
bool oled_ok(void);
