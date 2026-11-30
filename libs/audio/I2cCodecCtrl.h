#pragma once
#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_codec_dev.h"        // audio_codec_ctrl_if_t
#include "esp_codec_dev_defaults.h"
/**
 * I2C -> audio_codec_ctrl_if_t adapter for esp_codec_dev.
 * Works on top of a shared bus handle (does not own or delete the bus).
 * Replacement for the stock audio_codec_new_i2c_ctrl(), which is broken
 * in our version of the component.
 */
const audio_codec_ctrl_if_t *i2c_codec_ctrl_new(i2c_master_bus_handle_t bus,
                                                uint16_t addr,
                                                uint32_t scl_hz = 100000);
