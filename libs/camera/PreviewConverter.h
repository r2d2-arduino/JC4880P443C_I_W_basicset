#pragma once
#include <cstdint>
#include <cstddef>

/// Bayer pattern phase of the sensor output.
enum BayerPhase : uint8_t { BAYER_RGGB = 0, BAYER_GRBG, BAYER_GBRG, BAYER_BGGR };

/// Software white balance gains (multipliers, green = 1.0).
struct Awb { float r = 1.8f, g = 1.0f, b = 1.5f; };

/**
 * CPU Bayer RAW8 -> RGB565 preview converter with nearest-neighbor scaling,
 * letterbox placement and a 3-row source window cache in internal RAM.
 * Also provides RAW10 -> RAW8 helpers for both sensor container layouts.
 */
class PreviewConverter {
public:
    /// Bayer RAW8 sw x sh -> screen dw x dh, letterbox without rotation (black bars).
    void configure_letterbox(int sw, int sh, int dw, int dh, BayerPhase ph, const Awb& awb);
    /// raw8 frame (sw*sh bytes) -> fb (dw*dh uint16_t RGB565).
    void convert_letterbox(const uint8_t* raw8, uint16_t* fb);

    /// RAW10 in a 16-bit container -> RAW8 (shift auto-detected on the first call).
    static void raw10x16_to_raw8(const uint16_t* src, uint8_t* dst, size_t n);
    /// MIPI packed RAW10 (4 pixels = 5 bytes) -> RAW8 (high 8 bits).
    static void raw10packed_to_raw8(const uint8_t* src, uint8_t* dst, size_t npix);
private:
    int sw_ = 0, sh_ = 0, dw_ = 0, dh_ = 0;
    int ox_ = 0, oy_ = 0;              // letterbox offsets
    float sx_ = 1.0f, sy_ = 1.0f;      // source-frame step per screen pixel
    BayerPhase ph_ = BAYER_BGGR;
    Awb awb_{};
    uint8_t* lb_[3] = {};              // 3 source rows in internal RAM
    void load_window(const uint8_t* raw8, int r);
};
