#pragma once
#include <atomic>
#include <cstdint>
#include "esp_err.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"     // типы audio_codec_*_if_t, esp_codec_dev_sample_info_t
#include "es8311_codec.h"           // es8311_codec_new
#include "AudioDecoder.h"

// Конвейер: файл -> декодер (WAV/MP3, PCM 16 бит стерео) -> I2S -> ES8311 -> NS4150
// Управление кодеком (I2C, fs, громкость, PA) — через esp_codec_dev.
class AudioPlayer {
public:
    enum class State : uint8_t { Idle, Playing, Paused };

    AudioPlayer() = default;
    ~AudioPlayer();
    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    esp_err_t init();                       // кодек + I2S, один раз

    // Блокирующие: возврат по окончании трека, stop() или ошибке.
    esp_err_t playFile(const char* filepath);   // формат по расширению
    esp_err_t playWavFile(const char* filepath);
    esp_err_t playMp3File(const char* filepath);

    void stop();                            // можно из другой задачи
    void pause();
    void resume();
    void setVolume(int percent);            // 0..100 -> аппаратная громкость ES8311 (дБ)

    State    getState()      const { return state_.load(); }
    bool     isPlaying()     const { return state_.load() == State::Playing; }
    uint32_t getDurationMs() const { return duration_ms_.load(); }
    uint32_t getPositionMs() const { return position_ms_.load(); }

private:
    esp_err_t initCodec();
    esp_err_t initI2S(uint32_t sample_rate);
    esp_err_t ensureFormat(uint32_t sample_rate);
    esp_err_t playDecoder(AudioDecoder& dec, const char* filepath);

    const audio_codec_ctrl_if_t* i2c_if_   = nullptr;
    const audio_codec_if_t*      codec_if_ = nullptr;
    i2s_chan_handle_t tx_   = nullptr;
    uint32_t            rate_ = 0;
    std::atomic<int>      volume_pct_{60};
    std::atomic<uint32_t> duration_ms_{0};
    std::atomic<uint32_t> position_ms_{0};
    std::atomic<State>    state_{State::Idle};
    std::atomic<bool>     stop_req_{false};
    std::atomic<bool>     pause_req_{false};
};