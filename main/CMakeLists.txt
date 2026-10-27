idf_component_register(
    SRCS "main.cpp" "test_helper.cpp" "../libs/ST7701_MPI.cpp" "../libs/I2CBus.cpp"
        "../libs/SD_FS.cpp" "../libs/SD_MMC.cpp"
        "../libs/AudioPlayer.cpp" "../libs/Mp3Decoder.cpp" "../libs/WavDecoder.cpp"
    INCLUDE_DIRS "."
    REQUIRES 
        esp_lcd 
        esp_lcd_st7701
        esp_lcd_touch_gt911
        esp_mm
        driver
        esp_timer
        esp_jpeg
        #SDMMC reqs
        fatfs sdmmc esp_driver_sdmmc esp_driver_gpio
        esp_codec_dev
)