#pragma once
#include <cstdio>
#include "AudioDecoder.h"
#include "minimp3.h"      // declarations only here; the implementation lives in Mp3Decoder.cpp

/// MP3 (Layer III) decoder based on minimp3. A leading ID3v2 tag is skipped.
/// Output follows the AudioDecoder contract (PCM16 stereo).
class Mp3Decoder : public AudioDecoder {
public:
    Mp3Decoder() = default;
    ~Mp3Decoder() override { close(); }

    esp_err_t open(const char* path) override;
    int  read(int16_t* out, size_t max_frames) override;
    void close() override;

private:
    static constexpr size_t IN_BUF_SIZE = 16 * 1024;   // input buffer (minimp3 recommendation)

    FILE*      f_      = nullptr;
    mp3dec_t*  dec_    = nullptr;   // ~6.7 KB, on the heap rather than the stack
    uint8_t*   in_     = nullptr;
    size_t     in_pos_ = 0;         // start of unprocessed data
    size_t     in_len_ = 0;         // end of valid data
    bool       eof_    = false;
};
