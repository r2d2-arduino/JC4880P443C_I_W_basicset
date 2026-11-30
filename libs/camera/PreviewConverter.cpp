#include "PreviewConverter.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <cstring>
#include <algorithm>

static const char* TAG = "PreviewConverter";

void PreviewConverter::raw10x16_to_raw8(const uint16_t* src, uint8_t* dst, size_t n) {
    static int shift = -1;
    static bool first_call = true;

    // Probe the sample range once to pick the right shift (left- or right-aligned)
    if (first_call) {
        first_call = false;
        ESP_LOGI(TAG, "raw10x16_to_raw8 called: n=%zu, src=%p, dst=%p", n, src, dst);
        uint16_t mx = 0;
        for (size_t i = 0; i < 4096 && i < n; ++i) if (src[i] > mx) mx = src[i];
        shift = (mx > 1023) ? 8 : 2;
        ESP_LOGI(TAG, "raw10 probe: max=%u -> shift=%d", mx, shift);
    }

    for (size_t i = 0; i < n; ++i) {
        dst[i] = (uint8_t)(src[i] >> shift);
    }
}

void PreviewConverter::raw10packed_to_raw8(const uint8_t* s, uint8_t* d, size_t npix) {
    for (size_t i = 0, j = 0; i + 3 < npix; i += 4, j += 5) {   // MIPI RAW10: 4 px = 5 bytes
        d[i] = s[j]; d[i+1] = s[j+1]; d[i+2] = s[j+2]; d[i+3] = s[j+3];  // high 8 bits
    }
}

static inline uint8_t color_id(BayerPhase ph, int x, int y) {   // 0=R 1=G 2=B
    static const uint8_t tab[4][4] = {
        {0,1,1,2}, {1,0,2,1}, {1,2,0,1}, {2,1,1,0} };
    return tab[ph][((y & 1) << 1) | (x & 1)];
}

static inline uint16_t rgb565(uint32_t r, uint32_t g, uint32_t b) {
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (uint16_t)((r >> 3 << 11) | (g >> 2 << 5) | (b >> 3));
}

// Simple edge-aware demosaic from three neighboring rows, then AWB gains
static inline void demosaic(const uint8_t* rm1, const uint8_t* r0, const uint8_t* rp1,
                            int c, int r, int sw, BayerPhase ph, const Awb& awb,
                            uint32_t& R, uint32_t& G, uint32_t& B) {
    int xm = c > 0 ? c - 1 : 0, xp = c < sw - 1 ? c + 1 : sw - 1;
    uint8_t own = r0[c];
    switch (color_id(ph, c, r)) {
    case 0:  R = own;
             G = (r0[xm] + r0[xp] + rm1[c] + rp1[c] + 2) >> 2;
             B = (rm1[xm] + rm1[xp] + rp1[xm] + rp1[xp] + 2) >> 2; break;
    case 2:  B = own;
             G = (r0[xm] + r0[xp] + rm1[c] + rp1[c] + 2) >> 2;
             R = (rm1[xm] + rm1[xp] + rp1[xm] + rp1[xp] + 2) >> 2; break;
    default: G = own;
             if (color_id(ph, xm, r) == 0) { R = (r0[xm] + r0[xp] + 1) >> 1; B = (rm1[c] + rp1[c] + 1) >> 1; }
             else                          { B = (r0[xm] + r0[xp] + 1) >> 1; R = (rm1[c] + rp1[c] + 1) >> 1; }
    }
    R = (uint32_t)(R * awb.r); G = (uint32_t)(G * awb.g); B = (uint32_t)(B * awb.b);
}

void PreviewConverter::load_window(const uint8_t* raw8, int r) {
    for (int i = -1; i <= 1; ++i) {
        int rr = std::clamp(r + i, 0, sh_ - 1);
        memcpy(lb_[i + 1], raw8 + (size_t)rr * sw_, sw_);
    }
}

void PreviewConverter::configure_letterbox(int sw, int sh, int dw, int dh, BayerPhase ph, const Awb& awb) {
    sw_ = sw; sh_ = sh; dw_ = dw; dh_ = dh; ph_ = ph; awb_ = awb;
    for (auto& p : lb_)
        if (!p) p = (uint8_t*)heap_caps_malloc(sw, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    float s = std::min((float)dw / sw, (float)dh / sh);
    sx_ = sy_ = 1.0f / s;
    ox_ = (dw - (int)(sw * s)) / 2;
    oy_ = (dh - (int)(sh * s)) / 2;
}

void PreviewConverter::convert_letterbox(const uint8_t* raw8, uint16_t* fb) {
    int ow = dw_ - 2 * ox_, oh = dh_ - 2 * oy_;
    int last_r = -1;
    for (int y = 0; y < dh_; ++y) {
        uint16_t* dst = fb + (size_t)y * dw_;
        int yy = y - oy_;
        if (yy < 0 || yy >= oh) { memset(dst, 0, dw_ * 2); continue; }   // black bars
        int r = (int)(yy * sy_); if (r > sh_ - 1) r = sh_ - 1;
        if (r != last_r) { load_window(raw8, r); last_r = r; }
        for (int x = 0; x < dw_; ++x) {
            int xx = x - ox_;
            if (xx < 0 || xx >= ow) { dst[x] = 0; continue; }
            int c = (int)(xx * sx_); if (c > sw_ - 1) c = sw_ - 1;
            uint32_t R, G, B;
            demosaic(lb_[0], lb_[1], lb_[2], c, r, sw_, ph_, awb_, R, G, B);
            dst[x] = rgb565(R, G, B);
        }
    }
}
