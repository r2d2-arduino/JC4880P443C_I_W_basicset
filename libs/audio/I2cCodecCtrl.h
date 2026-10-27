#pragma once
#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_codec_dev.h"        // audio_codec_ctrl_if_t
#include "esp_codec_dev_defaults.h"
/**
 * Адаптер I2C -> audio_codec_ctrl_if_t для esp_codec_dev.
 * Работает поверх общего bus-handle (шину не владеет, не удаляет).
 * Замена штатному audio_codec_new_i2c_ctrl(), нерабочему в нашей версии компонента.
 */
const audio_codec_ctrl_if_t *i2c_codec_ctrl_new(i2c_master_bus_handle_t bus,
                                                uint16_t addr,
                                                uint32_t scl_hz = 100000);