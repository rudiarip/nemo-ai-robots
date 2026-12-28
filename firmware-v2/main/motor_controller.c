#include "motor_controller.h"

#include <stdlib.h>
#include <string.h>

#include "driver/ledc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nemo_v2_config.h"
#include "pins_v2.h"

static const char *TAG = "motor_v2";
static int16_t s_cur_left = 0;
static int16_t s_cur_right = 0;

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

    motor_stop();
    ESP_LOGI(TAG, "DRV8833 ready (AIN1=%d AIN2=%d BIN1=%d BIN2=%d, STBY->3V3)",
             PIN_MOTOR_AIN1, PIN_MOTOR_AIN2, PIN_MOTOR_BIN1, PIN_MOTOR_BIN2);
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

/* Ramping halus (soft-start / soft-stop) agar tegangan 5V_SYS tidak drop mendadak. */
static void ramp_to(int16_t target_l, int16_t target_r, int duration_ms)
{
    const int step_ms = 20;
    int steps = duration_ms / step_ms;
    if (steps < 1) steps = 1;
    int16_t start_l = s_cur_left;
    int16_t start_r = s_cur_right;
    for (int i = 1; i <= steps; i++) {
        int16_t l = start_l + (int16_t)((target_l - start_l) * i / steps);
        int16_t r = start_r + (int16_t)((target_r - start_r) * i / steps);
        motor_set_raw(l, r);
        vTaskDelay(pdMS_TO_TICKS(step_ms));
    }
}

void motor_stop(void)
{
    motor_set_raw(0, 0);
}

static void move_tethered(int16_t l, int16_t r, int hold_ms)
{
    ramp_to(l, r, 80);
    vTaskDelay(pdMS_TO_TICKS(hold_ms));
    ramp_to(0, 0, 80);
}

void motor_play_action(const char *action, int speed, int duration_ms)
{
    if (!action || strcmp(action, "stop") == 0) {
        motor_stop();
        return;
    }
    int sp = (speed > 0 && speed <= 255) ? speed : NEMO_MOTOR_DEFAULT_SPEED;
    int dur = (duration_ms > 0 && duration_ms <= 5000) ? duration_ms : 260;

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
            move_tethered(sp, -sp, 120);
            move_tethered(-sp, sp, 120);
        }
    } else if (strcmp(action, "greeting_roll") == 0) {
        move_tethered(sp, sp, 140);
        vTaskDelay(pdMS_TO_TICKS(60));
        move_tethered(-sp, -sp, 140);
    } else if (strcmp(action, "look_around") == 0) {
        move_tethered(-sp * 3 / 4, sp * 3 / 4, 180);
        vTaskDelay(pdMS_TO_TICKS(150));
        move_tethered(sp * 3 / 4, -sp * 3 / 4, 320);
        vTaskDelay(pdMS_TO_TICKS(150));
        move_tethered(-sp * 3 / 4, sp * 3 / 4, 160);
    } else if (strcmp(action, "curious_peek") == 0) {
        move_tethered(sp * 2 / 3, sp, 160);
        vTaskDelay(pdMS_TO_TICKS(120));
        move_tethered(-sp * 2 / 3, -sp, 160);
    } else if (strcmp(action, "happy_dance") == 0) {
        for (int i = 0; i < 2; i++) {
            move_tethered(sp, -sp, 150);
            move_tethered(-sp, sp, 150);
            move_tethered(sp, sp, 90);
            move_tethered(-sp, -sp, 90);
        }
    } else if (strcmp(action, "excited_hop") == 0) {
        move_tethered(220, 220, 100);
        vTaskDelay(pdMS_TO_TICKS(50));
        move_tethered(-220, -220, 100);
    } else if (strcmp(action, "shy_retreat") == 0) {
        move_tethered(-sp * 2 / 3, -sp * 2 / 3, 220);
    } else if (strcmp(action, "surprised_jolt") == 0) {
        motor_set_raw(-230, -230);
        vTaskDelay(pdMS_TO_TICKS(90));
        motor_stop();
    } else if (strcmp(action, "shiver") == 0) {
        for (int i = 0; i < 5; i++) {
            motor_set_raw(140, -140);
            vTaskDelay(pdMS_TO_TICKS(45));
            motor_set_raw(-140, 140);
            vTaskDelay(pdMS_TO_TICKS(45));
        }
        motor_stop();
    } else if (strcmp(action, "sleepy_sway") == 0) {
        ramp_to(110, -110, 260);
        vTaskDelay(pdMS_TO_TICKS(120));
        ramp_to(-110, 110, 320);
        ramp_to(0, 0, 220);
    } else if (strcmp(action, "nod_yes") == 0) {
        for (int i = 0; i < 2; i++) {
            move_tethered(sp, sp, 85);
            move_tethered(-sp, -sp, 85);
        }
    } else if (strcmp(action, "shake_no") == 0) {
        for (int i = 0; i < 2; i++) {
            move_tethered(-sp, sp, 95);
            move_tethered(sp, -sp, 95);
        }
    }
    motor_stop();
}
