#include "test_helper.h"

#include <cstdio>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "../fonts/LibreBodoni_Bold_40pt.h"

#include "../libs/JPEG_P4.h"

#include <linux/videodev2.h>
#include "../libs/camera/VideoCapture.h"
#include "../libs/camera/PreviewConverter.h"
#include "../libs/camera/PreviewScaler.h"
#include "../libs/camera/PpaScaler.h"

#include "../libs/BatteryGauge.h"

namespace {
    #define PREVIEW_PPA 1       // 1 = PPA SRM hardware scaling (zero-copy), 0 = CPU software scaling
    #define PREVIEW_BILINEAR 1  // only for PREVIEW_PPA=0: 0 = nearest (faster, WB in a separate pass)
    #define PREVIEW_WB_ISP 1    // 1 = WB in ISP hardware (WBG, no CPU pass-through), 0 = WB via LUT pass-through after PPA
    // ISP WBG gains, relative to green=1.0. Initial estimate derived from previous Q8 gains.
    // LUT paths (408/230/408): r/g = b/g = 408/230 ≈ 1.775. The signal path is linear (ISP gamma is disabled by default), 
    // so the gains are close to the previous ones; these should be fine-tuned at the hardware level.
    #define ISP_WB_RED_GAIN  1.775f
    #define ISP_WB_BLUE_GAIN 1.775f

    VideoCapture cam;
    PreviewConverter conv;
    PreviewScaler scaler;
    PpaScaler ppa;

    void fps_tick() {
        static uint32_t fcnt = 0;      // static = state persists between calls
        static int64_t  t0   = 0;
        if (t0 == 0) t0 = esp_timer_get_time();
        if (++fcnt >= 60) {            // 60-frame window ≈ 2 s at 30 fps
            int64_t dt = esp_timer_get_time() - t0;          // ms
            ESP_LOGI("CAM", "fps=%.1f, avg frame=%.1f ms",
                     fcnt * 1e6 / (double)dt, dt / 1000.0 / fcnt);
            fcnt = 0;
            t0 = esp_timer_get_time();
        }
    }
}


namespace test {

    void text(ST7701_MPI_FB<16>& tft) {
        const char* text = "Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod tempor incididunt ut labore et dolore magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris nisi ut aliquip ex ea commodo consequat. Duis aute irure dolor in reprehenderit in voluptate velit esse cillum dolore eu fugiat nulla pariatur. Excepteur sint occaecat cupidatat non proident, sunt in culpa qui officia deserunt mollit anim id est laborum.";
        tft.draw_text(0, 0, text, tft.get_color(Colors::YELLOW), LibreBodoni_Bold_40pt);
    }

    void draw(ST7701_MPI_FB<16>& tft) {
        uint16_t SCREEN_WIDTH  = tft.screen_width;
        uint16_t SCREEN_HEIGHT = tft.screen_height;
        
        tft.fill_screen(tft.get_color(Colors::BLACK));
        tft.draw_ellipse(SCREEN_WIDTH >> 1, SCREEN_HEIGHT >> 1,
                        (SCREEN_WIDTH >> 1) - 2, (SCREEN_WIDTH >> 1) - 2,
                        tft.get_color(Colors::BLUE), 2);
        tft.fill_ellipse(SCREEN_WIDTH >> 2, SCREEN_HEIGHT - (SCREEN_HEIGHT >> 2) + 16,
                        SCREEN_WIDTH >> 2, SCREEN_WIDTH >> 2,
                        tft.get_color(Colors::YELLOW));
        tft.draw_rect(10, 10, (SCREEN_WIDTH >> 1) - 20, SCREEN_HEIGHT >> 2,
                    tft.get_color(Colors::RED), 2);
        tft.fill_rect(10, (uint16_t)(SCREEN_HEIGHT / 3), (SCREEN_WIDTH >> 1) - 20, SCREEN_HEIGHT >> 2,
                    tft.get_color(Colors::MAGENTA));
        
        uint16_t line_steps = SCREEN_HEIGHT / 8;
        for (uint16_t y = 0; y <= line_steps; y++) {
            tft.draw_line(0, 0, SCREEN_WIDTH - 1, y * 8, tft.get_color(Colors::GREEN));
        }
    }

