#pragma once
#include <cstdio>
#include "AudioDecoder.h"

/// WAV decoder: PCM 16-bit, 1-2 channels. The header is parsed chunk by chunk
/// (LIST and other chunks are skipped). Output follows the AudioDecoder contract.
class WavDecoder : public AudioDecoder {
public:
    WavDecoder() = default;
    ~WavDecoder() override { close(); }

    esp_err_t open(const char* path) override;
    int  read(int16_t* out, size_t max_frames) override;
    void close() override;

private:
    FILE*    f_           = nullptr;
    uint32_t left_        = 0;   // data bytes remaining
    uint8_t  frame_bytes_ = 4;   // bytes per frame in the file (channels * 2)
};
