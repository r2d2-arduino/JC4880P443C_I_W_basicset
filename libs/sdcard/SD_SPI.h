#pragma once
#include "SD_FS.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"

/** SD card in SPI mode (legacy JC3248W535 board). */
class SD_SPI : public SD_FS {
public:
    struct Config {
        gpio_num_t mosi = GPIO_NUM_11;
        gpio_num_t miso = GPIO_NUM_13;
        gpio_num_t clk  = GPIO_NUM_12;
        gpio_num_t cs   = GPIO_NUM_10;
        spi_host_device_t host_id = SPI3_HOST; // must not clash with the display (QSPI on SPI2)
        uint32_t max_freq_khz = 0;             // 0 = default frequency (SDSPI)
    };

    SD_SPI() = default;
    explicit SD_SPI(const Config& cfg) : _cfg(cfg) {}
    ~SD_SPI() override;

    esp_err_t mount(void)   override;
    esp_err_t unmount(void) override;

private:
    Config       _cfg;
    sdmmc_host_t _host{};
    bool         _bus_initialized = false;
};

// Compatibility with legacy code:
// using SDCARD = SD_SPI;
