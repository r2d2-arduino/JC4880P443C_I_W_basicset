#pragma once
#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_err.h"

/**
 * V4L2 capture wrapper for the OV02C10 camera sensor (esp_video driver).
 * Provides zero-copy frame access to the driver's mmap buffers, optional
 * CPU cache sync, and hardware white balance via the ISP WBG module.
 */
class VideoCapture {
public:
    /// Frame inside the driver's internal mmap buffer (zero-copy).
    /// Valid from acquire_frame() until release_frame().
    struct Frame {
        const uint8_t* data = nullptr;
        size_t bytesused = 0;
        uint32_t pixfmt = 0;
        int index = -1;
    };

    /// Initializes esp_video, the sensor and the CSI stream; negotiates the pixel format.
    esp_err_t init(i2c_master_bus_handle_t ext_i2c = nullptr);

    /// DQBUF without copying: f.data points into the driver buffer.
    /// CPU readers need sync_frame() after acquire;
    /// DMA consumers (PPA, 2D-DMA) do not.
    esp_err_t acquire_frame(Frame& f);
    /// Cache invalidation — only needed when the CPU will read the frame.
    void sync_frame(const Frame& f);
    /// QBUF: return the frame to the driver.
    void release_frame(const Frame& f);

    /// Legacy copy API: acquire + sync + memcpy + release.
    esp_err_t grab_frame(uint8_t* rgb565_buffer, size_t buffer_size, uint32_t timeout_ms);

    /// Hardware white balance of the ISP WBG module (gains relative to green=1.0).
    /// Set via V4L2_CID_USER_ESP_ISP_WB on the ISP device /dev/video20, which
    /// shares isp_proc with the CSI stream /dev/video0: gains apply immediately
    /// (live-reconfigure). Call after init() — the video20 node exists only
    /// after esp_video_init().
    esp_err_t set_isp_wb(float red_gain, float blue_gain);

    int width() const { return width_; }
    int height() const { return height_; }
    void deinit();
    uint32_t pixfmt() const { return pixfmt_; }
    int frame_size() const { return frame_size_; }
    bool rgb565_accepted() const { return rgb565_accepted_; }
    bool is_raw10_16bit() const { return is_raw10_16bit_; }

private:
    int fd_ = -1;
    int isp_fd_ = -1;   // /dev/video20 — V4L2 ISP controls (WB) only
    int width_ = 0;
    int height_ = 0;
    uint8_t* frame_buffers_[4] = {};
    size_t frame_size_ = 0;
    uint32_t pixfmt_ = 0;
    bool rgb565_accepted_ = false;
    bool is_raw10_16bit_ = false;
    static constexpr int num_buffers_ = 4;
};
