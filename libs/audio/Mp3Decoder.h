#pragma once
#include <cstdio>
#include "AudioDecoder.h"
#include "minimp3.h"      // здесь только объявления; реализация в Mp3Decoder.cpp

// MP3 (Layer III) на базе minimp3. ID3v2 в начале файла пропускается.
class Mp3Decoder : public AudioDecoder {
public:
    Mp3Decoder() = default;
    ~Mp3Decoder() override { close(); }

    esp_err_t open(const char* path) override;
    int  read(int16_t* out, size_t max_frames) override;
    void close() override;

private:
    static constexpr size_t IN_BUF_SIZE = 16 * 1024;   // входной буфер (рекомендация minimp3)

    FILE*      f_      = nullptr;
    mp3dec_t*  dec_    = nullptr;   // ~6.7 КБ, в куче, а не на стеке
    uint8_t*   in_     = nullptr;
    size_t     in_pos_ = 0;         // начало необработанных данных
    size_t     in_len_ = 0;         // конец валидных данных
    bool       eof_    = false;
};
