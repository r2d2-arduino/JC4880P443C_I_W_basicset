#pragma once

#include <cstddef>
#include <cstdint>

#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "ST7701_MPI_FB.h"
//#define JPEG_P4_LOG 1

/**
 * Как кадр вписывается в экран дисплея.
 */
enum class JpegFit : uint8_t {
    // Вписать в экран с сохранением пропорций, остатки залить letterboxColor.
    // Масштаб PPA квантован шагом 1/16, поэтому режим округляет его к БЛИЖАЙШЕМУ
    // кванту: кадр может срезаться по центру на единицы процентов (обычно <=7% по
    // одной оси) — зато не появляется чёрная рамка «как на картине».
    FIT,
    FILL,     // заполнить весь экран, обрезая кадр по центру
    STRETCH,  // растянуть на весь экран без сохранения пропорций
    CENTER,   // 1:1 по центру: больше экрана — обрезка, меньше — поля
};

/**
 * JPEG_P4 — аппаратный JPEG-декодер для ESP32-P4, привязанный к конкретному
 * дисплею. Дисплей передаётся ОДИН раз в конструкторе; все методы работают
 * с ним через сохранённую ссылку (внутренний указатель).
 *
 * Подгонка кадра под экран (масштаб, поворот, кроп, поля) выполняется аппаратным
 * блоком PPA (движок SRM) за один проход, без промежуточного полноэкранного буфера.
 * Если PPA недоступен, тот же план размещения исполняется программно.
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

        // --- размещение кадра на экране ---
        JpegFit  fit       = JpegFit::FIT;          // см. JpegFit
        Rotation rotation  = Rotation::DEGREE_0;    // явный поворот ПО ЧАСОВОЙ стрелке
        // Повернуть кадр на 90° по часовой, если его ориентация не совпадает с
        // ориентацией экрана (landscape-кадр на portrait-экране и наоборот).
        // Квадратные кадры не поворачиваются. Не срабатывает при явно заданном
        // rotation != DEGREE_0 — настройка имеет приоритет.
        bool     autoRotate = true;
        uint16_t letterboxColor = 0x0000;           // цвет полей (RGB565), по умолчанию чёрный
        bool     usePpa    = true;   // аппаратный PPA; при отказе — программная обработка

        // Потолок буфера выхода декодера, байт. Аппаратный JPEG-декодер уменьшать
        // кадр НЕ умеет: он обязан выдать изображение полного разрешения, а уменьшает
        // уже PPA. Поэтому буфер растёт под размер самого крупного показанного кадра,
        // начиная с одного экрана. 4 МБ хватает на FullHD (1920x1088 в RGB565).
        size_t   maxDecodeBufferBytes = 8 * 1024 * 1024;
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

    /** Работает ли подгонка кадра через аппаратный PPA (иначе — программно). */
    bool isPpaActive() const { return m_ppaSrm != nullptr; }

    // --- настройки размещения, действуют на все последующие вызовы ---
    void setFit(JpegFit fit)              { m_cfg.fit = fit; }
    void setLetterboxColor(uint16_t rgb565) { m_cfg.letterboxColor = rgb565; }

    /** Явный поворот ПО ЧАСОВОЙ. Отключает автоопределение ориентации. */
    void setRotation(Rotation rot) {
        m_cfg.rotation   = rot;
        m_cfg.autoRotate = false;
    }
    /** Автоопределение ориентации. При включении сбрасывает явный поворот,
     *  иначе он имел бы приоритет и автоопределение никогда бы не сработало. */
    void setAutoRotate(bool enable) {
        m_cfg.autoRotate = enable;
        if (enable) m_cfg.rotation = Rotation::DEGREE_0;
    }

    JpegFit  fit()      const { return m_cfg.fit; }
    Rotation rotation() const { return m_cfg.rotation; }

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

    /** Закодировать кадр RGB565 в JPEG-файл аппаратным энкодером P4.
     *  Статический: привязка объекта к дисплею и init() НЕ нужны — движок
     *  энкодера создаётся и уничтожается внутри вызова.
     *  Входной буфер может быть невыровненным (драйвер сам делает msync),
     *  выходной выделяется через jpeg_alloc_encoder_mem.
     *  pixelReverse — поменять R/B местами, если цвета на фото инвертированы. */
    static bool encodeRgb565ToJpegFile(const uint16_t* rgb565, int width, int height,
                                       const char* path, uint8_t quality = 90,
                                       bool pixelReverse = false);

    // --- приватная секция ---
