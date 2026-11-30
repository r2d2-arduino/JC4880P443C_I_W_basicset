# sdcard — SD filesystem wrappers

FAT filesystem on an SD card with a transport-independent base class.
The card is mounted at `/sdcard` (VFS), so standard `fopen`/`fread` paths
work everywhere in the project.

## Files

| File        | Purpose                                                          |
|-------------|------------------------------------------------------------------|
| `SD_FS.*`   | abstract base: mount interface + shared file helpers             |
| `SD_MMC.*`  | native 4-bit SDIO via the SDMMC host (JC4880P443C, ESP32-P4)     |
| `SD_SPI.*`  | SPI-mode card (legacy JC3248W535 board)                          |

## Capabilities

- **SD_MMC** — SDMMC **slot 0** on the IOMUX pins (CLK 43, CMD 44,
  D0–D3 39–42), up to 40 MHz, 4-bit bus. Handles the card power rail:
  internal LDO channel 4 and the AO3401 power switch on GPIO45
  (power-cycle on mount). Slot 1 is reserved for the esp_hosted SDIO link
  to the C6 Wi-Fi coprocessor and must not be used for the card.
- **SD_SPI** — SDSPI on a configurable SPI host (default SPI3, so it does
  not clash with a QSPI display), DMA enabled.
- **File helpers** (identical for both transports):
  - `list_files()` — log a directory with sizes;
  - `get_file_list()` — full paths with case-insensitive extension filter
    and optional sorting;
  - `read_file()` / `write_file()` — whole-file string I/O;
  - `read_lines()` — text lines with CR/LF stripped;
  - `read_bin()` — bounded binary read;
  - `file_exists()`.
- No auto-format on mount failure (`format_if_mount_failed = false`).

## Usage

```cpp
#include "libs/sdcard/SD_MMC.h"

SD_MMC sd;                       // default Config matches JC4880P443C
if (sd.mount() == ESP_OK) {
    auto jpgs = sd.get_file_list("/sdcard/jpeg", ".jpg");
    std::string data;
    sd.read_file("/sdcard/config.txt", data);
}
```

Code written against the base class (`SD_FS*`) works with either transport.
