#include "WavDecoder.h"
#include <cstring>
#include "esp_log.h"

static const char* TAG = "WavDecoder";

static inline uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

esp_err_t WavDecoder::open(const char* path) {
    close();

    f_ = fopen(path, "rb");
    if (!f_) {
        ESP_LOGE(TAG, "Failed to open file: %s", path);
        return ESP_FAIL;
    }

    fseek(f_, 0, SEEK_END);
    long file_size = ftell(f_);
    fseek(f_, 0, SEEK_SET);

    // Validate the RIFF/WAVE container
    uint8_t riff[12];
    if (fread(riff, 1, 12, f_) != 12 || memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        ESP_LOGE(TAG, "Not a valid WAV file");
        close();
        return ESP_ERR_INVALID_ARG;
    }

    bool     have_fmt = false, have_data = false;
    uint16_t tag = 0, channels = 0, bits = 0;
    uint32_t rate = 0, data_size = 0;

    // Walk the chunks until "data" is found
    uint8_t ck[8];
    while (fread(ck, 1, 8, f_) == 8) {
        uint32_t sz = le32(ck + 4);

        if (memcmp(ck, "fmt ", 4) == 0) {
            uint8_t fmt[16];
            if (sz < 16 || fread(fmt, 1, 16, f_) != 16) break;
            tag      = le16(fmt);
            channels = le16(fmt + 2);
            rate     = le32(fmt + 4);
            bits     = le16(fmt + 14);
            have_fmt = true;
            fseek(f_, (long)(sz - 16) + (long)(sz & 1), SEEK_CUR);
        } else if (memcmp(ck, "data", 4) == 0) {
            data_size = sz;
            have_data = true;
            break;
        } else {
            fseek(f_, (long)sz + (long)(sz & 1), SEEK_CUR);   // chunks are 2-byte aligned
        }
    }

    if (!have_fmt || !have_data) {
        ESP_LOGE(TAG, "WAV: fmt/data chunk not found");
        close();
        return ESP_ERR_INVALID_ARG;
    }
    // 1 = PCM, 0xFFFE = WAVE_FORMAT_EXTENSIBLE (accepted when it carries 16-bit PCM)
    if ((tag != 1 && tag != 0xFFFE) || bits != 16 || channels < 1 || channels > 2 || rate == 0) {
        ESP_LOGE(TAG, "Unsupported WAV (need PCM 16-bit, 1-2 ch): tag=%u bits=%u ch=%u",
                 tag, bits, channels);
        close();
        return ESP_ERR_NOT_SUPPORTED;
    }

    // The data size in the header is not always honest (streamed recordings):
    // clamp it to the actual file size
    long data_start = ftell(f_);
    uint32_t remain = (file_size > data_start) ? (uint32_t)(file_size - data_start) : 0;
    if (data_size == 0 || data_size > remain) data_size = remain;

    frame_bytes_ = (uint8_t)(channels * 2);
    left_ = data_size - (data_size % frame_bytes_);
    if (left_ == 0) {
        ESP_LOGE(TAG, "WAV: no audio data");
        close();
        return ESP_ERR_INVALID_SIZE;
    }

    info_.sample_rate = rate;
    info_.channels    = (uint8_t)channels;
    info_.duration_ms = (uint32_t)((uint64_t)(left_ / frame_bytes_) * 1000 / rate);
    return ESP_OK;
}

int WavDecoder::read(int16_t* out, size_t max_frames) {
    if (!f_ || left_ == 0) return 0;

    // For mono we read into the start of the buffer (it has twice the space needed)
    // and expand to stereo in place
    size_t want = max_frames * frame_bytes_;
    if (want > left_) want = left_;

    size_t n = fread(out, 1, want, f_);
    left_ = (n < want) ? 0 : left_ - (uint32_t)n;

    size_t frames = n / frame_bytes_;
    if (frames == 0) return 0;

    if (info_.channels == 1) monoToStereoInPlace(out, frames);
    return (int)frames;
}

void WavDecoder::close() {
    if (f_) {
        fclose(f_);
        f_ = nullptr;
    }
    left_ = 0;
    info_ = AudioInfo();
}
