#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "../libs/ST7701_MPI_FB.h"
#include "../libs/sdcard/SD_MMC.h"
#include "../libs/audio/AudioPlayer.h"

#include "../images/mount480x800.h"
#include "../libs/I2CBus.h"
#include "test_helper.h"
#include "esp_timer.h" 

#include "../libs/BrokerClientP4.h"
#include "../libs/Tab5Kb.h"

static I2CBus main_i2c_bus;
static AudioPlayer player;
static SD_MMC sd;
static Tab5Kb keyboard;

// Функция: keyboardTask() — спит на INT, вычитывает очередь целиком
static void keyboardTask(void *)
{
    Tab5Kb::Event ev{};
    for (;;) {
        keyboard.waitIrq(100);
        // Нет ни флага ISR, ни активного INT → клавиатура не готова, шину не трогаем
        if (!keyboard.consumeIrqFlag() && !keyboard.intActive()) continue;
        while (keyboard.poll(ev) == ESP_OK) {
            ESP_LOGI("KB", "text='%s' mod=0x%02X", ev.text, ev.modifier);
        }
    }
}

void audio_task(void* pvParameters) {
    player.init(main_i2c_bus);
    player.setVolume(30);
    for (auto& f : sd.get_file_list("/sdcard/music", ".mp3")) {
        std::string path = (f.front() == '/') ? f : std::string("/sdcard/music/") + f;
        if (player.playMp3File(path.c_str()) != ESP_OK) break; 
    }
    vTaskDelete(nullptr);
}

void ret_test(BrokerClientP4& client){
    if (client.connect()) {
        ESP_LOGI("APP", "WiFi OK, my IP=%s, server IP=%s",
                 client.currentIP().c_str(),
                 client.serverIP().c_str());
        
        char c_reply[512];
        int res = client.sendMsg("ret/meteo", c_reply, sizeof(c_reply));

        if (res > 0){
            printf( "Response: %s\n", c_reply);

            SensorVal temp = BrokerClientP4::getSensorValue(c_reply, "temp");
            const char* temp_val = "-";
            if (temp.success) {
                temp_val = temp.value.c_str();    
            }
            printf("Temp: %s\n", temp_val);

            SensorVal hum = BrokerClientP4::getSensorValue(c_reply, "hum");
            if (hum.success) {
                printf("Hum: %s\n", hum.value.c_str());
            }
        } else {
            printf( "No response!\n");
        }
    } else {
        ESP_LOGE("APP", "WiFi connect failed");
    }
}



extern "C" void app_main(void) {
    vTaskDelay(pdMS_TO_TICKS(2000));

    BrokerClientP4 client;

    I2CBus::Config i2c_cfg;                 // port0 / SDA7 / SCL8 / pullups
    if (main_i2c_bus.init(i2c_cfg) != ESP_OK) ESP_LOGE("MAIN", "I2C bus init failed");
    main_i2c_bus.scan(); 

    SD_MMC::Config p4_cfg;            // JC4880P443C (ESP32-P4)
    SD_MMC sd(p4_cfg);
    
    if (sd.mount() == ESP_OK) {
        sd.list_files("/sdcard/jpeg");
    }

    ST7701_MPI_FB<16> tft(Rotation::DEGREE_0);
    tft.backlight_set(20);

    tft.fill_screen( tft.get_color(Colors::BLACK) );
    
    uint64_t start_time = esp_timer_get_time(); 

    
    //test::text(tft);
    //test::draw(tft);
    //tft.draw_image(0, 0, 480, 800, mount480x800);
    
    uint64_t elapsed_us = esp_timer_get_time() - start_time;   
    float elapsed_ms = elapsed_us / 1000.0f;

    tft.show();

    printf("Draw screen time: %.1f ms (%llu us)\n", elapsed_ms, elapsed_us);



    //test::gallery(tft, sd);
    //test::video(tft, sd);
    //xTaskCreate(audio_task, "audio_task", 1024 * 32, NULL, 5, NULL);
    //test::camera(tft, main_i2c_bus.handle(), &sd);

    //test::touch(tft, main_i2c_bus.handle());
    
    

    //ret_test(client);

    //test::battery();

    Tab5Kb::Config kcfg{
        .i2c_handle = main_i2c_bus.handle(),
        .intPin     = GPIO_NUM_34,
        .freqHz     = 100000,          // ключевое изменение
    };
    if (keyboard.init(kcfg) != ESP_OK) {
        ESP_LOGW("APP", "keyboard absent, panel continues without it");
    } else {
        xTaskCreate(keyboardTask, "tab5kb", 4096, nullptr, 5, nullptr);
    }


    ESP_LOGI("MAIN", "=== END ===");
    while (1) vTaskDelay(pdMS_TO_TICKS(1000));
}


// *** P4 FB 16 800x480 *** //
// show   0.7
// text  13.6
// draw  15.8
// imag  25.0
// jpeg   8.4
