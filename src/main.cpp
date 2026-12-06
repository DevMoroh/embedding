#include <Arduino.h>
#include "ledControl.h"

constexpr uint8_t LED_1_PIN = 16;
constexpr uint8_t LED_2_PIN = 17;
constexpr uint8_t LED_3_PIN = 11;

// Кнопка BOOT на платі: натиснута — LOW
constexpr uint8_t BUTTON_PIN = 0;
// Скільки чекати, поки контакти кнопки перестануть брязкотіти
constexpr uint32_t DEBOUNCE_MS = 50;

static ledControl_t led_1;
static ledControl_t led_2;
static ledControl_t led_3;

// Хендли задач: через них кнопка зупиняє і запускає задачі
static TaskHandle_t ledTaskHandles[3];
static TaskHandle_t buttonTaskHandle;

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

// Створює задачу ledTask для одного світлодіода і записує її хендл у *handle
static void startLedTask(ledControl_t *led, const char *name, TaskHandle_t *handle) {
    BaseType_t result = xTaskCreatePinnedToCore(
        ledTask,  // функція задачі
        name,     // ім'я задачі (видно при налагодженні)
        2048,     // розмір стека в байтах
        led,      // параметр, який прийде в pvParameters
        1,        // пріоритет (як у loop() Arduino)
        handle,   // сюди FreeRTOS запише хендл створеної задачі
        1);       // ядро 1, на ньому працює і Arduino; ядро 0 зайняте Wi-Fi/BT
    if (result != pdPASS) {
        Serial.printf("Error: task %s was not created\n", name);
    }
}

// Обробник переривання кнопки: лише будить задачу кнопки, всю роботу робить вона
static void IRAM_ATTR buttonIsr() {
    BaseType_t higherPriorityWoken = pdFALSE;
    vTaskNotifyGiveFromISR(buttonTaskHandle, &higherPriorityWoken);
    // Якщо розбудили важливішу задачу — перемикаємося на неї одразу після виходу з переривання
    portYIELD_FROM_ISR(higherPriorityWoken);
}

// Задача кнопки: кожне натискання по черзі зупиняє і знову запускає блимання
static void buttonTask(void *pvParameters) {
    bool paused = false;

    while (true) {
        // Спить, поки переривання не надішле сповіщення
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        // Брязкіт: чекаємо, поки контакти заспокояться, і перевіряємо, що кнопка ще натиснута
        vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
        if (digitalRead(BUTTON_PIN) != LOW) {
            continue;
        }

        paused = !paused;
        for (TaskHandle_t handle : ledTaskHandles) {
            if (paused) {
                vTaskSuspend(handle);
            } else {
                vTaskResume(handle);
            }
        }
        // Задача могла зупинитися, коли світлодіод світив, тож гасимо всі вручну
        if (paused) {
            ledControl_set(&led_1, LED_OUTPUT_OFF);
            ledControl_set(&led_2, LED_OUTPUT_OFF);
            ledControl_set(&led_3, LED_OUTPUT_OFF);
        }
        Serial.println(paused ? "LEDs stopped" : "LEDs resumed");

        // Чекаємо, поки кнопку відпустять, щоб одне натискання не спрацювало двічі
        while (digitalRead(BUTTON_PIN) == LOW) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        // Викидаємо сповіщення, які брязкіт встиг накидати за час натискання
        ulTaskNotifyTake(pdTRUE, 0);
    }
}

void setup() {
    Serial.begin(115200);

    // Ініціалізація світлодіодів
    // LED_MODE_OFF: бібліотека лише налаштовує пін і запам'ятовує час, блимає вже задача
    ledControl_init(&led_1, LED_1_PIN, true, LED_MODE_OFF, 200, 200);
    ledControl_init(&led_2, LED_2_PIN, true, LED_MODE_OFF, 500, 500);
    ledControl_init(&led_3, LED_3_PIN, true, LED_MODE_OFF, 1000, 1000);

    startLedTask(&led_1, "led_1", &ledTaskHandles[0]);
    startLedTask(&led_2, "led_2", &ledTaskHandles[1]);
    startLedTask(&led_3, "led_3", &ledTaskHandles[2]);

    // Кнопка: внутрішня підтяжка до 3,3 В, натискання тягне пін на GND
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    xTaskCreatePinnedToCore(buttonTask, "button", 2048, NULL, 2, &buttonTaskHandle, 1);
    // Переривання вмикаємо тільки після створення задачі, інакше buttonTaskHandle ще порожній
    attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), buttonIsr, FALLING);

    Serial.println("3 LED tasks started, press BOOT to stop/resume");
}

// Уся робота — в задачах, тож задача Arduino з loop() більше не потрібна
void loop() {
    vTaskDelete(NULL);
}
