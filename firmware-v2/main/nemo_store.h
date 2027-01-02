#pragma once

#include <stdbool.h>

typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    char server_url[128];
    char device_token[96];
} nemo_net_cfg_t;

typedef struct {
    int vad_threshold_rms;
    int sleep_timeout_sec;
    int idle_min_sec;
    int idle_max_sec;
    float speaker_gain;
    int motor_speed;
    int display_rotation;
    char boot_mode[16];
} nemo_rt_cfg_t;

void nemo_store_load_net(nemo_net_cfg_t *out);
bool nemo_store_save_net(const nemo_net_cfg_t *in);

void nemo_store_load_rt(nemo_rt_cfg_t *out);
bool nemo_store_save_rt(const nemo_rt_cfg_t *in);
