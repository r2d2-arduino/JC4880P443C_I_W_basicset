#pragma once

#include "ST7701_MPI.h"
#include "GFX_FB.h"

template <uint8_t BITS_PER_PIXEL>
class ST7701_MPI_FB : public ST7701_MPI, public GFX_FB<BITS_PER_PIXEL> {
public:
    ST7701_MPI_FB(Rotation rotation = Rotation::DEGREE_0)
        : ST7701_MPI(BITS_PER_PIXEL, rotation), 
          GFX_FB<BITS_PER_PIXEL>(LCD_H_RES, LCD_V_RES)
    {
        this->set_rotation(rotation);
    }

    static inline uint32_t rgb(uint8_t red, uint8_t green, uint8_t blue) {
        if constexpr (BITS_PER_PIXEL == 16) {
            // Базовое формирование 16-битного цвета (RGB565)
            uint16_t color = (((red >> 3) & 0x1F) << 11) | (((green >> 2) & 0x3F) << 5) | ((blue >> 3) & 0x1F);
            
            // Оригинальный вывод для Raspberry Pi Pico
            return (uint32_t) color;
        } else if constexpr (BITS_PER_PIXEL >= 18) {
            return ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
        }
        return 0; // Для 4-битного режима эта функция обычно не используется
    }

    void show(void) {
        // Размер пикселя в байтах: 2 для 16bpp, 3 для 18/24bpp.
        // Раньше здесь жёстко стоял sizeof(uint16_t) — при 18/24 битах DPI
        // считал буфер вдвое меньше нужного, отсюда и «поплывшие» полосы.
        const size_t bpp = this->bytes_per_pixel();
        const size_t fb_bytes = (size_t)LCD_H_RES * LCD_V_RES * bpp;

        // CPU -> DMA: сбросить кэш в PSRAM. Без этого часть строк не доезжает!
        ESP_ERROR_CHECK(esp_cache_msync(this->buffer, fb_bytes,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M));

        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(this->panel_handle, 0, 0, LCD_H_RES, LCD_V_RES, this->buffer));
    }

    uint8_t* get_framebuffer() {
        return this->buffer;
    }
};