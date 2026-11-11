#pragma once
#include <cstdint>

enum BayerPhase : uint8_t { BAYER_RGGB = 0, BAYER_GRBG, BAYER_GBRG, BAYER_BGGR };

struct Awb { float r = 1.8f, g = 1.0f, b = 1.5f; };

class PreviewConverter {
public:
    /// Байер RAW8 sw x sh -> экран dw x dh, letterbox без поворота (чёрные полосы)
    void configure_letterbox(int sw, int sh, int dw, int dh, BayerPhase ph, const Awb& awb);
    /// Кадр raw8 (sw*sh байт) -> fb (dw*dh uint16_t RGB565)
    void convert_letterbox(const uint8_t* raw8, uint16_t* fb);
private:
    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    int ox_ = 0, oy_ = 0;              // отступы letterbox
    float sx_ = 1.0f, sy_ = 1.0f;      // шаг по исходному кадру на пиксель экрана
    BayerPhase ph_ = BAYER_BGGR;
    Awb awb_{};
    uint8_t* lb_[3] = {};              // 3 строки исходника во внутренней RAM
    void load_window(const uint8_t* raw8, int r);
};