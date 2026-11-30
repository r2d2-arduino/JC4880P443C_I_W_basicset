#pragma once
#include <cstdint>
#include <cstddef>

/// White balance gains in Q8 (256 = 1.0).
struct WbGains { int rq8 = 408, gq8 = 230, bq8 = 408; };

/**
 * Software RGB565 frame scaling: center crop to the screen aspect ratio +
 * bilinear interpolation (Q8), two-row cache, WB applied inside the pass.
 */
class PreviewScaler {
public:
    ~PreviewScaler();

    /// sw x sh (source) -> dw x dh (screen). Lookup tables and row cache are allocated here.
    void configure(int sw, int sh, int dw, int dh, const WbGains& wb = {});
    void set_bilinear(bool on) { bilinear_ = on; }

    /// RGB565 frame (sw*sh pixels) -> fb (dw*dh uint16_t).
    void convert(const uint16_t* src, uint16_t* fb);

    /// In-place RGB565 white balance (for the nearest path without WB inside).
    static void wb_fix(uint16_t* px, size_t n, int rq8, int gq8, int bq8);

private:
    const uint16_t* hrow(const uint16_t* src, int r);
    void convert_bilinear(const uint16_t* src, uint16_t* fb);
    void convert_nearest(const uint16_t* src, uint16_t* fb);

    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;   // source / screen
    int cw_ = 0, ch_ = 0, x0_ = 0, y0_ = 0;   // center-crop region
    uint16_t* cx_ = nullptr; uint8_t* wx_ = nullptr;   // X tables (dw_)
    uint16_t* cy_ = nullptr; uint8_t* wy_ = nullptr;   // Y tables (dh_)
    int      cache_row_[2] = {-1, -1};
    uint16_t* cache_buf_[2] = {};
    int      next_ = 0;
    WbGains  wb_{};
    bool     bilinear_ = true;
};
