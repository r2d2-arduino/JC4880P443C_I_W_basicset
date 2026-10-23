#include "ST7701_MPI.h"


ST7701_MPI::ST7701_MPI( uint8_t bits_per_pixel, Rotation rotation ){
    ESP_LOGI(TAG, "=== Start ST7701 ===");

    // Поддерживаем только 16 / 18 / 24 бит (кратные байтам форматы)
    if (bits_per_pixel != 16 && bits_per_pixel != 18 && bits_per_pixel != 24) {
        ESP_LOGE(TAG, "Unsupported bits_per_pixel=%d, falling back to 16", bits_per_pixel);
        bits_per_pixel = 16;
    }
    this->bits_per_pixel = bits_per_pixel;
    this->rotation = rotation;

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

    lcd_rgb_element_order_t bgr = LCD_RGB_ELEMENT_ORDER_BGR;
    if (bits_per_pixel == 16){
        bgr = LCD_RGB_ELEMENT_ORDER_RGB;
    }

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST_GPIO,      // GPIO5, как BSP_LCD_RST в демо
        .rgb_ele_order  = bgr,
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
    }

    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));


    backlight_init();
    backlight_set(100);
}

esp_err_t ST7701_MPI::i2c_init(void)
{
    //I2C was initialized before 
    if (i2c_initialized) {
        return ESP_OK;
    }

    i2c_master_bus_config_t i2c_bus_conf = {
        .i2c_port = TOUCH_I2C_PORT,
        .sda_io_num = TOUCH_I2C_SDA,
        .scl_io_num = TOUCH_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_conf, &i2c_bus));

    i2c_initialized = true;

    return ESP_OK;
}

esp_err_t ST7701_MPI::i2c_deinit(void)
{
    if (i2c_initialized && i2c_bus) {
        ESP_ERROR_CHECK(i2c_del_master_bus(i2c_bus));
        i2c_initialized = false;
    }
    return ESP_OK;
}

bool ST7701_MPI::init_touch(void)
{
    // Initilize I2C
    ESP_ERROR_CHECK(i2c_init());

    // Initialize touch
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_H_RES,
        .y_max = LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC, // Shared with LCD reset
        .int_gpio_num = GPIO_NUM_NC,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy  = (rotation == Rotation::DEGREE_90  or rotation == Rotation::DEGREE_270),
            .mirror_x = (rotation == Rotation::DEGREE_90  or rotation == Rotation::DEGREE_180),
            .mirror_y = (rotation == Rotation::DEGREE_180 or rotation == Rotation::DEGREE_270),
        },
    };

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = {                                                   
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, 
        .control_phase_bytes = 1,
        .dc_bit_offset = 0,
        .lcd_cmd_bits = 16,
        .flags = 
        { 
            .disable_control_phase = 1,
        },
        .scl_speed_hz = 400000,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus, &tp_io_config, &tp_io_handle));
    esp_err_t touch_res = esp_lcd_touch_new_i2c_gt911(tp_io_handle, &tp_cfg, &touch_handle);

    return (touch_res == ESP_OK);
}