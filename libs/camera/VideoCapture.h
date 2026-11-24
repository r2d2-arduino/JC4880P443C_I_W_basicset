#pragma once
#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_err.h"

class VideoCapture {
public:
    /// Кадр во внутреннем mmap-буфере драйвера (zero-copy).
    /// Валиден от acquire_frame() до release_frame().
    struct Frame {
        const uint8_t* data = nullptr;
        size_t bytesused = 0;
        uint32_t pixfmt = 0;
        int index = -1;
    };

    esp_err_t init(i2c_master_bus_handle_t ext_i2c = nullptr);

    /// DQBUF без копирования: f.data указывает на буфер драйвера.
    /// Для чтения кадра CPU после acquire нужен sync_frame();
    /// для DMA-потребителей (PPA, 2D-DMA) — не нужен.
    esp_err_t acquire_frame(Frame& f);
    /// Инвалидация кэша — только если кадр будет читать CPU
    void sync_frame(const Frame& f);
    /// QBUF: вернуть кадр драйверу
    void release_frame(const Frame& f);

    /// Прежний API с копией: acquire + sync + memcpy + release
    esp_err_t grab_frame(uint8_t* rgb565_buffer, size_t buffer_size, uint32_t timeout_ms);

    /// Аппаратный WB модуля WBG в ISP (гейны относительно green=1.0).
    /// Ставится через V4L2_CID_USER_ESP_ISP_WB на ISP-устройстве /dev/video20,
    /// которое делит isp_proc с CSI-потоком /dev/video0: гейны применяются
    /// сразу (live-reconfigure). Вызывать после init() — узел video20
    /// существует только после esp_video_init().
    esp_err_t set_isp_wb(float red_gain, float blue_gain);

    int width() const { return width_; }
    int height() const { return height_; }
    void deinit();
    uint32_t pixfmt() const { return pixfmt_; }
    int frame_size() const { return frame_size_; }
    bool rgb565_accepted() const { return rgb565_accepted_; }
    bool is_raw10_16bit() const { return is_raw10_16bit_; }  // <-- ДОБАВИТЬ
    
private:
    int fd_ = -1;
    int isp_fd_ = -1;   // /dev/video20 — только для V4L2-контролов ISP (WB)
    int width_ = 0;
    int height_ = 0;
    uint8_t* frame_buffers_[4] = {};
    size_t frame_size_ = 0;
    uint32_t pixfmt_ = 0;
    bool rgb565_accepted_ = false;
    bool is_raw10_16bit_ = false;  // <-- ДОБАВИТЬ
    static constexpr int num_buffers_ = 4;
};