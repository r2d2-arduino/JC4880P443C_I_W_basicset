#include "SD_FS.h"
#include "esp_log.h"

#include <cstdio>
#include <cstring>
#include <algorithm>  // std::sort
#include <cctype>     // std::tolower

static const char *TAG = "SD_FS";

SD_FS::~SD_FS() {
    // Safety net: a virtual unmount() must not be called from the base destructor,
    // so unmount directly if the descendant did not get to it.
    if (_mounted) {
        esp_vfs_fat_sdcard_unmount(_mount_point, _card);
        _mounted = false;
        _card    = nullptr;
    }
}

esp_err_t SD_FS::unmount(void) {
    if (!_mounted) return ESP_OK;
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(_mount_point, _card);
    if (ret == ESP_OK) {
        _mounted = false;
        _card    = nullptr;
        ESP_LOGI(TAG, "SD-карта размонтирована");
    } else {
        ESP_LOGE(TAG, "Ошибка размонтирования: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_vfs_fat_sdmmc_mount_config_t SD_FS::default_mount_config() {
    return {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };
}

void SD_FS::list_files(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        ESP_LOGE(TAG, "Не удалось открыть директорию %s", path);
        return;
    }
    struct dirent *entry;
    ESP_LOGI(TAG, "Список файлов в %s:", path);
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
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

bool SD_FS::read_file(const char* path, std::string& out) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "Не удалось открыть файл: %s", path);
        return false;
    }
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

bool SD_FS::write_file(const char* path, const std::string& data) {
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

bool SD_FS::read_lines(const char* path, std::vector<std::string>& lines) {
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) {
        // Strip \n and \r
        size_t len = strlen(buf);
        while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r')) {
            buf[--len] = '\0';
        }
        lines.emplace_back(buf);
    }
    fclose(f);
    return true;
}

bool SD_FS::file_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

bool SD_FS::read_bin(const char* path, uint8_t* buf, size_t buf_size, size_t& out_size) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    out_size = fread(buf, 1, buf_size, f);
    fclose(f);
    return true;
}

bool SD_FS::has_extension(const std::string& filename, const char* ext) {
    if (!ext || ext[0] == '\0') return true;  // empty filter — accept everything
    size_t ext_len = strlen(ext);
    if (filename.size() < ext_len) return false;
    for (size_t i = 0; i < ext_len; i++) {
        char c1 = std::tolower(filename[filename.size() - ext_len + i]);
        char c2 = std::tolower(ext[i]);
        if (c1 != c2) return false;
    }
    return true;
}

std::vector<std::string> SD_FS::get_file_list(const char *path,
                                              const char *extension_filter,
                                              bool sort) {
    std::vector<std::string> result;
    DIR *dir = opendir(path);
    if (!dir) {
        ESP_LOGE(TAG, "Не удалось открыть директорию %s", path);
        return result;
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        std::string name = entry->d_name;
        if (!has_extension(name, extension_filter)) continue;
        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s/%s", path, name.c_str());
        result.emplace_back(full_path);
    }
    closedir(dir);
    if (sort) std::sort(result.begin(), result.end());
    ESP_LOGI(TAG, "Найдено %u файлов в %s", (unsigned)result.size(), path);
    return result;
}
