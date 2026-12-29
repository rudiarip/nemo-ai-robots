#pragma once

typedef enum {
    TOUCH_EVT_NONE = 0,
    TOUCH_EVT_SINGLE_TAP, /* 1x tap instan -> ganti mode */
    TOUCH_EVT_DOUBLE_TAP, /* reserved */
    TOUCH_EVT_PET,        /* tahan singkat 1,2 detik -> elus manja */
    TOUCH_EVT_TICKLE,     /* 3x tap cepat -> gelitik */
    TOUCH_EVT_HOLD_SLEEP, /* tahan 4 detik -> tidur */
} touch_evt_t;

void touch_v2_init(void);
touch_evt_t touch_v2_poll(void);
