#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_st7701.h"

static const char *TAG = "minimal_lcd";

#define LCD_PIN_NUM_PWM  24
#define LCD_PWM_CHANNEL  LEDC_CHANNEL_0
#define LCD_H_RES        480
#define LCD_V_RES        800

void lcd_pwm_init(void) {
    ledc_channel_config_t ledc_channel = {
        .gpio_num   = LCD_PIN_NUM_PWM,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LCD_PWM_CHANNEL,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = LEDC_TIMER_0,
        .duty       = 0,
        .hpoint     = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,  // <-- правильный enum тип
        .flags      = {},
    };
    ledc_channel_config(&ledc_channel);

    ledc_timer_config_t ledc_timer = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num       = LEDC_TIMER_0,
        .freq_hz         = 5000,
        .clk_cfg         = LEDC_AUTO_CLK,
        .deconfigure     = false,
    };
    ledc_timer_config(&ledc_timer);
}

void lcd_backlight_on(void) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LCD_PWM_CHANNEL, 1023);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LCD_PWM_CHANNEL);
}
/*
extern "C" void app_main(void) {
    ESP_LOGI(TAG, "=== TEST START ===");
    
    // Тест 1: Просто мигаем встроенным LED (если есть) или выводим логи
    for (int i = 0; i < 5; i++) {
        ESP_LOGI(TAG, "Test loop %d", i);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    
    ESP_LOGI(TAG, "=== TEST END ===");
    
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "App start. Waiting for power to stabilize...");
    vTaskDelay(pdMS_TO_TICKS(200)); // Даем дисплею время на стабилизацию питания

    ESP_LOGI(TAG, "Step 1: Init PWM...");
    lcd_pwm_init();
    ESP_LOGI(TAG, "Step 1 OK.");

    ESP_LOGI(TAG, "Step 2: Create DSI bus...");
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id            = 0,
        .num_data_lanes    = 2,
        .phy_clk_src       = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 500, // <-- ВАЖНО: Верните 500! 800 может быть нестабильно для v1.3
        .flags             = {},
    };
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus));
    ESP_LOGI(TAG, "Step 2 OK.");

    ESP_LOGI(TAG, "Step 3: Create Panel IO...");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits    = 8,
        .lcd_param_bits  = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle));
    ESP_LOGI(TAG, "Step 3 OK.");

    ESP_LOGI(TAG, "Step 4: Create Panel...");

    // 3. DPI конфиг - СТРОГИЙ ПОРЯДОК ПОЛЕЙ!
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 35,
        .pixel_format       = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .in_color_format    = LCD_COLOR_FMT_RGB565,
        .out_color_format   = LCD_COLOR_FMT_RGB565,
        .num_fbs            = 1,
        .video_timing = {
            .h_size            = LCD_H_RES,
            .v_size            = LCD_V_RES,
            .hsync_pulse_width = 8,
            .hsync_back_porch  = 20,
            .hsync_front_porch = 20,
            .vsync_pulse_width = 4,
            .vsync_back_porch  = 8,
            .vsync_front_porch = 12,
        },
        .flags = { .use_dma2d = true },
    };

    // 4. Вендорский конфиг ST7701
    st7701_vendor_config_t vendor_config = {
        .init_cmds      = NULL,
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

    // 5. Общая конфигурация панели - СТРОГИЙ ПОРЯДОК!
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = GPIO_NUM_NC,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian    = LCD_RGB_DATA_ENDIAN_LITTLE,
        .bits_per_pixel = 16,
        .flags          = {},
        .vendor_config  = &vendor_config,
    };

    // 6. Создание панели
    esp_lcd_panel_handle_t panel_handle = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7701(io_handle, &panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));

    ESP_LOGI(TAG, "LCD initialized!");

    // 7. Фрейм-буфер
    size_t buffer_size = LCD_H_RES * LCD_V_RES * 2;
    uint16_t *frame_buffer = (uint16_t *)heap_caps_malloc(buffer_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!frame_buffer) {
        ESP_LOGE(TAG, "Failed to allocate frame buffer!");
        return;
    }

    for (int i = 0; i < LCD_H_RES * LCD_V_RES; i++) {
        frame_buffer[i] = 0x07E0;
    }

    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel_handle, 0, 0, LCD_H_RES, LCD_V_RES, frame_buffer));

    lcd_backlight_on();
    ESP_LOGI(TAG, "Display ON!");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}*/

#define HB_PIN GPIO_NUM_24

static void hb_init(void) {
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << HB_PIN,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&cfg);
    gpio_set_level(HB_PIN, 0);
}

