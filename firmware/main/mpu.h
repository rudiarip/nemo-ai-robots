#pragma once

#include <stdbool.h>

void mpu_init(void);
bool mpu_ok(void);
bool mpu_shake_detected(void);
void mpu_get_tilt(float *pitch_deg, float *roll_deg);
bool mpu_is_upside_down(void);       /* flipped vs boot orientation → sad */
bool mpu_gentle_sway_detected(void); /* soft side-to-side, not a shake → suspicious */
