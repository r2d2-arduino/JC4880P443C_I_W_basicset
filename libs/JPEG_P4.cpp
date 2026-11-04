#include "JPEG_P4.h"

#include <cstring>
#include <cstdio>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "JPEG_P4";

// ---------------------------------------------------------------------------
// Жизненный цикл
// ---------------------------------------------------------------------------
static bool freadTag(FILE* f, char tag[4]) {
    return fread(tag, 1, 4, f) == 4;
}

static uint32_t freadU32(FILE* f) {
    uint8_t b[4];
    if (fread(b, 1, 4, f) != 4) return 0;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

JPEG_P4::~JPEG_P4() {
    deinit();
}

bool JPEG_P4::init() {
    if (m_ready) {
        ESP_LOGW(TAG, "Уже инициализирован");
        return true;
    }
    if (!m_tft) {
        ESP_LOGE(TAG, "Дисплей не привязан");
        return false;
    }

    // 1. Движок аппаратного декодера.
    jpeg_decode_engine_cfg_t engCfg = {
        .intr_priority = m_cfg.intr_priority,
        .timeout_ms    = m_cfg.timeout_ms,
    };
    esp_err_t ret = jpeg_new_decoder_engine(&engCfg, &m_decoder);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось создать декодер: %s", esp_err_to_name(ret));
        return false;
    }

    const uint16_t fbW = m_tft->phys_width;
    const uint16_t fbH = m_tft->phys_height;

    // 2. Буфер выхода декодера: кадр дисплея + 16-пиксельный padding (YUV420/422).
    const size_t paddedW = ((size_t)fbW + 15) & ~15u;
    const size_t paddedH = ((size_t)fbH + 15) & ~15u;
    const size_t decodeBufBytes = paddedW * paddedH * sizeof(uint16_t);

    jpeg_decode_memory_alloc_cfg_t memCfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    m_decodeBuffer = (uint8_t*)jpeg_alloc_decoder_mem(
        decodeBufBytes, &memCfg, &m_decodeBufferSize);
    if (!m_decodeBuffer) {
        ESP_LOGE(TAG, "Не удалось выделить буфер декодера (%u байт)",
                 (unsigned)decodeBufBytes);
        deinit();
        return false;
    }

    // 3. Буфер поворота/масштабирования — ровно кадр дисплея.
    m_rotateBufferSize = (size_t)fbW * fbH * sizeof(uint16_t);
    m_rotateBuffer = (uint16_t*)heap_caps_aligned_alloc(
        16, m_rotateBufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!m_rotateBuffer) {
        ESP_LOGE(TAG, "Не удалось выделить буфер поворота (%u байт)",
                 (unsigned)m_rotateBufferSize);
        deinit();
        return false;
    }

    m_ready = true;
    ESP_LOGI(TAG, "Инициализирован: дисплей %ux%u, буфер декодера %u байт",
             fbW, fbH, (unsigned)m_decodeBufferSize);
    return true;
}

void JPEG_P4::deinit() {
    // ЕДИНСТВЕННОЕ место освобождения персистентных буферов.
    if (m_rotateBuffer) {
        heap_caps_free(m_rotateBuffer);
        m_rotateBuffer     = nullptr;
        m_rotateBufferSize = 0;
    }
    if (m_decodeBuffer) {
        heap_caps_free(m_decodeBuffer);
        m_decodeBuffer     = nullptr;
        m_decodeBufferSize = 0;
    }
    if (m_decoder) {
        jpeg_del_decoder_engine(m_decoder);
        m_decoder = nullptr;
    }
    m_ready = false;
}

// ---------------------------------------------------------------------------
// Вспомогательные
// ---------------------------------------------------------------------------

