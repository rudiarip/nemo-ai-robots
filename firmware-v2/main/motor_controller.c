#include "motor_controller.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "driver/ledc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nemo_v2_config.h"
#include "pins_v2.h"

static const char *TAG = "motor_v2";
static int16_t s_cur_left = 0;
static int16_t s_cur_right = 0;
static volatile bool s_abort = false;
static volatile int s_default_speed = NEMO_MOTOR_DEFAULT_SPEED;
static QueueHandle_t s_motor_q = NULL;

void motor_set_default_speed(int speed)
{
    if (speed < 60) speed = 60;
    if (speed > 255) speed = 255;
    s_default_speed = speed;
    ESP_LOGI(TAG, "Default motor speed set to %d", s_default_speed);
}

typedef struct {
    char action[24];
    int speed;
    int duration_ms;
} motor_cmd_t;

static void pwm_channel_init(ledc_channel_t ch, int gpio)
{
    ledc_channel_config_t cfg = {
        .gpio_num = gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = ch,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&cfg);
}

static bool abortable_delay(int ms)
{
    const int slice = 20;
    while (ms > 0) {
        if (s_abort) return true;
        int d = ms > slice ? slice : ms;
        vTaskDelay(pdMS_TO_TICKS(d));
        ms -= d;
    }
    return s_abort;
}

static void apply_channel(ledc_channel_t ch_fwd, ledc_channel_t ch_rev, int16_t pwm)
{
    if (pwm > 255) pwm = 255;
    if (pwm < -255) pwm = -255;
    if (pwm >= 0) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, ch_fwd, (uint32_t)pwm);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, ch_rev, 0);
    } else {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, ch_fwd, 0);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, ch_rev, (uint32_t)(-pwm));
    }
    ledc_update_duty(LEDC_LOW_SPEED_MODE, ch_fwd);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, ch_rev);
}

void motor_set_raw(int16_t left_pwm, int16_t right_pwm)
{
#if MOTOR_INVERT_LEFT
    left_pwm = -left_pwm;
#endif
#if MOTOR_INVERT_RIGHT
    right_pwm = -right_pwm;
#endif
    s_cur_left = left_pwm;
    s_cur_right = right_pwm;
    apply_channel(LEDC_CHANNEL_0, LEDC_CHANNEL_1, left_pwm);
    apply_channel(LEDC_CHANNEL_2, LEDC_CHANNEL_3, right_pwm);
}

static void ramp_to(int16_t target_l, int16_t target_r, int duration_ms)
{
    const int step_ms = 20;
    int steps = duration_ms / step_ms;
    if (steps < 1) steps = 1;
    int16_t start_l = s_cur_left;
    int16_t start_r = s_cur_right;
    for (int i = 1; i <= steps; i++) {
        if (s_abort) return;
        int16_t l = start_l + (int16_t)((target_l - start_l) * i / steps);
        int16_t r = start_r + (int16_t)((target_r - start_r) * i / steps);
        motor_set_raw(l, r);
        vTaskDelay(pdMS_TO_TICKS(step_ms));
    }
}

void motor_stop(void)
{
    s_abort = true;
    if (s_motor_q) {
        xQueueReset(s_motor_q);
    }
    motor_set_raw(0, 0);
}

static bool move_tethered(int16_t l, int16_t r, int hold_ms)
{
    ramp_to(l, r, 80);
    if (abortable_delay(hold_ms)) return true;
    ramp_to(0, 0, 80);
    return s_abort;
}

