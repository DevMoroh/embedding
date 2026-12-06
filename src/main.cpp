#include <Arduino.h>
#include "ledControl.h"

constexpr uint8_t LED_1_PIN = 16;
constexpr uint8_t LED_2_PIN = 17;
constexpr uint8_t LED_3_PIN = 11;

static ledControl_t led_1;
static ledControl_t led_2;
static ledControl_t led_3;

// Задача FreeRTOS: блимає одним світлодіодом. Параметр — вказівник на його ledControl_t
static void ledTask(void *pvParameters) {
    ledControl_t *led = (ledControl_t *)pvParameters;

    while (true) {
        ledControl_set(led, LED_OUTPUT_ON);
        vTaskDelay(pdMS_TO_TICKS(led->onTimeMs));
        ledControl_set(led, LED_OUTPUT_OFF);
        vTaskDelay(pdMS_TO_TICKS(led->offTimeMs));
    }
}

// Створює задачу ledTask для одного світлодіода
static void startLedTask(ledControl_t *led, const char *name) {
    BaseType_t result = xTaskCreatePinnedToCore(
        ledTask,  // функція задачі
        name,     // ім'я задачі (видно при налагодженні)
        2048,     // розмір стека в байтах
        led,      // параметр, який прийде в pvParameters
        1,        // пріоритет (як у loop() Arduino)
        NULL,     // хендл задачі нам не потрібен
        1);       // ядро 1, на ньому працює і Arduino; ядро 0 зайняте Wi-Fi/BT
    if (result != pdPASS) {
        Serial.printf("Error: task %s was not created\n", name);
    }
}

void setup() {
    Serial.begin(115200);

    // Ініціалізація світлодіодів
    // LED_MODE_OFF: бібліотека лише налаштовує пін і запам'ятовує час, блимає вже задача
    ledControl_init(&led_1, LED_1_PIN, true, LED_MODE_OFF, 200, 200);
    ledControl_init(&led_2, LED_2_PIN, true, LED_MODE_OFF, 500, 500);
    ledControl_init(&led_3, LED_3_PIN, true, LED_MODE_OFF, 1000, 1000);

    startLedTask(&led_1, "led_1");
    startLedTask(&led_2, "led_2");
    startLedTask(&led_3, "led_3");

    Serial.println("3 LED tasks started");
}

// Уся робота — в задачах, тож задача Arduino з loop() більше не потрібна
void loop() {
    vTaskDelete(NULL);
}
