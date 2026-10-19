#pragma once
#include "AXS15231B_QSPI.h"
#include "GFX_FB.h"

template <uint8_t BITS_PER_PIXEL>
class AXS15231B_QSPI_FB : public AXS15231B_QSPI, public GFX_FB<BITS_PER_PIXEL> {
public:
    AXS15231B_QSPI_FB(Rotation rotation = Rotation::DEGREE_0)
        : AXS15231B_QSPI(BITS_PER_PIXEL), 
          GFX_FB<BITS_PER_PIXEL>(LCD_H_RES, LCD_V_RES)
    {
        set_rotation(rotation);
    }

    bool set_rotation(Rotation rot) {
        // 1. Аппаратно ставим 0 или 180
        bool res = AXS15231B_QSPI::set_rotation(rot);
        
        if (res) {
            // 2. Программно доворачиваем на 90 градусов (Landscape) для положений 1 и 3
            this->set_soft_rotation(rot == Rotation::DEGREE_90 || rot == Rotation::DEGREE_270);
        }
        return res;
    }

    esp_err_t show(void) {
        if (!this->buffer || !this->panel_handle) return ESP_ERR_INVALID_STATE;

        while (xSemaphoreTake(this->trans_done_sem, 0) == pdTRUE) {}

        int pending = 0;   
        
        // ВАЖНО: Драйвер QSPI всегда забирает буфер в его физическом виде (320x480)
        uint16_t width  = this->phys_width;
        uint16_t height = this->phys_height;
        uint8_t bytes_pp = (BITS_PER_PIXEL == 16) ? 2 : 3;

        for (int y = 0; y < height; y += STRIP_LINES) {
            int y_end = (y + STRIP_LINES > height) ? height : y + STRIP_LINES;
            const uint8_t *src = this->buffer + (size_t)y * width * bytes_pp;

            esp_err_t err = esp_lcd_panel_draw_bitmap(this->panel_handle, 0, y, width, y_end, src);
            if (err != ESP_OK) return err;
            
            pending++;
            if (pending >= 2) {
                if (xSemaphoreTake(this->trans_done_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
                    return ESP_ERR_TIMEOUT;
                }
                pending--;
            }
        }

        while (pending > 0) {
            if (xSemaphoreTake(this->trans_done_sem, pdMS_TO_TICKS(500)) != pdTRUE) return ESP_ERR_TIMEOUT;
            pending--;
        }
        return ESP_OK;
    }

    uint8_t* get_framebuffer() {
        return this->buffer;
    }
};