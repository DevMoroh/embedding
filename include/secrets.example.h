#pragma once

// Скопіюйте цей файл у include/secrets.h і впишіть свої значення.
// secrets.h є в .gitignore і в репозиторій не потрапляє

// Wi-Fi 2,4 ГГц (ESP32-S3 не працює з 5 ГГц)
#define WIFI_SSID "my-wifi"
#define WIFI_PASSWORD "my-password"

// Брокер MQTT: mqtt://host:port
#define MQTT_BROKER_URI "mqtt://test.mosquitto.org:1883"
// Логін і пароль брокера; якщо брокер без авторизації — залиште порожні рядки
#define MQTT_USERNAME ""
#define MQTT_PASSWORD ""

// Ваше ім'я в топіках: EMB1/<MQTT_STUDENT>/temp
#define MQTT_STUDENT "oivanchuk"
