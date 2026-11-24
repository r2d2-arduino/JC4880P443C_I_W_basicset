#pragma once
#include <cstdint>
#include <cstddef>

/// Коррекция белого в Q8 (256 = 1.0)
struct WbGains { int rq8 = 408, gq8 = 230, bq8 = 408; };

/// Софт-масштаб кадра RGB565: центр-кроп до пропорций экрана + билинейка (Q8),
/// кэш двух строк, WB применяется внутри прохода.
class PreviewScaler {
public:
    ~PreviewScaler();

    /// sw x sh (источник) -> dw x dh (экран). Таблицы и кэш строк выделяются здесь.
    void configure(int sw, int sh, int dw, int dh, const WbGains& wb = {});
    void set_bilinear(bool on) { bilinear_ = on; }

    /// Кадр RGB565 (sw*sh пикселей) -> fb (dw*dh uint16_t)
    void convert(const uint16_t* src, uint16_t* fb);

    /// WB-коррекция RGB565 на месте (для пути nearest без WB внутри)
    static void wb_fix(uint16_t* px, size_t n, int rq8, int gq8, int bq8);

private:
    const uint16_t* hrow(const uint16_t* src, int r);
    void convert_bilinear(const uint16_t* src, uint16_t* fb);
    void convert_nearest(const uint16_t* src, uint16_t* fb);

    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;   // источник / экран
    int cw_ = 0, ch_ = 0, x0_ = 0, y0_ = 0;   // область центр-кропа
    uint16_t* cx_ = nullptr; uint8_t* wx_ = nullptr;   // таблицы по X (dw_)
    uint16_t* cy_ = nullptr; uint8_t* wy_ = nullptr;   // таблицы по Y (dh_)
    int      cache_row_[2] = {-1, -1};
    uint16_t* cache_buf_[2] = {};
    int      next_ = 0;
    WbGains  wb_{};
    bool     bilinear_ = true;
};
