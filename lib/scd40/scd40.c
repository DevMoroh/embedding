#include "scd40.h"

#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c.h"

#define SCD40_I2C_ADDRESS 0x62U
#define SCD40_I2C_SPEED_HZ 100000U
#define SCD40_I2C_TIMEOUT_MS 100U

/* Команди SCD40: 16-бітні коди з даташита Sensirion */
#define SCD40_CMD_START_PERIODIC_MEASUREMENT 0x21B1U
#define SCD40_CMD_START_LOW_POWER_PERIODIC_MEASUREMENT 0x21ACU
#define SCD40_CMD_STOP_PERIODIC_MEASUREMENT 0x3F86U
#define SCD40_CMD_READ_MEASUREMENT 0xEC05U
#define SCD40_CMD_GET_DATA_READY_STATUS 0xE4B8U
#define SCD40_CMD_GET_SERIAL_NUMBER 0x3682U

/* Скільки датчик виконує команду, перш ніж з нього можна читати відповідь */
#define SCD40_READ_DELAY_MS 1U
#define SCD40_STOP_DELAY_MS 500U

/* Кожне 16-бітне слово у відповіді датчика йде разом зі своїм байтом CRC */
#define SCD40_WORD_WITH_CRC_SIZE 3U

static const char *TAG = "scd40";

struct scd40_s {
    i2c_master_dev_handle_t device;
};

/* CRC-8 Sensirion: поліном 0x31, початкове значення 0xFF. */
static uint8_t crc8(const uint8_t *data, size_t size)
{
    uint8_t crc = 0xFFU;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80U) ? (uint8_t)((crc << 1U) ^ 0x31U) : (uint8_t)(crc << 1U);
        }
    }
    return crc;
}

/* Надсилає 16-бітну команду (старший байт першим). */
static esp_err_t send_command(scd40_handle_t sensor, uint16_t command)
{
    const uint8_t buffer[2] = {(uint8_t)(command >> 8U), (uint8_t)(command & 0xFFU)};
    return i2c_write(sensor->device, buffer, sizeof(buffer), SCD40_I2C_TIMEOUT_MS);
}

/*
 * Надсилає команду, чекає її виконання і читає word_count слів відповіді,
 * перевіряючи CRC кожного.
 */
static esp_err_t read_words(scd40_handle_t sensor, uint16_t command, uint16_t *words, size_t word_count)
{
    uint8_t buffer[3U * SCD40_WORD_WITH_CRC_SIZE];
    const size_t size = word_count * SCD40_WORD_WITH_CRC_SIZE;
    if (size > sizeof(buffer)) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = send_command(sensor, command);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(SCD40_READ_DELAY_MS) + 1);

    err = i2c_read(sensor->device, buffer, size, SCD40_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    for (size_t i = 0; i < word_count; i++) {
        const uint8_t *word = &buffer[i * SCD40_WORD_WITH_CRC_SIZE];
        if (crc8(word, 2U) != word[2]) {
            ESP_LOGE(TAG, "CRC mismatch in word %u of command 0x%04X", (unsigned)i, command);
            return ESP_ERR_INVALID_CRC;
        }
        words[i] = (uint16_t)((word[0] << 8U) | word[1]);
    }
    return ESP_OK;
}

esp_err_t scd40_init(i2c_master_bus_handle_t bus, scd40_handle_t *sensor)
{
    if (bus == NULL || sensor == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *sensor = NULL;

    struct scd40_s *ctx = calloc(1U, sizeof(*ctx));
    if (ctx == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const i2c_device_settings_t settings = {
        .address = SCD40_I2C_ADDRESS,
        .scl_speed_hz = SCD40_I2C_SPEED_HZ,
    };
    esp_err_t err = i2c_device_add(bus, &settings, &ctx->device);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SCD40 initialization failed: %s", esp_err_to_name(err));
        free(ctx);
        return err;
    }

    // Після перезапуску ESP32 датчик може ще вимірювати: у цьому режимі він
    // не відповідає на більшість команд, тож спершу зупиняємо вимірювання
    err = scd40_stop_periodic_measurement(ctx);
    if (err == ESP_OK) {
        uint64_t serial = 0;
        err = scd40_get_serial_number(ctx, &serial);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "SCD40 serial number 0x%012llX", (unsigned long long)serial);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SCD40 does not respond: %s", esp_err_to_name(err));
        i2c_device_remove(ctx->device);
        free(ctx);
        return err;
    }

    *sensor = ctx;
    return ESP_OK;
}

esp_err_t scd40_deinit(scd40_handle_t sensor)
{
    if (sensor == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = i2c_device_remove(sensor->device);
    free(sensor);
    return err;
}

esp_err_t scd40_get_serial_number(scd40_handle_t sensor, uint64_t *serial)
{
    if (sensor == NULL || serial == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t words[3];
    const esp_err_t err = read_words(sensor, SCD40_CMD_GET_SERIAL_NUMBER, words, 3U);
    if (err != ESP_OK) {
        return err;
    }
    *serial = ((uint64_t)words[0] << 32U) | ((uint64_t)words[1] << 16U) | words[2];
    return ESP_OK;
}

esp_err_t scd40_start_periodic_measurement(scd40_handle_t sensor)
{
    if (sensor == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return send_command(sensor, SCD40_CMD_START_PERIODIC_MEASUREMENT);
}

esp_err_t scd40_start_low_power_periodic_measurement(scd40_handle_t sensor)
{
    if (sensor == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return send_command(sensor, SCD40_CMD_START_LOW_POWER_PERIODIC_MEASUREMENT);
}

esp_err_t scd40_stop_periodic_measurement(scd40_handle_t sensor)
{
    if (sensor == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = send_command(sensor, SCD40_CMD_STOP_PERIODIC_MEASUREMENT);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(SCD40_STOP_DELAY_MS));
    }
    return err;
}

esp_err_t scd40_get_data_ready(scd40_handle_t sensor, bool *ready)
{
    if (sensor == NULL || ready == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t status = 0;
    const esp_err_t err = read_words(sensor, SCD40_CMD_GET_DATA_READY_STATUS, &status, 1U);
    if (err != ESP_OK) {
        return err;
    }
    // Дані готові, якщо хоч один з молодших 11 бітів ненульовий
    *ready = (status & 0x07FFU) != 0U;
    return ESP_OK;
}

esp_err_t scd40_read_measurement(scd40_handle_t sensor, scd40_measurement_t *measurement)
{
    if (sensor == NULL || measurement == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t words[3];
    const esp_err_t err = read_words(sensor, SCD40_CMD_READ_MEASUREMENT, words, 3U);
    if (err != ESP_OK) {
        return err;
    }
    // Формули з даташита: сире 16-бітне значення переводиться в °C і %
    measurement->co2_ppm = words[0];
    measurement->temperature_c = -45.0f + 175.0f * (float)words[1] / 65535.0f;
    measurement->humidity_rh = 100.0f * (float)words[2] / 65535.0f;
    return ESP_OK;
}
