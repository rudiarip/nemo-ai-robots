idf_component_register(
    SRCS "main.c" "oled_stub.c" "mpu_stub.c" "touch_stub.c" "ws_client_stub.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_event esp_netif freertos driver esp_timer
)
