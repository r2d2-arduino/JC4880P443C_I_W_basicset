// Camera.cpp
#include "Camera.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "esp_check.h"

esp_err_t Camera::init(I2CBus& bus, int w, int h) {
    ESP_RETURN_ON_ERROR(bus.add_device(0x36, 400000, &sccb_), "CAM", "sccb dev");
    ESP_RETURN_ON_ERROR(bus.probe(0x36, 100),                "CAM", "ov02c10 not on bus");

    w_ = w; h_ = h;

    // Правильная структура для ESP-IDF 5.5.5
    esp_cam_ctlr_csi_config_t cfg{};
    cfg.ctlr_id               = 0;
    cfg.h_res                 = w_;                    // НЕ width!
    cfg.v_res                 = h_;                    // НЕ height!
    cfg.lane_bit_rate_mbps    = 800;                   // таблица 2-1: 1080p60, 2 lanes
    cfg.input_data_color_type = CAM_CTLR_COLOR_RAW10;  // НЕ CAM_CTLR_FORMAT_RAW10!
    cfg.output_data_color_type = CAM_CTLR_COLOR_RAW10; // оставляем RAW для демозаики в софте
    cfg.data_lane_num         = 2;                     // НЕ num_data_lanes!
    cfg.byte_swap_en          = false;
    cfg.queue_items           = 1;

    ESP_RETURN_ON_ERROR(esp_cam_new_csi_ctlr(&cfg, &ctlr_), "CAM", "csi ctlr");
    return ESP_OK;
}

esp_err_t Camera::start() {
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_enable(ctlr_), "CAM", "enable");
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_start(ctlr_), "CAM", "start");
    return ESP_OK;
}

esp_err_t Camera::grab(uint8_t* dst, size_t size, uint32_t timeout_ms) {
    esp_cam_ctlr_trans_t trans{};
    trans.buffer = dst;
    trans.buflen = size;
    
    esp_err_t err = esp_cam_ctlr_receive(ctlr_, &trans, timeout_ms);
    if (err == ESP_OK) {
        // DMA писало в PSRAM мимо кэша CPU -> инвалидация перед чтением!
        esp_cache_msync(dst, trans.received_size, 
                       ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    return err;
}