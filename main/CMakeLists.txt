idf_component_register(
    SRCS "main.cpp" "../libs/ST7701_MPI.cpp"
    INCLUDE_DIRS "."
    REQUIRES 
        esp_lcd 
        esp_lcd_st7701
        esp_mm
        driver
)