// The minimp3 implementation is included in exactly one .cpp, and the defines must precede the include
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "Mp3Decoder.h"

#include <cstring>
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char* TAG = "Mp3Decoder";

static inline uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// Frame count from the Xing/Info header (VBR and many CBR files). 0 if the tag is absent.
// hdr points at the 4-byte header of the first frame.
static uint32_t xingFrameCount(const uint8_t* hdr, size_t len) {
    const bool mpeg1 = ((hdr[1] >> 3) & 3) == 3;
    const bool mono  = ((hdr[3] >> 6) & 3) == 3;
    const bool crc   = (hdr[1] & 1) == 0;

    size_t off = 4 + (crc ? 2 : 0) + (mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if (off + 12 > len) return 0;

    const uint8_t* x = hdr + off;
    if (memcmp(x, "Xing", 4) != 0 && memcmp(x, "Info", 4) != 0) return 0;
    if ((be32(x + 4) & 1) == 0) return 0;      // "frame count present" flag
    return be32(x + 8);
}

esp_err_t Mp3Decoder::open(const char* path) {
    close();

    f_ = fopen(path, "rb");
    if (!f_) {
        ESP_LOGE(TAG, "Failed to open file: %s", path);
        return ESP_FAIL;
    }

    fseek(f_, 0, SEEK_END);
    long file_size = ftell(f_);
    fseek(f_, 0, SEEK_SET);

    // Skip ID3v2 (size is stored in 4 bytes of 7 bits each)
    long audio_start = 0;
    uint8_t id3[10];
    if (fread(id3, 1, 10, f_) == 10 && memcmp(id3, "ID3", 3) == 0) {
        uint32_t tag = ((uint32_t)(id3[6] & 0x7F) << 21) | ((uint32_t)(id3[7] & 0x7F) << 14) |
                       ((uint32_t)(id3[8] & 0x7F) << 7)  |  (uint32_t)(id3[9] & 0x7F);
        audio_start = 10 + (long)tag + ((id3[5] & 0x10) ? 10 : 0);   // bit 4 = footer
    }
    if (audio_start >= file_size) {
        ESP_LOGE(TAG, "MP3: no audio data");
        close();
        return ESP_ERR_INVALID_SIZE;
    }
    fseek(f_, audio_start, SEEK_SET);

    // Decoder state and input buffer in internal RAM
    dec_ = (mp3dec_t*)heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    in_  = (uint8_t*)heap_caps_malloc(IN_BUF_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!dec_ || !in_) {
        ESP_LOGE(TAG, "Out of memory");
        close();
        return ESP_ERR_NO_MEM;
    }

    in_pos_ = 0;
    in_len_ = fread(in_, 1, IN_BUF_SIZE, f_);
    eof_    = in_len_ < IN_BUF_SIZE;

    // Probe the first frame (pcm = nullptr: header parsing only, nothing is decoded)
    mp3dec_init(dec_);
    mp3dec_frame_info_t fi = {};
    int  samples = 0;
    bool found   = false;
    size_t pos   = 0;
    while (pos < in_len_) {
        samples = mp3dec_decode_frame(dec_, in_ + pos, (int)(in_len_ - pos), nullptr, &fi);
        if (samples > 0) { found = true; break; }
        if (fi.frame_bytes == 0) break;
        pos += (size_t)fi.frame_bytes;
    }
    if (!found) {
        ESP_LOGE(TAG, "MP3: no valid frame found");
        close();
        return ESP_ERR_NOT_SUPPORTED;
    }

    in_pos_ = pos + (size_t)fi.frame_offset;     // start of the first frame (not consumed yet)

    info_.sample_rate = (uint32_t)fi.hz;
    info_.channels    = (uint8_t)fi.channels;

    // Duration: exact via Xing/Info, otherwise estimated from bitrate (correct for CBR)
    uint32_t xing = xingFrameCount(in_ + in_pos_, (size_t)(fi.frame_bytes - fi.frame_offset));
    if (xing > 0) {
        info_.duration_ms = (uint32_t)((uint64_t)xing * (uint32_t)samples * 1000 / (uint32_t)fi.hz);
    } else if (fi.bitrate_kbps > 0) {
        info_.duration_ms = (uint32_t)((uint64_t)(file_size - audio_start) * 8 / (uint32_t)fi.bitrate_kbps);
    }

    mp3dec_init(dec_);   // reset state after probing
    return ESP_OK;
}

int Mp3Decoder::read(int16_t* out, size_t max_frames) {
    if (!f_ || !dec_) return 0;
    if (max_frames < AUDIO_MIN_READ_FRAMES) return -1;

    for (;;) {
        size_t avail = in_len_ - in_pos_;

        // Refill when less than half of the buffer remains
        if (!eof_ && avail < IN_BUF_SIZE / 2) {
            memmove(in_, in_ + in_pos_, avail);
            in_pos_ = 0;
            in_len_ = avail;
            size_t want = IN_BUF_SIZE - in_len_;
            size_t n = fread(in_ + in_len_, 1, want, f_);
            in_len_ += n;
            if (n < want) eof_ = true;
            avail = in_len_;
        }
        if (avail == 0) return 0;

        mp3dec_frame_info_t fi = {};
        int samples = mp3dec_decode_frame(dec_, in_ + in_pos_, (int)avail, out, &fi);
        in_pos_ += (size_t)fi.frame_bytes;

        if (samples > 0) {
            if (fi.channels == 1) monoToStereoInPlace(out, (size_t)samples);
            return samples;
        }

        // samples == 0: either garbage/broken frame was skipped (frame_bytes > 0, continue),
        // or the buffer holds an incomplete frame (frame_bytes == 0)
        if (fi.frame_bytes == 0) {
            if (eof_) return 0;      // truncated file tail
            in_pos_ += 1;            // guard against an infinite loop
        }
    }
}

void Mp3Decoder::close() {
    if (f_) {
        fclose(f_);
        f_ = nullptr;
    }
    if (dec_) { heap_caps_free(dec_); dec_ = nullptr; }
    if (in_)  { heap_caps_free(in_);  in_  = nullptr; }
    in_pos_ = in_len_ = 0;
    eof_ = false;
    info_ = AudioInfo();
}