bool JPEG_P4::getJpegInfo(const uint8_t* jpegData, size_t jpegSize,
                          jpeg_decode_picture_info_t* info) {
    esp_err_t ret = jpeg_decoder_get_info(jpegData, jpegSize, info);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось разобрать заголовок JPEG: %s",
                 esp_err_to_name(ret));
        return false;
    }
    #ifdef JPEG_P4_LOG
    ESP_LOGI(TAG, "JPEG: %lux%lu, sample: %d",
             (unsigned long)info->width, (unsigned long)info->height,
             info->sample_method);
    #endif
    return true;
}

void JPEG_P4::rotateRgb565_90cw(const uint16_t* src, int srcW, int srcH,
                                uint16_t* dst, int dstW, int dstH) {
    for (int y = 0; y < srcH; ++y) {
        for (int x = 0; x < srcW; ++x) {
            const int dx = srcH - 1 - y;
            const int dy = x;
            if (dx < dstW && dy < dstH) {
                dst[dy * dstW + dx] = src[y * srcW + x];
            }
        }
    }
}

void JPEG_P4::scaleRgb565(const uint16_t* src, int srcW, int srcH,
                          uint16_t* dst, int dstW, int dstH) {
    const float xRatio = (float)srcW / (float)dstW;
    const float yRatio = (float)srcH / (float)dstH;
    for (int y = 0; y < dstH; ++y) {
        int sy = (int)(y * yRatio);
        if (sy >= srcH) sy = srcH - 1;
        for (int x = 0; x < dstW; ++x) {
            int sx = (int)(x * xRatio);
            if (sx >= srcW) sx = srcW - 1;
            dst[y * dstW + x] = src[sy * srcW + sx];
        }
    }
}

// ---------------------------------------------------------------------------
// Декодирование и вывод одного кадра
// ---------------------------------------------------------------------------

