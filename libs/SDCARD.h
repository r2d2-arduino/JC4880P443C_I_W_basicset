#pragma once
#include <cstring>
#include <sys/unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string>
#include <vector>

#define MOUNT_POINT "/sdcard"

// Пины для JC3248W535
#define PIN_NUM_MISO 13
#define PIN_NUM_MOSI 11
#define PIN_NUM_CLK  12
#define PIN_NUM_CS   10

// Используем SPI3_HOST, чтобы не конфликтовать с дисплеем (QSPI на SPI2_HOST)
#define SD_SPI_HOST  SPI3_HOST

class SDCARD {
public:
    SDCARD();
    ~SDCARD();
    esp_err_t mount(void);
    esp_err_t unmount(void);
    
    // Старый метод — для логирования
    void list_files(const char *path = MOUNT_POINT);
    
    // НОВЫЙ метод — возвращает список полных путей к файлам
    // extension_filter: если не NULL, возвращает только файлы с указанным расширением (например, ".jpg")
    // sort: если true, сортирует список по имени файла
    std::vector<std::string> get_file_list(const char *path, 
                                            const char *extension_filter = nullptr, 
                                            bool sort = true);
    
    bool read_file(const char* path, std::string& out);
    bool write_file(const char* path, const std::string& data);
    bool read_lines(const char* path, std::vector<std::string>& lines);
    bool file_exists(const char* path);
    bool read_bin(const char* path, uint8_t* buf, size_t buf_size, size_t& out_size);

private:
    sdmmc_card_t* _card = nullptr;
    sdmmc_host_t  _host;
    bool          _mounted = false;
    const char*   _mount_point = MOUNT_POINT;
    
    // Вспомогательная функция для проверки расширения (без учёта регистра)
    static bool has_extension(const std::string& filename, const char* ext);
};