void motor_play_action(const char *action, int speed, int duration_ms)
{
    if (!action || strcmp(action, "stop") == 0) {
        motor_stop();
        return;
    }
    s_abort = false;
    int sp = (speed > 0 && speed <= 255) ? speed : s_default_speed;
    int dur = (duration_ms > 0 && duration_ms <= 5000) ? duration_ms : 650;
    ESP_LOGI(TAG, "motor action=%s speed=%d dur=%dms", action, sp, dur);

    if (strcmp(action, "forward") == 0) {
        move_tethered(sp, sp, dur);
    } else if (strcmp(action, "backward") == 0) {
        move_tethered(-sp, -sp, dur);
    } else if (strcmp(action, "turn_left") == 0 || strcmp(action, "spin_left") == 0) {
        move_tethered(-sp, sp, dur);
    } else if (strcmp(action, "turn_right") == 0 || strcmp(action, "spin_right") == 0) {
        move_tethered(sp, -sp, dur);
    } else if (strcmp(action, "wiggle") == 0) {
        for (int i = 0; i < 2; i++) {
            if (move_tethered(sp, -sp, 120) || move_tethered(-sp, sp, 120)) break;
        }
    } else if (strcmp(action, "greeting_roll") == 0) {
        if (!move_tethered(sp, sp, 140) && !abortable_delay(60)) {
            move_tethered(-sp, -sp, 140);
        }
    } else if (strcmp(action, "look_around") == 0) {
        if (!move_tethered(-sp * 3 / 4, sp * 3 / 4, 180) && !abortable_delay(150)) {
            if (!move_tethered(sp * 3 / 4, -sp * 3 / 4, 320) && !abortable_delay(150)) {
                move_tethered(-sp * 3 / 4, sp * 3 / 4, 160);
            }
        }
    } else if (strcmp(action, "curious_peek") == 0) {
        if (!move_tethered(sp * 2 / 3, sp, 160) && !abortable_delay(120)) {
            move_tethered(-sp * 2 / 3, -sp, 160);
        }
    } else if (strcmp(action, "happy_dance") == 0) {
        for (int i = 0; i < 2; i++) {
            if (move_tethered(sp, -sp, 150) || move_tethered(-sp, sp, 150) ||
                move_tethered(sp, sp, 90) || move_tethered(-sp, -sp, 90)) break;
        }
    } else if (strcmp(action, "excited_hop") == 0) {
        if (!move_tethered(220, 220, 100) && !abortable_delay(50)) {
            move_tethered(-220, -220, 100);
        }
    } else if (strcmp(action, "shy_retreat") == 0) {
        move_tethered(-sp * 2 / 3, -sp * 2 / 3, 220);
    } else if (strcmp(action, "surprised_jolt") == 0) {
        motor_set_raw(-230, -230);
        abortable_delay(90);
    } else if (strcmp(action, "shiver") == 0) {
        for (int i = 0; i < 5; i++) {
            if (s_abort) break;
            motor_set_raw(140, -140);
            if (abortable_delay(45)) break;
            motor_set_raw(-140, 140);
            if (abortable_delay(45)) break;
        }
    } else if (strcmp(action, "sleepy_sway") == 0) {
        ramp_to(110, -110, 260);
        if (!abortable_delay(120)) {
            ramp_to(-110, 110, 320);
            ramp_to(0, 0, 220);
        }
    } else if (strcmp(action, "nod_yes") == 0) {
        for (int i = 0; i < 2; i++) {
            if (move_tethered(sp, sp, 85) || move_tethered(-sp, -sp, 85)) break;
        }
    } else if (strcmp(action, "shake_no") == 0) {
        for (int i = 0; i < 2; i++) {
            if (move_tethered(-sp, sp, 95) || move_tethered(sp, -sp, 95)) break;
        }
    }
    motor_set_raw(0, 0);
}

static void motor_task(void *arg)
{
    (void)arg;
    motor_cmd_t cmd;
    while (1) {
        if (xQueueReceive(s_motor_q, &cmd, portMAX_DELAY) == pdTRUE) {
            motor_play_action(cmd.action, cmd.speed, cmd.duration_ms);
        }
    }
}

void motor_enqueue_action(const char *action, int speed, int duration_ms)
{
    if (!action || strcmp(action, "stop") == 0) {
        motor_stop();
        return;
    }
    if (!s_motor_q) return;
    motor_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    strncpy(cmd.action, action, sizeof(cmd.action) - 1);
    cmd.speed = speed;
    cmd.duration_ms = duration_ms;
    /* Jika queue penuh, buang perintah lama agar selalu responsif terhadap perintah terbaru */
    if (xQueueSend(s_motor_q, &cmd, 0) != pdTRUE) {
        motor_cmd_t old;
        xQueueReceive(s_motor_q, &old, 0);
        xQueueSend(s_motor_q, &cmd, 0);
    }
}

void motor_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = NEMO_MOTOR_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer);

    pwm_channel_init(LEDC_CHANNEL_0, PIN_MOTOR_AIN1);
    pwm_channel_init(LEDC_CHANNEL_1, PIN_MOTOR_AIN2);
    pwm_channel_init(LEDC_CHANNEL_2, PIN_MOTOR_BIN1);
    pwm_channel_init(LEDC_CHANNEL_3, PIN_MOTOR_BIN2);

    s_motor_q = xQueueCreate(4, sizeof(motor_cmd_t));
    xTaskCreate(motor_task, "motor_v2", 3072, NULL, 4, NULL);

    motor_set_raw(0, 0);
    ESP_LOGI(TAG, "DRV8833 motor_task ready (non-blocking, AIN1=%d AIN2=%d BIN1=%d BIN2=%d)",
             PIN_MOTOR_AIN1, PIN_MOTOR_AIN2, PIN_MOTOR_BIN1, PIN_MOTOR_BIN2);
}
