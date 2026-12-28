#pragma once

#include <stdbool.h>

void display_tft_init(void);
void display_tft_set_emotion(const char *emotion);
void display_tft_set_mode(const char *mode); /* "face" | "clock" | "weather" */
void display_tft_set_voice_state(const char *state); /* "idle" | "listening" | "thinking" | "speaking" | "sleep" */
void display_tft_set_sleeping(bool sleeping);
void display_tft_set_weather(float temp_c, const char *desc, float wind_kmh);
void display_tft_tick(void); /* call periodically from main loop for animations */
