#pragma once

#include <stdbool.h>

void oled_init(void);
void oled_set_emotion(const char *emotion);
void oled_set_clock(const char *hhmm);
void oled_set_display_mode(const char *mode); /* face | clock | weather */
void oled_set_weather_line(const char *line);
void oled_set_talking(bool on); /* mulut gerak lebih cepat saat voice */
void oled_tick(void);
const char *oled_get_emotion(void);
const char *oled_get_display_mode(void);
bool oled_ok(void);