private:
    // План размещения кадра: что берём из буфера декодера и куда кладём на экране.
    // Размеры выходного блока считаются ровно по той же формуле, что и драйвер PPA
    // (scale_int * n + scale_frag * n / 16), поэтому расхождения быть не может.
    struct FramePlan {
        Rotation rot = Rotation::DEGREE_0;   // поворот по часовой (пользовательская семантика)
        ppa_srm_rotation_angle_t angle = PPA_SRM_ROTATION_ANGLE_0;  // то же для PPA (против часовой)
        bool     swapped  = false;  // при 90/270 выходные оси меняются местами
        uint32_t picW = 0, picH = 0;        // реальные размеры буфера декодера (MCU-выровненные)
        uint32_t blockX = 0, blockY = 0;    // кроп источника
        uint32_t blockW = 0, blockH = 0;
        uint32_t scaleX16 = 16, scaleY16 = 16;  // масштаб в единицах 1/16
        uint32_t preW = 0, preH = 0;        // размер после масштаба, ДО поворота
        uint32_t outX = 0, outY = 0;        // прямоугольник на экране
        uint32_t outW = 0, outH = 0;
    };

    bool decodeAndShowFrame(const uint8_t* jpegData, size_t jpegSize,
                            bool forceRotate);

    bool getJpegInfo(const uint8_t* jpegData, size_t jpegSize,
                     jpeg_decode_picture_info_t* info);

    /** Дорастить буфер выхода декодера до `need` байт (только рост, в пределах
     *  Config::maxDecodeBufferBytes). */
    bool ensureDecodeBuffer(size_t need);

    // --- PPA ---
    bool ppaInit();
    void ppaDeinit();
    bool presentViaPpa(const FramePlan& plan, uint16_t* fb, size_t fbBytes,
                       uint32_t fbW, uint32_t fbH);
    void fillRect(uint16_t* fb, size_t fbBytes, uint32_t fbW, uint32_t fbH,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    void fillBars(uint16_t* fb, size_t fbBytes, uint32_t fbW, uint32_t fbH,
                  const FramePlan& plan);

    // --- программный запасной путь ---
    bool ensureRotateBuffer();
    bool presentViaCpu(const FramePlan& plan, uint16_t* fb, uint32_t fbW, uint32_t fbH);

    // --- расчёт размещения (чистые функции) ---
    static ppa_srm_rotation_angle_t toPpaAngle(Rotation rot);
    static void solveAxis(uint32_t scale16, uint32_t target, uint32_t srcN,
                          uint32_t& blockN, uint32_t& outN);
    static uint32_t refineScale(uint32_t start, uint32_t target, uint32_t srcN);
    static uint32_t refineScaleBoth(uint32_t start, uint32_t tgtX, uint32_t srcW,
                                    uint32_t tgtY, uint32_t srcH);
    static bool buildPlan(const jpeg_decode_picture_info_t& info,
                          uint32_t picW, uint32_t picH, Rotation rot, JpegFit fit,
                          uint32_t fbW, uint32_t fbH, FramePlan& plan);
    static void resolveDecodedSize(const jpeg_decode_picture_info_t& info,
                                   uint32_t outSize, uint32_t bytesPerPixel,
                                   uint32_t& picW, uint32_t& picH);

    // Программные масштабирование и поворот (только для запасного пути).
    static void rotateRgb565(const uint16_t* src, uint32_t srcW, uint32_t srcH,
                             uint16_t* dst, uint32_t dstW, uint32_t dstH,
                             int32_t dstX, int32_t dstY, Rotation rot);
    static void scaleRgb565(const uint16_t* src, uint32_t srcStride,
                            uint32_t srcW, uint32_t srcH,
                            uint16_t* dst, uint32_t dstStride,
                            uint32_t dstW, uint32_t dstH);

    Config m_cfg{};

    ST7701_MPI_FB<16>* m_tft = nullptr;   // дисплей, переданный в конструкторе

    jpeg_decoder_handle_t m_decoder = nullptr;

    ppa_client_handle_t m_ppaSrm  = nullptr;  // PPA: масштаб/поворот/зеркало
    ppa_client_handle_t m_ppaFill = nullptr;  // PPA: заливка полей (может быть null)
    bool m_fillWarned = false;                // не спамить логом на каждом кадре видео

    uint8_t*  m_decodeBuffer     = nullptr;  // выход декодера, растёт по мере надобности
    size_t    m_decodeBufferSize = 0;

    // Временный буфер программного пути. При работающем PPA не выделяется вовсе.
    uint16_t* m_rotateBuffer     = nullptr;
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
