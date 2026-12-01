#pragma once
#include <cstdint>
#include "esp_err.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"

/**
 * Battery voltage gauge on an ADC channel with a resistor divider
 * (R52=68K / R57=100K, Vbat = Vadc * 1.68). Oversampled readings with
 * EMA smoothing; uses factory ADC calibration when available, otherwise
 * a linear conversion. percent() maps the voltage through a Li-ion curve.
 */
class BatteryGauge {
public:
    /// Initializes the ADC unit/channel (12 dB attenuation) and takes a first reading.
    esp_err_t init(adc_unit_t unit, adc_channel_t channel);
    /// Takes an oversampled reading and updates the smoothed battery voltage.
    void      update();
    float     voltageMv() const { return _mv; }
    /// Estimated state of charge, 0..100, from the Li-ion discharge curve.
    uint8_t   percent()   const;
    /// True when a battery is detected (voltage above 2.5 V).
    bool      present()   const { return _mv > 2500.f; }

private:
    adc_oneshot_unit_handle_t _unit = nullptr;
    adc_cali_handle_t         _cali = nullptr;
    adc_unit_t                _unitId = ADC_UNIT_1;
    adc_channel_t             _chan   = ADC_CHANNEL_0;
    float                     _mv     = 0.f;
};