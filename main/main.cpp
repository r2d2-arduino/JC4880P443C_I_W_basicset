#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "../libs/ST7701_MPI_FB.h"

#include "test_helper.h"

extern "C" void app_main(void) {
    ST7701_MPI_FB<16> tft;
    tft.init();
    tft.backlight_set(20);

    tft.fill_screen( tft.get_color(Colors::MAGENTA) );

    test::text(tft);
    //tft.test_fill();

    tft.show();

    ESP_LOGI("MAIN", "=== SHOULD BE GREEN ===");
    while (1) vTaskDelay(pdMS_TO_TICKS(1000));
}