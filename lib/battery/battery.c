#include "battery.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

#define BATTERY_ADC_UNIT  ADC_UNIT_1
#define BATTERY_ADC_ATTEN ADC_ATTEN_DB_12 /* вхід АЦП до ~3,1 В */
#define BATTERY_SAMPLES   16              /* скільки вимірювань усереднювати */

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_channel;
static float s_divider;

esp_err_t battery_init(adc_channel_t channel, float divider)
{
    s_channel = channel;
    s_divider = divider;

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = BATTERY_ADC_UNIT,
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
    if (err != ESP_OK) {
        return err;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = BATTERY_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_oneshot_config_channel(s_adc, channel, &chan_cfg);
    if (err != ESP_OK) {
        return err;
    }

    /* Калібрування із заводських даних eFuse: сирі відліки -> мілівольти */
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = BATTERY_ADC_UNIT,
        .chan = channel,
        .atten = BATTERY_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    return adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali);
}

esp_err_t battery_read_mv(int *battery_mv)
{
    int sum = 0;
    for (int i = 0; i < BATTERY_SAMPLES; i++) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_adc, s_channel, &raw);
        if (err != ESP_OK) {
            return err;
        }
        sum += raw;
    }

    int pin_mv = 0;
    esp_err_t err = adc_cali_raw_to_voltage(s_cali, sum / BATTERY_SAMPLES, &pin_mv);
    if (err != ESP_OK) {
        return err;
    }
    /* На виводі напруга батареї, поділена дільником */
    *battery_mv = (int)(pin_mv * s_divider);
    return ESP_OK;
}

int battery_percent(int battery_mv)
{
    /* Крива розряду Li-ion: напруга не спадає рівномірно, тому таблиця, а не пряма лінія */
    static const struct {
        int mv;
        int percent;
    } table[] = {
        {4200, 100}, {4100, 90}, {4000, 78}, {3900, 63}, {3800, 42},
        {3750, 27},  {3700, 15}, {3600, 5},  {3300, 0},
    };
    const int count = sizeof(table) / sizeof(table[0]);

    if (battery_mv >= table[0].mv) {
        return 100;
    }
    if (battery_mv <= table[count - 1].mv) {
        return 0;
    }
    for (int i = 1; i < count; i++) {
        if (battery_mv >= table[i].mv) {
            /* Лінійна інтерполяція між двома сусідніми точками таблиці */
            return table[i].percent + (battery_mv - table[i].mv) * (table[i - 1].percent - table[i].percent) /
                                          (table[i - 1].mv - table[i].mv);
        }
    }
    return 0;
}
