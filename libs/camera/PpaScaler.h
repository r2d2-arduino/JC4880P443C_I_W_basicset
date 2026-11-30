#pragma once
#include <cstdint>
#include <cstddef>
#include "esp_err.h"
#include "driver/ppa.h"

/// White balance gains in Q8 (256 = 1.0); all 256 = WB disabled.
struct PpaWb { int rq8 = 256, gq8 = 256, bq8 = 256; };

/**
 * Hardware RGB565 scaling via PPA SRM: center crop + scale with exact
 * dw x dh fill (no black bars).
 *
 * PPA quantizes scale in 1/16 steps, so init() searches the quanta
 * (k/16, m/16) and crop sizes such that floor(crop*k/16) == dw and
 * floor(crop*m/16) == dh, with minimal aspect distortion (8% threshold)
 * and maximal field of view.
 *
 * Note: SRM is incompatible with flash encryption for buffers in external memory.
 */
class PpaScaler {
public:
    /// Searches a valid crop/scale combination and registers the PPA SRM client.
    esp_err_t init(int sw, int sh, int dw, int dh);
    void deinit();

    void set_wb(const PpaWb& wb);                 // rebuilds the LUTs; all 256 = off
    void set_byte_swap(bool on) { byte_swap_ = on; }  // when R/B come out swapped

    /// RGB565 frame (sw*sh) -> fb (dw*dh). Blocking PPA call;
    /// with WB enabled it also invalidates the fb cache and runs the LUT pass.
    esp_err_t convert(const void* src, void* fb, size_t fb_size);

    int crop_w() const { return cw_; }
    int crop_h() const { return ch_; }

private:
    void build_lut();
    void apply_wb(uint16_t* fb, size_t npix);

    ppa_client_handle_t srm_ = nullptr;
    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    int cw_ = 0, ch_ = 0, ox_ = 0, oy_ = 0;   // crop region and its offset
    float sx_ = 1.0f, sy_ = 1.0f;
    bool byte_swap_ = false;
    PpaWb wb_{};
    bool wb_enabled_ = false;
    uint16_t lut_r_[32] = {};   // LUT values pre-shifted into their RGB565 fields
    uint16_t lut_g_[64] = {};
    uint16_t lut_b_[32] = {};
};
