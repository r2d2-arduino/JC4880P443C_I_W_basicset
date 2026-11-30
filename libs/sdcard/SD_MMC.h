#pragma once
#include "SD_FS.h"
#include "driver/sdmmc_host.h"
#include "driver/sdmmc_defs.h"
#include "driver/gpio.h"
#include "esp_ldo_regulator.h"

/** SD card in native SDIO mode via the SDMMC host (JC4880P443C, ESP32-P4). */
class SD_MMC : public SD_FS {
public:
    struct Config {
        // SDIO pins — cross-check against the full board schematic!
        gpio_num_t clk = GPIO_NUM_43;
        gpio_num_t cmd = GPIO_NUM_44;
        gpio_num_t d0  = GPIO_NUM_39;
        gpio_num_t d1  = GPIO_NUM_40;
        gpio_num_t d2  = GPIO_NUM_41;
        gpio_num_t d3  = GPIO_NUM_42;
        uint8_t  width = 4;              // 4-bit SDIO; 1 is fine for debugging
        uint32_t max_freq_khz = 40 * 1000;   // 20000 or 400 is fine for debugging
        int      pwr_gpio     = 45;      // card power switch GPIO (AO3401); -1 = no switch
        uint8_t  pwr_on_level = 0;       // high-side PMOS: 0 = power on
        bool     internal_pullups = false;
        int ldo_chan = 4;      // internal LDO channel powering the card (no ESP_LDO_VO4); -1 = external rail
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
