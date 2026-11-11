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
static VideoCapture video;
static PreviewConverter conv;


void audio_task(void* pvParameters) {
    player.init(main_i2c_bus);
    player.setVolume(30);
    for (auto& f : sd.get_file_list("/sdcard/music", ".mp3")) {
        std::string path = (f.front() == '/') ? f : std::string("/sdcard/music/") + f;
        if (player.playMp3File(path.c_str()) != ESP_OK) break;   // блокирует до конца трека
    }
    vTaskDelete(nullptr);
}

static void raw10x16_to_raw8(const uint16_t* src, uint8_t* dst, size_t n) {
    static int shift = -1;
    static bool first_call = true;
    
    if (first_call) {
        first_call = false;
        ESP_LOGI("MAIN", "raw10x16_to_raw8 called: n=%zu, src=%p, dst=%p", n, src, dst);
        uint16_t mx = 0;
        for (size_t i = 0; i < 4096 && i < n; ++i) if (src[i] > mx) mx = src[i];
        shift = (mx > 1023) ? 8 : 2;
        ESP_LOGI("MAIN", "raw10 probe: max=%u -> shift=%d", mx, shift);
    }
    
    for (size_t i = 0; i < n; ++i) {
        dst[i] = (uint8_t)(src[i] >> shift);
    }
}

static void raw10packed_to_raw8(const uint8_t* s, uint8_t* d, size_t npix) {
    for (size_t i = 0, j = 0; i + 3 < npix; i += 4, j += 5) {   // MIPI RAW10: 4 px = 5 байт
        d[i] = s[j]; d[i+1] = s[j+1]; d[i+2] = s[j+2]; d[i+3] = s[j+3];  // старшие 8 бит
    }
}

static void wb_fix_rgb565(uint16_t* px, size_t n, int rq8, int gq8, int bq8) {  // 256 = 1.0
    for (size_t i = 0; i < n; ++i) {
        uint16_t v = px[i];
        uint32_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
        r = (r * rq8) >> 8; g = (g * gq8) >> 8; b = (b * bq8) >> 8;
        if (r > 31) r = 31; 
        if (g > 63) g = 63; 
        if (b > 31) b = 31;
        px[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}

static void scale_rgb565_crop_center(const uint16_t* src, int sw, int sh,
                                     uint16_t* dst, int dw, int dh) {
    // окно портретного аспекта dw:dh по центру ландшафтного кадра sw x sh
    int cw = (int)((int64_t)sh * dw / dh);          // 728*480/800 = 436
    if (cw > sw) cw = sw;
    int ch = (int)((int64_t)cw * dh / dw);          // <= sh
    if (ch > sh) { ch = sh; cw = (int)((int64_t)ch * dw / dh); }
    const int x0 = (sw - cw) / 2, y0 = (sh - ch) / 2;   // (1288-436)/2=426, (728-726)/2=1
    const float sx = (float)cw / dw, sy = (float)ch / dh;
    for (int y = 0; y < dh; ++y) {
        int r = y0 + (int)(y * sy); if (r > sh - 1) r = sh - 1;
        const uint16_t* srow = src + (size_t)r * sw + x0;
        uint16_t* drow = dst + (size_t)y * dw;
        for (int x = 0; x < dw; ++x) {
            int c = (int)(x * sx); if (c > cw - 1) c = cw - 1;
            drow[x] = srow[c];
        }
    }
}

#include "driver/ppa.h"

static ppa_client_handle_t s_ppa = nullptr;

static void ppa_init_once() {
    if (s_ppa) return;
    ppa_client_config_t cc = {};
    cc.oper_type = PPA_OPERATION_SRM;              // Scale-Rotate-Mirror
    cc.max_pending_trans_num = 2;
    if (ppa_register_client(&cc, &s_ppa) != ESP_OK) {
        ESP_LOGE("PPA", "Failed to register client");
        s_ppa = nullptr;
    }
}

static bool ppa_scale_crop(const uint16_t* src, int sw, int sh, uint16_t* dst, int dw, int dh) {
    if (!s_ppa) return false;
    
    // Входной блок кратен 16 для PPA
    int cw = 432;  // 432 / 16 = 27 (кратно)
    int ch = 720;  // 720 / 16 = 45 (кратно)
    int x0 = (sw - cw) / 2;  // (1288-432)/2 = 428
    int y0 = (sh - ch) / 2;  // (728-720)/2 = 4
    
    // Выравниваем x0 по 16 пикселей (32 байта для RGB565)
    x0 = (x0 / 16) * 16;  // 428 → 416
    y0 = (y0 / 16) * 16;  // 4 → 0
    
    ppa_srm_oper_config_t cfg = {};
    
    cfg.in.buffer = (void*)src;
    cfg.in.pic_w = sw;
    cfg.in.pic_h = sh;
    cfg.in.block_w = cw;
    cfg.in.block_h = ch;
    cfg.in.block_offset_x = x0;
    cfg.in.block_offset_y = y0;
    cfg.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    
    cfg.out.buffer = (void*)dst;
    cfg.out.pic_w = dw;
    cfg.out.pic_h = dh;
    cfg.out.buffer_size = (size_t)dw * dh * 2;
    cfg.out.block_offset_x = 0;
    cfg.out.block_offset_y = 0;
    cfg.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    
    cfg.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
    cfg.scale_x = (float)dw / cw;  // 480/432 ≈ 1.111
    cfg.scale_y = (float)dh / ch;  // 800/720 ≈ 1.111
    cfg.mirror_x = false;
    cfg.mirror_y = false;
    cfg.mode = PPA_TRANS_MODE_BLOCKING;
    
    return ppa_do_scale_rotate_mirror(s_ppa, &cfg) == ESP_OK;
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

    ppa_init_once();

    while (true) {
        if (video.grab_frame(raw, video.frame_size(), 100) == ESP_OK) {
            if (video.pixfmt() == V4L2_PIX_FMT_RGB565) {
                // Очистить framebuffer чёрным (убирает мусор/рамки)
                memset(fb, 0, (size_t)LCD_H_RES * LCD_V_RES * 2);
                
                esp_cache_msync(raw, (size_t)video.width()*video.height()*2,
                            ESP_CACHE_MSYNC_FLAG_DIR_C2M);
                
                if (!ppa_scale_crop((const uint16_t*)raw, video.width(), video.height(),
                                fb, LCD_H_RES, LCD_V_RES)) {
                    // Fallback на софт
                    scale_rgb565_crop_center((const uint16_t*)raw, video.width(), video.height(),
                                            fb, LCD_H_RES, LCD_V_RES);
                }
                
                esp_cache_msync(fb, (size_t)LCD_H_RES*LCD_V_RES*2,
                            ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
                wb_fix_rgb565(fb, (size_t)LCD_H_RES * LCD_V_RES, 408, 230, 408);

            } else if (video.pixfmt() == V4L2_PIX_FMT_SBGGR10) {
                // RAW10 в 16-битном контейнере: конвертируем в RAW8
                raw10x16_to_raw8((const uint16_t*)raw, raw8,
                                (size_t)video.width() * video.height());
                conv.convert_letterbox(raw8, fb);
            } else if (video.pixfmt() == V4L2_PIX_FMT_SBGGR8) {
                // Чистый RAW8
                conv.convert_letterbox(raw, fb);
            } else {
                ESP_LOGW("MAIN", "Unknown format: %08X", (unsigned)video.pixfmt());
            }
            tft.show();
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
