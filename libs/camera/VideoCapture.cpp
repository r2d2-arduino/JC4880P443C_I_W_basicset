#include "VideoCapture.h"
#include "esp_log.h"
#include "esp_cache.h"
#include "esp_video_init.h"
#include "esp_video_device.h"          // ESP_VIDEO_ISP1_DEVICE_NAME
#include "esp_video_isp_ioctl.h"       // V4L2_CID_USER_ESP_ISP_WB, esp_video_isp_wb_t
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/videodev2.h>
#include <unistd.h>
#include <errno.h>

#include <dirent.h>

#ifndef MAP_FAILED
#define MAP_FAILED ((void *) -1)
#endif

static const char* TAG = "VideoCapture";

esp_err_t VideoCapture::init(i2c_master_bus_handle_t ext_i2c) {
    ESP_LOGI(TAG, "Initializing esp_video for OV02C10...");

    // SCCB (sensor I2C): either adopt the shared bus or create our own
    esp_video_init_csi_config_t csi_config = {};
    if (ext_i2c) {
        csi_config.sccb_config.init_sccb  = false;     // the bus was not created by us
        csi_config.sccb_config.i2c_handle = ext_i2c;   // reuse the external one
    } else {
        csi_config.sccb_config.init_sccb = true;
        csi_config.sccb_config.i2c_config.port    = 1;
        csi_config.sccb_config.i2c_config.scl_pin = GPIO_NUM_8;
        csi_config.sccb_config.i2c_config.sda_pin = GPIO_NUM_7;
    }
    csi_config.sccb_config.freq = 100000;
    csi_config.reset_pin = GPIO_NUM_NC;
    csi_config.pwdn_pin = GPIO_NUM_NC;

    esp_video_init_config_t cam_config = {};
    cam_config.csi = &csi_config;

    esp_err_t err = esp_video_init(&cam_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_video_init failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "esp_video initialized successfully");

    // Probe the video nodes created by esp_video_init() and try RGB565 first
    const char* paths[] = {"/dev/video0","/dev/video1","/dev/video2","/dev/video10","/dev/video20"};
    for (const char* p : paths) {
        int fd = open(p, O_RDWR);
        if (fd < 0) continue;

        // Read the node's current format
        struct v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(fd, VIDIOC_G_FMT, &fmt);

        // Try to set RGB565
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;

        if (ioctl(fd, VIDIOC_S_FMT, &fmt) == 0) {
            // === SUCCESS === S_FMT accepted RGB565
            rgb565_accepted_ = true;
            ESP_LOGI(TAG, "%s: RGB565 accepted", p);
        } else {
            // === FAILURE === S_FMT rejected RGB565 (e.g. errno=22)
            rgb565_accepted_ = false;  // IMPORTANT: set false on failure!
            ESP_LOGW(TAG, "%s: RGB565 rejected (errno=%d) - fallback to default", p, errno);
            ioctl(fd, VIDIOC_G_FMT, &fmt);  // read the default format back
        }

        fd_ = fd;
        pixfmt_ = fmt.fmt.pix.pixelformat;  // either RGB565 or the default (BA81/BG10)
        break;
    }

    if (fd_ < 0) return ESP_ERR_NOT_FOUND;

    // Latch the geometry and derive the frame size from the pixel format
    struct v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ioctl(fd_, VIDIOC_G_FMT, &fmt);
    width_  = fmt.fmt.pix.width;
    height_ = fmt.fmt.pix.height;
    pixfmt_ = fmt.fmt.pix.pixelformat;

    if (pixfmt_ == V4L2_PIX_FMT_RGB565) {
        frame_size_ = (size_t)width_ * height_ * 2;
        is_raw10_16bit_ = false;
    } else if (pixfmt_ == V4L2_PIX_FMT_SBGGR10 || pixfmt_ == V4L2_PIX_FMT_SBGGR8) {
        // The driver may deliver RAW10 in a 16-bit container (2 bytes per pixel)
        // or packed (1.25 bytes per pixel).
        // Verified against the actual bytesused after the first grab.
        frame_size_ = (size_t)width_ * height_ * 2;  // assume a 16-bit container
        is_raw10_16bit_ = true;  // flag for correction in grab_frame
    } else {
        frame_size_ = (size_t)width_ * height_;
    }

    ESP_LOGI(TAG, "final: %dx%d size=%zu", width_, height_, frame_size_);

    // Request the mmap buffer queue
    struct v4l2_requestbuffers req = {};
    req.count = num_buffers_;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if (ioctl(fd_, VIDIOC_REQBUFS, &req) != 0) {
        ESP_LOGE(TAG, "VIDIOC_REQBUFS failed: %d", errno);
        close(fd_);
        fd_ = -1;
        return ESP_FAIL;
    }

    // Map each buffer into our address space and queue it to the driver
    for (int i = 0; i < num_buffers_; ++i) {
        struct v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (ioctl(fd_, VIDIOC_QUERYBUF, &buf) != 0) {
            ESP_LOGE(TAG, "VIDIOC_QUERYBUF failed for buf %d: %d", i, errno);
            close(fd_);
            fd_ = -1;
            return ESP_FAIL;
        }

        frame_buffers_[i] = (uint8_t*)mmap(NULL, buf.length, PROT_READ | PROT_WRITE,
                                           MAP_SHARED, fd_, buf.m.offset);
        if (frame_buffers_[i] == MAP_FAILED) {
            ESP_LOGE(TAG, "mmap failed for buf %d: %d", i, errno);
            close(fd_);
            fd_ = -1;
            return ESP_FAIL;
        }

        if (ioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
            ESP_LOGE(TAG, "VIDIOC_QBUF failed for buf %d: %d", i, errno);
            close(fd_);
            fd_ = -1;
            return ESP_FAIL;
        }
    }

    // Start streaming
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd_, VIDIOC_STREAMON, &type) != 0) {
        ESP_LOGE(TAG, "VIDIOC_STREAMON failed: %d", errno);
        close(fd_);
        fd_ = -1;
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Video streaming started with %d buffers", num_buffers_);
    return ESP_OK;
}

