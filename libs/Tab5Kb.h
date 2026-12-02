// ─────────────────────────────────────────────────────────────
// Tab5Kb — M5Stack Tab5 keyboard (STM32F030 slave) on a shared I2C bus.
// The driver does NOT own the bus: it receives an i2c_master_bus_handle_t
// and registers only its own device, same contract as touch / codec.
//
// Protocol notes (verified against M5Tab5-Keyboard-Internal-FW and the
// official m5_tab5_keyboard component):
//   0x00 INT_CFG, 0x01 INT_STA, 0x02 EVENT_NUM, 0x03 BRIGHTNESS
//   0x10 MODE, 0x40 CHAR_EVENT_LEN (packet size INCLUDING modifier),
//   0x50 CHAR_EVENT data (reading it pops one event), 0xFE VERSION.
//   Writing 0 to INT_STA de-asserts INT and re-arms the falling edge.
//   Writing MODE resets the event FIFO — never do it as "bus recovery".
// ─────────────────────────────────────────────────────────────
#pragma once

#include <atomic>
#include <cstdint>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

class Tab5Kb {
public:
    static constexpr uint8_t REG_INT_CFG  = 0x00;
    static constexpr uint8_t REG_INT_STA  = 0x01;   // interrupt status (write 0 to clear / de-assert INT)
    static constexpr uint8_t REG_EVENT_NUM= 0x02;   // queued event count
    static constexpr uint8_t REG_MODE     = 0x10;
    static constexpr uint8_t REG_CHAR_LEN = 0x40;   // char packet length, modifier included
    static constexpr uint8_t REG_DATA     = 0x50;   // char packet data, auto-pops one event
    static constexpr uint8_t REG_VERSION  = 0xFE;
    static constexpr uint8_t MODE_CHAR    = 0x02;
    static constexpr uint8_t DEFAULT_ADDR = 0x6D;
    static constexpr uint8_t MAX_STR_LEN  = 32;
    static constexpr int     RETRY_COUNT  = 2;      // per-transfer retries, like the official driver

    struct Config {
        i2c_master_bus_handle_t i2c_handle = nullptr;
        gpio_num_t intPin     = GPIO_NUM_30;
        uint8_t    address    = DEFAULT_ADDR;
        uint32_t   freqHz     = 100000;   // keyboard MCU is reliable at 100k
        int        timeoutMs  = 100;      // finite: bounds the NACK / bus-busy wait
        uint32_t   sclWaitUs  = 5000;     // tolerate slave clock stretching
        uint32_t   irqSettleUs= 1000;     // settle after INT fall before first read
    };

    struct Event {
        char    text[MAX_STR_LEN + 1]{};
        uint8_t len = 0;
        uint8_t modifier = 0;
    };

    bool intActive() const { return gpio_get_level(m_cfg.intPin) == 0; }

    esp_err_t init(const Config& cfg);
    void      deinit();

    bool    isConnected() const { return m_connected; }
    uint8_t version()     const { return m_version; }

    esp_err_t waitIrq(uint32_t timeoutMs);
    bool      consumeIrqFlag();
    esp_err_t readEvent(Event& ev);
    esp_err_t poll(Event& ev, uint32_t delayMs = 10);
    esp_err_t clearInterruptStatus();

private:
    static void IRAM_ATTR isrTrampoline(void* arg);
    esp_err_t readReg(uint8_t reg, uint8_t* data, size_t len);
    esp_err_t writeReg(uint8_t reg, uint8_t value);

    Config   m_cfg{};
    i2c_master_bus_handle_t m_bus = nullptr;   // not owned: bus lifetime belongs to I2CBus
    i2c_master_dev_handle_t m_dev = nullptr;   // we own only our device
    bool     m_connected = false;
    uint8_t  m_version = 0;
    std::atomic<bool> m_keyAvailable{false};
    SemaphoreHandle_t m_irqSem = nullptr;
};
