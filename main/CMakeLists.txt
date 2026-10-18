idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
    REQUIRES 
        esp_lcd 
        esp_lcd_st7701
        esp_mm
        driver
)