#include "pot.h"

#include <string.h>

#include "esp_adc/adc_cali_scheme.h"

#define POT_ATTEN ADC_ATTEN_DB_12
#define POT_BITWIDTH ADC_BITWIDTH_12

// Створює калібрування АЦП, якщо чип його підтримує (на ESP32-S3 — curve fitting).
static adc_cali_handle_t pot_cali_create(adc_unit_t unit, adc_channel_t channel) {
    adc_cali_handle_t handle = NULL;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t config = {
        .unit_id = unit,
        .chan = channel,
        .atten = POT_ATTEN,
        .bitwidth = POT_BITWIDTH,
    };
    if (adc_cali_create_scheme_curve_fitting(&config, &handle) != ESP_OK) {
        handle = NULL;
    }
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t config = {
        .unit_id = unit,
        .atten = POT_ATTEN,
        .bitwidth = POT_BITWIDTH,
    };
    if (adc_cali_create_scheme_line_fitting(&config, &handle) != ESP_OK) {
        handle = NULL;
    }
#endif
    return handle;
}

static void pot_cali_delete(adc_cali_handle_t handle) {
    if (handle == NULL) {
        return;
    }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_delete_scheme_curve_fitting(handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_delete_scheme_line_fitting(handle);
#endif
}

esp_err_t pot_init(pot_t *pot, gpio_num_t gpio) {
    if (pot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(pot, 0, sizeof(*pot));

    adc_unit_t unit;
    esp_err_t err = adc_oneshot_io_to_channel(gpio, &unit, &pot->channel);
    if (err != ESP_OK) {
        return err;   // GPIO без каналу АЦП
    }
    // ADC2 на ESP32-S3 конфліктує з Wi-Fi, тож дозволяємо тільки ADC1 (GPIO1–GPIO10)
    if (unit != ADC_UNIT_1) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = unit,
    };
    err = adc_oneshot_new_unit(&unit_config, &pot->unit);
    if (err != ESP_OK) {
        return err;
    }

    adc_oneshot_chan_cfg_t channel_config = {
        .atten = POT_ATTEN,
        .bitwidth = POT_BITWIDTH,
    };
    err = adc_oneshot_config_channel(pot->unit, pot->channel, &channel_config);
    if (err != ESP_OK) {
        adc_oneshot_del_unit(pot->unit);
        return err;
    }

    pot->cali = pot_cali_create(unit, pot->channel);
    pot->initialized = true;
    return ESP_OK;
}

esp_err_t pot_deinit(pot_t *pot) {
    if (pot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!pot->initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    pot_cali_delete(pot->cali);
    esp_err_t err = adc_oneshot_del_unit(pot->unit);
    memset(pot, 0, sizeof(*pot));
    return err;
}

esp_err_t pot_read(pot_t *pot, uint32_t samples, uint32_t *raw, int *mv) {
    if (pot == NULL || samples == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!pot->initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    // Усереднення прибирає шум АЦП, щоб швидкість двигуна не «тремтіла»
    uint32_t sum = 0;
    for (uint32_t i = 0; i < samples; i++) {
        int value = 0;
        esp_err_t err = adc_oneshot_read(pot->unit, pot->channel, &value);
        if (err != ESP_OK) {
            return err;
        }
        sum += (uint32_t)value;
    }
    const uint32_t average = (sum + samples / 2) / samples;

    if (raw != NULL) {
        *raw = average;
    }
    if (mv != NULL) {
        *mv = -1;
        if (pot->cali != NULL) {
            int voltage = 0;
            if (adc_cali_raw_to_voltage(pot->cali, (int)average, &voltage) == ESP_OK) {
                *mv = voltage;
            }
        }
    }
    return ESP_OK;
}
