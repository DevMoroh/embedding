#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "i2c.h"
#include "oled.h"
#include "scd40.h"
#include "nvs_flash.h"
#include "secrets.h"
#include "wifi_setup.h"
#include "mqtt.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "app";

// Шина I2C: OLED і SCD40 на одних і тих самих SDA/SCL
#define I2C_MASTER_SCL_IO  GPIO_NUM_9
#define I2C_MASTER_SDA_IO  GPIO_NUM_8
#define I2C_MASTER_NUM     I2C_NUM_0

#define OLED_ADDRESS  0x3C
#define SCD40_ADDRESS 0x62

// Як часто публікувати в MQTT (вимога завдання — не рідше 1 разу на секунду)
#define PUBLISH_PERIOD_MS 1000

// Датчик і "поштова скринька" з його останнім вимірюванням.
// Черга довжиною 1: датчик перезаписує значення, публікація читає, не забираючи
static scd40_handle_t s_scd40;
static QueueHandle_t s_measurement_queue;

// Задача датчика: раз на секунду питає SCD40, чи є нове вимірювання, і кладе його в скриньку
static void sensor_task(void *pvParameters)
{
    while (1) {
        bool ready = false;
        esp_err_t err = scd40_get_data_ready(s_scd40, &ready);
        if (err == ESP_OK && ready) {
            scd40_measurement_t m = {};
            err = scd40_read_measurement(s_scd40, &m);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "SCD40: T %.1f C, H %.0f %%, CO2 %u ppm",
                         m.temperature_c, m.humidity_rh, m.co2_ppm);
                xQueueOverwrite(s_measurement_queue, &m);
            }
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SCD40 error: %s", esp_err_to_name(err));
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

// Публікує одне значення в топік EMB1/<MQTT_STUDENT>/<name>
static void publish_value(const char *name, const char *value)
{
    char topic[64];
    snprintf(topic, sizeof(topic), "EMB1/%s/%s", MQTT_STUDENT, name);
    mqtt_publish(topic, value);
}

// Задача публікації: щосекунди відправляє останнє вимірювання з поштової скриньки
static void publish_task(void *pvParameters)
{
    TickType_t last_wake = xTaskGetTickCount();
    while (1) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(PUBLISH_PERIOD_MS));

        scd40_measurement_t m;
        // Peek читає значення, але лишає його в черзі для наступної публікації
        if (xQueuePeek(s_measurement_queue, &m, 0) != pdTRUE) {
            continue;   // перше вимірювання ще не готове
        }
        if (!mqtt_is_connected()) {
            ESP_LOGW(TAG, "MQTT not connected, skipping publish");
            continue;
        }

        char value[16];
        snprintf(value, sizeof(value), "%.1f", m.temperature_c);
        publish_value("temp", value);
        snprintf(value, sizeof(value), "%.0f", m.humidity_rh);
        publish_value("hum", value);
        snprintf(value, sizeof(value), "%u", m.co2_ppm);
        publish_value("co2", value);
        ESP_LOGI(TAG, "Published T %.1f, H %.0f, CO2 %u", m.temperature_c, m.humidity_rh, m.co2_ppm);
    }
}

// Скільки показувати одного студента, перш ніж перемкнутися на іншого
#define DISPLAY_HOLD_MS 5000

// Одне отримане значення: від кого, що саме і скільки
typedef struct {
    char student[32];
    char field[16];
    float value;
} telemetry_t;

// Черга від обробника MQTT до задачі дисплея: кожне повідомлення стає в кінець
static QueueHandle_t s_telemetry_queue;