esp_err_t VideoCapture::acquire_frame(Frame& f) {
    if (fd_ < 0) return ESP_ERR_INVALID_STATE;

    struct v4l2_buffer buf = {};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;

    if (ioctl(fd_, VIDIOC_DQBUF, &buf) != 0) {
        if (errno == EAGAIN) return ESP_ERR_TIMEOUT;
        ESP_LOGE(TAG, "VIDIOC_DQBUF failed: %d", errno);
        return ESP_FAIL;
    }

    // Determine the format from the actual bytesused
    if      (buf.bytesused == (size_t)width_ * height_)        pixfmt_ = V4L2_PIX_FMT_SBGGR8;
    else if (buf.bytesused == (size_t)width_ * height_ * 5/4)  pixfmt_ = V4L2_PIX_FMT_SBGGR10P;
    else if (buf.bytesused == (size_t)width_ * height_ * 2)    pixfmt_ = V4L2_PIX_FMT_RGB565;

    f.data = frame_buffers_[buf.index];
    f.bytesused = buf.bytesused;
    f.pixfmt = pixfmt_;
    f.index = buf.index;
    return ESP_OK;
}

void VideoCapture::sync_frame(const Frame& f) {
    esp_cache_msync((void*)f.data, f.bytesused,
                    ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
}

void VideoCapture::release_frame(const Frame& f) {
    struct v4l2_buffer buf = {};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = f.index;
    if (ioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
        ESP_LOGW(TAG, "VIDIOC_QBUF failed: %d", errno);
    }
}

esp_err_t VideoCapture::grab_frame(uint8_t* rgb565_buffer, size_t buffer_size, uint32_t timeout_ms) {
    Frame f;
    esp_err_t err = acquire_frame(f);
    if (err != ESP_OK) return err;

    sync_frame(f);

    size_t copy_size = (f.bytesused > 0 && f.bytesused < buffer_size) ? f.bytesused : buffer_size;
    memcpy(rgb565_buffer, f.data, copy_size);

    release_frame(f);
    return ESP_OK;
}

esp_err_t VideoCapture::set_isp_wb(float red_gain, float blue_gain) {
    // Open the ISP control node lazily (exists only after esp_video_init)
    if (isp_fd_ < 0) {
        isp_fd_ = open(ESP_VIDEO_ISP1_DEVICE_NAME, O_RDWR);
        if (isp_fd_ < 0) {
            ESP_LOGE(TAG, "open %s failed: errno=%d", ESP_VIDEO_ISP1_DEVICE_NAME, errno);
            return ESP_FAIL;
        }
    }

    esp_video_isp_wb_t wb = {};
    wb.enable     = true;
    wb.red_gain   = red_gain;
    wb.blue_gain  = blue_gain;

    // Push the gains through a V4L2 extended control (live-reconfigure)
    struct v4l2_ext_control control = {};
    control.id   = V4L2_CID_USER_ESP_ISP_WB;
    control.p_u8 = (uint8_t*)&wb;

    struct v4l2_ext_controls controls = {};
    controls.ctrl_class = V4L2_CTRL_CLASS_USER;
    controls.count      = 1;
    controls.controls   = &control;

    if (ioctl(isp_fd_, VIDIOC_S_EXT_CTRLS, &controls) != 0) {
        ESP_LOGE(TAG, "VIDIOC_S_EXT_CTRLS(WB) failed: errno=%d", errno);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "ISP WB: red=%.3f blue=%.3f (green=1.0)", red_gain, blue_gain);
    return ESP_OK;
}

void VideoCapture::deinit() {
    if (isp_fd_ >= 0) {
        close(isp_fd_);
        isp_fd_ = -1;
    }
    if (fd_ >= 0) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(fd_, VIDIOC_STREAMOFF, &type);
        for (int i = 0; i < num_buffers_; ++i) {
            if (frame_buffers_[i] && frame_buffers_[i] != MAP_FAILED) {
                munmap(frame_buffers_[i], frame_size_);
            }
        }
        close(fd_);
        fd_ = -1;
    }
}
