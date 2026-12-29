#ifndef SCD40_DRIVER_H
#define SCD40_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Непрозорий дескриптор SCD40. */
typedef struct scd40_s *scd40_handle_t;

/* Одне вимірювання SCD40. */
typedef struct {
    uint16_t co2_ppm;    /* CO2, ppm */
    float temperature_c; /* температура, °C */
    float humidity_rh;   /* відносна вологість, % */
} scd40_measurement_t;

/*
 * Додає SCD40 (I2C-адреса 0x62, 100 кГц) до ініціалізованої шини,
 * зупиняє вимірювання, якщо датчик лишився в цьому режимі після перезапуску ESP32,
 * і читає серійний номер, щоб перевірити зв'язок.
 * bus    - дескриптор шини з i2c_bus_init()
 * sensor - [out] дескриптор створеного пристрою
 */
esp_err_t scd40_init(i2c_master_bus_handle_t bus, scd40_handle_t *sensor);

/* Видаляє пристрій SCD40; шина I2C залишається відкритою. */
esp_err_t scd40_deinit(scd40_handle_t sensor);

/* Серійний номер датчика (48 біт). Працює тільки поза періодичним вимірюванням. */
esp_err_t scd40_get_serial_number(scd40_handle_t sensor, uint64_t *serial);

/* Запускає періодичне вимірювання: нове значення раз на 5 с. */
esp_err_t scd40_start_periodic_measurement(scd40_handle_t sensor);

/*
 * Запускає періодичне вимірювання з низьким споживанням: нове значення раз на 30 с,
 * середній струм ~3,2 мА замість ~15 мА. Зупиняється тією ж scd40_stop_periodic_measurement().
 */
esp_err_t scd40_start_low_power_periodic_measurement(scd40_handle_t sensor);

/* Зупиняє періодичне вимірювання (виконується 500 мс). */
esp_err_t scd40_stop_periodic_measurement(scd40_handle_t sensor);

/* Перевіряє, чи готове нове вимірювання. */
esp_err_t scd40_get_data_ready(scd40_handle_t sensor, bool *ready);

/* Читає останнє вимірювання. Після читання датчик скидає ознаку готовності. */
esp_err_t scd40_read_measurement(scd40_handle_t sensor, scd40_measurement_t *measurement);

#ifdef __cplusplus
}
#endif

#endif
