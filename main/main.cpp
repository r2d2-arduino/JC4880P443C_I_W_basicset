#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "../libs/ST7701_MPI_FB.h"
#include "../libs/SD_MMC.h"

//#include "../images/mount480x800_16b.h"
#include "../images/mount480x800.h"

#include "test_helper.h"

#include "../fonts/LibreBodoni_Bold_24pt.h"

void touch(ST7701_MPI_FB<16>& tft) {
    bool has_toush = tft.init_touch();
    bool was_touched = false;

    // Отладка: раз в ~1 с печатаем сырые координаты из GT911.
    // Если при касании здесь появляются ненулевые X/Y, а на экране ничего не
    // меняется — проблема в отрисовке; если X/Y всегда 0 — в I2C/питании тач-части.
    int dbg_divider = 1000 / 30;  // цикл крутится каждые 30 мс

    while (has_toush) {
        esp_lcd_touch_read_data(tft.touch_handle);
        esp_lcd_touch_point_data_t points[5] = {};
        uint8_t touch_cnt = 0;
        esp_lcd_touch_get_data(tft.touch_handle, points, &touch_cnt, 5);

        if (--dbg_divider <= 0) {
            dbg_divider = 1000 / 30;
            // Читаем регистр статуса GT911 напрямую: после штатного read_data()
            // (который стробит INT и забирает данные) он должен быть сброшен в 0.
            // При касании драйвер обязан видеть здесь 0x8X (X = число точек).
            uint8_t status = 0xFF;
            esp_err_t st_err = esp_lcd_panel_io_rx_param(tft.tp_io_handle, 0x814E, &status, 1);
            ESP_LOGI("TOUCH_DBG", "cnt=%u x=%u y=%u reg814E=%s0x%02X", (unsigned)touch_cnt,
                     touch_cnt ? (unsigned)points[0].x : 0,
                     touch_cnt ? (unsigned)points[0].y : 0,
                     st_err == ESP_OK ? "" : "ERR ",
                     status);
        }
        
        bool is_touched = (touch_cnt > 0);
        char touch_str_buf[256];
        
        if (is_touched && !was_touched) {
            std::snprintf(touch_str_buf, sizeof(touch_str_buf), "X = %d  Y = %d", points[0].x, points[0].y);
            const char* touch_str = touch_str_buf;
            
            tft.fill_screen(tft.get_color(Colors::BLACK));
            tft.draw_text(10, 100, touch_str, tft.get_color(Colors::YELLOW), LibreBodoni_Bold_24pt);
            tft.show();
        }
        was_touched = is_touched;
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    ESP_LOGW("TOUCH", "Тачскрин НЕ инициализирован — цикл опроса пропускается.");
}

extern "C" void app_main(void) {
    ST7701_MPI_FB<16> tft(Rotation::DEGREE_0);
    //tft.init();
    tft.backlight_set(20);

    tft.fill_screen( tft.get_color(Colors::BLACK) );
    
    uint64_t start_time = esp_timer_get_time(); 

    
    //test::text(tft);
    test::draw(tft);
    //tft.draw_image(0, 0, 480, 800, mount480x800);
    
    uint64_t elapsed_us = esp_timer_get_time() - start_time;   
    float elapsed_ms = elapsed_us / 1000.0f;

    tft.show();
    //tft.test_fill();

    printf("Draw screen time: %.1f ms (%llu us)\n", elapsed_ms, elapsed_us);

    /*SD_MMC::Config p4_cfg;            // JC4880P443C (ESP32-P4)
    SD_MMC sd_p4(p4_cfg);

    SD_FS* fs = &sd_p4;               // работа через указатель на базовый класс
    if (fs->mount() == ESP_OK) {
        fs->list_files("/sdcard/jpeg");
        fs->unmount();
    }*/
    touch(tft);


    ESP_LOGI("MAIN", "=== END OF DRAWING ===");
    while (1) vTaskDelay(pdMS_TO_TICKS(1000));
}

// *** P4 FB 16 800x480 *** //
// show  0.7
// text 13.6
// draw 15.8
// imag 25.0

// *** P4 FB 18 800x480 *** //
// show 
// text 
// draw 
// imag 45.0