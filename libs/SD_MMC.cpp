#include "SD_MMC.h"
#include "esp_log.h"

static const char *TAG = "SD_MMC";

SD_MMC::~SD_MMC() {
    if (_mounted) unmount();
}

void SD_MMC::set_power(bool on) {
    if (_cfg.pwr_gpio < 0) return;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << _cfg.pwr_gpio,
        .mode         = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level((gpio_num_t)_cfg.pwr_gpio, on ? _cfg.pwr_on_level
                                                  : (uint8_t)!_cfg.pwr_on_level);
}

esp_err_t SD_MMC::mount(void) {
    if (_mounted) {
        ESP_LOGW(TAG, "SD-карта уже смонтирована");
        return ESP_OK;
    }

    auto mount_config = default_mount_config();

    // Power-cycle карты через ключ питания (если он есть на плате)
    if (_cfg.pwr_gpio >= 0) {
        set_power(false);
        vTaskDelay(pdMS_TO_TICKS(50));
        set_power(true);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = _cfg.max_freq_khz;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk   = _cfg.clk;
    slot.cmd   = _cfg.cmd;
    slot.d0    = _cfg.d0;
    slot.d1    = _cfg.d1;
    slot.d2    = _cfg.d2;
    slot.d3    = _cfg.d3;
    slot.width = _cfg.width;
    if (_cfg.internal_pullups) slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    ESP_LOGI(TAG, "Монтирование ФС (SDMMC/SDIO, %u bit)...", _cfg.width);
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(_mount_point, &host, &slot,
                                            &mount_config, &_card);
    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Не удалось смонтировать ФС. Карта не отформатирована в FAT?");
        } else {
            ESP_LOGE(TAG, "Ошибка инициализации карты (%s). Проверьте линии SDIO и подтяжки.",
                     esp_err_to_name(ret));
        }
        set_power(false);
        return ret;
    }

    sdmmc_card_print_info(stdout, _card);
    _mounted = true;
    return ESP_OK;
}