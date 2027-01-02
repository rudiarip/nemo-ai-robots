#pragma once

#include <stdint.h>

void motor_init(void);
void motor_stop(void);
void motor_set_raw(int16_t left_pwm, int16_t right_pwm); /* -255..255 */

/* Non-blocking: masukkan gerakan ke queue FreeRTOS motor_task agar tidak memblokir WebSocket. */
void motor_enqueue_action(const char *action, int speed, int duration_ms);

/* Atur kecepatan default motor (60..255) secara runtime dari server/FE. */
void motor_set_default_speed(int speed);

/* Blocking helper (dipanggil dari motor_task). */
void motor_play_action(const char *action, int speed, int duration_ms);
