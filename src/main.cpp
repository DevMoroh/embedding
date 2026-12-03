#include <math.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "drv8833.h"
#include "encoder.h"
#include "pid.h"
#include "pot.h"

// Драйвер DRV8833: входи першого каналу (виходи OUT1/OUT2 — на двигун).
// GPIO керують світлодіодами оптронів PC817, а ті вже подають сигнал на IN1/IN2:
// землі ESP32 і драйвера розділені
#define MOTOR_IN1 GPIO_NUM_16
#define MOTOR_IN2 GPIO_NUM_17

// Як підключено вихід оптрона:
// 0 — макетка: резистор з емітера на GND_POWER, оптрон не інвертує (HIGH на GPIO — HIGH на IN);
// 1 — плата hardware/motor_control: резистор з колектора на +5 В, оптрон інвертує
//     (HIGH на GPIO — LOW на IN), тож ШІМ інвертуємо апаратно, щоб на IN прийшов правильний сигнал
#define OPTO_INVERTS 0

// Потенціометр B10K: середній вивід на GPIO4 (ADC1_CH3)
#define POT_GPIO GPIO_NUM_4
#define POT_SAMPLES 16U
// На який кут повертається ручка від упору до упору (у B10K зазвичай близько 270°)
#define POT_TRAVEL_DEG 270.0f

// Енкодер KY-040 на вихідному валу двигуна: канали A (CLK) і B (DT)
#define ENCODER_A GPIO_NUM_7
#define ENCODER_B GPIO_NUM_15
// 20 клацань на оберт, PCNT рахує 4 фронти на клацання
#define ENCODER_COUNTS_PER_REVOLUTION 80
// Якщо двигун тікає від цілі замість того, щоб до неї їхати, — змініть на -1
#define ENCODER_DIRECTION 1
#define ENCODER_GLITCH_FILTER_NS 10000

// ШІМ: 2 кГц і 12 біт, як у драйвері з уроку
#define PWM_FREQUENCY_HZ 2000
#define PWM_RESOLUTION LEDC_TIMER_12_BIT

// З якого заповнення ШІМ двигун зрушує з місця. З енкодером на валу тертя більше,
// ніж на першому етапі; 50 % підібрано в гілці уроку на такому ж двигуні з KY-040
#define MIN_MOVING_PWM_PERCENT 50
// Ближче за цей кут до цілі — вважаємо, що доїхали (один крок енкодера — 4,5°)
#define ANGLE_TOLERANCE_DEG 5.0f
// Якщо похибка більша, значить двигун тікає від цілі: аварійна зупинка
#define RUNAWAY_LIMIT_DEG 540.0f

// Період циклу керування; тік FreeRTOS у цьому проєкті — 10 мс
#define CONTROL_PERIOD_MS 10
#define LOG_PERIOD_MS 250

// Коефіцієнти PID з гілки уроку; вихід — відсотки ШІМ, знак задає напрямок
static const pid_config_t PID_CONFIG = {
    .kp = 5.0f,
    .ki = 7.0f,
    .kd = 30.0f,
    .output_min = -100.0f,
    .output_max = 100.0f,
    .integral_min = -500.0f,
    .integral_max = 500.0f,
};

// Кут ручки від -POT_TRAVEL_DEG/2 до +POT_TRAVEL_DEG/2, середина — 0°
static float pot_to_angle(uint32_t raw) {
    return (float)raw * POT_TRAVEL_DEG / POT_RAW_MAX - POT_TRAVEL_DEG / 2.0f;
}

// Кут валу двигуна за відліками енкодера
static float encoder_to_angle(int32_t count) {
    return count * 360.0f / ENCODER_COUNTS_PER_REVOLUTION * ENCODER_DIRECTION;
}

