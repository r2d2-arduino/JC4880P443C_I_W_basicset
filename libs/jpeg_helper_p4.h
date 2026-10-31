#pragma once
#include <cstdio>
#include <cstring>
#include <vector>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "driver/jpeg_decode.h"  // <-- Аппаратный JPEG-декодер ESP32-P4
#include "ST7701_MPI_FB.h"

static const char* TAG = "JPEG_HW";

// Статические буферы и хэндл
static jpeg_decoder_handle_t g_decoder_handle = nullptr;
static uint8_t* g_persistent_decode_buffer = nullptr;
static size_t   g_persistent_buffer_size = 0;
static uint16_t* g_rotate_buffer = nullptr;

#define MAX_JPEG_SIZE (512 * 1024 * 2)
/**
 * @brief Инициализация аппаратного JPEG-декодера
 */
bool init_jpeg_display(ST7701_MPI_FB<16>& tft) {
    if (g_decoder_handle) {
        ESP_LOGW(TAG, "JPEG-декодер уже инициализирован");
        return true;
    }

    // Создаём движок декодера
    jpeg_decode_engine_cfg_t eng_cfg = {
        .intr_priority = 0,      // Дефолтный приоритет прерывания
        .timeout_ms = 100,       // Таймаут 100 мс (с запасом)
    };
    esp_err_t ret = jpeg_new_decoder_engine(&eng_cfg, &g_decoder_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось создать JPEG-декодер: %s", esp_err_to_name(ret));
        return false;
    }

    jpeg_decode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    g_persistent_decode_buffer = (uint8_t*)jpeg_alloc_decoder_mem(
        MAX_JPEG_SIZE, &mem_cfg, &g_persistent_buffer_size);
    
    if (!g_persistent_decode_buffer) {
        ESP_LOGE(TAG, "Не удалось выделить постоянный буфер");
        return false;
    }

    
    uint16_t fb_w = tft.phys_width;   // 480
    uint16_t fb_h = tft.phys_height;  // 800
    g_rotate_buffer = (uint16_t*)heap_caps_aligned_alloc(
        16, fb_w * fb_h * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);


    ESP_LOGI(TAG, "Аппаратный JPEG-декодер инициализирован");
    return true;
}

/**
 * @brief Освобождение ресурсов декодера
 */
void deinit_jpeg_display() {
    if (g_persistent_decode_buffer) {
        heap_caps_free(g_persistent_decode_buffer);
        g_persistent_decode_buffer = nullptr;
        g_persistent_buffer_size = 0;
    }
    if (g_decoder_handle) {
        jpeg_del_decoder_engine(g_decoder_handle);
        g_decoder_handle = nullptr;
    }
    if (g_rotate_buffer) {
        heap_caps_free(g_rotate_buffer);
        g_rotate_buffer = nullptr;
    }
}

/**
 * @brief Получение информации о JPEG-файле без декодирования
 */
static bool get_jpeg_info(const uint8_t* jpeg_data, size_t jpeg_size, 
                          jpeg_decode_picture_info_t* info) {
    if (!g_decoder_handle) {
        ESP_LOGE(TAG, "JPEG-декодер не инициализирован!");
        return false;
    }
    
    esp_err_t ret = jpeg_decoder_get_info(jpeg_data, jpeg_size, info);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось получить информацию о JPEG: %s", esp_err_to_name(ret));
        return false;
    }
    
    ESP_LOGI(TAG, "JPEG: %dx%d, sample: %d", info->width, info->height, info->sample_method);
    return true;
}

/**
 * @brief Выделение DMA-совместимой памяти для выходного буфера
 */
static uint8_t* allocate_output_buffer(size_t required_size, size_t* actual_size) {
    jpeg_decode_memory_alloc_cfg_t mem_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    
    void* ptr = jpeg_alloc_decoder_mem(required_size, &mem_cfg, actual_size);
    if (!ptr) {
        ESP_LOGE(TAG, "Не удалось выделить %u байт для выходного буфера", (unsigned)required_size);
        return nullptr;
    }
    
    ESP_LOGI(TAG, "Выделено %u байт (запрошено %u)", (unsigned)*actual_size, (unsigned)required_size);
    return (uint8_t*)ptr;
}

/**
 * @brief Поворот RGB565 изображения на 90° по часовой стрелке
 */
static void rotate_rgb565_90_cw(const uint16_t* src, int src_w, int src_h, 
                                 uint16_t* dst, int dst_w, int dst_h) {
    for (int y = 0; y < src_h; y++) {
        for (int x = 0; x < src_w; x++) {
            int dst_x = src_h - 1 - y;
            int dst_y = x;
            if (dst_x < dst_w && dst_y < dst_h) {
                dst[dst_y * dst_w + dst_x] = src[y * src_w + x];
            }
        }
    }
}

/**
 * @brief Масштабирование RGB565 изображения (nearest-neighbor для скорости)
 */
