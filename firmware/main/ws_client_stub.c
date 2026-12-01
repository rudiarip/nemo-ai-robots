#include "ws_client_stub.h"

#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "ws";

/* Provision via menuconfig / NVS in later revision.
 * Defaults are placeholders — override before flash. */
#ifndef NEMO_SERVER_URL
#define NEMO_SERVER_URL "ws://192.168.1.10:8080/ws/device"
#endif
#ifndef NEMO_DEVICE_TOKEN
#define NEMO_DEVICE_TOKEN "replace-me"
#endif

void ws_client_start(void)
{
    ESP_LOGI(TAG, "WS stub target=%s token=%s...", NEMO_SERVER_URL, NEMO_DEVICE_TOKEN);
    ESP_LOGI(TAG, "Wire esp_websocket_client: auth JSON then heartbeat; binary=PCM audio");
}

void ws_client_loop(void)
{
    /* Heartbeat / reconnect placeholder. */
}