// Розбирає топік EMB1/<student>/<field> на ім'я студента і назву величини.
// Повертає false, якщо топік іншого формату або частини не влазять у буфери
static bool parse_topic(const char *topic, char *student, size_t student_size,
                        char *field, size_t field_size)
{
    const char *prefix = "EMB1/";
    const size_t prefix_len = strlen(prefix);
    if (strncmp(topic, prefix, prefix_len) != 0) {
        return false;
    }

    const char *name = topic + prefix_len;      // "oivanchuk/temp"
    const char *slash = strchr(name, '/');      // "/temp"
    if (slash == NULL) {
        return false;
    }
    const size_t name_len = (size_t)(slash - name);
    const char *field_start = slash + 1;        // "temp"
    const size_t field_len = strlen(field_start);
    if (name_len == 0 || name_len >= student_size || field_len == 0 || field_len >= field_size) {
        return false;
    }

    memcpy(student, name, name_len);
    student[name_len] = '\0';
    strcpy(field, field_start);
    return true;
}

// Викликається клієнтом MQTT на кожне повідомлення з підписаних топіків
static void handle_mqtt_message(const char *topic, const char *data)
{
    char student[32];
    char field[16];
    if (!parse_topic(topic, student, sizeof(student), field, sizeof(field))) {
        return;
    }
    // Свої ж повідомлення теж приходять, бо ми підписані на EMB1/+/+
    if (strcmp(student, MQTT_STUDENT) == 0) {
        return;
    }
    ESP_LOGI(TAG, "From %s: %s = %s", student, field, data);

    telemetry_t t = {};
    strcpy(t.student, student);
    strcpy(t.field, field);
    t.value = strtof(data, NULL);
    // Таймаут 0: обробник працює в задачі клієнта MQTT, блокувати її не можна
    if (xQueueSend(s_telemetry_queue, &t, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Telemetry queue is full, message from %s dropped", student);
    }
}

// Останні відомі значення одного студента
typedef struct {
    char student[32];
    float temp, hum, pres, co2;
    bool has_temp, has_hum, has_pres, has_co2;
} station_t;

// Записує отримане значення у відповідне поле станції. false — невідома величина
static bool station_update(station_t *st, const telemetry_t *t)
{
    if (strcmp(t->field, "temp") == 0) {
        st->temp = t->value;
        st->has_temp = true;
    } else if (strcmp(t->field, "hum") == 0) {
        st->hum = t->value;
        st->has_hum = true;
    } else if (strcmp(t->field, "pres") == 0) {
        st->pres = t->value;
        st->has_pres = true;
    } else if (strcmp(t->field, "co2") == 0) {
        st->co2 = t->value;
        st->has_co2 = true;
    } else {
        return false;
    }
    return true;
}

// Малює станцію у форматі із завдання:
//   EMB1
//   oivanchuk
//
//   T21.2  P762  H60%
// Замість тиску показуємо CO2 (C850), якщо студент публікує його; "-" — значення ще не прийшло
static void draw_station(oled_handle_t oled, const station_t *st)
{
    char t[8], p[8], h[8];
    if (st->has_temp) {
        snprintf(t, sizeof(t), "T%.1f", st->temp);
    } else {
        strcpy(t, "T-");
    }
    if (st->has_pres) {
        snprintf(p, sizeof(p), "P%.0f", st->pres);
    } else if (st->has_co2) {
        snprintf(p, sizeof(p), "C%.0f", st->co2);
    } else {
        strcpy(p, "P-");
    }
    if (st->has_hum) {
        snprintf(h, sizeof(h), "H%.0f%%", st->hum);
    } else {
        strcpy(h, "H-");
    }

    oled_printf(oled, 0, 1, "%-16s", "EMB1");
    oled_printf(oled, 1, 1, "%-16.16s", st->student);
    oled_printf(oled, 3, 1, "%s %s %s", t, p, h);
}

// Задача дисплея: спить, поки в черзі немає повідомлень, і перемальовує екран на кожне нове
static void display_task(void *pvParameters)
{
    oled_handle_t oled = (oled_handle_t)pvParameters;
    station_t shown = {};
    TickType_t shown_since = 0;

    oled_clear(oled);
    oled_print(oled, 0, 1, false, "EMB1");
    oled_print(oled, 3, 1, false, "Waiting data...");

    while (1) {
        telemetry_t t;
        xQueueReceive(s_telemetry_queue, &t, portMAX_DELAY);

        const bool same_student = strcmp(t.student, shown.student) == 0;
        if (!same_student) {
            // Інший студент: перемикаємося, тільки якщо поточного показували досить довго,
            // інакше при кількох студентах екран мерехтів би щосекунди
            const bool hold_over = xTaskGetTickCount() - shown_since >= pdMS_TO_TICKS(DISPLAY_HOLD_MS);
            if (shown.student[0] != '\0' && !hold_over) {
                continue;
            }
            memset(&shown, 0, sizeof(shown));
            strcpy(shown.student, t.student);
            shown_since = xTaskGetTickCount();
            oled_clear(oled);
        }

        if (station_update(&shown, &t)) {
            draw_station(oled, &shown);
        }
    }
}

extern "C" void app_main()
{
    vTaskDelay(pdMS_TO_TICKS(2000));   // чекаємо, поки підключиться монітор
    ESP_LOGI(TAG, "Start");

    i2c_master_bus_handle_t bus = NULL;
    i2c_bus_settings_t bus_cfg = {};
    bus_cfg.port = I2C_MASTER_NUM;
    bus_cfg.sda_pin = I2C_MASTER_SDA_IO;
    bus_cfg.scl_pin = I2C_MASTER_SCL_IO;
    bus_cfg.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_bus_init(&bus_cfg, &bus));

    // Перевіряємо, що обидва пристрої відповідають на шині
    ESP_LOGI(TAG, "OLED  0x%02X: %s", OLED_ADDRESS,
             i2c_bus_probe(bus, OLED_ADDRESS, 100) == ESP_OK ? "found" : "NOT found");
    ESP_LOGI(TAG, "SCD40 0x%02X: %s", SCD40_ADDRESS,
             i2c_bus_probe(bus, SCD40_ADDRESS, 100) == ESP_OK ? "found" : "NOT found");

    oled_settings_t oled_cfg = OLED_SETTINGS_128X64_DEFAULT();
    oled_handle_t oled = NULL;
    ESP_ERROR_CHECK(oled_init(bus, &oled_cfg, &oled));
    ESP_ERROR_CHECK(oled_clear(oled));
    oled_print(oled, 0, 1, false, "EMB1");
    oled_print(oled, 2, 1, false, "MQTT + SCD40");

     // NVS (енергонезалежне сховище у flash) потрібне драйверу Wi-Fi для калібрування радіо
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    oled_print(oled, 2, 1, false, "WiFi...       ");
    if (wifi_init_sta(WIFI_SSID, WIFI_PASSWORD) == ESP_OK) {
        oled_print(oled, 2, 1, false, "WiFi OK       ");
    } else {
        oled_print(oled, 2, 1, false, "WiFi error    ");
    }
    
    // Черга має існувати до запуску MQTT: перше повідомлення може прийти одразу після підписки
    s_telemetry_queue = xQueueCreate(10, sizeof(telemetry_t));

    mqtt_set_message_handler(handle_mqtt_message);
    ESP_ERROR_CHECK(mqtt_app_start(MQTT_BROKER_URI, MQTT_USERNAME, MQTT_PASSWORD, "EMB1/+/+"));

    ESP_ERROR_CHECK(scd40_init(bus, &s_scd40));
    ESP_ERROR_CHECK(scd40_start_periodic_measurement(s_scd40));
    ESP_LOGI(TAG, "SCD40 measuring, first result in ~5 s");

    s_measurement_queue = xQueueCreate(1, sizeof(scd40_measurement_t));
    xTaskCreatePinnedToCore(display_task, "display", 4096, oled, 1, NULL, 1);
    xTaskCreatePinnedToCore(sensor_task, "sensor", 4096, NULL, 2, NULL, 1);
    xTaskCreatePinnedToCore(publish_task, "publish", 4096, NULL, 1, NULL, 1);
}
