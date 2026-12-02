// ─────────────────────────────────────────────────────────────
// Tab5Kb implementation — see Tab5Kb.h for protocol notes.
// ─────────────────────────────────────────────────────────────
#include "Tab5Kb.h"

#include <algorithm>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "esp_rom_sys.h"

static const char *TAG = "Tab5Kb";

esp_err_t Tab5Kb::init(const Config& cfg)
{
    if (m_dev) return ESP_OK;                        // idempotent
    if (!cfg.i2c_handle) return ESP_ERR_INVALID_ARG; // bus must already exist
    m_cfg = cfg;
    m_bus = cfg.i2c_handle;

    // Register ONLY our device — same contract as touch / codec.
    i2c_device_config_t d{};
    d.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    d.device_address  = cfg.address;
    d.scl_speed_hz    = cfg.freqHz ? cfg.freqHz : 100000;
    d.scl_wait_us     = cfg.sclWaitUs;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(m_bus, &d, &m_dev),
                        TAG, "add dev 0x%02X", cfg.address);

    // INT: input + pull-up + falling edge.
    gpio_config_t io{
        .pin_bit_mask = 1ULL << cfg.intPin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "int gpio");

    m_irqSem = xSemaphoreCreateBinary();
    if (!m_irqSem) return ESP_ERR_NO_MEM;

    esp_err_t err = gpio_install_isr_service(0);     // may already be installed by touch
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(cfg.intPin, &Tab5Kb::isrTrampoline, this),
                        TAG, "isr add");

    // Detect the keyboard and select Character Mode once (MODE write clears the
    // FIFO, which is fine here — no keys are queued yet at init time).
    m_connected = (readReg(REG_VERSION, &m_version, 1) == ESP_OK);
    if (m_connected) {
        m_connected = (writeReg(REG_MODE, MODE_CHAR) == ESP_OK);
        ESP_LOGI(TAG, "OK: fw v%u, addr 0x%02X", m_version, cfg.address);
    } else {
        ESP_LOGW(TAG, "keyboard not found at 0x%02X", cfg.address);
    }
    return m_connected ? ESP_OK : ESP_ERR_NOT_FOUND;
}

void Tab5Kb::deinit()
{
    gpio_isr_handler_remove(m_cfg.intPin);
    if (m_dev) { i2c_master_bus_rm_device(m_dev); m_dev = nullptr; }
    if (m_irqSem) { vSemaphoreDelete(m_irqSem); m_irqSem = nullptr; }
    m_bus = nullptr;            // forget the handle; never call i2c_del_master_bus()
    m_connected = false;
}

// Register read with a short retry, matching the official driver. We never
// reset the shared bus here: a stuck slave is left to its own firmware watchdog.
esp_err_t Tab5Kb::readReg(uint8_t reg, uint8_t* data, size_t len)
{
    esp_err_t err = ESP_OK;
    for (int i = 0; i < RETRY_COUNT; ++i) {
        err = i2c_master_transmit_receive(m_dev, &reg, 1, data, len, m_cfg.timeoutMs);
        if (err == ESP_OK) return ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return err;
}

esp_err_t Tab5Kb::writeReg(uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = {reg, value};
    esp_err_t err = ESP_OK;
    for (int i = 0; i < RETRY_COUNT; ++i) {
        err = i2c_master_transmit(m_dev, buf, sizeof(buf), m_cfg.timeoutMs);
        if (err == ESP_OK) return ESP_OK;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return err;
}

void IRAM_ATTR Tab5Kb::isrTrampoline(void* arg)
{
    auto* self = static_cast<Tab5Kb*>(arg);
    self->m_keyAvailable = true;

    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(self->m_irqSem, &hp);
    if (hp == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

bool Tab5Kb::consumeIrqFlag()
{
    return m_keyAvailable.exchange(false);
}

// Read one character event. 0x40 reports the packet length (modifier included);
// 0x50 serves that packet and pops it from the FIFO. We read len+1 bytes like the
// official driver — the slave wraps its TX buffer, so the extra byte is harmless
// and this stays correct whether or not the length counts the modifier.
esp_err_t Tab5Kb::readEvent(Event& ev)
{
    uint8_t len = 0;
    esp_err_t err = readReg(REG_CHAR_LEN, &len, 1);
    if (err != ESP_OK) return err;
    if (len == 0)      return ESP_ERR_NOT_FOUND;     // FIFO empty
    if (len > MAX_STR_LEN) return ESP_ERR_INVALID_SIZE;

    uint8_t buf[MAX_STR_LEN + 2]{};
    err = readReg(REG_DATA, buf, len + 1);
    if (err != ESP_OK) return err;

    ev.modifier = buf[0];
    ev.len = 0;
    for (uint8_t i = 1; i <= len; ++i) {
        const uint8_t b = buf[i];
        if ((b >= 32 && b <= 126) || b == 8 || b == 9 || b == 13)
            ev.text[ev.len++] = static_cast<char>(b);
    }
    ev.text[ev.len] = '\0';
    return ESP_OK;
}

// Writing 0 to INT_STA clears the status flags and pulls INT high, re-arming
// the falling edge for the next key. Without this the line stays asserted and
// the task would poll the bus continuously.
esp_err_t Tab5Kb::clearInterruptStatus()
{
    return writeReg(REG_INT_STA, 0x00);
}

// Drain a single event. On empty queue or a failed read we clear INT status and
// return; we deliberately do NOT bus-reset or rewrite MODE (a MODE write would
// discard every queued keypress, and a bus reset disturbs all shared-bus peers).
esp_err_t Tab5Kb::poll(Event& ev, uint32_t delayMs)
{
    (void)delayMs;
    const esp_err_t err = readEvent(ev);
    if (err != ESP_OK) {
        clearInterruptStatus();
        m_keyAvailable = false;
    }
    return err;
}

esp_err_t Tab5Kb::waitIrq(uint32_t timeoutMs)
{
    if (!m_irqSem) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(m_irqSem, pdMS_TO_TICKS(timeoutMs)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    esp_rom_delay_us(m_cfg.irqSettleUs);   // let the MCU finish filling the buffer
    return ESP_OK;
}
