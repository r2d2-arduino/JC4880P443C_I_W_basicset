#pragma once
#include <cstdint>
#include <cstddef>
#include "esp_err.h"
#include "driver/ppa.h"

/// Коэффициенты WB в Q8 (256 = 1.0); все по 256 = WB выключен
struct PpaWb { int rq8 = 256, gq8 = 256, bq8 = 256; };

/// Аппаратный масштаб RGB565 через PPA SRM: центр-кроп + масштабирование
/// с точным заполнением dw x dh (без чёрных полос).
///
/// PPA квантует масштаб шагом 1/16, поэтому init() перебирает кванты
/// (k/16, m/16) и размеры кропа так, чтобы floor(crop*k/16) == dw и
/// floor(crop*m/16) == dh, с минимальным искажением пропорций (порог 8%)
/// и максимальным полем зрения.
///
/// Внимание: SRM несовместим с flash encryption для буферов во внешней памяти.
class PpaScaler {
public:
    esp_err_t init(int sw, int sh, int dw, int dh);
    void deinit();

    void set_wb(const PpaWb& wb);                 // перестраивает LUT; все 256 = off
    void set_byte_swap(bool on) { byte_swap_ = on; }  // если R/B перепутаны местами

    /// Кадр RGB565 (sw*sh) -> fb (dw*dh). Блокирующий вызов PPA;
    /// при включённом WB дополнительно инвалидирует кэш fb и проходится LUT.
    esp_err_t convert(const void* src, void* fb, size_t fb_size);

    int crop_w() const { return cw_; }
    int crop_h() const { return ch_; }

private:
    void build_lut();
    void apply_wb(uint16_t* fb, size_t npix);

    ppa_client_handle_t srm_ = nullptr;
    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    int cw_ = 0, ch_ = 0, ox_ = 0, oy_ = 0;   // область кропа и её отступ
    float sx_ = 1.0f, sy_ = 1.0f;
    bool byte_swap_ = false;
    PpaWb wb_{};
    bool wb_enabled_ = false;
    uint16_t lut_r_[32] = {};   // LUT уже сдвинуты в свои поля RGB565
    uint16_t lut_g_[64] = {};
    uint16_t lut_b_[32] = {};
};
