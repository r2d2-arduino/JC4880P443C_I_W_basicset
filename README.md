# base_set — ESP32-P4 multimedia demo for JC4880P443C_I_W

Firmware for the Guition **JC4880P443C_I_W** board (ESP32-P4 + ESP32-C6 Wi-Fi
coprocessor) with a 4.3" **480x800 MIPI-DSI** display. The project is a base
set of self-contained C++ wrappers over ESP-IDF drivers (`libs/`) plus a set
of demo modes (`main/test_helper.*`) exercising display, camera, audio,
SD card and Wi-Fi.

## Hardware

| Block        | Part / interface                                        |
|--------------|---------------------------------------------------------|
| MCU          | ESP32-P4 (RISC-V, PSRAM)                                |
| Display      | ST7701, 480x800, MIPI-DSI (2 lanes), RGB565/666/888      |
| Touch        | GT911, capacitive, shared I2C bus                       |
| Camera       | OV02C10, MIPI-CSI, 1288x728 RAW10 @ 30 fps               |
| Audio        | ES8311 codec + NS4150 amplifier, I2S                    |
| Storage      | microSD, native 4-bit SDIO (SDMMC slot 0)               |
| Wi-Fi        | ESP32-C6 over SDIO (esp_hosted / esp_wifi_remote)       |

## Features

- **Graphics** — `GFX_FB` CPU framebuffer with pixels, rectangles, lines,
  ellipses, bitmap fonts and images; software rotation; cache-correct
  flush to the DSI panel (`ST7701_MPI_FB::show()`).
- **JPEG** — hardware JPEG decode on the P4 engine with PPA-accelerated
  fit/fill/stretch/center placement, rotation and letterbox; MJPEG and
  AVI (MJPEG) playback from memory or SD card with a prefetch pipeline;
  hardware RGB565 → JPEG encoding for snapshots.
- **Camera** — zero-copy V4L2 capture (`VideoCapture`), hardware preview
  scaling via PPA SRM (`PpaScaler`), hardware ISP white balance,
  software fallbacks (`PreviewScaler`, `PreviewConverter`).
- **Audio** — MP3 (minimp3) and WAV playback through `esp_codec_dev`,
  per-track sample-rate reconfiguration, hardware volume, pause/stop.
- **SD card** — FAT filesystem over SDMMC (or SPI on legacy boards) with
  file listing/filtering and read/write helpers.
- **Wi-Fi / broker** — `BrokerClientP4`: STA link over the C6 RPC transport,
  request/response TCP exchange and a persistent subscription task with
  push updates; JSON sensor-value parsing.
- **Shared I2C** — single bus owner (`I2CBus`) adopted by touch, codec and
  camera SCCB, per-device clock speeds.

## Repository layout

```
libs/            reusable C++ wrappers (see per-directory READMEs)
  audio/         audio playback pipeline (AudioPlayer, decoders, codec I2C)
  camera/        capture and preview scaling (VideoCapture, PpaScaler, ...)
  sdcard/        SD filesystem (SD_FS base, SD_MMC, SD_SPI)
main/            app_main + demo modes (test_helper)
components/      local ov02c10 sensor driver (esp_cam_sensor framework)
fonts/           bitmap fonts for GFX_FB
images/          built-in demo images
5-Schematic/     board schematic
```

## Building

Requires **ESP-IDF v5.5.x** (developed against v5.5.5). Managed components
(`esp_lcd_st7701`, `esp_lcd_touch_gt911`, `esp_jpeg`, `esp_codec_dev`,
`esp_video`, `esp_wifi_remote`, `esp_hosted`) are fetched by the IDF
component manager; versions are pinned in `dependencies.lock`.

```
idf.py set-target esp32p4
idf.py build
idf.py flash monitor
```

Wi-Fi credentials and the broker port are set in `libs/Config.h`.

## Demo modes

`app_main` in `main/main.cpp` brings up the display, I2C and SD card.
Uncomment the desired mode in `app_main` (implementations live in
`main/test_helper.cpp`):

| Mode            | What it does                                          |
|-----------------|-------------------------------------------------------|
| `test::text`    | bitmap-font text rendering                            |
| `test::draw`    | primitives benchmark (pixels, rects, lines, ellipses) |
| `test::touch`   | GT911 touch input                                     |
| `test::gallery` | JPEG image gallery from `/sdcard/jpeg`                |
| `test::video`   | AVI/MJPEG video playback from SD                      |
| `test::camera`  | OV02C10 live preview; with an SD pointer it also saves one JPEG snapshot to `/sdcard/photos` |

Audio playback (`audio_task`) and the broker request example (`ret_test`)
are likewise enabled from `app_main`.
