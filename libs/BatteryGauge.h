#pragma once
#include <cstdint>
#include "esp_err.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"

class BatteryGauge {
public:
    esp_err_t init(adc_unit_t unit, adc_channel_t channel);
    void      update();                     
    float     voltageMv() const { return _mv; }
    uint8_t   percent()   const;
    bool      present()   const { return _mv > 2500.f; }

private:
    adc_oneshot_unit_handle_t _unit = nullptr;
    adc_cali_handle_t         _cali = nullptr;
    adc_unit_t                _unitId = ADC_UNIT_1;
    adc_channel_t             _chan   = ADC_CHANNEL_0;
    float                     _mv     = 0.f;
};