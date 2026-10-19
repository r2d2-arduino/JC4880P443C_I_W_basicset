#pragma once

#include "ST7701_MPI.h"
#include "GFX_FB.h"

template <uint8_t BITS_PER_PIXEL>
class ST7701_MPI_FB : public ST7701_MPI, public GFX_FB<BITS_PER_PIXEL> {
public:
    ST7701_MPI_FB(Rotation rotation = Rotation::DEGREE_0)
        : ST7701_MPI(BITS_PER_PIXEL), 
          GFX_FB<BITS_PER_PIXEL>(LCD_H_RES, LCD_V_RES)
    {
        set_rotation(rotation);
    }

    bool set_rotation(Rotation rot) {
        // 1. Аппаратно ставим 0 или 180
        bool res = ST7701_MPI::set_rotation(rot);
        
        /*if (res) {
            // 2. Программно доворачиваем на 90 градусов (Landscape) для положений 1 и 3
            this->set_soft_rotation(rot == Rotation::DEGREE_90 || rot == Rotation::DEGREE_270);
        }*/
        return res;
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
        // CPU -> DMA: сбросить кэш в PSRAM. Без этого часть строк не доезжает!
        /*ESP_ERROR_CHECK(esp_cache_msync(this->buffer, LCD_H_RES * LCD_V_RES * sizeof(uint16_t),
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M));*/

        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(this->panel_handle, 0, 0, LCD_H_RES, LCD_V_RES, this->buffer));
    }

    uint8_t* get_framebuffer() {
        return this->buffer;
    }
};