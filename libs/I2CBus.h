#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"

/**
 * Единственный владелец общей шины I2C (JC4880P443C: SDA=GPIO7, SCL=GPIO8).
 * Создаётся один раз в app_main; потребители (тач, кодек, камера...) получают
 * handle и НЕ должны удалять шину. Скорость задаётся на уровне УСТРОЙСТВА,
 * поэтому одна шина спокойно кормит и 100k (кодек), и 400k (тач).
 */
class I2CBus {
public:
    struct Config {
        i2c_port_t port   = I2C_NUM_1;
        gpio_num_t sda    = GPIO_NUM_7;
        gpio_num_t scl    = GPIO_NUM_8;
        bool     pullups  = true;      // внутренние подтяжки (внешние на плате тоже есть)
        uint8_t  glitch   = 7;
    };

    I2CBus() = default;
    ~I2CBus();
    I2CBus(const I2CBus&) = delete;
    I2CBus& operator=(const I2CBus&) = delete;

    bool adopted() const { return adopted_; }


    esp_err_t init(const Config& cfg);   // идемпотентно: повторный вызов = ESP_OK
    void      deinit();                       // зовёт только владелец

    bool ready() const { return bus_ != nullptr; }
    i2c_master_bus_handle_t handle() const { return bus_; }
    i2c_port_t port() const { return cfg_.port; }

    /// Устройство с собственной скоростью (100k кодек, 400k тач и т.д.)
    esp_err_t add_device(uint16_t addr, uint32_t scl_hz, i2c_master_dev_handle_t* out) const;
    esp_err_t probe(uint8_t addr, uint32_t timeout_ms = 50) const;
    void      scan(uint8_t from = 0x08, uint8_t to = 0x78) const;   // отладка

    static I2CBus& instance();   // для кода, куда параметр не передать (C‑колбэки)

private:
    bool adopted_ = false;
    Config cfg_{};
    i2c_master_bus_handle_t bus_ = nullptr;
};