#ifndef WIFI_H
#define WIFI_H

#include <stdint.h>

#include "esp_err.h"

/*
 * Готує Wi-Fi у режимі клієнта (STA): мережевий інтерфейс, цикл подій, драйвер, SSID і пароль.
 * Радіо не вмикає - для цього wifi_connect(). Потрібен ініціалізований NVS (nvs_flash_init).
 */
esp_err_t wifi_init(const char *ssid, const char *password);

/*
 * Вмикає радіо і чекає, поки ESP32 підключиться до мережі й отримає IP.
 * timeout_ms - скільки чекати; ESP_ERR_TIMEOUT, якщо не встигли, ESP_FAIL після всіх повторних спроб.
 * Якщо не вдалося, радіо вимикається саме.
 */
esp_err_t wifi_connect(uint32_t timeout_ms);

/* Відключається від мережі й вимикає радіо, щоб не витрачати енергію. */
esp_err_t wifi_disconnect(void);

#endif // WIFI_H
