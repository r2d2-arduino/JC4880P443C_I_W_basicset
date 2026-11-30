#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

/// Source parameters, known after open().
struct AudioInfo {
    uint32_t sample_rate = 0;   // Hz
    uint8_t  channels    = 0;   // channels in the source file (1 or 2)
    uint32_t duration_ms = 0;   // 0 = unknown
};

// Minimum output buffer size (in stereo frames) for read().
// One MP3 frame yields up to 1152 frames, so passing less is not allowed.
constexpr size_t AUDIO_MIN_READ_FRAMES = 1152;

/**
 * Decoder contract:
 *   * output is ALWAYS PCM, 16-bit, stereo, interleaved (L R L R ...);
 *     mono sources are expanded to stereo by the decoder itself;
 *   * sample rate = info().sample_rate.
 */
class AudioDecoder {
public:
    virtual ~AudioDecoder() = default;

    /// Opens the file and parses its header into info().
    virtual esp_err_t open(const char* path) = 0;

    // Writes up to max_frames stereo frames into out (buffer: max_frames * 2 int16).
    // Returns: >0 number of frames, 0 end of file, <0 error.
    virtual int read(int16_t* out, size_t max_frames) = 0;

    virtual void close() = 0;

    const AudioInfo& info() const { return info_; }

protected:
    AudioInfo info_;
};

/// Mono -> stereo expansion right in the buffer (walk backwards to avoid overwriting data).
inline void monoToStereoInPlace(int16_t* buf, size_t frames) {
    for (size_t i = frames; i-- > 0;) {
        const int16_t s = buf[i];
        buf[2 * i]     = s;
        buf[2 * i + 1] = s;
    }
}
