#include "SDCARD.h"
#include "esp_log.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <fstream>
#include <sstream>
#include <algorithm>  // для std::sort
#include <cctype>     // для std::tolower

static const char *TAG = "SDCARD";

SDCARD::SDCARD() {
    _host = SDSPI_HOST_DEFAULT();
    _host.slot = SD_SPI_HOST;
    //_host.max_freq_khz = 30 * 1000;
}

SDCARD::~SDCARD() {
    unmount();
}

esp_err_t SDCARD::mount(void) {
    if (_mounted) {
        ESP_LOGW(TAG, "SD-карта уже смонтирована");
        return ESP_OK;
    }

    esp_err_t ret;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };

    ESP_LOGI(TAG, "Инициализация SD-карты на JC3248W535");

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = PIN_NUM_MOSI,
        .miso_io_num = PIN_NUM_MISO,
        .sclk_io_num = PIN_NUM_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4000,
    };

    ret = spi_bus_initialize((spi_host_device_t)_host.slot, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось инициализировать шину SPI");
        return ret;
    }

    vTaskDelay(pdMS_TO_TICKS(100));

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = (gpio_num_t) PIN_NUM_CS;
    slot_config.host_id = (spi_host_device_t) _host.slot;

    ESP_LOGI(TAG, "Монтирование файловой системы...");
    ret = esp_vfs_fat_sdspi_mount(_mount_point, &_host, &slot_config, &mount_config, &_card);

    
    //vTaskDelay(pdMS_TO_TICKS(300));   // помогает нестабильным картам

    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Не удалось смонтировать ФС. Возможно, карта не отформатирована в FAT. "
                          "Попробуйте .format_if_mount_failed = true (осторожно, удалит данные).");
        } else {
            ESP_LOGE(TAG, "Ошибка инициализации карты (%s). Проверьте линии и подтягивающие резисторы.",
                     esp_err_to_name(ret));
        }
        spi_bus_free((spi_host_device_t) _host.slot);
        return ret;
    }

    ESP_LOGI(TAG, "Файловая система смонтирована успешно!");
    sdmmc_card_print_info(stdout, _card);
    _mounted = true;
    return ESP_OK;
}

esp_err_t SDCARD::unmount(void) {
    if (!_mounted) {
        return ESP_OK;
    }

    esp_err_t ret = esp_vfs_fat_sdcard_unmount(_mount_point, _card);
    if (ret == ESP_OK) {
        spi_bus_free((spi_host_device_t)_host.slot);
        _mounted = false;
        _card = nullptr;
        ESP_LOGI(TAG, "SD-карта размонтирована");
    } else {
        ESP_LOGE(TAG, "Ошибка размонтирования: %s", esp_err_to_name(ret));
    }
    return ret;
}

void SDCARD::list_files(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        ESP_LOGE(TAG, "Не удалось открыть директорию %s", path);
        return;
    }

    struct dirent *entry;
    ESP_LOGI(TAG, "Список файлов в %s:", path);
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s/%s", path, entry->d_name);
        struct stat st;
        if (stat(full_path, &st) == 0) {
            ESP_LOGI(TAG, "  %s (%ld байт)", entry->d_name, st.st_size);
        } else {
            ESP_LOGI(TAG, "  %s", entry->d_name);
        }
    }
    closedir(dir);
    ESP_LOGI(TAG, "--- Конец списка ---");
}



bool SDCARD::read_file(const char* path, std::string& out) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "Не удалось открыть файл: %s", path);
        return false;
    }

    // Узнаём размер
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    out.resize(size);
    size_t read = fread(&out[0], 1, size, f);
    fclose(f);

    if (read != (size_t)size) {
        ESP_LOGE(TAG, "Прочитано %u из %ld байт", (unsigned)read, size);
        return false;
    }

    ESP_LOGI(TAG, "Прочитано %ld байт из %s", size, path);
    return true;
}

bool SDCARD::write_file(const char* path, const std::string& data) {
    FILE* f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "Не удалось создать файл: %s", path);
        return false;
    }

    size_t written = fwrite(data.data(), 1, data.size(), f);
    fclose(f);

    if (written != data.size()) {
        ESP_LOGE(TAG, "Записано %u из %u байт", (unsigned)written, (unsigned)data.size());
        return false;
    }

    ESP_LOGI(TAG, "Записано %u байт в %s", (unsigned)written, path);
    return true;
}

bool SDCARD::read_lines(const char* path, std::vector<std::string>& lines) {
    FILE* f = fopen(path, "r");
    if (!f) return false;

    char buf[256];
    while (fgets(buf, sizeof(buf), f)) {
        // Убираем \n и \r
        size_t len = strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r')) {
            buf[--len] = '\0';
        }
        lines.emplace_back(buf);
    }
    fclose(f);
    return true;
}

bool SDCARD::file_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

bool SDCARD::read_bin(const char* path, uint8_t* buf, size_t buf_size, size_t& out_size) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;

    out_size = fread(buf, 1, buf_size, f);
    fclose(f);
    return true;
}

// Вспомогательная функция: проверка расширения файла (без учёта регистра)
bool SDCARD::has_extension(const std::string& filename, const char* ext) {
    if (!ext || ext[0] == '\0') return true;  // Если фильтр пустой — принимаем всё
    
    size_t ext_len = strlen(ext);
    if (filename.size() < ext_len) return false;
    
    // Сравниваем последние ext_len символов в нижнем регистре
    for (size_t i = 0; i < ext_len; i++) {
        char c1 = std::tolower(filename[filename.size() - ext_len + i]);
        char c2 = std::tolower(ext[i]);
        if (c1 != c2) return false;
    }
    return true;
}

std::vector<std::string> SDCARD::get_file_list(const char *path, 
                                                const char *extension_filter, 
                                                bool sort) {
    std::vector<std::string> result;
    
    DIR *dir = opendir(path);
    if (!dir) {
        ESP_LOGE("SDCARD", "Не удалось открыть директорию %s", path);
        return result;
    }
    
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        // Пропускаем "." и ".."
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        std::string name = entry->d_name;
        
        // Применяем фильтр по расширению
        if (!has_extension(name, extension_filter)) {
            continue;
        }
        
        // Формируем полный путь
        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s/%s", path, name.c_str());
        result.emplace_back(full_path);
    }
    
    closedir(dir);
    
    // Сортировка по имени файла
    if (sort) {
        std::sort(result.begin(), result.end());
    }
    
    ESP_LOGI("SDCARD", "Найдено %u файлов в %s", (unsigned)result.size(), path);
    return result;
}