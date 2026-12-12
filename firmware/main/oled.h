#pragma once

#include <stdbool.h>

typedef enum {
    OLED_VOICE_OFF = 0,   /* not in a voice session */
    OLED_VOICE_LISTEN,    /* session active, waiting for user */
    OLED_VOICE_SPEAK,     /* Nemo is talking */
} oled_voice_state_t;

void oled_init(void);
void oled_show_boot_splash(void); /* WELCOME, then animated NEMO */
void oled_set_emotion(const char *emotion);
void oled_set_clock(const char *hhmm);
void oled_set_date(const char *text);                          /* e.g. "KAM 10 DES" */
void oled_set_weather(float temp_c, int code, float wind_kmh); /* WMO weather code */
void oled_set_display_mode(const char *mode); /* face | clock | weather */
void oled_set_weather_line(const char *line);
void oled_set_talking(bool on);
void oled_set_voice_state(oled_voice_state_t st);
oled_voice_state_t oled_get_voice_state(void);
void oled_set_pupil(float x, float y); /* roughly ±12 / ±10 from tilt */
void oled_tick(void);
const char *oled_get_emotion(void);
const char *oled_get_display_mode(void);
bool oled_ok(void);
