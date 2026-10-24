#pragma once
#include <cstdio>
#include "AudioDecoder.h"

// PCM 16 бит, 1-2 канала. Заголовок разбирается по чанкам (LIST и прочие пропускаются).
class WavDecoder : public AudioDecoder {
public:
    WavDecoder() = default;
    ~WavDecoder() override { close(); }

    esp_err_t open(const char* path) override;
    int  read(int16_t* out, size_t max_frames) override;
    void close() override;

private:
    FILE*    f_           = nullptr;
    uint32_t left_        = 0;   // сколько байт данных осталось
    uint8_t  frame_bytes_ = 4;   // байт на фрейм в файле (канал * 2)
};
