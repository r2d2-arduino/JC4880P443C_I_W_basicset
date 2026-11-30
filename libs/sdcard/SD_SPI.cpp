#include "SD_SPI.h"
#include "esp_log.h"

static const char *TAG = "SD_SPI";

SD_SPI::~SD_SPI() {
    if (_mounted) unmount();  // virtual call is fine here: dispatches to SD_SPI::unmount
}

esp_err_t SD_SPI::mount(void) {
    if (_mounted) {
        ESP_LOGW(TAG, "SD-карта уже смонтирована");
        return ESP_OK;
    }

    auto mount_config = default_mount_config();

    // SDSPI host on the configured SPI peripheral
    _host = SDSPI_HOST_DEFAULT();
    _host.slot = _cfg.host_id;
    if (_cfg.max_freq_khz) _host.max_freq_khz = _cfg.max_freq_khz;

    // Initialize the SPI bus with DMA
    spi_bus_config_t bus_cfg = {
        .mosi_io_num     = (int)_cfg.mosi,
        .miso_io_num     = (int)_cfg.miso,
        .sclk_io_num     = (int)_cfg.clk,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = 4000,
    };
    esp_err_t ret = spi_bus_initialize(_cfg.host_id, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось инициализировать шину SPI: %s", esp_err_to_name(ret));
        return ret;
    }
    _bus_initialized = true;
    vTaskDelay(pdMS_TO_TICKS(100));

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = _cfg.cs;
    slot_config.host_id = _cfg.host_id;

    // Mount the FAT filesystem
    ESP_LOGI(TAG, "Монтирование ФС (SPI-режим)...");
    ret = esp_vfs_fat_sdspi_mount(_mount_point, &_host, &slot_config, &mount_config, &_card);
    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Не удалось смонтировать ФС. Карта не отформатирована в FAT?");
        } else {
            ESP_LOGE(TAG, "Ошибка инициализации карты (%s). Проверьте линии и подтяжки.",
                     esp_err_to_name(ret));
        }
        spi_bus_free(_cfg.host_id);
        _bus_initialized = false;
        return ret;
    }

    sdmmc_card_print_info(stdout, _card);
    _mounted = true;
    return ESP_OK;
}

esp_err_t SD_SPI::unmount(void) {
    esp_err_t ret = SD_FS::unmount();
    if (ret == ESP_OK && _bus_initialized) {
        spi_bus_free(_cfg.host_id);
        _bus_initialized = false;
    }
    return ret;
}
