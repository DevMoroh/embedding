#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "i2c.h"
#include "oled.h"
#include "scd40.h"
#include "battery.h"
#include "nvs_flash.h"
#include "secrets.h"
#include "wifi.h"
#include "telegram.h"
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
#define CO2_MIN_VALID 300

#define CO2_ALERT_ON    1200
#define CO2_ALERT_OFF   1000
#define ALERT_REMIND_MS (30 * 60 * 1000)   // нагадування, якщо CO2 досі високий
#define ALERT_RETRY_MS  (5 * 60 * 1000)    // пауза після невдалого надсилання (немає Wi-Fi)

// Дільник напруги батареї: OUT+ TP4056 ─ 100k ─ GPIO4 ─ 100k ─ GND
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_3   // GPIO4 = ADC1, канал 3
#define BATTERY_DIVIDER     2.0f            // (100k + 100k) / 100k
// Вивід CHRG TP4056 (ніжка 7) через 1 кОм: 0 = заряджається
#define CHARGE_PIN GPIO_NUM_5
// Кнопка BOOT: натиснули - екран світиться DISPLAY_ON_MS і гасне
#define BUTTON_PIN    GPIO_NUM_0
#define DISPLAY_ON_MS 10000
#define DEBOUNCE_MS   50
// Події для задачі дисплея (біти сповіщення задачі)
#define EVT_NEW_DATA (1 << 0)   // датчик поклав нове вимірювання
#define EVT_BUTTON   (1 << 1)   // натиснули кнопку

static scd40_handle_t s_scd40;
// "Поштова скринька" з останнім вимірюванням: черга довжиною 1
static QueueHandle_t s_measurement_queue;

// Окрема скринька для задачі сповіщень: кожна задача забирає вимірювання зі своєї
static QueueHandle_t s_alert_queue;
static TaskHandle_t s_display_task;

