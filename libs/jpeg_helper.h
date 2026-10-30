#pragma once
#include <cstdio>
#include <cstring>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "jpeg_decoder.h"
#include "ST7701_MPI_FB.h"

#define MAX_JPEG_SIZE (512 * 1024 * 2)

static uint8_t *decoded_img_buffer = nullptr;

bool init_jpeg_display() {
    if (!decoded_img_buffer) {
        decoded_img_buffer = (uint8_t *)heap_caps_aligned_alloc(
            16, MAX_JPEG_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!decoded_img_buffer) {
            ESP_LOGE("JPEG", "Не удалось выделить буфер для изображения");
            return false;
        }
        ESP_LOGI("JPEG", "Буфер JPEG инициализирован");
    }
    return true;
}

// Поворот RGB565 на 90° по часовой стрелке
static void rotate_rgb565_90_cw(const uint16_t* src, int src_w, int src_h, uint16_t* dst) {
    for (int dst_y = 0; dst_y < src_w; dst_y++) {
        const uint16_t* src_col = src + dst_y;
        uint16_t* dst_row = dst + dst_y * src_h;
        for (int dst_x = 0; dst_x < src_h; dst_x++) {
            dst_row[dst_x] = src_col[(src_h - 1 - dst_x) * src_w];
        }
    }
}

// Декодирование и отображение ОДНОГО JPEG-кадра из буфера
// Возвращает true при успехе
static bool decode_and_show_frame(const uint8_t* jpeg_data, size_t jpeg_size,
                                   ST7701_MPI_FB<16>& tft) {
    if (!decoded_img_buffer) {
        ESP_LOGE("JPEG", "decoded_img_buffer не инициализирован!");
        return false;
    }
    if (!jpeg_data || jpeg_size == 0) {
        ESP_LOGE("JPEG", "Пустые входные данные");
        return false;
    }

    esp_jpeg_image_cfg_t cfg;
    esp_jpeg_image_output_t img;
    memset(&cfg, 0, sizeof(cfg));
    memset(&img, 0, sizeof(img));

    cfg.indata = (uint8_t*)jpeg_data;
    cfg.indata_size = (uint32_t)jpeg_size;
    //cfg.outbuf = decoded_img_buffer;
    //cfg.outbuf_size = MAX_JPEG_SIZE;
    cfg.outbuf = (uint8_t*)tft.get_framebuffer();
    cfg.outbuf_size = tft.phys_width * tft.phys_height * 2;

    cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
    cfg.out_scale = JPEG_IMAGE_SCALE_0;
    cfg.flags.swap_color_bytes = 0;
    cfg.advanced.working_buffer = NULL;
    cfg.advanced.working_buffer_size = 0;

    esp_err_t ret = esp_jpeg_decode(&cfg, &img);
    if (ret != ESP_OK) {
        ESP_LOGE("JPEG", "Ошибка декодирования кадра: %d (0x%x)", ret, ret);
        return false;
    } 
    //ESP_LOGI("JPEG", "Кадр декодирован: %dx%d", img.width, img.height);

    /*uint16_t fb_w = tft.phys_width;
    uint16_t fb_h = tft.phys_height;
    uint16_t *fb = (uint16_t *)tft.get_framebuffer();

    if (img.width == fb_w && img.height == fb_h) {
        memcpy(fb, decoded_img_buffer, img.output_len);
    } else if (img.width == fb_h && img.height == fb_w) {
        rotate_rgb565_90_cw((const uint16_t*)decoded_img_buffer, img.width, img.height, fb);
    } else {
        ESP_LOGW("JPEG", "Размер кадра %dx%d не соответствует экрану %dx%d",
                 img.width, img.height, fb_w, fb_h);
        size_t copy_size = img.output_len;
        if (copy_size > MAX_JPEG_SIZE) copy_size = MAX_JPEG_SIZE;
        memcpy(fb, decoded_img_buffer, copy_size);
    }*/

    tft.show();
    return true;
}

