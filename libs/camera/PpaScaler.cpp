#include "PpaScaler.h"
#include "esp_cache.h"
#include "esp_log.h"
#include <cmath>

static const char* TAG = "PpaScaler";

// Maximum acceptable aspect distortion (|crop_aspect/screen_aspect - 1|) for a
// combination to be considered; among acceptable ones the largest crop wins.
static constexpr double kMaxDistortion = 0.08;

esp_err_t PpaScaler::init(int sw, int sh, int dw, int dh) {
    sw_ = sw; sh_ = sh; dw_ = dw; dh_ = dh;

    // Search scale quanta k/16 (scale_x) and m/16 (scale_y), 1..64 -> 0.0625..4.0.
    // The PPA driver computes new_block = floor(block * k / 16):
    //   floor(cw*k/16) == dw  <=>  cw in [ceil(16*dw/k), floor((16*(dw+1)-1)/k)]
    double best_dist = 1e9;
    long   best_fov = -1;
    int bk = -1, bm = -1, bcw = 0, bch = 0;

    for (int k = 1; k <= 64; ++k) {
        int cw_lo = (16 * dw + k - 1) / k;
        int cw_hi = (16 * (dw + 1) - 1) / k;
        if (cw_lo > sw || cw_lo > cw_hi) continue;
        int cw = cw_hi < sw ? cw_hi : sw;          // largest crop for this k
        for (int m = 1; m <= 64; ++m) {
            int ch_lo = (16 * dh + m - 1) / m;
            int ch_hi = (16 * (dh + 1) - 1) / m;
            if (ch_lo > sh || ch_lo > ch_hi) continue;
            int ch = ch_hi < sh ? ch_hi : sh;
            double dist = std::fabs((double)cw * dh / ((double)ch * dw) - 1.0);
            long fov = (long)cw * ch;
            bool better;
            if (dist <= kMaxDistortion) {
                // among "almost distortion-free" combos — maximal field of view
                better = (best_dist > kMaxDistortion) || (fov > best_fov);
            } else {
                // none acceptable — minimal distortion
                better = (best_dist > kMaxDistortion) && (dist < best_dist);
            }
            if (better) {
                best_dist = dist; best_fov = fov;
                bk = k; bm = m; bcw = cw; bch = ch;
            }
        }
    }

    if (bk < 0) {
        ESP_LOGE(TAG, "no PPA scale combo for %dx%d -> %dx%d", sw, sh, dw, dh);
        return ESP_ERR_NOT_SUPPORTED;
    }

    // Latch the winning crop/scale and register the SRM client
    cw_ = bcw; ch_ = bch;
    ox_ = (sw - cw_) / 2; oy_ = (sh - ch_) / 2;
    sx_ = bk / 16.0f; sy_ = bm / 16.0f;           // k/16 is exactly representable in float
    ESP_LOGI(TAG, "crop %dx%d @(%d,%d), scale %.4fx%.4f (k=%d, m=%d), distortion=%.1f%%, fov=%.1f%%",
             cw_, ch_, ox_, oy_, sx_, sy_, bk, bm, best_dist * 100.0,
             100.0 * best_fov / ((double)sw * sh));

    ppa_client_config_t cfg = {};
    cfg.oper_type = PPA_OPERATION_SRM;
    cfg.max_pending_trans_num = 1;                 // blocking mode, no queue needed
    esp_err_t err = ppa_register_client(&cfg, &srm_);
    if (err != ESP_OK) ESP_LOGE(TAG, "ppa_register_client: %s", esp_err_to_name(err));
    return err;
}

void PpaScaler::deinit() {
    if (srm_) { ppa_unregister_client(srm_); srm_ = nullptr; }
}

void PpaScaler::set_wb(const PpaWb& wb) {
    wb_ = wb;
    wb_enabled_ = (wb.rq8 != 256 || wb.gq8 != 256 || wb.bq8 != 256);
    build_lut();
}

void PpaScaler::build_lut() {
    for (int i = 0; i < 32; ++i) { int v = i * wb_.rq8 >> 8; if (v > 31) v = 31; lut_r_[i] = (uint16_t)(v << 11); }
    for (int i = 0; i < 64; ++i) { int v = i * wb_.gq8 >> 8; if (v > 63) v = 63; lut_g_[i] = (uint16_t)(v << 5); }
    for (int i = 0; i < 32; ++i) { int v = i * wb_.bq8 >> 8; if (v > 31) v = 31; lut_b_[i] = (uint16_t)v; }
}

void PpaScaler::apply_wb(uint16_t* fb, size_t npix) {
    for (size_t i = 0; i < npix; ++i) {
        uint16_t v = fb[i];
        fb[i] = (uint16_t)(lut_r_[(v >> 11) & 31] | lut_g_[(v >> 5) & 63] | lut_b_[v & 31]);
    }
}

esp_err_t PpaScaler::convert(const void* src, void* fb, size_t fb_size) {
    if (!srm_) return ESP_ERR_INVALID_STATE;

    // One blocking SRM pass: center crop of the source -> full destination
    ppa_srm_oper_config_t oper = {};
    oper.in.buffer         = src;
    oper.in.pic_w          = sw_;
    oper.in.pic_h          = sh_;
    oper.in.block_w        = cw_;
    oper.in.block_h        = ch_;
    oper.in.block_offset_x = ox_;
    oper.in.block_offset_y = oy_;
    oper.in.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;

    oper.out.buffer         = fb;
    oper.out.buffer_size    = fb_size;
    oper.out.pic_w          = dw_;
    oper.out.pic_h          = dh_;
    oper.out.block_offset_x = 0;
    oper.out.block_offset_y = 0;
    oper.out.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;

    oper.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
    oper.scale_x        = sx_;
    oper.scale_y        = sy_;
    oper.byte_swap      = byte_swap_;
    oper.mode           = PPA_TRANS_MODE_BLOCKING;

    esp_err_t err = ppa_do_scale_rotate_mirror(srm_, &oper);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SRM failed: %s", esp_err_to_name(err));
        return err;
    }

    if (wb_enabled_) {
        // PPA wrote fb via DMA: invalidate the cache, otherwise the CPU reads the previous frame
        esp_cache_msync(fb, fb_size,
                        ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        apply_wb((uint16_t*)fb, (size_t)dw_ * dh_);
        // dirty CPU lines will be flushed by show() with its C2M msync
    }
    return ESP_OK;
}
