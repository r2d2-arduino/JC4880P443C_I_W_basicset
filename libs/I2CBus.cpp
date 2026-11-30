#include "I2CBus.h"
#include "esp_check.h"
#include "esp_log.h"

static const char* TAG = "I2CBus";

I2CBus::~I2CBus() { deinit(); }

esp_err_t I2CBus::init(const Config& cfg) {
    if (bus_) return ESP_OK;
    cfg_ = cfg;

    // Quietly check whether the port is already taken (esp_video may have started earlier):
    // i2c_master_get_bus_handle() logs an ERROR inside the driver on an empty port.
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    const bool occupied = (i2c_master_get_bus_handle(cfg_.port, &bus_) == ESP_OK) && bus_;
    esp_log_level_set("i2c.master", ESP_LOG_INFO);        // restore the driver default level

    if (occupied) {
        adopted_ = true;
        ESP_LOGW(TAG, "port=%d already owned (esp_video sccb), handle adopted", (int)cfg_.port);
        return ESP_OK;
    }

    i2c_master_bus_config_t c = {};
    c.i2c_port          = cfg_.port;
    c.sda_io_num        = cfg_.sda;
    c.scl_io_num        = cfg_.scl;
    c.clk_source        = I2C_CLK_SRC_DEFAULT;
    c.glitch_ignore_cnt = cfg_.glitch;
    c.flags.enable_internal_pullup = cfg_.pullups;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&c, &bus_), TAG, "port=%d", (int)cfg_.port);
    adopted_ = false;
    ESP_LOGI(TAG, "shared bus ready: port=%d, sda=%d, scl=%d (owner)",
             (int)cfg_.port, (int)cfg_.sda, (int)cfg_.scl);
    return ESP_OK;
}

void I2CBus::deinit() {
    if (bus_ && !adopted_) i2c_del_master_bus(bus_);   // never delete a bus we do not own!
    bus_ = nullptr; adopted_ = false;
}

esp_err_t I2CBus::add_device(uint16_t addr, uint32_t scl_hz, i2c_master_dev_handle_t* out) const {
    if (!bus_ || !out) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t d = {};
    d.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    d.device_address  = addr;
    d.scl_speed_hz    = scl_hz ? scl_hz : 100000;
    return i2c_master_bus_add_device(bus_, &d, out);
}

esp_err_t I2CBus::probe(uint8_t addr, uint32_t timeout_ms) const {
    if (!bus_) return ESP_ERR_INVALID_STATE;
    return i2c_master_probe(bus_, addr, timeout_ms);
}

void I2CBus::scan(uint8_t from, uint8_t to) const {
    if (!bus_) return;
    for (uint8_t a = from; a <= to; a++)
        if (i2c_master_probe(bus_, a, 50) == ESP_OK)
            ESP_LOGW(TAG, "scan: device at 0x%02X", a);
}

I2CBus& I2CBus::instance() {
    static I2CBus s;      // fallback singleton; the primary path is an explicit object in app_main
    return s;
}