// ============================================================================
// ПОКАЗ ОДНОГО JPEG-файла (из буфера в памяти)
// ============================================================================
bool show_jpeg_data(const uint8_t* jpeg_data, size_t jpeg_size,
                    ST7701_MPI_FB<16>& tft) {
    return decode_and_show_frame(jpeg_data, jpeg_size, tft);
}

// ============================================================================
// ПРОИГРЫВАНИЕ MJPEG-файЛА (из буфера в памяти)
// ============================================================================
// mjpeg_data - указатель на весь MJPEG-файл в памяти
// mjpeg_size - размер файла в байтах
// fps - желаемая частота кадров (0 = максимальная, без задержек)
// max_frames - максимум кадров для проигрывания (0 = все кадры)
// loop - зацикливать ли проигрывание
// Возвращает количество проигранных кадров
size_t play_mjpeg_data(const uint8_t* mjpeg_data, size_t mjpeg_size,
                       ST7701_MPI_FB<16>& tft,
                       uint8_t fps = 10, size_t max_frames = 0, bool loop = false) {
    if (!mjpeg_data || mjpeg_size < 4) {
        ESP_LOGE("MJPEG", "Пустые или слишком маленькие данные");
        return 0;
    }

    // Тайминг между кадрами
    const uint32_t frame_delay_ms = (fps > 0) ? (1000 / fps) : 0;

    size_t frames_shown = 0;
    size_t iteration = 0;

    do {
        size_t pos = 0;
        bool first_frame = true;
        //uint64_t frame_start_time = 0;

        // Сканируем буфер в поисках JPEG-кадров
        while (pos + 4 < mjpeg_size) {
            // Ищем начало кадра: FF D8 (SOI)
            if (mjpeg_data[pos] != 0xFF || mjpeg_data[pos + 1] != 0xD8) {
                pos++;
                continue;
            }

            size_t frame_start = pos;

            // Ищем конец кадра: FF D9 (EOI)
            // Важно: FF D9 может встречаться внутри данных, но после FF D8
            // настоящий EOI — это тот, после которого идёт либо FF D8 (следующий кадр),
            // либо конец файла, либо FF D9 FF D8
            size_t frame_end = 0;
            for (size_t i = pos + 2; i + 1 < mjpeg_size; i++) {
                if (mjpeg_data[i] == 0xFF && mjpeg_data[i + 1] == 0xD9) {
                    frame_end = i + 2;  // включая FF D9
                    // Проверяем, что это действительно конец кадра:
                    // после FF D9 должен идти FF D8 (следующий кадр) или конец файла
                    if (frame_end + 1 < mjpeg_size) {
                        if (mjpeg_data[frame_end] == 0xFF && mjpeg_data[frame_end + 1] == 0xD8) {
                            break;  // нашли настоящий EOI
                        }
                        // Иначе ищем дальше
                    } else {
                        break;  // конец файла
                    }
                }
            }

            if (frame_end == 0 || frame_end <= frame_start) {
                pos++;
                continue;
            }

            size_t frame_size = frame_end - frame_start;

            // Логируем первый кадр
            if (first_frame) {
                ESP_LOGI("MJPEG", "Первый кадр: %u байт", (unsigned)frame_size);
                first_frame = false;
                //frame_start_time = esp_timer_get_time();
            }

            // Декодируем и показываем кадр
            uint64_t t0 = esp_timer_get_time();
            bool ok = decode_and_show_frame(mjpeg_data + frame_start, frame_size, tft);
            //uint64_t decode_time = esp_timer_get_time() - t0;

            if (ok) {
                frames_shown++;

                // Задержка для нужного FPS
                if (frame_delay_ms > 0) {
                    uint32_t elapsed_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
                    if (elapsed_ms < frame_delay_ms) {
                        vTaskDelay(pdMS_TO_TICKS(frame_delay_ms - elapsed_ms));
                    }
                }
            }

            // Проверка лимита кадров
            if (max_frames > 0 && frames_shown >= max_frames) {
                return frames_shown;
            }

            // Переходим к следующему кадру
            pos = frame_end;
        }

        iteration++;
    } while (loop);

    ESP_LOGI("MJPEG", "Проиграно кадров: %u", (unsigned)frames_shown);
    return frames_shown;
}