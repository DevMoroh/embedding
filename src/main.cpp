#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_pm.h"
#include "i2c.h"
#include "oled.h"
#include "scd40.h"
#include "battery.h"
#include <stdio.h>

static const char *TAG = "app";

// Шина I2C: OLED і SCD40 на одних і тих самих SDA/SCL
#define I2C_MASTER_SCL_IO  GPIO_NUM_9
#define I2C_MASTER_SDA_IO  GPIO_NUM_8
#define I2C_MASTER_NUM     I2C_NUM_0

#define SCD40_ADDRESS 0x62
#define OLED_ADDRESS  0x3C

// Пороги оцінки повітря, ppm
#define CO2_GOOD_MAX 800
#define CO2_FAIR_MAX 1200

// Дільник напруги батареї: OUT+ TP4056 ─ 100k ─ GPIO4 ─ 100k ─ GND
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_3   // GPIO4 = ADC1, канал 3
#define BATTERY_DIVIDER     2.0f            // (100k + 100k) / 100k
// Вивід CHRG TP4056 (ніжка 7) через 1 кОм: 0 = заряджається
#define CHARGE_PIN GPIO_NUM_5

static scd40_handle_t s_scd40;
// "Поштова скринька" з останнім вимірюванням: черга довжиною 1
static QueueHandle_t s_measurement_queue;

