#pragma once

#include "../libs/ST7701_MPI_FB.h"
#include "../libs/sdcard/SD_MMC.h"
//#include "../libs/AudioPlayer.h"

namespace test {
    void text(ST7701_MPI_FB<16>& tft);
    void draw(ST7701_MPI_FB<16>& tft);
    void touch(ST7701_MPI_FB<16>& tft, i2c_master_bus_handle_t i2c_handle);
    void gallery(ST7701_MPI_FB<16>& tft, SD_MMC& sd);
    void video(ST7701_MPI_FB<16>& tft, SD_MMC& sd);
    void camera(ST7701_MPI_FB<16>& tft, i2c_master_bus_handle_t i2c_handle,
                SD_MMC* sd = nullptr);
    void battery();
}