#pragma once

#include "ST7701_MPI.h"
#include "GFX_FB.h"

/**
 * Display layer combining the ST7701_MPI panel driver with a GFX_FB
 * framebuffer: draw with the GFX_FB API, then call show() to flush the
 * whole frame to the panel over MIPI-DSI.
 */
template <uint8_t BITS_PER_PIXEL>
class ST7701_MPI_FB : public ST7701_MPI, public GFX_FB<BITS_PER_PIXEL> {
public:
    ST7701_MPI_FB(Rotation rotation = Rotation::DEGREE_0)
        : ST7701_MPI(BITS_PER_PIXEL, rotation),
          GFX_FB<BITS_PER_PIXEL>(LCD_H_RES, LCD_V_RES)
    {
        this->set_rotation(rotation);
    }

    /// Converts 8-bit R/G/B components to the native pixel value (no byte swap).
    static inline uint32_t rgb(uint8_t red, uint8_t green, uint8_t blue) {
        if constexpr (BITS_PER_PIXEL == 16) {
            // Build the 16-bit RGB565 color
            uint16_t color = (((red >> 3) & 0x1F) << 11) | (((green >> 2) & 0x3F) << 5) | ((blue >> 3) & 0x1F);

            // Native byte order (as in the original Raspberry Pi Pico code)
            return (uint32_t) color;
        } else if constexpr (BITS_PER_PIXEL >= 18) {
            return ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
        }
        return 0; // Not used in 4-bit mode
    }

    /// Flushes the framebuffer to the panel (cache writeback + DPI bitmap draw).
    void show(void) {
        // Pixel size in bytes: 2 for 16bpp, 3 for 18/24bpp.
        // This used to be hard-coded to sizeof(uint16_t) — with 18/24 bpp DPI
        // treated the buffer as half its real size, causing "drifting" stripes.
        const size_t bpp = this->bytes_per_pixel();
        const size_t fb_bytes = (size_t)LCD_H_RES * LCD_V_RES * bpp;

        // CPU -> DMA: write the cache back to PSRAM. Without this some rows never arrive!
        ESP_ERROR_CHECK(esp_cache_msync(this->buffer, fb_bytes,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M));

        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(this->panel_handle, 0, 0, LCD_H_RES, LCD_V_RES, this->buffer));
    }

    /// Direct access to the framebuffer memory (e.g. for zero-copy camera paths).
    uint8_t* get_framebuffer() {
        return this->buffer;
    }
};
