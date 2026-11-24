#pragma once

// Так как AXS15231B_QSPI_FB - это шаблонный класс, нам обязательно нужно 
// подключить его заголовок здесь, иначе компилятор не сможет распарсить сигнатуру.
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
                SD_MMC* sd = nullptr);   // превью OV02C10, не возвращает;
                                         // sd != nullptr — один тестовый снимок
                                         // в /sdcard/photos на первом кадре
}