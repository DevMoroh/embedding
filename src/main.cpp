#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "drv8833.h"
#include "pot.h"

// Драйвер DRV8833: входи першого каналу (виходи OUT1/OUT2 — на двигун)
#define MOTOR_IN1 GPIO_NUM_16
#define MOTOR_IN2 GPIO_NUM_17

// Потенціометр B10K: середній вивід на GPIO4 (ADC1_CH3)
#define POT_GPIO GPIO_NUM_4
#define POT_SAMPLES 16U

// ШІМ: 2 кГц і 12 біт, як у драйвері з уроку
#define PWM_FREQUENCY_HZ 2000
#define PWM_RESOLUTION LEDC_TIMER_12_BIT

// Середина ручки ± DEADBAND_PERCENT — двигун стоїть
#define DEADBAND_PERCENT 8
// З якого заповнення ШІМ двигун зрушує з місця; нижче він тільки гуде.
// Підбирається під свій двигун і напругу живлення
#define MIN_MOVING_PWM_PERCENT 35
// Плавний розгін: на скільки відсотків змінюється швидкість за один цикл
#define RAMP_STEP_PERCENT 4

#define CONTROL_PERIOD_MS 20
#define LOG_PERIOD_MS 250

// Перетворює положення ручки на швидкість від -100 до 100 %:
// ліва половина — назад, права — вперед, біля середини — стоп
static int16_t pot_to_speed(uint32_t raw) {
    const int32_t center = POT_RAW_MAX / 2;
    // Відхилення від середини у відсотках, -100..100
    int32_t position = ((int32_t)raw - center) * 100 / center;
    if (position > 100) position = 100;
    if (position < -100) position = -100;

    // Якщо ручка близько до середини, вважаємо її нульовою
    const int32_t magnitude = abs(position);
    if (magnitude <= DEADBAND_PERCENT) {
        return 0;
    }

    // Решту ходу ручки розтягуємо на робочий діапазон MIN_MOVING_PWM_PERCENT..100
    const int32_t speed = MIN_MOVING_PWM_PERCENT +
        (magnitude - DEADBAND_PERCENT) * (100 - MIN_MOVING_PWM_PERCENT) /
        (100 - DEADBAND_PERCENT);
    return (int16_t)(position > 0 ? speed : -speed);
}

// Наближає поточну швидкість до цільової не більше ніж на RAMP_STEP_PERCENT за крок,
// щоб не було кидків струму, які просаджують живлення
static int16_t ramp(int16_t current, int16_t target) {
    if (target > current + RAMP_STEP_PERCENT) return current + RAMP_STEP_PERCENT;
    if (target < current - RAMP_STEP_PERCENT) return current - RAMP_STEP_PERCENT;
    return target;
}

extern "C" void app_main() {
    drv8833_t motor = {};
    // Обидва PWM-канали використовують один таймер, частоту й роздільність
    const drv8833_config_t motor_config = {
        .in1 = {
            .gpio = MOTOR_IN1,
            .channel = LEDC_CHANNEL_0,
            .timer = LEDC_TIMER_0,
            .frequency_hz = PWM_FREQUENCY_HZ,
            .resolution = PWM_RESOLUTION,
            .duty = 0,
            .inverted = false,
        },
        .in2 = {
            .gpio = MOTOR_IN2,
            .channel = LEDC_CHANNEL_1,
            .timer = LEDC_TIMER_0,
            .frequency_hz = PWM_FREQUENCY_HZ,
            .resolution = PWM_RESOLUTION,
            .duty = 0,
            .inverted = false,
        },
    };
    ESP_ERROR_CHECK(drv8833_init(&motor, &motor_config));

    pot_t pot = {};
    ESP_ERROR_CHECK(pot_init(&pot, POT_GPIO));

    printf("DRV8833 + B10K: middle = stop, left = reverse, right = forward\n");
    printf("Motor IN1=GPIO%d IN2=GPIO%d, pot GPIO%d, PWM %d Hz, start from %d%%\n",
           MOTOR_IN1, MOTOR_IN2, POT_GPIO, PWM_FREQUENCY_HZ, MIN_MOVING_PWM_PERCENT);

    int16_t speed = 0;
    uint32_t log_elapsed_ms = 0;
    // Записує час останнього пробудження для vTaskDelayUntil
    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        uint32_t raw = 0;
        int mv = 0;
        ESP_ERROR_CHECK(pot_read(&pot, POT_SAMPLES, &raw, &mv));

        const int16_t target = pot_to_speed(raw);
        speed = ramp(speed, target);
        ESP_ERROR_CHECK(drv8833_set_speed(&motor, speed));

        log_elapsed_ms += CONTROL_PERIOD_MS;
        if (log_elapsed_ms >= LOG_PERIOD_MS) {
            log_elapsed_ms = 0;
            printf("pot: %4lu (%4d mV) -> target %4d%%, motor %4d%%\n",
                   (unsigned long)raw, mv, target, speed);
        }

        // робимо затримку відповідно до CONTROL_PERIOD_MS, щоб підтримувати стабільний цикл управління
        // Не використовуємо vTaskDelay, бо вона не гарантує стабільний цикл управління
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROL_PERIOD_MS));
    }
}