static void scale_rgb565(const uint16_t* src, int src_w, int src_h,
                         uint16_t* dst, int dst_w, int dst_h) {
    float x_ratio = (float)src_w / dst_w;
    float y_ratio = (float)src_h / dst_h;
    
    for (int y = 0; y < dst_h; y++) {
        int src_y = (int)(y * y_ratio);
        if (src_y >= src_h) src_y = src_h - 1;
        
        for (int x = 0; x < dst_w; x++) {
            int src_x = (int)(x * x_ratio);
            if (src_x >= src_w) src_x = src_w - 1;
            
            dst[y * dst_w + x] = src[src_y * src_w + src_x];
        }
    }
}

/**
 * @brief Декодирование и отображение одного JPEG-кадра
 */
static bool decode_and_show_frame(const uint8_t* jpeg_data, size_t jpeg_size,
                                   ST7701_MPI_FB<16>& tft,
                                   bool force_rotate = false) {
    if (!g_decoder_handle || !jpeg_data || jpeg_size == 0) {
        ESP_LOGE(TAG, "Некорректные входные данные");
        return false;
    }

    // 1. Получаем информацию о JPEG
    jpeg_decode_picture_info_t header_info;
    if (!get_jpeg_info(jpeg_data, jpeg_size, &header_info)) {
        return false;
    }

    uint16_t fb_w = tft.phys_width;   // 480
    uint16_t fb_h = tft.phys_height;  // 800

    // 2. Определяем, нужен ли поворот
    bool need_rotate = force_rotate || 
                       (header_info.width == fb_h && header_info.height == fb_w);
    
    uint16_t out_w = header_info.width;
    uint16_t out_h = header_info.height;
    
    if (need_rotate) {
        // После поворота размеры меняются местами
        out_w = header_info.height;
        out_h = header_info.width;
    }

    // 3. Вычисляем размер выходного буфера (с учётом padding для YUV420/422)
    // YUV420/422 требуют выравнивания до 16 пикселей
    uint16_t padded_w = (out_w + 15) & ~15;  // Округление вверх до 16
    uint16_t padded_h = (out_h + 15) & ~15;
    size_t required_size = padded_w * padded_h * 2;  // RGB565 = 2 байта на пиксель

    // 4. Выделяем DMA-совместимый буфер
    //size_t actual_size = 0;
    //uint8_t* decode_buffer = allocate_output_buffer(required_size, &actual_size);

    uint8_t* decode_buffer = g_persistent_decode_buffer;
    size_t actual_size = g_persistent_buffer_size;

    if (!decode_buffer) {
        return false;
    }

    // ЗАЩИТА: не переполняем персистентный буфер
    if (required_size > actual_size) {
        ESP_LOGE(TAG, "Изображение слишком большое: нужно %u байт, буфер %u байт",
                 (unsigned)required_size, (unsigned)actual_size);
        return false;
    }


    // 5. Настраиваем декодирование
    jpeg_decode_cfg_t decode_cfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,  // Для большинства дисплеев
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };

    // 6. Декодируем JPEG
    uint64_t t0 = esp_timer_get_time();
    uint32_t out_size = 0;
    esp_err_t ret = jpeg_decoder_process(g_decoder_handle, &decode_cfg, 
                                         jpeg_data, jpeg_size, 
                                         decode_buffer, actual_size, &out_size);
    
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ошибка декодирования: %s", esp_err_to_name(ret));
        heap_caps_free(decode_buffer);
        return false;
    }
    
    uint64_t decode_time = esp_timer_get_time() - t0;
    ESP_LOGI(TAG, "Декодирование: %.1f мс, выход: %u байт", 
             decode_time / 1000.0f, (unsigned)out_size);

    // 7. Получаем указатель на фреймбуфер дисплея
    uint16_t* fb = (uint16_t*)tft.get_framebuffer();
    
    // 8. Очищаем фреймбуфер
    memset(fb, 0, fb_w * fb_h * sizeof(uint16_t));

    // 9. Копируем декодированное изображение во фреймбуфер
    t0 = esp_timer_get_time();
    
    if (header_info.width == fb_w && header_info.height == fb_h && !need_rotate) {
        // Идеальное совпадение — просто копируем
        memcpy(fb, decode_buffer, fb_w * fb_h * sizeof(uint16_t));
        
    } else if (need_rotate) {
        // Поворот на 90°
        uint16_t* temp_buffer = g_rotate_buffer;

        if (temp_buffer) {
            rotate_rgb565_90_cw((uint16_t*)decode_buffer, 
                               header_info.width, header_info.height,
                               temp_buffer, fb_w, fb_h);
            
            // Центрируем, если размеры не совпадают
            int offset_x = (fb_w > out_w) ? (fb_w - out_w) / 2 : 0;
            int offset_y = (fb_h > out_h) ? (fb_h - out_h) / 2 : 0;
            
            for (int y = 0; y < out_h && (y + offset_y) < fb_h; y++) {
                uint16_t* src_row = temp_buffer + y * fb_w;
                uint16_t* dst_row = fb + (y + offset_y) * fb_w + offset_x;
                size_t copy_w = (out_w + offset_x <= fb_w) ? out_w : (fb_w - offset_x);
                if (copy_w > 0) {
                    memcpy(dst_row, src_row + offset_x, copy_w * sizeof(uint16_t));
                }
            }
        }
        
    } else if (header_info.width != fb_w || header_info.height != fb_h) {
        // Масштабирование + центрирование
        int offset_x = (fb_w > header_info.width) ? (fb_w - header_info.width) / 2 : 0;
        int offset_y = (fb_h > header_info.height) ? (fb_h - header_info.height) / 2 : 0;
        
        if (header_info.width <= fb_w && header_info.height <= fb_h) {
            // Изображение меньше — центрируем без масштабирования
            for (int y = 0; y < header_info.height && (y + offset_y) < fb_h; y++) {
                uint16_t* src_row = (uint16_t*)decode_buffer + y * header_info.width;
                uint16_t* dst_row = fb + (y + offset_y) * fb_w + offset_x;
                memcpy(dst_row, src_row, header_info.width * sizeof(uint16_t));
            }
        } else {
            // Изображение больше — масштабируем
            uint16_t* scaled_buffer = (uint16_t*)heap_caps_malloc(
                fb_w * fb_h * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (scaled_buffer) {
                scale_rgb565((uint16_t*)decode_buffer, 
                            header_info.width, header_info.height,
                            scaled_buffer, fb_w, fb_h);
                memcpy(fb, scaled_buffer, fb_w * fb_h * sizeof(uint16_t));
                heap_caps_free(scaled_buffer);
            }
        }
    }
    
    uint64_t process_time = esp_timer_get_time() - t0;
    ESP_LOGI(TAG, "Обработка: %.1f мс", process_time / 1000.0f);

    // 10. Сбрасываем кэш CPU в RAM для MIPI-DSI
    esp_cache_msync(fb, fb_w * fb_h * sizeof(uint16_t), ESP_CACHE_MSYNC_FLAG_DIR_C2M);

    // 12. Показываем на экране
    tft.show();
    return true;
}

