#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*ws_emotion_cb_t)(const char *emotion);
typedef void (*ws_mode_cb_t)(const char *mode);
typedef void (*ws_weather_cb_t)(const char *line);
typedef void (*ws_pcm_cb_t)(const uint8_t *data, int len);

void ws_client_start(void);
void ws_client_loop(void);
bool ws_client_online(void);
bool ws_client_session_active(void);

void ws_client_set_callbacks(ws_emotion_cb_t on_emotion, ws_mode_cb_t on_mode,
                            ws_weather_cb_t on_weather, ws_pcm_cb_t on_pcm);

void ws_client_send_state(const char *emotion, const char *mode);
/* Structured weather pushed by the server: temperature (C), WMO weather code, wind (km/h). */
typedef void (*ws_weather_data_cb_t)(float temp_c, int code, float wind_kmh);
void ws_client_set_weather_data_cb(ws_weather_data_cb_t cb);
void ws_client_request_weather(void);

void ws_client_session_start(void);
void ws_client_session_end(void);
/* Server/half-duplex may disable uplink while Nemo speaks or awaits a reply. */
bool ws_client_mic_tx_allowed(void);
/* Returns bytes sent, or -1 if not sent (no session / gated / send failed). */
int ws_client_send_pcm(const uint8_t *data, int len);
