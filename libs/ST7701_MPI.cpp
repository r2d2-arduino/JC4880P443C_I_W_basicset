#include "ST7701_MPI.h"


ST7701_MPI::ST7701_MPI( uint8_t bits_per_pixel ){
    ESP_LOGI(TAG, "=== Запуск теста AXS15231B ===");

    this->bits_per_pixel = bits_per_pixel;
    //uint8_t bytes_pp = (bits_per_pixel >= 18) ? 3 : 2;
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

    ESP_LOGI(TAG, "STEP 3: DPI = макрос 1.1.3 из демо (28 МГц, 42/12/42, 8/2/166)");
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 28,
        .pixel_format       = LCD_COLOR_PIXEL_FORMAT_RGB565,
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

    ESP_LOGI(TAG, "STEP 5: reset -> init (порядок демо), без disp_on_off");
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));   // явно, как в демо
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));


    backlight_init();
    backlight_set(100);
}

bool ST7701_MPI::set_rotation(Rotation rot) {    
    this->rotation = rot;

    uint8_t bgr = 0;

    if (rotation == Rotation::DEGREE_0)        memory_access_control(0, 1, 0, 0, bgr, 0);
    else if (rotation == Rotation::DEGREE_90)  memory_access_control(0, 0, 1, 0, bgr, 0);
    else if (rotation == Rotation::DEGREE_180) memory_access_control(1, 0, 0, 0, bgr, 0);
    else if (rotation == Rotation::DEGREE_270) memory_access_control(1, 1, 1, 0, bgr, 0);       

    return true;
}

void ST7701_MPI::memory_access_control(uint8_t my, uint8_t mx, uint8_t mv, uint8_t ml, 
        uint8_t bgr_val, uint8_t mh) {

    uint8_t data = 0;
    data |= (mh << 2);
    data |= (bgr_val << 3);
    data |= (ml << 4);
    data |= (mv << 5);
    data |= (mx << 6);
    data |= (my << 7);
    esp_lcd_panel_io_tx_param(io_handle, 0x36, &data, 1);
}

void ST7701_MPI::test_fill(){
    ESP_LOGI(TAG, "STEP 6: framebuffer + msync");
    void *fb = NULL;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel_handle, 1, &fb));
    uint16_t *screen = (uint16_t *)fb;
    for (int y = 0; y < LCD_V_RES; y++) {
        uint16_t color;
        switch ((y / 100) % 8) {
            case 0: color = 0xF800; break;  // красный
            case 1: color = 0x07E0; break;  // зелёный
            case 2: color = 0x001F; break;  // синий
            case 3: color = 0xFFE0; break;  // жёлтый
            case 4: color = 0xF81F; break;  // пурпурный
            case 5: color = 0x07FF; break;  // голубой
            case 6: color = 0xFFFF; break;  // белый
            default: color = 0x0000; break; // чёрный
        }
        for (int x = 0; x < LCD_H_RES; x++) {
            screen[y * LCD_H_RES + x] = color;
        }
    }
    // CPU -> DMA: сбросить кэш в PSRAM. Без этого часть строк не доезжает!
    ESP_ERROR_CHECK(esp_cache_msync(fb, LCD_H_RES * LCD_V_RES * sizeof(uint16_t),
                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M));
}