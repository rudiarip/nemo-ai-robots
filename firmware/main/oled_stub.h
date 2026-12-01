#pragma once

void oled_init(void);
void oled_set_emotion(const char *emotion);
void oled_set_clock(const char *hhmm);
void oled_tick(void);
