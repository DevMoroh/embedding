#ifndef LIB_POT_POT_H
#define LIB_POT_POT_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"
#include "hal/gpio_types.h"

#define POT_RAW_MAX 4095U   // 12-бітний АЦП ESP32-S3

// Потенціометр на вході АЦП: крайні виводи на 3V3 і GND, середній — на GPIO.
typedef struct {
    adc_oneshot_unit_handle_t unit;
    adc_channel_t channel;
    adc_cali_handle_t cali;   // NULL, якщо калібрування недоступне
    bool initialized;
} pot_t;

#ifdef __cplusplus
extern "C" {
#endif

// Налаштовує АЦП на GPIO потенціометра (діапазон до ~3,1 В, 12 біт).
esp_err_t pot_init(pot_t *pot, gpio_num_t gpio);

// Звільняє АЦП і калібрування.
esp_err_t pot_deinit(pot_t *pot);

// Читає середнє з samples вимірів: raw — 0..POT_RAW_MAX, mv — напруга в мВ
// (якщо калібрування недоступне, mv дорівнює -1). Будь-який із вказівників може бути NULL.
esp_err_t pot_read(pot_t *pot, uint32_t samples, uint32_t *raw, int *mv);

#ifdef __cplusplus
}
#endif

#endif /* LIB_POT_POT_H */
