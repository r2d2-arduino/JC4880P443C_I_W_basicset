#include "ST7701_MPI.h"


ST7701_MPI::ST7701_MPI( uint8_t bits_per_pixel, Rotation rot ){
    ESP_LOGI(TAG, "=== Start ST7701 ===");

    // Only 16 / 18 / 24 bpp are supported (byte-aligned formats)
    if (bits_per_pixel != 16 && bits_per_pixel != 18 && bits_per_pixel != 24) {
        ESP_LOGE(TAG, "Unsupported bits_per_pixel=%d, falling back to 16", bits_per_pixel);
        bits_per_pixel = 16;
    }
    this->bits_per_pixel = bits_per_pixel;
    this->rotation = rot;

    this->init();
}

void ST7701_MPI::backlight_init(void) {
    // 5 kHz PWM, 10-bit resolution, on the backlight GPIO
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

    if (panel_handle) { ESP_LOGW(TAG, "already initialized, skip"); return; }

    // Step 0: enable the internal LDO that powers the MIPI D-PHY
    ESP_LOGI(TAG, "STEP 0: LDO3 for D-PHY");
    esp_ldo_channel_handle_t ldo_mipi = NULL;
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id    = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &ldo_mipi));

    // Step 1: DSI bus, 2 data lanes
    ESP_LOGI(TAG, "STEP 1: DSI bus 750 Mbps (as in the demo!)");
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id             = 0,
        .num_data_lanes     = 2,
        .phy_clk_src        = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 750,      // <-- hard-coded value from bsp_display_new_with_handles
        .flags              = {},
    };
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus));

    // Step 2: DBI command IO (used for the panel init sequence)
    ESP_LOGI(TAG, "STEP 2: DBI IO");

    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits    = 8,
        .lcd_param_bits  = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle));

    // Step 3: DPI video stream configuration
    ESP_LOGI(TAG, "STEP 3: DPI (%d bpp)", bits_per_pixel);

    // IMPORTANT: the DPI controller pixel format MUST match bits_per_pixel.
    // The "drifting" stripes in 18/24-bit mode happen exactly when
    // panel_config.bits_per_pixel = 18/24 (the driver expects 3 bytes per pixel)
    // while pixel_format stays RGB565 (DPI reads 2 bytes per pixel from the framebuffer).
    lcd_color_rgb_pixel_format_t pix_fmt;
    switch (bits_per_pixel) {
        case 16:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB565; break; // 2 bytes/pixel
        case 18:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB888; break; // 3 bytes/pixel (RGB666)
        default:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB888; break; // 24 bpp: also 3 bytes/pixel
    }

    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 28,
        .pixel_format       = pix_fmt,
        .num_fbs            = 1,   // as in the demo: CONFIG_BSP_LCD_DPI_BUFFER_NUMS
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

    // Step 4: create the ST7701 panel with the vendor init sequence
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
        .reset_gpio_num = LCD_RST_GPIO,      // GPIO5, same as BSP_LCD_RST in the demo
        .rgb_ele_order  = bgr,
        .bits_per_pixel = bits_per_pixel,
        .vendor_config  = &vendor_config,    // data_endian left untouched, as in the demo
    };

    ESP_ERROR_CHECK(esp_lcd_new_panel_st7701(io_handle, &panel_config, &panel_handle));

    // Step 5: hardware reset, COLMOD, then the init sequence
    ESP_LOGI(TAG, "STEP 5: reset -> init");
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));   // explicit reset, as in the demo

    // COLMOD (0x3A) — color depth of the ST7701 panel itself.
    // Must agree with the DPI controller pixel_format and bits_per_pixel:
    //   0x55 = RGB565 (16 bpp), 0x66 = RGB666 (18 bpp), 0x77 = RGB888 (24 bpp).
    // The esp_lcd_st7701 driver does not send COLMOD on its own, so we do it here,
    // before the Sleep Out (0x11) command from the init list.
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

bool ST7701_MPI::init_touch(i2c_master_bus_handle_t i2c_handle)
{
    // Initialize touch; axis swap/mirroring follow the software rotation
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

    // GT911 on the shared I2C bus: 16-bit register addresses, no control phase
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
    ESP_ERROR_CHECK( esp_lcd_new_panel_io_i2c(i2c_handle, &tp_io_config, &tp_io_handle) );
    esp_err_t touch_res = esp_lcd_touch_new_i2c_gt911(tp_io_handle, &tp_cfg, &touch_handle);

    return (touch_res == ESP_OK);
}
