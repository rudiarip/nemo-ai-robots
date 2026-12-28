#pragma once

#include <stdint.h>

void motor_init(void);
void motor_stop(void);
void motor_set_raw(int16_t left_pwm, int16_t right_pwm); /* -255..255 */

/* Jalankan gerakan dasar atau ekspresif (nama sama dengan tool move_robot di backend Go).
 * speed: 0..255 (0 = pakai default), duration_ms: 0 = pakai durasi default animasi. */
void motor_play_action(const char *action, int speed, int duration_ms);
