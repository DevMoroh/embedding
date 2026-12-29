#include "telegram.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

#define TELEGRAM_TIMEOUT_MS 10000

static const char *TAG = "telegram";

/*
 * Кодує рядок для тіла x-www-form-urlencoded: літери й цифри як є, пробіл -> '+',
 * решта байтів (зокрема UTF-8 кирилиці й емодзі) -> %XX. out має вміщати 3 * strlen(in) + 1.
 */
static void url_encode(const char *in, char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)in; *p != '\0'; p++) {
        const unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            *out++ = (char)c;
        } else if (c == ' ') {
            *out++ = '+';
        } else {
            *out++ = '%';
            *out++ = hex[c >> 4];
            *out++ = hex[c & 0x0F];
        }
    }
    *out = '\0';
}

esp_err_t telegram_send(const char *token, const char *chat_id, const char *text)
{
    if (token == NULL || chat_id == NULL || text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char url[160];
    if (snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/sendMessage", token) >= (int)sizeof(url)) {
        return ESP_ERR_INVALID_SIZE;
    }

    /* Тіло запиту: chat_id=...&text=... ; кожен байт після кодування займає до 3 символів */
    const size_t body_size = sizeof("chat_id=&text=") + 3 * (strlen(chat_id) + strlen(text));
    char *body = malloc(body_size);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }
    strcpy(body, "chat_id=");
    url_encode(chat_id, body + strlen(body));
    strcat(body, "&text=");
    url_encode(text, body + strlen(body));
    const int body_len = (int)strlen(body);

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = TELEGRAM_TIMEOUT_MS,
        /* Сертифікат api.telegram.org перевіряється за вбудованим набором кореневих сертифікатів */
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        free(body);
        return ESP_FAIL;
    }
    esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");

    esp_err_t err = esp_http_client_open(client, body_len);
    if (err == ESP_OK) {
        if (esp_http_client_write(client, body, body_len) != body_len) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) {
        err = ESP_FAIL;
    }

    if (err == ESP_OK) {
        const int status = esp_http_client_get_status_code(client);
        if (status == 200) {
            ESP_LOGI(TAG, "Message sent");
        } else {
            /* Telegram пояснює помилку в JSON: {"ok":false,"description":"Bad Request: chat not found"} */
            char response[256];
            const int len = esp_http_client_read(client, response, sizeof(response) - 1);
            response[len > 0 ? len : 0] = '\0';
            ESP_LOGE(TAG, "HTTP %d: %s", status, response);
            err = ESP_FAIL;
        }
    } else {
        ESP_LOGE(TAG, "Request failed: %s", esp_err_to_name(err));
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    free(body);
    return err;
}
