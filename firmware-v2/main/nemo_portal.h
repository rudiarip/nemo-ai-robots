#pragma once

#include <stdbool.h>

/* Mulai SoftAP "Nemo-Setup" (192.168.4.1) dengan form ganti Wi-Fi, URL server, dan token. */
void nemo_portal_start(void);
bool nemo_portal_active(void);
