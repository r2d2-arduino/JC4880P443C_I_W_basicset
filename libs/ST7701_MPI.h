#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_ldo_regulator.h"          // питание MIPI D-PHY
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_st7701.h"
#include "esp_cache.h"
#include "driver/i2c_master.h"
#include "esp_lcd_touch_gt911.h"

#define LCD_BACKLIGHT_GPIO  GPIO_NUM_23
#define LCD_RST_GPIO        GPIO_NUM_5
#define LCD_H_RES           480
#define LCD_V_RES           800

#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

#define TOUCH_I2C_SDA   GPIO_NUM_7    // net RTC_DAT/SDA1
#define TOUCH_I2C_SCL   GPIO_NUM_8    // net RTC_CLK/SCL1
#define TOUCH_RST_GPIO  GPIO_NUM_22
#define TOUCH_INT_GPIO  GPIO_NUM_21

// Эксперимент: временно «одолжить» свободный пин под линию INT тачскрина
// (для проверки гипотезы о неверном/подвешенном GPIO21 на этом модуле).
// Вернуть GPIO_NUM_NC, чтобы использовать штатный TOUCH_INT_GPIO.
#ifndef TOUCH_INT_ALT_GPIO
#define TOUCH_INT_ALT_GPIO GPIO_NUM_NC
#endif

static const st7701_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x13}, 5, 0},
    {0xEF, (uint8_t []){0x08}, 1, 0},
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x10}, 5, 0},
    {0xC0, (uint8_t []){0x63, 0x00}, 2, 0},
    {0xC1, (uint8_t []){0x0D, 0x02}, 2, 0},
    {0xC2, (uint8_t []){0x10, 0x08}, 2, 0},
    {0xCC, (uint8_t []){0x10}, 1, 0},

    {0xB0, (uint8_t []){0x80, 0x09, 0x53, 0x0C, 0xD0, 0x07, 0x0C, 0x09, 0x09, 0x28, 0x06, 0xD4, 0x13, 0x69, 0x2B, 0x71}, 16, 0},
    {0xB1, (uint8_t []){0x80, 0x94, 0x5A, 0x10, 0xD3, 0x06, 0x0A, 0x08, 0x08, 0x25, 0x03, 0xD3, 0x12, 0x66, 0x6A, 0x0D}, 16, 0},
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x11}, 5, 0},

    {0xB0, (uint8_t []){0x5D}, 1, 0},
    {0xB1, (uint8_t []){0x58}, 1, 0},
    {0xB2, (uint8_t []){0x87}, 1, 0},
    {0xB3, (uint8_t []){0x80}, 1, 0},
    {0xB5, (uint8_t []){0x4E}, 1, 0},
    {0xB7, (uint8_t []){0x85}, 1, 0},
    {0xB8, (uint8_t []){0x21}, 1, 0},
    {0xB9, (uint8_t []){0x10, 0x1F}, 2, 0},
    {0xBB, (uint8_t []){0x03}, 1,0},
    {0xBC, (uint8_t []){0x00}, 1,0},

    {0xC1, (uint8_t []){0x78}, 1, 0},
    {0xC2, (uint8_t []){0x78}, 1, 0},
    {0xD0, (uint8_t []){0x88}, 1, 0},

    {0xE0, (uint8_t []){0x00, 0x3A, 0x02}, 3, 0},
    {0xE1, (uint8_t []){0x04, 0xA0, 0x00, 0xA0, 0x05,0xA0, 0x00, 0xA0, 0x00, 0x40, 0x40}, 11, 0},
    {0xE2, (uint8_t []){0x30, 0x00, 0x40, 0x40, 0x32, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00}, 13, 0},
    {0xE3, (uint8_t []){0x00, 0x00, 0x33, 0x33}, 4, 0},
    {0xE4, (uint8_t []){0x44, 0x44}, 2, 0},
    {0xE5, (uint8_t []){0x09, 0x2E, 0xA0, 0xA0, 0x0B, 0x30, 0xA0, 0xA0, 0x05, 0x2A, 0xA0, 0xA0, 0x07, 0x2C, 0xA0, 0xA0}, 16, 0},
    {0xE6, (uint8_t []){0x00, 0x00, 0x33, 0x33}, 4, 0},
    {0xE7, (uint8_t []){0x44, 0x44}, 2, 0},
    {0xE8, (uint8_t []){0x08, 0x2D, 0xA0, 0xA0, 0x0A, 0x2F, 0xA0, 0xA0, 0x04, 0x29, 0xA0, 0xA0, 0x06, 0x2B, 0xA0, 0xA0}, 16, 0},

    {0xEB, (uint8_t []){0x00, 0x00, 0x4E, 0x4E, 0x00, 0x00, 0x00}, 7, 0},
    {0xEC, (uint8_t []){0x08, 0x01}, 2, 0},

    {0xED, (uint8_t []){0xB0, 0x2B, 0x98, 0xA4, 0x56, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xF7, 0x65, 0x4A, 0x89, 0xB2, 0x0B}, 16, 0},
    {0xEF, (uint8_t []){0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}, 6, 0},
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x00}, 5, 0},

    // COLMOD (0x3A) НЕ прошивается здесь статически!
    // Он отправляется из ST7701_MPI::init() в зависимости от bits_per_pixel:
    //   16 бит -> 0x55 (RGB565, 65K colors)
    //   18 бит -> 0x66 (RGB666, 262K colors)
    //   24 бит -> 0x77 (RGB888, 16M colors)
    {0x11, (uint8_t []){0x00}, 1, 120},
    {0x29, (uint8_t []){0x00}, 1, 20},

    /*{0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x12}, 5, 0},
    {0xD1, (uint8_t []){0x81}, 1, 0},
    {0xD2, (uint8_t []){0x08}, 1, 0},*/
};

class ST7701_MPI {
protected:
    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_io_handle_t io_handle = NULL;
    uint8_t bits_per_pixel = 16;

    i2c_master_bus_handle_t i2c_bus = nullptr;

public:
    static constexpr const char *TAG = "ST7701_MPI";

    ST7701_MPI( uint8_t bits_per_pixel = 16);

    void backlight_init(void);
    void backlight_set(int percent);
    void init();

    // Размер пикселя в БЭЙТАХ для текущего режима (2 для 16bpp, 3 для 18/24bpp)
    uint8_t bytes_per_pixel() const { return (bits_per_pixel == 16) ? 2 : 3; }
    esp_lcd_touch_handle_t  touch_handle = NULL;
    esp_lcd_panel_io_handle_t tp_io_handle = NULL;


    void test_fill();
    bool init_touch();
    // Чтение точек касания (обёртка над read_data/get_data). Возвращает true,
    // если есть хотя бы одна точка; *out_count заполняется числом точек.
    bool read_touch(esp_lcd_touch_point_data_t *points, uint8_t max_points, uint8_t *out_count);
    void touch_selftest(void);
};