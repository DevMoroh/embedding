#include "wifi.h"

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include <string.h>

#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1
#define WIFI_MAX_RETRY      5

static const char *TAG = "wifi";

static EventGroupHandle_t s_wifi_event_group;
static int s_retry_num = 0;
// true, коли ми самі відключаємось: тоді подія DISCONNECTED не повинна запускати повторне підключення
static bool s_stopping = false;

// Перевіряє код ініціалізації та повертає його виклику після запису в лог.
#define RETURN_ON_ERROR(operation) do { \
    esp_err_t err = (operation); \
    if (err != ESP_OK) { \
        ESP_LOGE(TAG, "%s failed: %s (0x%x)", #operation, esp_err_to_name(err), \
                 (unsigned int)err); \
        return err; \
    } \
} while (0)

static void event_handler(void *arg, esp_event_base_t event_base,
                          int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        // Радіо ввімкнулося - починаємо підключення
        if (esp_wifi_connect() != ESP_OK) {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_stopping) {
            return;
        }
        wifi_event_sta_disconnected_t *event = (wifi_event_sta_disconnected_t *)event_data;
        ESP_LOGW(TAG, "Disconnected from AP (reason=%d)", event->reason);

        if (s_retry_num < WIFI_MAX_RETRY && esp_wifi_connect() == ESP_OK) {
            s_retry_num++;
            ESP_LOGI(TAG, "Retry WiFi connection (%d/%d)", s_retry_num, WIFI_MAX_RETRY);
        } else {
            ESP_LOGE(TAG, "WiFi connection failed after %d retries", WIFI_MAX_RETRY);
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        // Розбуджуємо wifi_connect, яка чекає на цей біт
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

esp_err_t wifi_init(const char *ssid, const char *password)
{
    if (ssid == NULL || password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_config_t wifi_config = {};
    // Перевіряємо довжину до копіювання в обмежені буфери ESP-IDF.
    if (strlen(ssid) > sizeof(wifi_config.sta.ssid) ||
        strlen(password) >= sizeof(wifi_config.sta.password)) {
        ESP_LOGE(TAG, "WiFi SSID or password exceeds the supported length");
        return ESP_ERR_INVALID_SIZE;
    }

    s_wifi_event_group = xEventGroupCreate();
    if (s_wifi_event_group == NULL) {
        return ESP_ERR_NO_MEM;
    }

    RETURN_ON_ERROR(esp_netif_init());
    RETURN_ON_ERROR(esp_event_loop_create_default());
    if (esp_netif_create_default_wifi_sta() == NULL) {
        ESP_LOGE(TAG, "Failed to create default WiFi STA netif");
        return ESP_FAIL;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    RETURN_ON_ERROR(esp_wifi_init(&cfg));
    // Налаштування мережі задаємо при кожному старті, зберігати їх у flash не потрібно
    RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &event_handler, NULL, NULL));
    RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        &event_handler, NULL, NULL));

    memcpy(wifi_config.sta.ssid,     ssid,     strlen(ssid));
    memcpy(wifi_config.sta.password, password, strlen(password));

    RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA));
    RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    return ESP_OK;
}

esp_err_t wifi_connect(uint32_t timeout_ms)
{
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    s_retry_num = 0;
    s_stopping = false;

    // Після старту драйвер надішле WIFI_EVENT_STA_START, і обробник почне підключення
    RETURN_ON_ERROR(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                           WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }

    wifi_disconnect();
    if (bits & WIFI_FAIL_BIT) {
        return ESP_FAIL;
    }
    ESP_LOGE(TAG, "WiFi connection timeout (%lu ms)", (unsigned long)timeout_ms);
    return ESP_ERR_TIMEOUT;
}

esp_err_t wifi_disconnect(void)
{
    s_stopping = true;
    esp_wifi_disconnect();
    // Зупинка драйвера вимикає радіо - головний споживач енергії
    return esp_wifi_stop();
}
