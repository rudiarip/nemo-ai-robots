#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void (*on_emotion)(const char *emotion);
    void (*on_display_mode)(const char *mode);
    void (*on_voice_state)(const char *state);
    void (*on_motor)(const char *action, int speed, int duration_ms);
    void (*on_session_end)(const char *mode);
    void (*on_weather)(float temp_c, const char *desc, float wind_kmh);
} ws_v2_callbacks_t;

void ws_v2_init(const ws_v2_callbacks_t *cbs);
bool ws_v2_connected(void);
void ws_v2_send_session_start(void);
void ws_v2_send_session_end(void);
void ws_v2_send_wake_clip_start(int sample_rate);
void ws_v2_send_wake_check(const char *phrase, bool matched, int rms, int duration_ms);
void ws_v2_send_weather_request(void);
void ws_v2_send_audio(const int16_t *pcm, size_t samples);
