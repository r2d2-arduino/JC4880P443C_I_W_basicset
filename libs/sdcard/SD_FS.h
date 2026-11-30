#pragma once

#include <cstring>
#include <sys/unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <string>
#include <vector>

#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef MOUNT_POINT
#define MOUNT_POINT "/sdcard"
#endif

/**
 * SD_FS — abstract base class for the SD card filesystem.
 * It does not know HOW the card is attached: the connection method is
 * defined by the overridden mount()/unmount() in descendants (SD_SPI / SD_MMC).
 * All file helpers below work identically for both transports.
 */
class SD_FS {
public:
    virtual ~SD_FS();

    // --- Connection interface (implemented by descendants) ---
    virtual esp_err_t mount(void)   = 0;
    virtual esp_err_t unmount(void);

    bool        is_mounted(void)  const { return _mounted; }
    const char* mount_point(void) const { return _mount_point; }

    // --- File functionality (shared by SPI and SDMMC) ---
    /// Logs every entry of a directory with its size.
    void list_files(const char *path = MOUNT_POINT);
    /// Full paths of directory entries, optionally filtered by extension, sorted by name.
    std::vector<std::string> get_file_list(const char *path,
                                           const char *extension_filter = nullptr,
                                           bool sort = true);
    /// Reads the whole file into a string.
    bool read_file (const char* path, std::string& out);
    /// Creates/overwrites a file with the given content.
    bool write_file(const char* path, const std::string& data);
    /// Reads a text file line by line (CR/LF stripped).
    bool read_lines(const char* path, std::vector<std::string>& lines);
    bool file_exists(const char* path);
    /// Reads up to buf_size bytes; out_size receives the actual count.
    bool read_bin  (const char* path, uint8_t* buf, size_t buf_size, size_t& out_size);

    sdmmc_card_t* card() const { return _card; }

protected:
    SD_FS() = default;

    static bool has_extension(const std::string& filename, const char* ext);
    static esp_vfs_fat_sdmmc_mount_config_t default_mount_config();

    sdmmc_card_t* _card        = nullptr;
    bool          _mounted     = false;
    const char*   _mount_point = MOUNT_POINT;
};
