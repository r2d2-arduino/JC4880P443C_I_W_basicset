idf_component_register(
    SRCS "main.cpp" "test_helper.cpp" "../libs/ST7701_MPI.cpp" "../libs/I2CBus.cpp"
        "../libs/sdcard/SD_FS.cpp" "../libs/sdcard/SD_MMC.cpp"
        "../libs/audio/AudioPlayer.cpp" "../libs/audio/Mp3Decoder.cpp" "../libs/audio/WavDecoder.cpp" "../libs/audio/I2cCodecCtrl.cpp"
        "../libs/JPEG_P4.cpp"
        "../libs/camera/PreviewConverter.cpp"
        "../libs/camera/PreviewScaler.cpp"
        "../libs/camera/PpaScaler.cpp"
        "../libs/camera/VideoCapture.cpp"
        "../libs/BatteryGauge.cpp"
        "../libs/Tab5Kb.cpp"
        "../libs/BrokerClientP4.cpp"
    INCLUDE_DIRS "."
    REQUIRES 
        esp_lcd 
        esp_lcd_st7701
        esp_lcd_touch_gt911
        esp_mm
        driver
        esp_timer
        #JPEG
        esp_jpeg esp_driver_jpeg esp_driver_ppa 
        #SDMMC reqs
        fatfs sdmmc esp_driver_sdmmc esp_driver_gpio
        esp_codec_dev
        #Camera
        esp_driver_cam esp_psram
        #WiFi
        esp_wifi_remote esp_event nvs_flash esp_netif esp_hosted lwip json
        #battery
        esp_adc
)