// ============================================================================
// ПУБЛИЧНЫЙ API
// ============================================================================

/**
 * @brief Показ одного JPEG-файла из буфера памяти
 */
bool show_jpeg_data(const uint8_t* jpeg_data, size_t jpeg_size,
                    ST7701_MPI_FB<16>& tft, bool force_rotate = false) {
    return decode_and_show_frame(jpeg_data, jpeg_size, tft, force_rotate);
}

/**
 * @brief Проигрывание MJPEG-файла из буфера памяти
 */
size_t play_mjpeg_data(const uint8_t* mjpeg_data, size_t mjpeg_size,
                       ST7701_MPI_FB<16>& tft,
                       uint8_t fps = 10, size_t max_frames = 0, 
                       bool loop = false, bool force_rotate = false) {
    if (!mjpeg_data || mjpeg_size < 4) {
        ESP_LOGE(TAG, "Пустые или слишком маленькие данные");
        return 0;
    }

    const uint32_t frame_delay_ms = (fps > 0) ? (1000 / fps) : 0;
    size_t frames_shown = 0;
    size_t iteration = 0;

    do {
        size_t pos = 0;
        bool first_frame = true;

        while (pos + 4 < mjpeg_size) {
            // Ищем начало кадра: FF D8
            if (mjpeg_data[pos] != 0xFF || mjpeg_data[pos + 1] != 0xD8) {
                pos++;
                continue;
            }

            size_t frame_start = pos;

            // Ищем конец кадра: FF D9
            size_t frame_end = 0;
            for (size_t i = pos + 2; i + 1 < mjpeg_size; i++) {
                if (mjpeg_data[i] == 0xFF && mjpeg_data[i + 1] == 0xD9) {
                    frame_end = i + 2;
                    
                    if (frame_end + 1 < mjpeg_size) {
                        if (mjpeg_data[frame_end] == 0xFF && 
                            mjpeg_data[frame_end + 1] == 0xD8) {
                            break;
                        }
                    } else {
                        break;
                    }
                }
            }

            if (frame_end == 0 || frame_end <= frame_start) {
                pos++;
                continue;
            }

            size_t frame_size = frame_end - frame_start;

            if (first_frame) {
                ESP_LOGI(TAG, "Первый кадр: %u байт", (unsigned)frame_size);
                first_frame = false;
            }

            // Декодируем и показываем кадр
            uint64_t t0 = esp_timer_get_time();
            bool ok = decode_and_show_frame(mjpeg_data + frame_start, frame_size, 
                                           tft, force_rotate);
            
            if (ok) {
                frames_shown++;
                
                if (frame_delay_ms > 0) {
                    uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
                    if (elapsed_ms < frame_delay_ms) {
                        vTaskDelay(pdMS_TO_TICKS(frame_delay_ms - elapsed_ms));
                    }
                }
            }

            if (max_frames > 0 && frames_shown >= max_frames) {
                return frames_shown;
            }

            pos = frame_end;
        }
        iteration++;
    } while (loop);

    ESP_LOGI(TAG, "Проиграно кадров: %u", (unsigned)frames_shown);
    return frames_shown;
}