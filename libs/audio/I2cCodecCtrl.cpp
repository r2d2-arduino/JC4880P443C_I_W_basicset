#include "I2cCodecCtrl.h"
#include <cstdlib>
#include <cstring>

namespace {                      // колбэки по-прежнему приватные
struct I2cCtrlIf {
    audio_codec_ctrl_if_t base;
    i2c_master_dev_handle_t dev;
    bool opened;
};
int i2c_open(const audio_codec_ctrl_if_t *h, void *, int) { ((I2cCtrlIf*)h)->opened = true; return 0; }
bool i2c_is_open(const audio_codec_ctrl_if_t *h) { return ((I2cCtrlIf*)h)->opened; }
int i2c_close(const audio_codec_ctrl_if_t *h) { ((I2cCtrlIf*)h)->opened = false; return 0; }
int i2c_read_reg(const audio_codec_ctrl_if_t *h, int reg, int reg_len, void *data, int data_len) {
    auto *c = (I2cCtrlIf*)h;
    if (!c->dev || reg_len <= 0 || reg_len > 4) return -1;
    uint8_t rb[4];
    for (int i = 0; i < reg_len; i++) rb[i] = (uint8_t)(reg >> (8 * (reg_len - 1 - i)));
    return i2c_master_transmit_receive(c->dev, rb, reg_len, (uint8_t*)data, data_len, 100) == ESP_OK ? 0 : -1;
}
int i2c_write_reg(const audio_codec_ctrl_if_t *h, int reg, int reg_len, void *data, int data_len) {
    auto *c = (I2cCtrlIf*)h;
    if (!c->dev || reg_len <= 0 || reg_len + data_len > 8) return -1;
    uint8_t buf[8];
    for (int i = 0; i < reg_len; i++) buf[i] = (uint8_t)(reg >> (8 * (reg_len - 1 - i)));
    memcpy(&buf[reg_len], data, data_len);
    return i2c_master_transmit(c->dev, buf, reg_len + data_len, 100) == ESP_OK ? 0 : -1;
}
} // namespace

const audio_codec_ctrl_if_t *i2c_codec_ctrl_new(i2c_master_bus_handle_t bus, uint16_t addr, uint32_t scl_hz) {
    auto *c = (I2cCtrlIf*)calloc(1, sizeof(I2cCtrlIf));
    if (!c) return nullptr;
    i2c_device_config_t d = {};
    d.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    d.device_address  = addr;
    d.scl_speed_hz    = scl_hz;
    if (i2c_master_bus_add_device(bus, &d, &c->dev) != ESP_OK) { free(c); return nullptr; }
    c->base.open = i2c_open; c->base.is_open = i2c_is_open;
    c->base.read_reg = i2c_read_reg; c->base.write_reg = i2c_write_reg; c->base.close = i2c_close;
    c->opened = true;
    return &c->base;
}