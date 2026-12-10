#ifndef MQTT_H
#define MQTT_H

#include <stdbool.h>
#include "esp_err.h"
#include "mqtt_client.h"

typedef void (*mqtt_message_handler_t)(const char *topic, const char *data);

// Запускає клієнт MQTT. username і password можуть бути порожніми рядками, якщо брокер без авторизації.
// subscribe_topic (може містити + і #) підписується при кожному підключенні; NULL — без підписки
esp_err_t mqtt_app_start(const char *uri, const char *username, const char *password,
                         const char *subscribe_topic);
esp_mqtt_client_handle_t mqtt_get_client(void);
bool mqtt_is_connected(void);
void mqtt_set_message_handler(mqtt_message_handler_t handler);

// Публікує рядок у топік (QoS 0, без retain). Без з'єднання повертає ESP_ERR_INVALID_STATE
esp_err_t mqtt_publish(const char *topic, const char *data);

#endif // MQTT_H
