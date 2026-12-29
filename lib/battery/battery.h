#ifndef BATTERY_H
#define BATTERY_H

#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Налаштовує АЦП1 для вимірювання напруги батареї через дільник.
 * channel - канал ADC1, до якого підключено середню точку дільника (GPIO4 = ADC_CHANNEL_3)
 * divider - коефіцієнт дільника (R1 + R2) / R2; для 100k + 100k це 2.0
 */
esp_err_t battery_init(adc_channel_t channel, float divider);

/* Напруга батареї в мілівольтах (середнє з кількох вимірювань, з калібруванням АЦП). */
esp_err_t battery_read_mv(int *battery_mv);

/* Переводить напругу Li-ion акумулятора в заряд 0..100 % за кривою розряду. */
int battery_percent(int battery_mv);

#ifdef __cplusplus
}
#endif

#endif
