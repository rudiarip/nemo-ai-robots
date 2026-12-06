#pragma once

#include <stdbool.h>

void mpu_init(void);
bool mpu_ok(void);
bool mpu_shake_detected(void);
void mpu_get_tilt(float *pitch_deg, float *roll_deg);
