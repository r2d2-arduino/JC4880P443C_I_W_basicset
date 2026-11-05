#pragma once

#include <cstddef>
#include <cstdint>

#include "driver/jpeg_decode.h"
#include "ST7701_MPI_FB.h"
//#define JPEG_P4_LOG 1
/**
 * JPEG_P4 — аппаратный JPEG-декодер для ESP32-P4, привязанный к конкретному
 * дисплею. Дисплей передаётся ОДИН раз в конструкторе; все методы работают
 * с ним через сохранённую ссылку (внутренний указатель).
 *
 * Жизненный цикл:
 *   JPEG_P4 jpeg(tft);          // привязка к дисплею
 *   jpeg.init();                // выделение буферов под размер дисплея
 *   jpeg.showJpegData(buf, n);  // показать картинку
 *   jpeg.playMjpegData(buf, n); // проиграть MJPEG
 *   // деструктор сам освободит ресурсы
 *
 * ВАЖНО: объект `tft` должен жить НЕ МЕНЬШЕ, чем объект JPEG_P4.
 */
class JPEG_P4 {
public:
    struct Config {
        int intr_priority = 0;    // 0 = приоритет прерывания по умолчанию
        int timeout_ms    = 100;  // таймаут декодирования (с запасом)
    };

    // Дисплей передаётся один раз и на всё время жизни объекта.
    explicit JPEG_P4(ST7701_MPI_FB<16>& tft) : m_tft(&tft) {}
    JPEG_P4(ST7701_MPI_FB<16>& tft, const Config& cfg)
        : m_cfg(cfg), m_tft(&tft) {}

    ~JPEG_P4();

    // Класс владеет аппаратным ресурсом — копирование/перемещение запрещены.
    JPEG_P4(const JPEG_P4&)            = delete;
    JPEG_P4& operator=(const JPEG_P4&) = delete;
    JPEG_P4(JPEG_P4&&)                 = delete;
    JPEG_P4& operator=(JPEG_P4&&)      = delete;

    /** Инициализация декодера и буферов под размер привязанного дисплея. */
    bool init();

    /** Освобождение декодера и буферов. Вызывается автоматически в ~. */
    void deinit();

    bool isReady() const { return m_ready; }

    /** Показать один JPEG из буфера памяти. */
    bool showJpegData(const uint8_t* jpegData, size_t jpegSize,
                      bool forceRotate = false);

    /** Проиграть MJPEG из буфера памяти. Возвращает число показанных кадров. */
    size_t playMjpegData(const uint8_t* mjpegData, size_t mjpegSize,
                         uint8_t fps = 10, size_t maxFrames = 0,
                         bool loop = false, bool forceRotate = false);


                         // --- публичная секция ---
/** Проиграть AVI (MJPEG) с SD-карты. Возвращает число показанных кадров. */
    size_t playAviFile(const char* path,  bool loop = false,
                    size_t maxFrames = 0, bool forceRotate = false);

    // --- приватная секция ---
private:
    bool decodeAndShowFrame(const uint8_t* jpegData, size_t jpegSize,
                            bool forceRotate);

    bool getJpegInfo(const uint8_t* jpegData, size_t jpegSize,
                     jpeg_decode_picture_info_t* info);

    // Чистые функции без состояния.
    static void rotateRgb565_90cw(const uint16_t* src, int srcW, int srcH,
                                  uint16_t* dst, int dstW, int dstH);
    static void scaleRgb565(const uint16_t* src, int srcW, int srcH,
                            uint16_t* dst, int dstW, int dstH);

    Config m_cfg{};

    ST7701_MPI_FB<16>* m_tft = nullptr;   // дисплей, переданный в конструкторе

    jpeg_decoder_handle_t m_decoder = nullptr;

    uint8_t*  m_decodeBuffer     = nullptr;  // выход декодера (персистентный)
    size_t    m_decodeBufferSize = 0;

    uint16_t* m_rotateBuffer     = nullptr;  // буфер поворота/скейла (персистентный)
    size_t    m_rotateBufferSize = 0;

    bool m_ready = false;

    // --- AVI: конвейер чтения ---
    struct AviSlot {
        uint8_t* buf;
        size_t   size;
        size_t   cap;
    };
    struct AviReadCtx {
        FILE*       f;
        long        pos;          // текущая позиция чтения
        long        end;          // конец тела 'movi'
        AviSlot*    slots;
        uint8_t     nSlots;
        volatile bool stop;       // +++ запрос остановки
        SemaphoreHandle_t fillSem; // слот заполнен
        SemaphoreHandle_t freeSem; // слот свободен
        SemaphoreHandle_t doneSem; // +++ задача завершила работу
    };

    static void aviReadTask(void* arg);
    static bool findNextAviVideoChunk(FILE* f, long& pos, long end, uint32_t& sz);
    static bool aviGrowSlot(AviSlot& s, size_t need);

    size_t playMoviList(FILE* f, long bodyLen, uint32_t uspFrame,
                        size_t budget, bool forceRotate);
};