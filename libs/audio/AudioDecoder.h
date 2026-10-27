#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

// Параметры источника, известные после open()
struct AudioInfo {
    uint32_t sample_rate = 0;   // Гц
    uint8_t  channels    = 0;   // каналов в исходном файле (1 или 2)
    uint32_t duration_ms = 0;   // 0 = неизвестна
};

// Минимальный размер выходного буфера (в стерео-фреймах) для read().
// Один кадр MP3 даёт до 1152 фреймов, поэтому меньше передавать нельзя.
constexpr size_t AUDIO_MIN_READ_FRAMES = 1152;

// Контракт декодера:
//   * на выходе ВСЕГДА PCM, 16 бит, стерео, interleaved (L R L R ...);
//     моно-источники декодер сам превращает в стерео;
//   * частота дискретизации = info().sample_rate.
class AudioDecoder {
public:
    virtual ~AudioDecoder() = default;

    virtual esp_err_t open(const char* path) = 0;

    // Записывает в out до max_frames стерео-фреймов (буфер: max_frames * 2 int16).
    // Возвращает: >0 число фреймов, 0 конец файла, <0 ошибка.
    virtual int read(int16_t* out, size_t max_frames) = 0;

    virtual void close() = 0;

    const AudioInfo& info() const { return info_; }

protected:
    AudioInfo info_;
};

// Моно -> стерео прямо в буфере (идём с конца, чтобы не затереть данные).
inline void monoToStereoInPlace(int16_t* buf, size_t frames) {
    for (size_t i = frames; i-- > 0;) {
        const int16_t s = buf[i];
        buf[2 * i]     = s;
        buf[2 * i + 1] = s;
    }
}