bool JPEG_P4::decodeAndShowFrame(const uint8_t* jpegData, size_t jpegSize,
                                 bool forceRotate) {
    if (!m_ready || !m_decoder || !m_tft || !jpegData || jpegSize == 0) {
        ESP_LOGE(TAG, "Некорректное состояние или входные данные");
        return false;
    }

    jpeg_decode_picture_info_t headerInfo{};
    if (!getJpegInfo(jpegData, jpegSize, &headerInfo)) {
        return false;
    }

    const uint16_t fbW = m_tft->phys_width;
    const uint16_t fbH = m_tft->phys_height;

    const bool needRotate = forceRotate ||
        (headerInfo.width == fbH && headerInfo.height == fbW);

    uint16_t outW = headerInfo.width;
    uint16_t outH = headerInfo.height;
    if (needRotate) {
        outW = headerInfo.height;
        outH = headerInfo.width;
    }

    const size_t paddedW = ((size_t)outW + 15) & ~15u;
    const size_t paddedH = ((size_t)outH + 15) & ~15u;
    const size_t requiredSize = paddedW * paddedH * sizeof(uint16_t);

    // Защита от переполнения персистентного буфера.
    if (requiredSize > m_decodeBufferSize) {
        ESP_LOGE(TAG, "Кадр слишком большой: нужно %u байт, буфер %u байт",
                 (unsigned)requiredSize, (unsigned)m_decodeBufferSize);
        return false;
    }

    jpeg_decode_cfg_t decodeCfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order     = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std      = JPEG_YUV_RGB_CONV_STD_BT601,
    };

    // Декодируем в ПЕРСИСТЕНТНЫЙ буфер.
    uint64_t t0 = esp_timer_get_time();
    uint32_t outSize = 0;
    esp_err_t ret = jpeg_decoder_process(m_decoder, &decodeCfg,
                                         jpegData, jpegSize,
                                         m_decodeBuffer, m_decodeBufferSize,
                                         &outSize);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ошибка декодирования: %s", esp_err_to_name(ret));
        // ВАЖНО: m_decodeBuffer НЕ освобождаем — он персистентный.
        return false;
    }
    #ifdef JPEG_P4_LOG:
    ESP_LOGI(TAG, "Декодирование: %.1f мс, выход: %lu байт",
             (esp_timer_get_time() - t0) / 1000.0f, (unsigned long)outSize);
    #endif

    uint16_t* fb = (uint16_t*)m_tft->get_framebuffer();
    memset(fb, 0, (size_t)fbW * fbH * sizeof(uint16_t));

    // Перенос кадра во фреймбуфер.
    t0 = esp_timer_get_time();
    if (headerInfo.width == fbW && headerInfo.height == fbH && !needRotate) {
        // Точное совпадение.
        memcpy(fb, m_decodeBuffer, (size_t)fbW * fbH * sizeof(uint16_t));

    } else if (needRotate) {
        // Поворот 90° в персистентный буфер, затем центрирование.
        rotateRgb565_90cw((const uint16_t*)m_decodeBuffer,
                          headerInfo.width, headerInfo.height,
                          m_rotateBuffer, fbW, fbH);

        const int offsetX = (fbW > outW) ? (fbW - outW) / 2 : 0;
        const int offsetY = (fbH > outH) ? (fbH - outH) / 2 : 0;
        for (int y = 0; y < outH && (y + offsetY) < fbH; ++y) {
            uint16_t* srcRow = m_rotateBuffer + (size_t)y * fbW;
            uint16_t* dstRow = fb + (size_t)(y + offsetY) * fbW + offsetX;
            const size_t copyW =
                (outW + offsetX <= fbW) ? outW : (fbW - offsetX);
            if (copyW > 0) {
                memcpy(dstRow, srcRow + offsetX, copyW * sizeof(uint16_t));
            }
        }

    } else {
        // Масштабирование / центрирование.
        const int offsetX = (fbW > headerInfo.width)  ? (fbW - headerInfo.width)  / 2 : 0;
        const int offsetY = (fbH > headerInfo.height) ? (fbH - headerInfo.height) / 2 : 0;

        if (headerInfo.width <= fbW && headerInfo.height <= fbH) {
            // Кадр меньше экрана — центрируем.
            for (int y = 0; y < headerInfo.height && (y + offsetY) < fbH; ++y) {
                const uint16_t* srcRow =
                    (const uint16_t*)m_decodeBuffer + (size_t)y * headerInfo.width;
                uint16_t* dstRow = fb + (size_t)(y + offsetY) * fbW + offsetX;
                memcpy(dstRow, srcRow, headerInfo.width * sizeof(uint16_t));
            }
        } else {
            // Кадр больше экрана — масштабируем, используя буфер поворота как временный.
            scaleRgb565((const uint16_t*)m_decodeBuffer,
                        headerInfo.width, headerInfo.height,
                        m_rotateBuffer, fbW, fbH);
            memcpy(fb, m_rotateBuffer, (size_t)fbW * fbH * sizeof(uint16_t));
        }
    }
    #ifdef JPEG_P4_LOG:
    ESP_LOGI(TAG, "Обработка: %.1f мс", (esp_timer_get_time() - t0) / 1000.0f);
    #endif

    // Синхронизация кэша CPU -> RAM (обязательно для P4 / MIPI-DSI).
    esp_cache_msync(fb, (size_t)fbW * fbH * sizeof(uint16_t),
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M);

    // ВАЖНО: буферы НЕ освобождаем — только в deinit().
    m_tft->show();
    return true;
}

// ---------------------------------------------------------------------------
// Публичный API
// ---------------------------------------------------------------------------

bool JPEG_P4::showJpegData(const uint8_t* jpegData, size_t jpegSize,
                           bool forceRotate) {
    return decodeAndShowFrame(jpegData, jpegSize, forceRotate);
}

