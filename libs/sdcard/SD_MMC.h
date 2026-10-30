#pragma once
#include "SD_FS.h"
#include "driver/sdmmc_host.h"
#include "driver/sdmmc_defs.h"
#include "driver/gpio.h"
#include "esp_ldo_regulator.h"

/** SD-карта в нативном SDIO-режиме через SDMMC-хост (JC4880P443C, ESP32-P4). */
class SD_MMC : public SD_FS {
public:
    struct Config {
        // Пины SDIO — сверьте с полным schematic платы!
        gpio_num_t clk = GPIO_NUM_43;
        gpio_num_t cmd = GPIO_NUM_44;
        gpio_num_t d0  = GPIO_NUM_39;
        gpio_num_t d1  = GPIO_NUM_40;
        gpio_num_t d2  = GPIO_NUM_41;
        gpio_num_t d3  = GPIO_NUM_42;
        uint8_t  width = 4;              // 4-bit SDIO; для отладки можно 1
        uint32_t max_freq_khz = 40 * 1000;   // для отладки можно 20000 или 400
        int      pwr_gpio     = 45;      // GPIO ключа питания карты (AO3401); -1 = ключа нет
        uint8_t  pwr_on_level = 0;       // high-side PMOS: 0 = питание включено
        bool     internal_pullups = false;
        int ldo_chan = 4;      // канал внутреннего LDO, питающий карту (нет ESP_LDO_VO4); -1 = шина внешняя
        int ldo_mv   = 3300;
    };

    SD_MMC() = default;
    explicit SD_MMC(const Config& cfg) : _cfg(cfg) {}
    ~SD_MMC() override;

    esp_err_t mount(void) override;
    esp_err_t unmount(void) override;

private:
    void set_power(bool on);
    Config _cfg;

    esp_ldo_channel_handle_t _ldo = nullptr;
};