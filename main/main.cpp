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

static const char *TAG = "minimal_lcd";

#define LCD_BACKLIGHT_GPIO  GPIO_NUM_23
#define LCD_RST_GPIO        GPIO_NUM_5
#define LCD_H_RES           480
#define LCD_V_RES           800

// LDO_VO3 -> VDD_MIPI_DPHY (СЕКРЕТНЫЙ ИНГРЕДИЕНТ ИЗ ДЕМО)
#define MIPI_DSI_PHY_PWR_LDO_CHAN       3
#define MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV 2500

static void backlight_init(void) {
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

static void backlight_set(int percent) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (1023 * percent) / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "STEP 0: power up MIPI D-PHY via LDO%d", MIPI_DSI_PHY_PWR_LDO_CHAN);
    esp_ldo_channel_handle_t ldo_mipi = NULL;
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id    = MIPI_DSI_PHY_PWR_LDO_CHAN,      // 3 -> LDO_VO3 -> VDD_MIPI_DPHY
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV, // 2500
    };
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &ldo_mipi));

    ESP_LOGI(TAG, "STEP 1: create DSI bus (1000 Mbps)");
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id             = 0,
        .num_data_lanes     = 2,
        .phy_clk_src        = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 1000,   // как в BSP демо
        .flags              = {},
    };
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus));

    ESP_LOGI(TAG, "STEP 2: panel IO (DBI)");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits    = 8,
        .lcd_param_bits  = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle));

    ESP_LOGI(TAG, "STEP 3: DPI config (480x800 @ ~60Hz)");
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 30,   // 30 MHz для 480x800
        .pixel_format       = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs            = 1,
        .video_timing = {
            .h_size            = LCD_H_RES,   // 480
            .v_size            = LCD_V_RES,   // 800
            .hsync_pulse_width = 40,
            .hsync_back_porch  = 40,
            .hsync_front_porch = 40,
            .vsync_pulse_width = 8,
            .vsync_back_porch  = 20,
            .vsync_front_porch = 20,
        },
        .flags = { .use_dma2d = true },
    };

    ESP_LOGI(TAG, "STEP 3.5: manual panel reset on GPIO5");
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << LCD_RST_GPIO,
        .mode         = GPIO_MODE_OUTPUT,
    };
    gpio_config(&rst_cfg);
    gpio_set_level(LCD_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(LCD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(120));   // панель выходит из reset

    ESP_LOGI(TAG, "STEP 4: ST7701 panel");
    st7701_vendor_config_t vendor_config = {
        .init_cmds      = NULL,   // дефолтная инициализация из драйвера
        .init_cmds_size = 0,
        .mipi_config = {
            .dsi_bus    = mipi_dsi_bus,
            .dpi_config = &dpi_config,
        },
        .flags = {
            .use_mipi_interface = 1,
            .mirror_by_cmd      = 0,
            .auto_del_panel_io  = 1,
        },
    };
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST_GPIO,   // GPIO5!
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian    = LCD_RGB_DATA_ENDIAN_LITTLE,
        .bits_per_pixel = 16,        
        .flags          = {},
        .vendor_config  = &vendor_config,
    };
    esp_lcd_panel_handle_t panel_handle = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7701(io_handle, &panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));
    ESP_LOGI(TAG, "STEP 4 OK: panel initialized");

    ESP_LOGI(TAG, "STEP 5: framebuffer via draw_bitmap");
    size_t buffer_size = LCD_H_RES * LCD_V_RES * sizeof(uint16_t);
    uint16_t *frame_buffer = (uint16_t *)heap_caps_malloc(buffer_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!frame_buffer) {
        ESP_LOGE(TAG, "Failed to allocate frame buffer, size=%d", buffer_size);
        return;
    }
    ESP_LOGI(TAG, "frame_buffer=%p, size=%d", frame_buffer, buffer_size);

    // Зелёный цвет RGB565
    for (int i = 0; i < LCD_H_RES * LCD_V_RES; i++) {
        frame_buffer[i] = 0x07E0;
    }

    // Выводим через универсальный API
    esp_err_t ret = esp_lcd_panel_draw_bitmap(panel_handle, 0, 0, LCD_H_RES, LCD_V_RES, frame_buffer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap failed: %s", esp_err_to_name(ret));
    }

    ESP_LOGI(TAG, "STEP 6: backlight ON");
    backlight_init();
    backlight_set(100);

    ESP_LOGI(TAG, "=== DISPLAY SHOULD BE GREEN ===");
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}