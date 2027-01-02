#include "nemo_portal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nemo_store.h"

static const char *TAG = "nemo_portal";
static bool s_active = false;
static httpd_handle_t s_server = NULL;
static esp_netif_t *s_ap_netif = NULL;

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, char *dst, size_t dst_len)
{
    size_t i = 0;
    while (*src && i + 1 < dst_len) {
        if (*src == '+') {
            dst[i++] = ' ';
            src++;
        } else if (*src == '%' && src[1] && src[2]) {
            int hi = hex_val(src[1]);
            int lo = hex_val(src[2]);
            if (hi >= 0 && lo >= 0) {
                dst[i++] = (char)((hi << 4) | lo);
                src += 3;
            } else {
                dst[i++] = *src++;
            }
        } else {
            dst[i++] = *src++;
        }
    }
    dst[i] = '\0';
}

static bool form_get_field(const char *body, const char *key, char *out, size_t out_len)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *val = p + klen + 1;
            const char *end = strchr(val, '&');
            size_t raw_len = end ? (size_t)(end - val) : strlen(val);
            char raw[256];
            if (raw_len >= sizeof(raw)) raw_len = sizeof(raw) - 1;
            memcpy(raw, val, raw_len);
            raw[raw_len] = '\0';
            url_decode(raw, out, out_len);
            return true;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return false;
}

static void restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static esp_err_t handle_root(httpd_req_t *req)
{
    nemo_net_cfg_t cfg;
    nemo_store_load_net(&cfg);

    static char html[1600];
    snprintf(html, sizeof(html),
        "<!doctype html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Nemo v2 Setup</title>"
        "<style>body{font-family:sans-serif;background:#101828;color:#f1f5f9;padding:20px;max-width:420px;margin:auto}"
        "input,button{width:100%%;padding:12px;margin:6px 0 14px;border-radius:10px;border:1px solid #334155;box-sizing:border-box;font-size:15px}"
        "input{background:#1e293b;color:#fff}button{background:#38bdf8;color:#082f49;font-weight:700;border:none}"
        "label{font-size:13px;color:#94a3b8}</style></head><body>"
        "<h2>Nemo v2 Setup</h2>"
        "<p style='color:#94a3b8;font-size:13px'>Ganti Wi-Fi, URL server, atau token tanpa build/flash ulang.</p>"
        "<form method=POST action=/save>"
        "<label>Wi-Fi SSID</label><input name=ssid value='%s' required>"
        "<label>Password Wi-Fi (kosongkan jika tidak diganti)</label><input name=pass type=password placeholder='••••••'>"
        "<label>Server WebSocket URL</label><input name=url value='%s' required>"
        "<label>Device Token</label><input name=token value='%s' required>"
        "<button type=submit>Simpan & Restart</button></form></body></html>",
        cfg.wifi_ssid, cfg.server_url, cfg.device_token);

    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_save(httpd_req_t *req)
{
    char body[512];
    int total = req->content_len;
    if (total <= 0 || total >= (int)sizeof(body)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body length");
    }
    int recv = httpd_req_recv(req, body, total);
    if (recv <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Read failed");
    }
    body[recv] = '\0';

    nemo_net_cfg_t cfg;
    nemo_store_load_net(&cfg);

    char tmp[128];
    if (form_get_field(body, "ssid", tmp, sizeof(tmp)) && tmp[0] != '\0') {
        strncpy(cfg.wifi_ssid, tmp, sizeof(cfg.wifi_ssid) - 1);
        cfg.wifi_ssid[sizeof(cfg.wifi_ssid) - 1] = '\0';
    }
    if (form_get_field(body, "pass", tmp, sizeof(tmp)) && tmp[0] != '\0') {
        strncpy(cfg.wifi_pass, tmp, sizeof(cfg.wifi_pass) - 1);
        cfg.wifi_pass[sizeof(cfg.wifi_pass) - 1] = '\0';
    }
    if (form_get_field(body, "url", tmp, sizeof(tmp)) && tmp[0] != '\0') {
        strncpy(cfg.server_url, tmp, sizeof(cfg.server_url) - 1);
        cfg.server_url[sizeof(cfg.server_url) - 1] = '\0';
    }
    if (form_get_field(body, "token", tmp, sizeof(tmp)) && tmp[0] != '\0') {
        strncpy(cfg.device_token, tmp, sizeof(cfg.device_token) - 1);
        cfg.device_token[sizeof(cfg.device_token) - 1] = '\0';
    }

    nemo_store_save_net(&cfg);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req,
        "<!doctype html><html><body style='font-family:sans-serif;background:#101828;color:#f1f5f9;padding:24px'>"
        "<h3>Tersimpan!</h3><p>Nemo sedang restart dan mencoba menyambung ke Wi-Fi baru...</p></body></html>",
        HTTPD_RESP_USE_STRLEN);

    xTaskCreate(restart_task, "nemo_rst", 2048, NULL, 5, NULL);
    return ESP_OK;
}

bool nemo_portal_active(void)
{
    return s_active;
}

void nemo_portal_start(void)
{
    if (s_active) return;

    if (!s_ap_netif) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }
    wifi_config_t ap_cfg = {
        .ap = {
            .ssid = "Nemo-Setup",
            .ssid_len = sizeof("Nemo-Setup") - 1,
            .channel = 1,
            .max_connection = 4,
            .authmode = WIFI_AUTH_OPEN,
        },
    };
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    hcfg.stack_size = 4096;
    if (httpd_start(&s_server, &hcfg) == ESP_OK) {
        static const httpd_uri_t uri_root = {
            .uri = "/", .method = HTTP_GET, .handler = handle_root, .user_ctx = NULL
        };
        static const httpd_uri_t uri_save = {
            .uri = "/save", .method = HTTP_POST, .handler = handle_save, .user_ctx = NULL
        };
        httpd_register_uri_handler(s_server, &uri_root);
        httpd_register_uri_handler(s_server, &uri_save);
        s_active = true;
        ESP_LOGW(TAG, "SoftAP Provisioning ACTIVE! Connect to Wi-Fi 'Nemo-Setup', open 192.168.4.1");
    } else {
        ESP_LOGE(TAG, "Failed to start HTTP provisioning server");
    }
}
