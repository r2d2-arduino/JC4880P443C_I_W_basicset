#include "ST7701_MPI.h"


ST7701_MPI::ST7701_MPI( uint8_t bits_per_pixel ){
    ESP_LOGI(TAG, "=== Start ST7701 ===");

    // Поддерживаем только 16 / 18 / 24 бит (кратные байтам форматы)
    if (bits_per_pixel != 16 && bits_per_pixel != 18 && bits_per_pixel != 24) {
        ESP_LOGE(TAG, "Unsupported bits_per_pixel=%d, falling back to 16", bits_per_pixel);
        bits_per_pixel = 16;
    }
    this->bits_per_pixel = bits_per_pixel;

    this->init();
}

void ST7701_MPI::backlight_init(void) {
    ledc_timer_config_t timer = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num       = LEDC_TIMER_0,
        .freq_hz         = 5000,
        .clk_cfg         = LEDC_AUTO_CLK,
        .deconfigure     = false,
    };
    ledc_timer_config(&timer);
    ledc_channel_config_t ch = {
        .gpio_num   = LCD_BACKLIGHT_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LEDC_CHANNEL_0,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = LEDC_TIMER_0,
        .duty       = 0,
        .hpoint     = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
        .flags      = {},
    };
    ledc_channel_config(&ch);
}


void ST7701_MPI::backlight_set(int percent) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (1023 * percent) / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void ST7701_MPI::init(){
    ESP_LOGI(TAG, "STEP 0: LDO3 for D-PHY");
    esp_ldo_channel_handle_t ldo_mipi = NULL;
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id    = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &ldo_mipi));

    ESP_LOGI(TAG, "STEP 1: DSI bus 750 Mbps (как в демо!)");
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id             = 0,
        .num_data_lanes     = 2,
        .phy_clk_src        = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 750,      // <-- хардкод из bsp_display_new_with_handles
        .flags              = {},
    };
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus));

    ESP_LOGI(TAG, "STEP 2: DBI IO");
    
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits    = 8,
        .lcd_param_bits  = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle));

    ESP_LOGI(TAG, "STEP 3: DPI (%d bpp)", bits_per_pixel);

    // ВАЖНО: формат пикселей DPI-контроллера должен СООТВЕТСТВОВАТЬ bits_per_pixel.
    // «Поплывшие» полосы в 18/24-битном режиме — это ровно тот случай, когда
    // panel_config.bits_per_pixel = 18/24 (драйвер ждёт 3 байта на пиксель),
    // а pixel_format остался RGB565 (DPI читает из framebuffer 2 байта на пиксель).
    lcd_color_rgb_pixel_format_t pix_fmt;
    switch (bits_per_pixel) {
        case 16:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB565; break; // 2 байта/пиксель
        case 18:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB888; break; // 3 байта/пиксель (RGB666)
        default:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB888; break; // 24 бит: тоже 3 байта/пиксель
    }

    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 28,
        .pixel_format       = pix_fmt,
        .num_fbs            = 1,   // в демо: CONFIG_BSP_LCD_DPI_BUFFER_NUMS
        .video_timing = {
            .h_size            = LCD_H_RES,
            .v_size            = LCD_V_RES,
            .hsync_pulse_width = 12,
            .hsync_back_porch  = 42,
            .hsync_front_porch = 42,
            .vsync_pulse_width = 2,
            .vsync_back_porch  = 8,
            .vsync_front_porch = 166,
        },
        .flags = { .use_dma2d = true },
    };

    ESP_LOGI(TAG, "STEP 4: panel");
    st7701_vendor_config_t vendor_config = {
        .init_cmds      = lcd_init_cmds,
        .init_cmds_size = (uint16_t)(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0])),
        .mipi_config = {
            .dsi_bus    = mipi_dsi_bus,
            .dpi_config = &dpi_config,
        },
        .flags = {
            .use_mipi_interface = 1,
        },
    };
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST_GPIO,      // GPIO5, как BSP_LCD_RST в демо
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = bits_per_pixel,
        .vendor_config  = &vendor_config,    // data_endian НЕ трогаем, как в демо
    };
    
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7701(io_handle, &panel_config, &panel_handle));

    ESP_LOGI(TAG, "STEP 5: reset -> init");
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));   // явно, как в демо

    // COLMOD (0x3A) — переключение глубины цвета самой панели ST7701.
    // Должен быть согласован с pixel_format DPI-контроллера и bits_per_pixel:
    //   0x55 = RGB565 (16 бит), 0x66 = RGB666 (18 бит), 0x77 = RGB888 (24 бит).
    // Драйвер esp_lcd_st7701 сам COLMOD не шлёт, поэтому делаем это здесь,
    // до команды Sleep Out (0x11) из списка инициализации.
    {
        uint8_t colmod;
        switch (bits_per_pixel) {
            case 16:  colmod = 0x55; break;
            case 18:  colmod = 0x66; break;
            default:  colmod = 0x77; break;
        }
        ESP_LOGI(TAG, "SET COLMOD 0x3A = 0x%02X (%d bpp)", colmod, bits_per_pixel);
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(io_handle, 0x3A, &colmod, 1));

        uint8_t bgr = 0x08;
        if (bits_per_pixel == 16){
            bgr = 0x00;
        } 
        ESP_LOGI(TAG, "SET BGR 0x36 = 0x%02X ", bgr);
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(io_handle, 0x36, &bgr, 1));
    }

    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));


    backlight_init();
    backlight_set(100);
}

void ST7701_MPI::test_fill(){
    ESP_LOGI(TAG, "STEP 6: framebuffer + msync");
    const uint8_t bpp = bytes_per_pixel();   // 2 для RGB565, 3 для RGB666/RGB888
    void *fb = NULL;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel_handle, 1, &fb));

    for (int y = 0; y < LCD_V_RES; y++) {
        uint8_t r, g, b;
        switch ((y / 100) % 8) {
            case 0: r=255; g=0;   b=0;   break;  // красный
            case 1: r=0;   g=255; b=0;   break;  // зелёный
            case 2: r=0;   g=0;   b=255; break;  // синий
            case 3: r=255; g=255; b=0;   break;  // жёлтый
            case 4: r=255; g=0;   b=255; break;  // пурпурный
            case 5: r=0;   g=255; b=255; break;  // голубой
            case 6: r=255; g=255; b=255; break;  // белый
            default:r=0;   g=0;   b=0;   break;  // чёрный
        }
        uint8_t *row = (uint8_t *)fb + (size_t)y * LCD_H_RES * bpp;
        if (bpp == 2) {
            // RGB565: (R>>3)<<11 | (G>>2)<<5 | (B>>3), little-endian в памяти
            uint16_t c565 = ((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) | (uint16_t)(b >> 3);
            uint16_t *row16 = (uint16_t *)row;
            for (int x = 0; x < LCD_H_RES; x++) row16[x] = c565;
        } else {
            // RGB888/RGB666: байты R, G, B подряд (младшие биты при 666 отбрасываются панелью)
            for (int x = 0; x < LCD_H_RES; x++) {
                row[x * 3]     = r;
                row[x * 3 + 1] = g;
                row[x * 3 + 2] = b;
            }
        }
    }
    // CPU -> DMA: сбросить кэш в PSRAM. Без этого часть строк не доезжает!
    ESP_ERROR_CHECK(esp_cache_msync(fb, (size_t)LCD_H_RES * LCD_V_RES * bpp,
                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M));
}