size_t JPEG_P4::playMjpegData(const uint8_t* mjpegData, size_t mjpegSize,
                              uint8_t fps, size_t maxFrames,
                              bool loop, bool forceRotate) {
    if (!mjpegData || mjpegSize < 4) {
        ESP_LOGE(TAG, "Пустые или слишком маленькие данные");
        return 0;
    }

    const uint32_t frameDelayMs = (fps > 0) ? (1000u / fps) : 0;
    size_t framesShown = 0;

    do {
        size_t pos = 0;
        bool firstFrame = true;

        while (pos + 4 < mjpegSize) {
            if (mjpegData[pos] != 0xFF || mjpegData[pos + 1] != 0xD8) {
                ++pos;
                continue;
            }

            const size_t frameStart = pos;
            size_t frameEnd = 0;

            for (size_t i = pos + 2; i + 1 < mjpegSize; ++i) {
                if (mjpegData[i] == 0xFF && mjpegData[i + 1] == 0xD9) {
                    frameEnd = i + 2;
                    if (frameEnd + 1 < mjpegSize) {
                        if (mjpegData[frameEnd] == 0xFF &&
                            mjpegData[frameEnd + 1] == 0xD8) {
                            break;
                        }
                    } else {
                        break;
                    }
                }
            }

            if (frameEnd == 0 || frameEnd <= frameStart) {
                ++pos;
                continue;
            }

            const size_t frameSize = frameEnd - frameStart;
            if (firstFrame) {
                ESP_LOGI(TAG, "Первый кадр: %u байт", (unsigned)frameSize);
                firstFrame = false;
            }

            const uint64_t t0 = esp_timer_get_time();
            const bool ok = decodeAndShowFrame(mjpegData + frameStart, frameSize,
                                               forceRotate);
            if (ok) {
                ++framesShown;
                if (frameDelayMs > 0) {
                    const uint32_t elapsedMs =
                        (uint32_t)((esp_timer_get_time() - t0) / 1000);
                    if (elapsedMs < frameDelayMs) {
                        vTaskDelay(pdMS_TO_TICKS(frameDelayMs - elapsedMs));
                    }
                }
            }

            if (maxFrames > 0 && framesShown >= maxFrames) {
                return framesShown;
            }

            pos = frameEnd;
        }
    } while (loop);

    ESP_LOGI(TAG, "Проиграно кадров: %u", (unsigned)framesShown);
    return framesShown;
}

bool JPEG_P4::ensureAviBuffer(size_t need) {
    if (m_aviBufSize >= need) return true;
    size_t newSize = need < 0x20000 ? 0x20000 : need;   // минимум 128 КБ
    newSize = (newSize + 15) & ~15u;
    uint8_t* p = (uint8_t*)heap_caps_aligned_alloc(
        16, newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) { ESP_LOGE(TAG, "нет буфера AVI (%u байт)", (unsigned)newSize); return false; }
    if (m_aviBuf) heap_caps_free(m_aviBuf);
    m_aviBuf = p; m_aviBufSize = newSize;
    return true;
}

// Проигрывает тело списка 'movi'. budget==0 => без лимита.
size_t JPEG_P4::playMoviList(FILE* f, long bodyLen, uint32_t uspFrame,
                             size_t budget, bool forceRotate) {
    const long bodyEnd = ftell(f) + bodyLen;
    size_t shown = 0;
    int64_t nextUs = esp_timer_get_time();   // абсолютное расписание кадров

    while (ftell(f) + 8 <= bodyEnd) {
        if (budget > 0 && shown >= budget) break;

        char t[4];
        if (!freadTag(f, t)) break;
        uint32_t sz = freadU32(f);
        if (sz == 0 && memcmp(t, "LIST", 4) != 0) break;  // защита от зацикливания

        if (memcmp(t, "LIST", 4) == 0) {
            char lt[4];
            if (!freadTag(f, lt)) break;
            if (memcmp(lt, "rec ", 4) == 0) {
                // спускаемся внутрь 'rec ' — его чанки читаются в этом же цикле
                continue;
            }
            fseek(f, (long)sz - 4 + ((sz - 4) & 1), SEEK_CUR);
        }
        else if (t[2] == 'd' && t[3] == 'c') {          // '00dc' => видео-кадр (JPEG)
            if (!ensureAviBuffer(sz)) { fseek(f, (long)sz + (sz & 1), SEEK_CUR); continue; }
            if (fread(m_aviBuf, 1, sz, f) != sz) break;
            if (sz & 1) fseek(f, 1, SEEK_CUR);           // word-align padding

            decodeAndShowFrame(m_aviBuf, sz, forceRotate);
            ++shown;

            // --- плавный pacing без накопления дрейфа ---
            nextUs += (int64_t)uspFrame;
            int64_t waitUs = nextUs - esp_timer_get_time();
            if (waitUs > 0) {
                if (waitUs > 2000) vTaskDelay(pdMS_TO_TICKS((waitUs - 1500) / 1000));
                while (esp_timer_get_time() < nextUs) { } // доводим последние ~1.5 мс
            } else if (waitUs < -(int64_t)uspFrame * 4) {
                nextUs = esp_timer_get_time();           // сильно отстали — ресинк
            }
        }
        else {
            // 'JUNK', аудио '##wb', 'idx1' и пр. — пропускаем
            fseek(f, (long)sz + (sz & 1), SEEK_CUR);
        }
    }
    return shown;
}

