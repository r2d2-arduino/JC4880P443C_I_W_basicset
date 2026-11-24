#pragma once
#include <cstdint>
#include <cstddef>

enum BayerPhase : uint8_t { BAYER_RGGB = 0, BAYER_GRBG, BAYER_GBRG, BAYER_BGGR };

struct Awb { float r = 1.8f, g = 1.0f, b = 1.5f; };

class PreviewConverter {
public:
    /// Байер RAW8 sw x sh -> экран dw x dh, letterbox без поворота (чёрные полосы)
    void configure_letterbox(int sw, int sh, int dw, int dh, BayerPhase ph, const Awb& awb);
    /// Кадр raw8 (sw*sh байт) -> fb (dw*dh uint16_t RGB565)
    void convert_letterbox(const uint8_t* raw8, uint16_t* fb);

    /// RAW10 в 16-битном контейнере -> RAW8 (сдвиг автоопределяется по первому вызову)
    static void raw10x16_to_raw8(const uint16_t* src, uint8_t* dst, size_t n);
    /// MIPI packed RAW10 (4 пикселя = 5 байт) -> RAW8 (старшие 8 бит)
    static void raw10packed_to_raw8(const uint8_t* src, uint8_t* dst, size_t npix);
private:
    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    int ox_ = 0, oy_ = 0;              // отступы letterbox
    float sx_ = 1.0f, sy_ = 1.0f;      // шаг по исходному кадру на пиксель экрана
    BayerPhase ph_ = BAYER_BGGR;
    Awb awb_{};
    uint8_t* lb_[3] = {};              // 3 строки исходника во внутренней RAM
    void load_window(const uint8_t* raw8, int r);
};