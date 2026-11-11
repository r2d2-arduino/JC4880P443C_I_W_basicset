// Camera.h
#pragma once
#include "../I2CBus.h"
#include "esp_cam_ctlr.h"
#include "esp_cam_ctlr_csi.h"

class Camera {
public:
    esp_err_t init(I2CBus& bus, int w, int h);
    esp_err_t start();
    esp_err_t grab(uint8_t* dst, size_t size, uint32_t timeout_ms);
    int width()  const { return w_; }
    int height() const { return h_; }
private:
    i2c_master_dev_handle_t  sccb_{};
    esp_cam_ctlr_handle_t    ctlr_{};
    int w_ = 0, h_ = 0;
};