// Розтягує ненульовий вихід PID на робочий діапазон MIN_MOVING_PWM_PERCENT..100,
// щоб малі значення не губилися в зоні, де двигун лише гуде
static int16_t pid_to_pwm(int8_t output_percent) {
    if (output_percent == 0) {
        return 0;
    }
    const float magnitude = MIN_MOVING_PWM_PERCENT +
        fabsf((float)output_percent) * (100 - MIN_MOVING_PWM_PERCENT) / 100.0f;
    return (int16_t)lroundf(copysignf(magnitude, (float)output_percent));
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
            .inverted = OPTO_INVERTS,
        },
        .in2 = {
            .gpio = MOTOR_IN2,
            .channel = LEDC_CHANNEL_1,
            .timer = LEDC_TIMER_0,
            .frequency_hz = PWM_FREQUENCY_HZ,
            .resolution = PWM_RESOLUTION,
            .duty = 0,
            .inverted = OPTO_INVERTS,
        },
    };
    ESP_ERROR_CHECK(drv8833_init(&motor, &motor_config));

    pot_t pot = {};
    ESP_ERROR_CHECK(pot_init(&pot, POT_GPIO));

    encoder_ctx_t encoder = {};
    ESP_ERROR_CHECK(encoder_init(&encoder, ENCODER_A, ENCODER_B, GPIO_NUM_NC,
                                 ENCODER_GLITCH_FILTER_NS));

    pid_controller_t pid = {};
    ESP_ERROR_CHECK(pid_init(&pid, &PID_CONFIG));

    // Вважаємо, що на старті вал стоїть там, куди показує ручка:
    // далі двигун повторює зміни кута ручки відносно цього положення
    uint32_t raw = 0;
    ESP_ERROR_CHECK(pot_read(&pot, POT_SAMPLES, &raw, NULL));
    const float start_offset_deg = pot_to_angle(raw);
    int32_t start_count = 0;
    ESP_ERROR_CHECK(encoder_read(&encoder, &start_count));

    printf("DRV8833 + B10K + KY-040: the motor follows the knob angle\n");
    printf("Motor IN1=GPIO%d IN2=GPIO%d, pot GPIO%d, encoder A=GPIO%d B=GPIO%d\n",
           MOTOR_IN1, MOTOR_IN2, POT_GPIO, ENCODER_A, ENCODER_B);
    printf("Start angle %.1f deg, tolerance %.1f deg\n", start_offset_deg, ANGLE_TOLERANCE_DEG);

    uint32_t log_elapsed_ms = 0;
    // Записує час останнього пробудження для vTaskDelayUntil
    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        ESP_ERROR_CHECK(pot_read(&pot, POT_SAMPLES, &raw, NULL));
        const float target_deg = pot_to_angle(raw);

        int32_t count = 0;
        ESP_ERROR_CHECK(encoder_read(&encoder, &count));
        const float angle_deg = start_offset_deg + encoder_to_angle(count - start_count);
        const float error_deg = target_deg - angle_deg;

        // Похибка росте замість зменшуватися — напрямок енкодера не збігається з двигуном
        if (fabsf(error_deg) > RUNAWAY_LIMIT_DEG) {
            ESP_ERROR_CHECK(drv8833_set_speed(&motor, 0));
            printf("Motor runs away from the target (error %.0f deg). Stopped.\n", error_deg);
            printf("Swap the motor wires on OUT1/OUT2 or set ENCODER_DIRECTION to -1.\n");
            while (1) { // Зупиняємося тут назавжди, поки користувач не виправить підключення або напрямок енкодера
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }

        int8_t pid_output = 0;
        ESP_ERROR_CHECK(pid_compute(&pid, target_deg, angle_deg, CONTROL_PERIOD_MS, &pid_output));

        // Доїхали: зупиняємо двигун і скидаємо інтеграл, щоб він не накопичувався на місці
        if (fabsf(error_deg) <= ANGLE_TOLERANCE_DEG) {
            pid_output = 0;
            ESP_ERROR_CHECK(pid_reset(&pid));
        }

        const int16_t pwm = pid_to_pwm(pid_output);
        ESP_ERROR_CHECK(drv8833_set_speed(&motor, pwm));

        log_elapsed_ms += CONTROL_PERIOD_MS;
        if (log_elapsed_ms >= LOG_PERIOD_MS) {
            log_elapsed_ms = 0;
            printf("target %7.1f deg, angle %7.1f deg, error %6.1f deg, PWM %4d%%\n",
                   target_deg, angle_deg, error_deg, pwm);
        }

        // Робимо затримку відповідно до CONTROL_PERIOD_MS, щоб підтримувати стабільний цикл управління
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CONTROL_PERIOD_MS));
    }
}
