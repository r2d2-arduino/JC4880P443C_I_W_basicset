#include "test_helper.h"

// Подключаем заголовки, необходимые для реализации функций
#include <cstdio>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "../fonts/LibreBodoni_Bold_40pt.h"

// Если esp_lcd_touch используется внутри test_touch, убедитесь, что он подключен:
#include "../libs/jpeg_helper.h"

namespace test {

    void text(ST7701_MPI_FB<16>& tft) {
        const char* text = "Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod tempor incididunt ut labore et dolore magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris nisi ut aliquip ex ea commodo consequat. Duis aute irure dolor in reprehenderit in voluptate velit esse cillum dolore eu fugiat nulla pariatur. Excepteur sint occaecat cupidatat non proident, sunt in culpa qui officia deserunt mollit anim id est laborum.";
        tft.draw_text(0, 0, text, tft.get_color(Colors::YELLOW), LibreBodoni_Bold_40pt);
    }

    void draw(ST7701_MPI_FB<16>& tft) {
        uint16_t SCREEN_WIDTH  = tft.screen_width;
        uint16_t SCREEN_HEIGHT = tft.screen_height;
        
        tft.fill_screen(tft.get_color(Colors::BLACK));
        tft.draw_ellipse(SCREEN_WIDTH >> 1, SCREEN_HEIGHT >> 1,
                        (SCREEN_WIDTH >> 1) - 2, (SCREEN_WIDTH >> 1) - 2,
                        tft.get_color(Colors::BLUE), 2);
        tft.fill_ellipse(SCREEN_WIDTH >> 2, SCREEN_HEIGHT - (SCREEN_HEIGHT >> 2) + 16,
                        SCREEN_WIDTH >> 2, SCREEN_WIDTH >> 2,
                        tft.get_color(Colors::YELLOW));
        tft.draw_rect(10, 10, (SCREEN_WIDTH >> 1) - 20, SCREEN_HEIGHT >> 2,
                    tft.get_color(Colors::RED), 2);
        tft.fill_rect(10, (uint16_t)(SCREEN_HEIGHT / 3), (SCREEN_WIDTH >> 1) - 20, SCREEN_HEIGHT >> 2,
                    tft.get_color(Colors::MAGENTA));
        
        uint16_t line_steps = SCREEN_HEIGHT / 8;
        for (uint16_t y = 0; y <= line_steps; y++) {
            tft.draw_line(0, 0, SCREEN_WIDTH - 1, y * 8, tft.get_color(Colors::GREEN));
        }
    }

    void touch(ST7701_MPI_FB<16>& tft, i2c_master_bus_handle_t i2c_handle) {
        bool has_toush = tft.init_touch(i2c_handle);
        bool was_touched = false;
        
        while (has_toush) {
            esp_lcd_touch_read_data(tft.touch_handle);
            esp_lcd_touch_point_data_t points[1] = {};
            uint8_t touch_cnt = 0;
            esp_lcd_touch_get_data(tft.touch_handle, points, &touch_cnt, 1);
            
            bool is_touched = (touch_cnt > 0);
            char touch_str_buf[256];
            
            if (is_touched && !was_touched) {
                std::snprintf(touch_str_buf, sizeof(touch_str_buf), "X = %d  Y = %d", points[0].x, points[0].y);
                const char* touch_str = touch_str_buf;

                ESP_LOGI( "TOUCH_DBG", "X=%u Y=%u ", points[0].x, points[0].y );
                
                tft.fill_screen(tft.get_color(Colors::BLACK));
                tft.draw_text(10, 100, touch_str, tft.get_color(Colors::YELLOW), LibreBodoni_Bold_40pt);
                tft.show();
            }
            was_touched = is_touched;
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }

    void gallery(ST7701_MPI_FB<16>& tft, SD_MMC& sd){
        if (!init_jpeg_display()) {
            ESP_LOGE("MAIN", "Критическая ошибка: не удалось выделить буферы для JPEG");
            return;
        }

        std::vector<std::string> jpg_files = sd.get_file_list("/sdcard/jpeg", ".jpg", true);
        ESP_LOGI("MAIN", "Найдено %u JPEG-файлов", (unsigned)jpg_files.size());

        if (jpg_files.empty()) {
            ESP_LOGW("MAIN", "Нет JPG-файлов в /sdcard/jpeg");
            return;
        }

        // 5. Выделяем ОДИН буфер для чтения JPEG-файлов (переиспользуем для всех картинок)
        uint8_t *jpeg_file_buffer = (uint8_t *)heap_caps_malloc(
            MAX_JPEG_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!jpeg_file_buffer) {
            ESP_LOGE("MAIN", "Не удалось выделить буфер для чтения файлов");
            return;
        }

        // 6. Слайд-шоу: показываем все картинки по очереди
        for (const auto& filepath : jpg_files) {
            ESP_LOGI("MAIN", "=== Показываю: %s ===", filepath.c_str());

            // Читаем файл в буфер
            size_t file_size = 0;
            if (!sd.read_bin(filepath.c_str(), jpeg_file_buffer, MAX_JPEG_SIZE, file_size)) {
                ESP_LOGE("MAIN", "Не удалось прочитать: %s", filepath.c_str());
                continue;
            }

            // Декодируем и показываем
            uint64_t start_time = esp_timer_get_time();
            show_jpeg_data(jpeg_file_buffer, file_size, tft);
            uint64_t elapsed_us = esp_timer_get_time() - start_time;

            ESP_LOGI("MAIN", "Общее время (чтение + показ): %.1f ms", elapsed_us / 1000.0f);

            // Пауза между картинками
            vTaskDelay(pdMS_TO_TICKS(2000));
        }

        // Освобождаем буфер
        heap_caps_free(jpeg_file_buffer);
    }
}