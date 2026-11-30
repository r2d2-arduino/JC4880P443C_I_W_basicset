#include "PreviewScaler.h"
#include "esp_heap_caps.h"
#include <cstdlib>

static inline uint16_t lerp565(uint16_t a, uint16_t b, int w) {   // w: Q8
    int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
    int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
    int r = ar + (((br - ar) * w) >> 8);
    int g = ag + (((bg - ag) * w) >> 8);
    int bl = ab + (((bb - ab) * w) >> 8);
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

static inline uint16_t lerp565_wb(uint16_t a, uint16_t b, int w,
                                  int rq8, int gq8, int bq8) {
    int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
    int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
    int r = (ar + (((br - ar) * w) >> 8)) * rq8 >> 8;
    int g = (ag + (((bg - ag) * w) >> 8)) * gq8 >> 8;
    int bl = (ab + (((bb - ab) * w) >> 8)) * bq8 >> 8;
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (bl > 31) bl = 31;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

PreviewScaler::~PreviewScaler() {
    free(cx_); free(wx_); free(cy_); free(wy_);
    for (auto& p : cache_buf_) heap_caps_free(p);
}

void PreviewScaler::configure(int sw, int sh, int dw, int dh, const WbGains& wb) {
    sw_ = sw; sh_ = sh; dw_ = dw; dh_ = dh; wb_ = wb;
    // Center crop matching the screen aspect ratio
    int cw = (int)((int64_t)sh * dw / dh); if (cw > sw) cw = sw;
    int ch = (int)((int64_t)cw * dh / dw); if (ch > sh) { ch = sh; cw = (int)((int64_t)ch * dw / dh); }
    cw_ = cw; ch_ = ch;
    x0_ = (sw - cw) / 2; y0_ = (sh - ch) / 2;

    // Per-axis tables: source coordinate (integer part) + blend weight (Q8 fraction)
    free(cx_); free(wx_); free(cy_); free(wy_);
    cx_ = (uint16_t*)malloc(dw * sizeof(uint16_t));
    wx_ = (uint8_t*)malloc(dw);
    cy_ = (uint16_t*)malloc(dh * sizeof(uint16_t));
    wy_ = (uint8_t*)malloc(dh);

    for (int x = 0; x < dw; ++x) {
        uint32_t fx = (uint32_t)((uint64_t)x * cw * 256 / dw);
        int c = x0_ + (fx >> 8); if (c > x0_ + cw - 2) c = x0_ + cw - 2;
        cx_[x] = (uint16_t)c; wx_[x] = (uint8_t)(fx & 255);
    }
    for (int y = 0; y < dh; ++y) {
        uint32_t fy = (uint32_t)((uint64_t)y * ch * 256 / dh);
        int r = y0_ + (fy >> 8); if (r > y0_ + ch - 2) r = y0_ + ch - 2;
        cy_[y] = (uint16_t)r; wy_[y] = (uint8_t)(fy & 255);
    }
    // Two horizontally pre-scaled rows in internal RAM
    for (auto& p : cache_buf_)
        if (!p) p = (uint16_t*)heap_caps_malloc(dw * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    cache_row_[0] = cache_row_[1] = -1;
}

const uint16_t* PreviewScaler::hrow(const uint16_t* src, int r) {
    for (int i = 0; i < 2; ++i) if (cache_row_[i] == r) return cache_buf_[i];
    int slot = next_; next_ ^= 1;
    cache_row_[slot] = r;
    const uint16_t* srow = src + (size_t)r * sw_;
    uint16_t* d = cache_buf_[slot];
    for (int x = 0; x < dw_; ++x) {
        int c = cx_[x];
        d[x] = lerp565(srow[c], srow[c + 1], wx_[x]);
    }
    return d;
}

void PreviewScaler::convert_bilinear(const uint16_t* src, uint16_t* fb) {
    for (int y = 0; y < dh_; ++y) {
        int r = cy_[y], w = wy_[y];
        const uint16_t* t = hrow(src, r);
        const uint16_t* b = hrow(src, r + 1);
        uint16_t* d = fb + (size_t)y * dw_;
        for (int x = 0; x < dw_; ++x)
            d[x] = lerp565_wb(t[x], b[x], w, wb_.rq8, wb_.gq8, wb_.bq8);
    }
}

void PreviewScaler::convert_nearest(const uint16_t* src, uint16_t* fb) {  // fallback
    for (int y = 0; y < dh_; ++y) {
        int r = cy_[y];
        const uint16_t* srow = src + (size_t)r * sw_;
        uint16_t* d = fb + (size_t)y * dw_;
        for (int x = 0; x < dw_; ++x) d[x] = srow[cx_[x]];
    }
}

void PreviewScaler::convert(const uint16_t* src, uint16_t* fb) {
    if (bilinear_) convert_bilinear(src, fb);
    else convert_nearest(src, fb);
}

void PreviewScaler::wb_fix(uint16_t* px, size_t n, int rq8, int gq8, int bq8) {  // 256 = 1.0
    for (size_t i = 0; i < n; ++i) {
        uint16_t v = px[i];
        uint32_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
        r = (r * rq8) >> 8; g = (g * gq8) >> 8; b = (b * bq8) >> 8;
        if (r > 31) r = 31;
        if (g > 63) g = 63;
        if (b > 31) b = 31;
        px[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}
