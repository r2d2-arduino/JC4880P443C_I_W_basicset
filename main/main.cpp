#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "../libs/ST7701_MPI_FB.h"
#include "../libs/sdcard/SD_MMC.h"
#include "../libs/audio/AudioPlayer.h"

//#include "../images/mount480x800_16b.h"
#include "../images/mount480x800.h"
#include "../libs/I2CBus.h"
#include "test_helper.h"

#include <linux/videodev2.h>

static I2CBus main_i2c_bus; 
static AudioPlayer player;
static SD_MMC sd;

#include "../libs/camera/VideoCapture.h"
#include "../libs/camera/PreviewConverter.h"
#include "../libs/camera/PreviewScaler.h"

#define PREVIEW_BILINEAR 1  // 0 = nearest (быстрее, WB отдельным проходом)

static VideoCapture video;
static PreviewConverter conv;
static PreviewScaler scaler;


void audio_task(void* pvParameters) {
    player.init(main_i2c_bus);
    player.setVolume(30);
    for (auto& f : sd.get_file_list("/sdcard/music", ".mp3")) {
        std::string path = (f.front() == '/') ? f : std::string("/sdcard/music/") + f;
        if (player.playMp3File(path.c_str()) != ESP_OK) break;   // блокирует до конца трека
    }
    vTaskDelete(nullptr);
}


#include "esp_timer.h"   // если ещё не подключён (esp_timer_get_time)

static void fps_tick() {
    static uint32_t fcnt = 0;      // static = состояние живёт между вызовами
    static int64_t  t0   = 0;
    if (t0 == 0) t0 = esp_timer_get_time();
    if (++fcnt >= 60) {            // окно 60 кадров ≈ 2 с при 30 fps
        int64_t dt = esp_timer_get_time() - t0;          // микросекунды
        ESP_LOGI("MAIN", "fps=%.1f, avg frame=%.1f ms",
                 fcnt * 1e6 / (double)dt, dt / 1000.0 / fcnt);
        fcnt = 0;
        t0 = esp_timer_get_time();
    }
}

extern "C" void app_main(void) {

    I2CBus::Config i2c_cfg;                 // port0 / SDA7 / SCL8 / pullups
    if (main_i2c_bus.init(i2c_cfg) != ESP_OK) ESP_LOGE("MAIN", "I2C bus init failed");
    main_i2c_bus.scan(); 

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

    /*SD_MMC::Config p4_cfg;            // JC4880P443C (ESP32-P4)
    SD_MMC sd(p4_cfg);

    //SD_FS* fs = &sd_p4;               // работа через указатель на базовый класс
    
    if (sd.mount() == ESP_OK) {
        sd.list_files("/sdcard/jpeg");
    }*/

    //test::gallery(tft, sd);
    //test::video(tft, sd);
    //xTaskCreate(audio_task, "audio_task", 1024 * 32, NULL, 5, NULL);

    //test::touch(tft, main_i2c_bus.handle());
    
    ESP_LOGI("MAIN", "=== END OF DRAWING ===");

    uint16_t* fb = (uint16_t*) tft.get_framebuffer();

    ESP_LOGI("MAIN", "fb align: %u", (unsigned)((uintptr_t)fb % 64));   // ждём не 0

    // Camera block
    ESP_ERROR_CHECK(video.init(main_i2c_bus.handle()));
    ESP_LOGI("MAIN", "Camera: %dx%d", video.width(), video.height());

    scaler.configure(video.width(), video.height(), LCD_H_RES, LCD_V_RES);
    scaler.set_bilinear(PREVIEW_BILINEAR);

    conv.configure_letterbox(video.width(), video.height(), LCD_H_RES, LCD_V_RES,
                         BAYER_BGGR, Awb{1.8f, 1.0f, 1.5f});

    // raw должен вмещать bytesused с запасом:
    uint8_t* raw = (uint8_t*)heap_caps_aligned_alloc(64, (size_t)video.width()*video.height()*2,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);

    uint8_t* raw8 = (uint8_t*)heap_caps_malloc((size_t)video.width()*video.height(),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);

    if (!raw8) {
        ESP_LOGE("MAIN", "Failed to allocate raw8 buffer!");
        return;
    }

    static int64_t tg = 0, ts = 0, th = 0; 
    static uint32_t nn = 0;

    while (true) {
        int64_t t0 = esp_timer_get_time();
        if (video.grab_frame(raw, video.frame_size(), 100) == ESP_OK) {
            int64_t t1 = esp_timer_get_time();
            if (video.pixfmt() == V4L2_PIX_FMT_RGB565) {
                scaler.convert((const uint16_t*)raw, fb);   // WB внутри, msync не нужны
            #if !PREVIEW_BILINEAR
                PreviewScaler::wb_fix(fb, (size_t)LCD_H_RES * LCD_V_RES, 408, 230, 408);
            #endif
            } else if (video.pixfmt() == V4L2_PIX_FMT_SBGGR10) {
                PreviewConverter::raw10x16_to_raw8((const uint16_t*)raw, raw8, (size_t)video.width() * video.height());
                conv.convert_letterbox(raw8, fb);
            } else if (video.pixfmt() == V4L2_PIX_FMT_SBGGR8) {
                conv.convert_letterbox(raw, fb);
            }
            int64_t t2 = esp_timer_get_time();
            tft.show();
            int64_t t3 = esp_timer_get_time();
            tg += t1 - t0; ts += t2 - t1; th += t3 - t2;
            if (++nn >= 60) {
                ESP_LOGI("MAIN", "stage ms: grab=%.1f scale=%.1f show=%.1f",
                        tg / 1000.0 / nn, ts / 1000.0 / nn, th / 1000.0 / nn);
                tg = ts = th = 0; nn = 0;
            }
            fps_tick();
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    while (1) vTaskDelay(pdMS_TO_TICKS(1000));
}

// *** P4 FB 16 800x480 *** //
// show   0.7
// text  13.6
// draw  15.8
// imag  25.0
// jpeg   8.4
