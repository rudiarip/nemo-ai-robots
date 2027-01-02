#include "nemo_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nemo_v2_config.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "nemo_store";
static const char *NS = "nemo_cfg";

static void read_str(nvs_handle_t h, const char *key, char *dst, size_t dst_len, const char *fallback)
{
    size_t len = dst_len;
    if (nvs_get_str(h, key, dst, &len) != ESP_OK || dst[0] == '\0') {
        if (fallback) {
            strncpy(dst, fallback, dst_len - 1);
            dst[dst_len - 1] = '\0';
        } else {
            dst[0] = '\0';
        }
    }
}

void nemo_store_load_net(nemo_net_cfg_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    strncpy(out->wifi_ssid, NEMO_WIFI_SSID, sizeof(out->wifi_ssid) - 1);
    strncpy(out->wifi_pass, NEMO_WIFI_PASS, sizeof(out->wifi_pass) - 1);
    strncpy(out->server_url, NEMO_SERVER_URL, sizeof(out->server_url) - 1);
    strncpy(out->device_token, NEMO_DEVICE_TOKEN, sizeof(out->device_token) - 1);

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    read_str(h, "wifi_ssid", out->wifi_ssid, sizeof(out->wifi_ssid), NEMO_WIFI_SSID);
    read_str(h, "wifi_pass", out->wifi_pass, sizeof(out->wifi_pass), NEMO_WIFI_PASS);
    read_str(h, "srv_url", out->server_url, sizeof(out->server_url), NEMO_SERVER_URL);
    read_str(h, "dev_tok", out->device_token, sizeof(out->device_token), NEMO_DEVICE_TOKEN);
    nvs_close(h);
    ESP_LOGI(TAG, "Loaded net config from NVS (ssid=%s url=%s)", out->wifi_ssid, out->server_url);
}

bool nemo_store_save_net(const nemo_net_cfg_t *in)
{
    if (!in) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed for save_net");
        return false;
    }
    nvs_set_str(h, "wifi_ssid", in->wifi_ssid);
    nvs_set_str(h, "wifi_pass", in->wifi_pass);
    nvs_set_str(h, "srv_url", in->server_url);
    nvs_set_str(h, "dev_tok", in->device_token);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved net config to NVS (ssid=%s err=%s)", in->wifi_ssid, esp_err_to_name(err));
    return err == ESP_OK;
}

void nemo_store_load_rt(nemo_rt_cfg_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->vad_threshold_rms = NEMO_WAKE_VAD_RMS;
    out->sleep_timeout_sec = NEMO_SLEEP_TIMEOUT_MS / 1000;
    out->idle_min_sec = NEMO_IDLE_RANDOM_MIN_MS / 1000;
    out->idle_max_sec = NEMO_IDLE_RANDOM_MAX_MS / 1000;
    out->speaker_gain = 1.0f;
    out->motor_speed = NEMO_MOTOR_DEFAULT_SPEED;
    out->display_rotation = 0;
    strncpy(out->boot_mode, "face", sizeof(out->boot_mode) - 1);

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    int32_t v = 0;
    if (nvs_get_i32(h, "vad_rms", &v) == ESP_OK && v >= 300 && v <= 8000) out->vad_threshold_rms = (int)v;
    if (nvs_get_i32(h, "sleep_s", &v) == ESP_OK && v >= 30 && v <= 3600) out->sleep_timeout_sec = (int)v;
    if (nvs_get_i32(h, "idle_min", &v) == ESP_OK && v >= 10 && v <= 600) out->idle_min_sec = (int)v;
    if (nvs_get_i32(h, "idle_max", &v) == ESP_OK && v >= out->idle_min_sec && v <= 900) out->idle_max_sec = (int)v;
    if (nvs_get_i32(h, "gain_pct", &v) == ESP_OK && v >= 20 && v <= 200) out->speaker_gain = (float)v / 100.0f;
    if (nvs_get_i32(h, "motor_sp", &v) == ESP_OK && v >= 60 && v <= 255) out->motor_speed = (int)v;
    if (nvs_get_i32(h, "rot_deg", &v) == ESP_OK && (v == 0 || v == 90 || v == 180 || v == 270)) out->display_rotation = (int)v;
    read_str(h, "boot_mode", out->boot_mode, sizeof(out->boot_mode), "face");
    nvs_close(h);
    ESP_LOGI(TAG, "Loaded rt config from NVS (vad=%d sleep=%ds idle=%d-%ds gain=%.2f motor=%d rot=%d boot=%s)",
             out->vad_threshold_rms, out->sleep_timeout_sec, out->idle_min_sec, out->idle_max_sec,
             out->speaker_gain, out->motor_speed, out->display_rotation, out->boot_mode);
}

bool nemo_store_save_rt(const nemo_rt_cfg_t *in)
{
    if (!in) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    nvs_set_i32(h, "vad_rms", in->vad_threshold_rms);
    nvs_set_i32(h, "sleep_s", in->sleep_timeout_sec);
    nvs_set_i32(h, "idle_min", in->idle_min_sec);
    nvs_set_i32(h, "idle_max", in->idle_max_sec);
    int gain_pct = (int)(in->speaker_gain * 100.0f + 0.5f);
    if (gain_pct < 20) gain_pct = 20;
    if (gain_pct > 200) gain_pct = 200;
    nvs_set_i32(h, "gain_pct", gain_pct);
    nvs_set_i32(h, "motor_sp", in->motor_speed);
    nvs_set_i32(h, "rot_deg", in->display_rotation);
    if (in->boot_mode[0] != '\0') {
        nvs_set_str(h, "boot_mode", in->boot_mode);
    }
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}