    void touch(ST7701_MPI_FB<16>& tft, i2c_master_bus_handle_t i2c_handle) {
        bool has_toush = tft.init_touch(i2c_handle);
        bool was_touched = false;
        
        while (has_toush) {
            esp_lcd_touch_read_data(tft.touch_handle);
            esp_lcd_touch_point_data_t points[1] = {};
            uint8_t touch_cnt = 0;
            esp_lcd_touch_get_data(tft.touch_handle, points, &touch_cnt, 1);
            
            bool is_touched = (touch_cnt > 0);
            char touch_str_buf[256];
            
            if (is_touched && !was_touched) {
                std::snprintf(touch_str_buf, sizeof(touch_str_buf), "X = %d  Y = %d", points[0].x, points[0].y);
                const char* touch_str = touch_str_buf;

                ESP_LOGI( "TOUCH_DBG", "X=%u Y=%u ", points[0].x, points[0].y );
                
                tft.fill_screen(tft.get_color(Colors::BLACK));
                tft.draw_text(10, 100, touch_str, tft.get_color(Colors::YELLOW), LibreBodoni_Bold_40pt);
                tft.show();
            }
            was_touched = is_touched;
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }

    void gallery(ST7701_MPI_FB<16>& tft, SD_MMC& sd) {
        JPEG_P4 jpeg(tft);

        if (!jpeg.init()) {
            ESP_LOGE("JPEG", "JPEG init failed");
            return;
        }
        jpeg.setFit(JpegFit::FIT);
        //jpeg.setRotation(Rotation::DEGREE_0);
        jpeg.setAutoRotate(true);

        auto files = sd.get_file_list("/sdcard/jpeg", "", true);

        const size_t MAX_FILE_SIZE = 2 * 1024 * 1024;
        uint8_t* fileBuf = (uint8_t*)heap_caps_malloc(
            MAX_FILE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

        for (const auto& path : files) {
            size_t fileSize = 0;
            if (!sd.read_bin(path.c_str(), fileBuf, MAX_FILE_SIZE, fileSize)) {
                continue;
            }
            uint64_t t0 = esp_timer_get_time();
            jpeg.showJpegData(fileBuf, fileSize);   
            ESP_LOGI("JPEG", "Время: %.1f мс", (esp_timer_get_time() - t0) / 1000.0f);
            vTaskDelay(pdMS_TO_TICKS(2000));
        }

        heap_caps_free(fileBuf);
    }

    void video(ST7701_MPI_FB<16>& tft, SD_MMC& sd) {
        JPEG_P4 jpeg(tft);

        jpeg.setFit(JpegFit::FIT);
        jpeg.setRotation(Rotation::DEGREE_90);

        if (!jpeg.init()) {
            ESP_LOGE("MAIN", "JPEG init failed");
            return;
        }

        auto files = sd.get_file_list("/sdcard/video", ".avi", true);

        for (const auto& path : files) {
            uint64_t t0 = esp_timer_get_time();
            jpeg.playAviFile(path.c_str());
            ESP_LOGI("MAIN", "Время: %.1f мс", (esp_timer_get_time() - t0) / 1000.0f);
            //vTaskDelay(pdMS_TO_TICKS(2000));
            break;
        }

    }

    void camera(ST7701_MPI_FB<16>& tft, i2c_master_bus_handle_t i2c_handle, SD_MMC* sd) {
        uint16_t* fb = (uint16_t*)tft.get_framebuffer();
        ESP_LOGI("CAM", "fb align: %u", (unsigned)((uintptr_t)fb % 64));   

        ESP_ERROR_CHECK(cam.init(i2c_handle));
        ESP_LOGI("CAM", "Camera: %dx%d", cam.width(), cam.height());

        const size_t fb_bytes = (size_t)LCD_H_RES * LCD_V_RES * sizeof(uint16_t);

    #if PREVIEW_WB_ISP
        ESP_ERROR_CHECK(cam.set_isp_wb(ISP_WB_RED_GAIN, ISP_WB_BLUE_GAIN));
    #endif

    #if PREVIEW_PPA
        ESP_ERROR_CHECK(ppa.init(cam.width(), cam.height(), LCD_H_RES, LCD_V_RES));
        #if !PREVIEW_WB_ISP
        ppa.set_wb(PpaWb{408, 230, 408});
        #endif
    #else
        #if PREVIEW_WB_ISP
        scaler.configure(cam.width(), cam.height(), LCD_H_RES, LCD_V_RES, WbGains{256, 256, 256});
        #else
        scaler.configure(cam.width(), cam.height(), LCD_H_RES, LCD_V_RES);
        #endif
        scaler.set_bilinear(PREVIEW_BILINEAR);
    #endif

        conv.configure_letterbox(cam.width(), cam.height(), LCD_H_RES, LCD_V_RES,
                             BAYER_BGGR, Awb{1.8f, 1.0f, 1.5f});

        // `raw8` is only needed for `RAW10` within a 16-bit container (zero-copy: we no longer allocate a separate buffer 
        // for an entire `RGB565` frame — the PPA/CPU operate directly from the `V4L2` buffer).
        uint8_t* raw8 = nullptr;
        if (cam.pixfmt() == V4L2_PIX_FMT_SBGGR10) {
            raw8 = (uint8_t*)heap_caps_malloc((size_t)cam.width() * cam.height(),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
            if (!raw8) ESP_LOGE("CAM", "Failed to allocate raw8 buffer!");
        }

        static int64_t tg = 0, ts = 0, th = 0;
        static uint32_t nn = 0;
        bool snapshot_done = false;   // one test shot per run

        while (true) {
            int64_t t0 = esp_timer_get_time();
            VideoCapture::Frame f;
            if (cam.acquire_frame(f) == ESP_OK) {
                int64_t t1 = esp_timer_get_time();
                if (f.pixfmt == V4L2_PIX_FMT_RGB565) {
                #if PREVIEW_PPA
                    ppa.convert(f.data, fb, fb_bytes);   // The PPA reads the V4L2 buffer itself; msync is not needed.
                #else
                    cam.sync_frame(f);                 // CPU reads a frame — invalidate the cache
                    scaler.convert((const uint16_t*)f.data, fb);   // WB inner (bilinear)
                    #if !PREVIEW_BILINEAR && !PREVIEW_WB_ISP
                    PreviewScaler::wb_fix(fb, (size_t)LCD_H_RES * LCD_V_RES, 408, 230, 408);
                    #endif
                #endif
                } else if (f.pixfmt == V4L2_PIX_FMT_SBGGR10 && raw8) {
                    cam.sync_frame(f);
                    PreviewConverter::raw10x16_to_raw8((const uint16_t*)f.data, raw8, (size_t)cam.width() * cam.height());
                    conv.convert_letterbox(raw8, fb);
                } else if (f.pixfmt == V4L2_PIX_FMT_SBGGR8) {
                    cam.sync_frame(f);
                    conv.convert_letterbox(f.data, fb);
                }
                // --- Test shot: save the first RGB565 frame as a JPEG to /sdcard/photos ---
                if (!snapshot_done && sd && sd->is_mounted() &&
                    f.pixfmt == V4L2_PIX_FMT_RGB565) {
                    snapshot_done = true;
                    mkdir("/sdcard/photos", 0755);   // if it already exists — EEXIST, ignore it
                    const int next = (int)sd->get_file_list("/sdcard/photos", ".jpg").size() + 1;
                    char path[64];
                    std::snprintf(path, sizeof(path), "/sdcard/photos/IMG_%04d.jpg", next);
                    // The encoder reads the V4L2 buffer directly via DMA (zero-copy, without msync).
                    JPEG_P4::encodeRgb565ToJpegFile((const uint16_t*)f.data,
                                                    cam.width(), cam.height(), path);
                }
                cam.release_frame(f);
                int64_t t2 = esp_timer_get_time();
                tft.show();
                int64_t t3 = esp_timer_get_time();
                tg += t1 - t0; ts += t2 - t1; th += t3 - t2;
                if (++nn >= 60) {
                    ESP_LOGI("CAM", "stage ms: grab=%.1f scale=%.1f show=%.1f",
                            tg / 1000.0 / nn, ts / 1000.0 / nn, th / 1000.0 / nn);
                    tg = ts = th = 0; nn = 0;
                }
                fps_tick();
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }

        if (raw8) heap_caps_free(raw8);
    }

    void battery(){
        static BatteryGauge battery;
        // REPLACE with a real channel: GPIO16->ADC_CHANNEL_0 ... GPIO23->ADC_CHANNEL_7
        ESP_ERROR_CHECK(battery.init(ADC_UNIT_2, ADC_CHANNEL_4));

        while (true) {
            battery.update();
            ESP_LOGI("app", "BAT: %.0f mV, %u %%", battery.voltageMv(), battery.percent());
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
}