static void sensor_task(void *pvParameters)
{
    while (1) {
        bool ready = false;
        esp_err_t err = scd40_get_data_ready(s_scd40, &ready);
        if (err == ESP_OK && ready) {
            scd40_measurement_t m = {};
            err = scd40_read_measurement(s_scd40, &m);
            if (err == ESP_OK && m.co2_ppm < CO2_MIN_VALID) {
                ESP_LOGW(TAG, "Invalid SCD40 sample (CO2 %u ppm), skipped", m.co2_ppm);
            } else if (err == ESP_OK) {
                ESP_LOGI(TAG, "CO2 %u ppm, T %.1f C, H %.0f %%",
                         m.co2_ppm, m.temperature_c, m.humidity_rh);
                xQueueOverwrite(s_measurement_queue, &m);
                xQueueOverwrite(s_alert_queue, &m);
                xTaskNotify(s_display_task, EVT_NEW_DATA, eSetBits);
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

// Переривання кнопки. Для пробудження з light sleep воно рівневе (поки кнопка натиснута),
// тому одразу вимикаємо його, інакше воно спрацьовувало б знову і знову
static void IRAM_ATTR button_isr(void *arg)
{
    gpio_intr_disable(BUTTON_PIN);
    BaseType_t woken = pdFALSE;
    xTaskNotifyFromISR(s_display_task, EVT_BUTTON, eSetBits, &woken);
    portYIELD_FROM_ISR(woken);
}

// Задача дисплея: прокидається від нового вимірювання або кнопки, гасить екран за таймаутом
static void display_task(void *pvParameters)
{
    oled_handle_t oled = (oled_handle_t)pvParameters;
    float battery_filtered_mv = 0;
    int battery_pct = 0;
    bool charging = false;
    // Після старту екран увімкнений і показує "Measuring...", далі гасне сам
    bool screen_on = true;
    TickType_t screen_off_at = xTaskGetTickCount() + pdMS_TO_TICKS(DISPLAY_ON_MS);

    while (1) {
        // Поки екран світиться, чекаємо подію не довше, ніж до моменту його вимкнення
        TickType_t wait = portMAX_DELAY;
        if (screen_on) {
            const TickType_t now = xTaskGetTickCount();
            wait = screen_off_at > now ? screen_off_at - now : 0;
        }

        uint32_t events = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &events, wait) == pdFALSE) {
            // Подій не було, час вийшов: гасимо екран, у сні SSD1306 споживає мікроампери
            oled_power(oled, false);
            screen_on = false;
            continue;
        }

        if (events & EVT_NEW_DATA) {
            // Батарею міряємо з кожним вимірюванням, навіть коли екран вимкнений,
            // щоб згладжене значення було свіжим, коли його покажемо
            // CHRG притягнутий до GND, поки TP4056 заряджає батарею
            charging = gpio_get_level(CHARGE_PIN) == 0;
            int battery_mv = 0;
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
        }

        if (events & EVT_BUTTON) {
            if (!screen_on) {
                oled_power(oled, true);
                screen_on = true;
            }
            screen_off_at = xTaskGetTickCount() + pdMS_TO_TICKS(DISPLAY_ON_MS);
        }

        if (screen_on) {
            scd40_measurement_t m;
            // Peek: скринька зберігає останнє вимірювання, поки датчик не покладе нове
            if (xQueuePeek(s_measurement_queue, &m, 0) == pdTRUE) {
                draw_measurement(oled, &m, battery_pct, charging);
            }
        }

        if (events & EVT_BUTTON) {
            // Чекаємо, поки кнопку відпустять, і тільки тоді знову дозволяємо переривання
            while (gpio_get_level(BUTTON_PIN) == 0) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
            gpio_intr_enable(BUTTON_PIN);
        }
    }
}

// Вмикає Wi-Fi, надсилає повідомлення в Telegram і одразу вимикає радіо
static bool send_telegram(const char *text)
{
    if (wifi_connect(15000) != ESP_OK) {
        return false;
    }
    esp_err_t err = telegram_send(TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID, text);
    wifi_disconnect();
    return err == ESP_OK;
}

static void notify_task(void *pvParameters)
{
    send_telegram("CO2 monitor started");

    bool alert_active = false;   // тривогу надіслано, чекаємо, поки CO2 знизиться
    TickType_t last_sent = 0;    // коли надіслали останнє повідомлення про тривогу
    TickType_t retry_after = 0;  // до цього моменту не пробуємо знову після невдачі

    while (1) {
        scd40_measurement_t m;
        xQueueReceive(s_alert_queue, &m, portMAX_DELAY);
        const TickType_t now = xTaskGetTickCount();
        if (now < retry_after) {
            continue;   // Wi-Fi нещодавно не вдався: не витрачаємо батарею на спроби щохвилини
        }

        char text[128];
        bool next_active = alert_active;
        if (!alert_active && m.co2_ppm >= CO2_ALERT_ON) {
            snprintf(text, sizeof(text), "⚠️ CO2 %u ppm — провітріть приміщення\nT %.1f °C, H %.0f %%",
                     m.co2_ppm, m.temperature_c, m.humidity_rh);
            next_active = true;
        } else if (alert_active && m.co2_ppm <= CO2_ALERT_OFF) {
            snprintf(text, sizeof(text), "✅ CO2 знизився до %u ppm", m.co2_ppm);
            next_active = false;
        } else if (alert_active && now - last_sent >= pdMS_TO_TICKS(ALERT_REMIND_MS)) {
            snprintf(text, sizeof(text), "⚠️ CO2 досі %u ppm — провітріть приміщення", m.co2_ppm);
        } else {
            continue;   // нічого не змінилося
        }

        if (send_telegram(text)) {
            alert_active = next_active;
            last_sent = now;
        } else {
            ESP_LOGW(TAG, "Telegram not sent, next try in %d min", ALERT_RETRY_MS / 60000);
            retry_after = now + pdMS_TO_TICKS(ALERT_RETRY_MS);
        }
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

    // NVS (енергонезалежне сховище у flash) потрібне драйверу Wi-Fi для калібрування радіо
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(wifi_init(WIFI_SSID, WIFI_PASSWORD));


    ESP_ERROR_CHECK(battery_init(BATTERY_ADC_CHANNEL, BATTERY_DIVIDER));

    gpio_config_t charge_cfg = {};
    charge_cfg.pin_bit_mask = 1ULL << CHARGE_PIN;
    charge_cfg.mode = GPIO_MODE_INPUT;
    charge_cfg.pull_up_en = GPIO_PULLUP_ENABLE;   // CHRG — відкритий стік, підтяжка потрібна
    ESP_ERROR_CHECK(gpio_config(&charge_cfg));

    gpio_config_t button_cfg = {};
    button_cfg.pin_bit_mask = 1ULL << BUTTON_PIN;
    button_cfg.mode = GPIO_MODE_INPUT;
    button_cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    button_cfg.intr_type = GPIO_INTR_LOW_LEVEL;   // натиснута кнопка = 0
    ESP_ERROR_CHECK(gpio_config(&button_cfg));
    // У light sleep тактування GPIO зупинене: розбудити чип може тільки рівень на виводі
    ESP_ERROR_CHECK(gpio_wakeup_enable(BUTTON_PIN, GPIO_INTR_LOW_LEVEL));
    ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());
    // CONFIG_PM_SLP_DISABLE_GPIO відключає виводи на час сну; кнопка має працювати й уві сні
    ESP_ERROR_CHECK(gpio_sleep_sel_dis(BUTTON_PIN));

    ESP_ERROR_CHECK(scd40_init(bus, &s_scd40));

    uint64_t serial = 0;
    ESP_ERROR_CHECK(scd40_get_serial_number(s_scd40, &serial));
    ESP_LOGI(TAG, "SCD40 serial: 0x%012llX", serial);

    // Low power: вимірювання раз на 30 с, ~3,2 мА замість ~15 мА
    ESP_ERROR_CHECK(scd40_start_low_power_periodic_measurement(s_scd40));
    ESP_LOGI(TAG, "SCD40 low power measuring, first result in ~30 s");

    s_measurement_queue = xQueueCreate(1, sizeof(scd40_measurement_t));
    s_alert_queue = xQueueCreate(1, sizeof(scd40_measurement_t));
    if (s_measurement_queue == NULL || s_alert_queue == NULL) {
        ESP_LOGE(TAG, "Not enough memory for queues");
        abort();
    }

    if (xTaskCreatePinnedToCore(display_task, "display", 4096, oled, 1, &s_display_task, 1) != pdPASS ||
        xTaskCreatePinnedToCore(sensor_task, "sensor", 4096, NULL, 2, NULL, 1) != pdPASS ||
        xTaskCreatePinnedToCore(notify_task, "notify", 8192, NULL, 1, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "Not enough memory for tasks");
        abort();
    }
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BUTTON_PIN, button_isr, NULL));
}

