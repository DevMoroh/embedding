#ifndef WIFI_SETUP_H
#define WIFI_SETUP_H

#include "esp_err.h"

// Ініціалізує Wi-Fi в режимі клієнта (STA) і чекає, поки підключиться до мережі ssid
esp_err_t wifi_init_sta(const char *ssid, const char *password);

#endif // WIFI_SETUP_H
