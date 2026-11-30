#pragma once

#include <atomic>
#include <cstdint>
#include "esp_err.h"
#include "driver/i2s_std.h"
#include "driver/i2c_master.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "AudioDecoder.h"
#include "../I2CBus.h"

/**
 * Audio playback pipeline:
 * File -> decoder (WAV/MP3, PCM16 stereo) -> esp_codec_dev(I2S) -> ES8311 -> NS4150
 *
 * playFile() picks the decoder by extension and streams the file synchronously
 * in the calling task; stop()/pause() are async requests honored between chunks.
 * The I2C bus is shared (owned by I2CBus), the sample rate is reconfigured per track.
 */
class AudioPlayer {
public:
    enum class State : uint8_t { Idle, Playing, Paused };

    AudioPlayer() = default;
    ~AudioPlayer();
    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    /// Brings up I2S + ES8311 on the shared I2C bus.
    esp_err_t init(I2CBus& bus);
    /// Plays a file, choosing WAV or MP3 decoder by extension.
    esp_err_t playFile(const char* filepath);
    esp_err_t playWavFile(const char* filepath);
    esp_err_t playMp3File(const char* filepath);

    void stop();
    void pause();
    void resume();
    void setVolume(int percent);            // 0..100, hardware volume via esp_codec_dev

    State    getState()      const { return state_.load(); }
    bool     isPlaying()     const { return state_.load() == State::Playing; }
    uint32_t getDurationMs() const { return duration_ms_.load(); }
    uint32_t getPositionMs() const { return position_ms_.load(); }

private:
    esp_err_t initI2C();
    esp_err_t initI2S(uint32_t rate);
    esp_err_t initCodecDev(uint32_t rate);
    esp_err_t ensureFormat(uint32_t rate);
    esp_err_t playDecoder(AudioDecoder& dec, const char* filepath);

    i2c_master_bus_handle_t     i2c_bus_ = nullptr;
    i2c_port_t i2c_port_ = I2C_NUM_0;
    const audio_codec_ctrl_if_t *i2c_if_ = nullptr;
    const audio_codec_if_t      *codec_if_ = nullptr;
    const audio_codec_data_if_t *data_if_ = nullptr;
    esp_codec_dev_handle_t       dev_ = nullptr;
    i2s_chan_handle_t tx_ = nullptr, rx_ = nullptr;
    uint32_t rate_ = 0;
    std::atomic<int>      volume_pct_{60};
    std::atomic<uint32_t> duration_ms_{0}, position_ms_{0};
    std::atomic<State>    state_{State::Idle};
    std::atomic<bool>     stop_req_{false}, pause_req_{false};
};