static void hb_blink(int times, int ms) {
    for (int i = 0; i < times; i++) {
        gpio_set_level(HB_PIN, 1); vTaskDelay(pdMS_TO_TICKS(ms));
        gpio_set_level(HB_PIN, 0); vTaskDelay(pdMS_TO_TICKS(ms));
    }
}

void lcd_task(void *arg) {
    hb_init();
    hb_blink(3, 200);              // 3 коротких: таск стартовал
    ESP_LOGI(TAG, "=== STEP 1: Create DSI bus ===");

    esp_lcd_dsi_bus_handle_t mipi_dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = 2,
        .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 500,
        .flags = {},
    };
    esp_err_t ret = esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus);

    if (ret != ESP_OK) {
        hb_blink(10, 80);          // серия быстрых: ошибка создания шины
        while (1) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    gpio_set_level(HB_PIN, 1);     // ГОРИТ ПОСТОЯННО: шина создана, вызов вернулся!
    ESP_LOGI(TAG, "=== STEP 1 OK ===");

    vTaskDelay(pdMS_TO_TICKS(1500));

    // ШАГ 2: Panel IO
    ESP_LOGI(TAG, "=== STEP 2: Create Panel IO ===");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits    = 8,
        .lcd_param_bits  = 8,
    };
    
    ret = esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel IO creation failed: %s", esp_err_to_name(ret));
        while (1) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGI(TAG, "=== STEP 2 OK: Panel IO created ===");
    vTaskDelay(pdMS_TO_TICKS(500));

    // ШАГ 3: DPI конфиг
    ESP_LOGI(TAG, "=== STEP 3: Create DPI config ===");
    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 35,
        .pixel_format       = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .in_color_format    = LCD_COLOR_FMT_RGB565,
        .out_color_format   = LCD_COLOR_FMT_RGB565,
        .num_fbs            = 1,
        .video_timing = {
            .h_size            = LCD_H_RES,
            .v_size            = LCD_V_RES,
            .hsync_pulse_width = 8,
            .hsync_back_porch  = 20,
            .hsync_front_porch = 20,
            .vsync_pulse_width = 4,
            .vsync_back_porch  = 8,
            .vsync_front_porch = 12,
        },
        .flags = { .use_dma2d = true },
    };

    ESP_LOGI(TAG, "=== STEP 3 OK: DPI config created ===");
    vTaskDelay(pdMS_TO_TICKS(500));

    // ШАГ 4: Vendor config
    ESP_LOGI(TAG, "=== STEP 4: Create vendor config ===");
    st7701_vendor_config_t vendor_config = {
        .init_cmds      = NULL,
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
    ESP_LOGI(TAG, "=== STEP 4 OK: Vendor config created ===");
    vTaskDelay(pdMS_TO_TICKS(500));

    // ШАГ 5: Panel config
    ESP_LOGI(TAG, "=== STEP 5: Create panel config ===");
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = GPIO_NUM_NC,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian    = LCD_RGB_DATA_ENDIAN_LITTLE,
        .bits_per_pixel = 16,
        .flags          = {},
        .vendor_config  = &vendor_config,
    };
    ESP_LOGI(TAG, "=== STEP 5 OK: Panel config created ===");
    vTaskDelay(pdMS_TO_TICKS(500));

    // ШАГ 6: Создание панели
    ESP_LOGI(TAG, "=== STEP 6: Create ST7701 panel ===");
    esp_lcd_panel_handle_t panel_handle = NULL;
    ret = esp_lcd_new_panel_st7701(io_handle, &panel_config, &panel_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel creation failed: %s", esp_err_to_name(ret));
        while (1) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGI(TAG, "=== STEP 6 OK: Panel created ===");
    vTaskDelay(pdMS_TO_TICKS(500));

    // ШАГ 7: Инициализация панели
    ESP_LOGI(TAG, "=== STEP 7: Init panel ===");
    ret = esp_lcd_panel_init(panel_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel init failed: %s", esp_err_to_name(ret));
        while (1) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGI(TAG, "=== STEP 7 OK: Panel initialized ===");
    // ...
    ESP_LOGI(TAG, "=== ALL STEPS COMPLETED ===");
    //vTaskDelete(NULL);

    // В самом конце, после ALL STEPS:
    while (1) {                    // быстрое мигание forever: всё прошло до конца
        gpio_set_level(HB_PIN, 1); vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(HB_PIN, 0); vTaskDelay(pdMS_TO_TICKS(100));
    }
}


extern "C" void app_main(void) {
    ESP_LOGI(TAG, "app_main: spawn lcd_task with 8KB stack");
    xTaskCreatePinnedToCore(lcd_task, "lcd_task", 1024 * 32, NULL, 5, NULL, 0);
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
