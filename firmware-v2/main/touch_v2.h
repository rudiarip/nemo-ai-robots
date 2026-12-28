#pragma once

typedef enum {
    TOUCH_EVT_NONE = 0,
    TOUCH_EVT_SINGLE_TAP,
    TOUCH_EVT_DOUBLE_TAP,
    TOUCH_EVT_HOLD_SLEEP, /* tahan 4 detik */
} touch_evt_t;

void touch_v2_init(void);
touch_evt_t touch_v2_poll(void);
