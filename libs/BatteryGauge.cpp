#include "BatteryGauge.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

static const char *TAG = "battery";

// Voltage divider R52=68K / R57=100K: Vbat = Vadc * 1.68
static constexpr float kGain       = 1.68f;
static constexpr int   kOversample = 64;
static constexpr float kEmaAlpha   = 0.15f;

esp_err_t BatteryGauge::init(adc_unit_t unit, adc_channel_t channel)
{
    _unitId = unit;
    _chan   = channel;

    adc_oneshot_unit_init_cfg_t unitCfg = {};
    unitCfg.unit_id = unit;
    esp_err_t err = adc_oneshot_new_unit(&unitCfg, &_unit);
    if (err != ESP_OK) return err;

    adc_oneshot_chan_cfg_t chanCfg = {};
    chanCfg.atten    = ADC_ATTEN_DB_12;       // ~0..3.1 V, battery provides a maximum of 2.5 V.
    chanCfg.bitwidth = ADC_BITWIDTH_DEFAULT;  // 12 bit
    err = adc_oneshot_config_channel(_unit, _chan, &chanCfg);
    if (err != ESP_OK) return err;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t caliCfg = {};
    caliCfg.unit_id  = unit;
    caliCfg.chan     = _chan;
    caliCfg.atten    = ADC_ATTEN_DB_12;
    caliCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_cali_create_scheme_curve_fitting(&caliCfg, &_cali) != ESP_OK) {
        ESP_LOGW(TAG, "ADC2 has no factory calibration, using linear conversion");
        _cali = nullptr;
    }
#endif

    update();
    return ESP_OK;
}

void BatteryGauge::update()
{
    if (!_unit) return;

    int32_t acc = 0;
    for (int i = 0; i < kOversample; ++i) {
        int raw = 0;
        if (adc_oneshot_read(_unit, _chan, &raw) == ESP_OK)
            acc += raw;
    }
    const int raw = acc / kOversample;

    int adcMv = 0;
    if (_cali) {
        adc_cali_raw_to_voltage(_cali, raw, &adcMv);
    } else {
        adcMv = raw * 3100 / 4095; // backup option without calibration
    }

    const float batMv = adcMv * kGain;
    _mv = (_mv == 0.f) ? batMv : _mv + kEmaAlpha * (batMv - _mv);
}

uint8_t BatteryGauge::percent() const
{
    static constexpr struct { uint16_t mv; uint8_t pct; } kCurve[] = {
        {4200,100},{4150,95},{4100,90},{4050,85},{4000,80},
        {3950, 75},{3900,68},{3850,60},{3800,52},{3750,44},
        {3700, 36},{3650,28},{3600,20},{3550,14},{3500, 9},
        {3400,  4},{3300, 0},
    };
    constexpr size_t N = sizeof(kCurve) / sizeof(kCurve[0]);

    if (_mv >= kCurve[0].mv)   return 100;
    if (_mv <= kCurve[N-1].mv) return 0;

    for (size_t i = 1; i < N; ++i) {
        if (_mv >= kCurve[i].mv) {
            const auto &hi = kCurve[i-1];
            const auto &lo = kCurve[i];
            const float t = (_mv - lo.mv) / float(hi.mv - lo.mv);
            return uint8_t(lo.pct + t * (hi.pct - lo.pct) + 0.5f);
        }
    }
    return 0;
}