size_t JPEG_P4::playAviFile(const char* path, bool loop,
                            size_t maxFrames, bool forceRotate) {
    if (!m_ready) { ESP_LOGE(TAG, "декодер не инициализирован"); return 0; }

    size_t totalShown = 0;
    do {
        FILE* f = fopen(path, "rb");
        if (!f) { ESP_LOGE(TAG, "не открыть %s", path); return totalShown; }

        char tag[4];
        uint32_t uspFrame = 40000;              // запасные 25 fps
        size_t shownThisPass = 0;

        if (freadTag(f, tag) && memcmp(tag, "RIFF", 4) == 0) {
            uint32_t riffSize = freadU32(f);
            if (freadTag(f, tag) && memcmp(tag, "AVI ", 4) == 0) {
                const long aviEnd = 12 + (long)riffSize;

                while (ftell(f) + 8 <= aviEnd) {
                    if (!freadTag(f, tag)) break;
                    uint32_t sz = freadU32(f);

                    if (memcmp(tag, "LIST", 4) == 0) {
                        char lt[4];
                        if (!freadTag(f, lt)) break;

                        if (memcmp(lt, "hdrl", 4) == 0) {
                            // ищем 'avih' -> dwMicroSecPerFrame (период кадра, мкс)
                            const long listEnd = ftell(f) + (long)sz - 4;
                            while (ftell(f) + 8 <= listEnd) {
                                char st[4];
                                if (!freadTag(f, st)) break;
                                uint32_t ssz = freadU32(f);
                                if (memcmp(st, "avih", 4) == 0) {
                                    uint32_t usp = freadU32(f);
                                    if (usp > 0) uspFrame = usp;
                                    fseek(f, (long)ssz - 4, SEEK_CUR);
                                } else {
                                    fseek(f, (long)ssz + (ssz & 1), SEEK_CUR);
                                }
                            }
                        }
                        else if (memcmp(lt, "movi", 4) == 0) {
                            size_t budget = (maxFrames == 0) ? 0
                                            : (maxFrames - totalShown);
                            shownThisPass += playMoviList(f, (long)sz - 4,
                                                          uspFrame, budget,
                                                          forceRotate);
                        }
                        else {
                            fseek(f, (long)sz - 4 + ((sz - 4) & 1), SEEK_CUR);
                        }
                    }
                    else {
                        fseek(f, (long)sz + (sz & 1), SEEK_CUR);
                    }
                }
            }
        }
        fclose(f);

        totalShown += shownThisPass;
        if (maxFrames > 0 && totalShown >= maxFrames) break;
        if (shownThisPass == 0) break;   // пустой/битый файл — не крутим цикл
    } while (loop);

    ESP_LOGI(TAG, "AVI: показано кадров %u", (unsigned)totalShown);
    return totalShown;
}