static void sensor_task(void *pvParameters)
{
    while (1) {
        bool ready = false;
        esp_err_t err = scd40_get_data_ready(s_scd40, &ready);
        if (err == ESP_OK && ready) {
            scd40_measurement_t m = {};
            err = scd40_read_measurement(s_scd40, &m);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "CO2 %u ppm, T %.1f C, H %.0f %%",
                         m.co2_ppm, m.temperature_c, m.humidity_rh);
                xQueueOverwrite(s_measurement_queue, &m);
            }
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SCD40 error: %s", esp_err_to_name(err));
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void draw_measurement(oled_handle_t oled, const scd40_measurement_t *m, int battery_pct, bool charging)
{
    char line[20];

    if (charging) {
        snprintf(line, sizeof(line), "CO2 ppm     CHG");
    } else {
        snprintf(line, sizeof(line), "CO2 ppm    %3d%%", battery_pct);
    }
    oled_print(oled, 0, 1, false, line);

    snprintf(line, sizeof(line), "%-5u", m->co2_ppm);
    oled_print(oled, 1, 3, false, line);

    snprintf(line, sizeof(line), "T%.1fC  H%.0f%%  ", m->temperature_c, m->humidity_rh);
    oled_print(oled, 5, 1, false, line);

    if (m->co2_ppm < CO2_GOOD_MAX) {
        oled_print(oled, 7, 1, false, "Air: GOOD       ");
    } else if (m->co2_ppm <= CO2_FAIR_MAX) {
        oled_print(oled, 7, 1, false, "Air: FAIR       ");
    } else {
        oled_print(oled, 7, 1, true, "   VENTILATE!   ");
    }
}

// Задача дисплея: спить, поки в скриньці немає нового вимірювання, і перемальовує екран
static void display_task(void *pvParameters)
{
    oled_handle_t oled = (oled_handle_t)pvParameters;
    float battery_filtered_mv = 0;
    while (1) {
        scd40_measurement_t m;
        // Receive забирає значення зі скриньки, тож наступного разу задача чекатиме нового
        xQueueReceive(s_measurement_queue, &m, portMAX_DELAY);
                // CHRG притягнутий до GND, поки TP4056 заряджає батарею
        const bool charging = gpio_get_level(CHARGE_PIN) == 0;
        int battery_mv = 0;
        int battery_pct = 0;
        if (charging) {
            // Під час зарядки напруга на клемах завищена: відсоток не рахуємо,
            // а фільтр скидаємо, щоб після зарядки почати з чистого вимірювання
            battery_filtered_mv = 0;
            ESP_LOGI(TAG, "Battery charging");
        } else if (battery_read_mv(&battery_mv) == ESP_OK) {
            if (battery_filtered_mv == 0) {
                battery_filtered_mv = battery_mv;   // перше вимірювання беремо як є
            } else {
                // Експоненційне згладжування: нове вимірювання зсуває середнє лише на 10 %
                battery_filtered_mv += 0.1f * (battery_mv - battery_filtered_mv);
            }
            battery_pct = battery_percent((int)battery_filtered_mv);
            ESP_LOGI(TAG, "Battery %d mV (filtered %.0f mV), %d %%",
                     battery_mv, battery_filtered_mv, battery_pct);
        }
        draw_measurement(oled, &m, battery_pct, charging);
    }
}

extern "C" void app_main()
{ 
    vTaskDelay(pdMS_TO_TICKS(2000));   // чекаємо, поки підключиться монітор
    ESP_LOGI(TAG, "Start");

    // Керування живленням: частота 40–160 МГц і автоматичний light sleep,
    // коли всі задачі чекають (vTaskDelay, xQueueReceive)
    esp_pm_config_t pm_cfg = {};
    pm_cfg.max_freq_mhz = 160;
    pm_cfg.min_freq_mhz = 40;
    pm_cfg.light_sleep_enable = true;
    ESP_ERROR_CHECK(esp_pm_configure(&pm_cfg));

    i2c_master_bus_handle_t bus = NULL;
    i2c_bus_settings_t bus_cfg = {};
    bus_cfg.port = I2C_MASTER_NUM;
    bus_cfg.sda_pin = I2C_MASTER_SDA_IO;
    bus_cfg.scl_pin = I2C_MASTER_SCL_IO;
    bus_cfg.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_bus_init(&bus_cfg, &bus));

    ESP_LOGI(TAG, "SCD40 0x%02X: %s", SCD40_ADDRESS,
    i2c_bus_probe(bus, SCD40_ADDRESS, 100) == ESP_OK ? "found" : "NOT found");

    ESP_LOGI(TAG, "OLED  0x%02X: %s", OLED_ADDRESS,
            i2c_bus_probe(bus, OLED_ADDRESS, 100) == ESP_OK ? "found" : "NOT found");

    oled_settings_t oled_cfg = OLED_SETTINGS_128X64_DEFAULT();
    oled_handle_t oled = NULL;
    ESP_ERROR_CHECK(oled_init(bus, &oled_cfg, &oled));
    ESP_ERROR_CHECK(oled_clear(oled));
    // Бібліотека ставить максимальну яскравість 0xFF; для кімнати вистачає меншої,
    // а струм OLED майже пропорційний яскравості
    ESP_ERROR_CHECK(oled_set_contrast(oled, 0x20));
    oled_print(oled, 0, 1, false, "CO2 monitor");
    oled_print(oled, 3, 1, false, "Measuring...");

    ESP_ERROR_CHECK(battery_init(BATTERY_ADC_CHANNEL, BATTERY_DIVIDER));

    gpio_config_t charge_cfg = {};
    charge_cfg.pin_bit_mask = 1ULL << CHARGE_PIN;
    charge_cfg.mode = GPIO_MODE_INPUT;
    charge_cfg.pull_up_en = GPIO_PULLUP_ENABLE;   // CHRG — відкритий стік, підтяжка потрібна
    ESP_ERROR_CHECK(gpio_config(&charge_cfg));

    ESP_ERROR_CHECK(scd40_init(bus, &s_scd40));

    uint64_t serial = 0;
    ESP_ERROR_CHECK(scd40_get_serial_number(s_scd40, &serial));
    ESP_LOGI(TAG, "SCD40 serial: 0x%012llX", serial);

    // Low power: вимірювання раз на 30 с, ~3,2 мА замість ~15 мА
    ESP_ERROR_CHECK(scd40_start_low_power_periodic_measurement(s_scd40));
    ESP_LOGI(TAG, "SCD40 low power measuring, first result in ~30 s");

    s_measurement_queue = xQueueCreate(1, sizeof(scd40_measurement_t));
    xTaskCreatePinnedToCore(display_task, "display", 4096, oled, 1, NULL, 1);
    xTaskCreatePinnedToCore(sensor_task, "sensor", 4096, NULL, 2, NULL, 1);
}

