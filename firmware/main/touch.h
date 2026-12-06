#pragma once

#include <stdbool.h>
#include <stdint.h>

void touch_init(void);
bool touch_was_pressed(void);          /* short tap rising edge */
bool touch_long_pressed(void);         /* long-press edge once */
bool touch_is_down(void);
