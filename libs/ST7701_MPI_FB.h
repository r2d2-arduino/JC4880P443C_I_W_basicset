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
        
        if (res) {
            // 2. Программно доворачиваем на 90 градусов (Landscape) для положений 1 и 3
            this->set_soft_rotation(rot == Rotation::DEGREE_90 || rot == Rotation::DEGREE_270);
        }
        return res;
    }

    void show(void) {
        //ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(this->panel_handle, 1, &this->buffer));
        uint16_t *screen = (uint16_t *)this->buffer;
        for (int y = 0; y < LCD_V_RES; y++) {
            uint16_t color;
            switch ((y / 100) % 8) {
                case 0: color = 0xF800; break;  // красный
                case 1: color = 0x07E0; break;  // зелёный
                case 2: color = 0x001F; break;  // синий
                case 3: color = 0xFFE0; break;  // жёлтый
                case 4: color = 0xF81F; break;  // пурпурный
                case 5: color = 0x07FF; break;  // голубой
                case 6: color = 0xFFFF; break;  // белый
                default: color = 0x0000; break; // чёрный
            }
            for (int x = 0; x < LCD_H_RES; x++) {
                screen[y * LCD_H_RES + x] = color;
            }
        }
        // CPU -> DMA: сбросить кэш в PSRAM. Без этого часть строк не доезжает!
        ESP_ERROR_CHECK(esp_cache_msync(this->buffer, LCD_H_RES * LCD_V_RES * sizeof(uint16_t),
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M));
    }

    uint8_t* get_framebuffer() {
        return this->buffer;
    }
};