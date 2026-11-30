#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"

/**
 * Single owner of the shared I2C bus (JC4880P443C: SDA=GPIO7, SCL=GPIO8).
 * Created once in app_main; consumers (touch, codec, camera...) receive the
 * handle and must NOT delete the bus. Clock speed is configured per DEVICE,
 * so one bus happily serves both 100k (codec) and 400k (touch) devices.
 */
class I2CBus {
public:
    struct Config {
        i2c_port_t port   = I2C_NUM_1;
        gpio_num_t sda    = GPIO_NUM_7;
        gpio_num_t scl    = GPIO_NUM_8;
        bool     pullups  = true;      // internal pull-ups (the board also has external ones)
        uint8_t  glitch   = 7;
    };

    I2CBus() = default;
    ~I2CBus();
    I2CBus(const I2CBus&) = delete;
    I2CBus& operator=(const I2CBus&) = delete;

    /// True when the bus was created by someone else (e.g. esp_video SCCB) and adopted here.
    bool adopted() const { return adopted_; }

    /// Idempotent: a repeated call returns ESP_OK.
    esp_err_t init(const Config& cfg);
    /// Releases the bus; must be called only by the owner.
    void      deinit();

    bool ready() const { return bus_ != nullptr; }
    i2c_master_bus_handle_t handle() const { return bus_; }
    i2c_port_t port() const { return cfg_.port; }

    /// Attaches a device with its own clock speed (100k codec, 400k touch, etc.).
    esp_err_t add_device(uint16_t addr, uint32_t scl_hz, i2c_master_dev_handle_t* out) const;
    /// Checks whether a device acknowledges the given address.
    esp_err_t probe(uint8_t addr, uint32_t timeout_ms = 50) const;
    /// Logs every responding address in the range (debug helper).
    void      scan(uint8_t from = 0x08, uint8_t to = 0x78) const;

    /// Fallback accessor for code that cannot receive a parameter (C callbacks).
    static I2CBus& instance();

private:
    bool adopted_ = false;
    Config cfg_{};
    i2c_master_bus_handle_t bus_ = nullptr;
};
