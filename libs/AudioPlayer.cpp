#include "AudioPlayer.h"

#include <cmath>
#include <cstring>
#include <strings.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h" 

#include "WavDecoder.h"
#include "Mp3Decoder.h"

static const char* TAG = "AudioPlayer";

/* ---------- Аудио-пины JC4880P443C ---------- */
#define AUDIO_MCLK_IO   GPIO_NUM_12   // CODEC_I2SO_SCLK  (MCLK для ES8311 — обязателен)
#define AUDIO_BCLK_IO   GPIO_NUM_13   // CODEC_I2SO_BCLK
#define AUDIO_WS_IO     GPIO_NUM_10   // CODEC_I2SO_LRCK
#define AUDIO_DOUT_IO   GPIO_NUM_9    // CODEC_I2SO_DSDIN
#define AUDIO_PA_IO     GPIO_NUM_11   // SD усилителя NS4150 (дёргает драйвер ES8311)
#define AUDIO_I2C_PORT  I2C_NUM_0
#define AUDIO_I2C_SDA   GPIO_NUM_7
#define AUDIO_I2C_SCL   GPIO_NUM_8
#define ES8311_ADDR     0x18          // CE = GND

static constexpr uint32_t DMA_DESC_NUM  = 6;
static constexpr uint32_t DMA_FRAME_NUM = 240;
static constexpr size_t   BUF_FRAMES    = 2048;   // >= AUDIO_MIN_READ_FRAMES (1152)

AudioPlayer::~AudioPlayer() {
    if (tx_) { i2s_channel_disable(tx_); i2s_del_channel(tx_); tx_ = nullptr; }
    if (codec_if_) { codec_if_->mute(codec_if_, true); codec_if_->enable(codec_if_, false); } // PA -> 0
}

esp_err_t AudioPlayer::init() {
    if (codec_if_) return ESP_OK;
    ESP_RETURN_ON_ERROR(initCodec(), TAG, "codec init");
    return initI2S(44100);
}

/* ---------- Кодек: I2C-шина + ES8311, PA_PIN внутри драйвера ---------- */
esp_err_t AudioPlayer::initCodec() {
    audio_codec_i2c_cfg_t i2c_cfg = {};
    i2c_cfg.port = AUDIO_I2C_PORT;
    i2c_cfg.addr = ES8311_ADDR;
    i2c_if_ = audio_codec_new_i2c_bus(&i2c_cfg);
    if (!i2c_if_) return ESP_FAIL;

    es8311_codec_cfg_t cfg = {};
    cfg.ctrl_if     = i2c_if_;
    cfg.codec_mode  = ESP_CODEC_DEV_WORK_MODE_DAC;   // только воспроизведение
    cfg.pa_pin      = AUDIO_PA_IO;                   // NS4150: enable после open
    cfg.pa_reverted = false;
    cfg.master_mode = false;                         // ES8311 — slave, мастер — ESP32-P4
    cfg.use_mclk    = true;
    cfg.hw_gain     = 0;
    codec_if_ = es8311_codec_new(&cfg);
    if (!codec_if_) return ESP_FAIL;

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel         = 2;
    fs.sample_rate     = 44100;
    ESP_RETURN_ON_ERROR(codec_if_->open(codec_if_, &fs, sizeof(fs)) == 0 ? ESP_OK : ESP_FAIL,
                        TAG, "es8311 open");
    setVolume(volume_pct_.load());
    return ESP_OK;
}

/* ---------- I2S: создаётся один раз, дальше только reconfig clock ---------- */
esp_err_t AudioPlayer::initI2S(uint32_t sample_rate) {
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_desc_num  = DMA_DESC_NUM;
    cc.dma_frame_num = DMA_FRAME_NUM;
    cc.auto_clear    = true;                          // пауза/конец трека = тишина
    ESP_RETURN_ON_ERROR(i2s_new_channel(&cc, &tx_, nullptr), TAG, "i2s chan");

    i2s_std_config_t sc = {};
    sc.clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256; // ES8311 любит 256*Fs
    sc.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO);
    sc.gpio_cfg.mclk = AUDIO_MCLK_IO;
    sc.gpio_cfg.bclk = AUDIO_BCLK_IO;
    sc.gpio_cfg.ws   = AUDIO_WS_IO;
    sc.gpio_cfg.dout = AUDIO_DOUT_IO;
    sc.gpio_cfg.din  = I2S_GPIO_UNUSED;               // запись не нужна
    esp_err_t ret = i2s_channel_init_std_mode(tx_, &sc);
    if (ret != ESP_OK) { i2s_del_channel(tx_); tx_ = nullptr; return ret; }
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx_), TAG, "i2s enable");
    rate_ = sample_rate;
    return ESP_OK;
}

/* ---------- Смена частоты: I2S-такты + кодек, без пересоздания канала ---------- */
esp_err_t AudioPlayer::ensureFormat(uint32_t sample_rate) {
    if (rate_ == sample_rate) return ESP_OK;
    i2s_channel_disable(tx_);
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    clk.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    esp_err_t ret = i2s_channel_reconfig_std_clock(tx_, &clk);
    i2s_channel_enable(tx_);
    ESP_RETURN_ON_ERROR(ret, TAG, "i2s reconfig");
    rate_ = sample_rate;

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel         = 2;
    fs.sample_rate     = sample_rate;
    return (codec_if_->set_fs(codec_if_, &fs) == 0) ? ESP_OK : ESP_FAIL;
}

/* ---------- Громкость: процент -> дБ (логарифмическая кривая) ---------- */
void AudioPlayer::setVolume(int percent) {
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    volume_pct_ = percent;
    if (!codec_if_) return;
    if (percent == 0) { codec_if_->mute(codec_if_, true); return; }
    codec_if_->mute(codec_if_, false);
    codec_if_->set_vol(codec_if_, 20.0f * log10f(percent / 100.0f));  // 100% = 0 дБ
}

/* ---------- Диспетчер форматов ---------- */
static bool hasExtension(const char* path, const char* ext) {
    const char* dot = strrchr(path, '.');
    return dot && strcasecmp(dot, ext) == 0;
}
esp_err_t AudioPlayer::playFile(const char* p) {
    if (!p || !p[0]) return ESP_ERR_INVALID_ARG;
    if (hasExtension(p, ".wav")) return playWavFile(p);
    if (hasExtension(p, ".mp3")) return playMp3File(p);
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t AudioPlayer::playWavFile(const char* p) { WavDecoder d; return playDecoder(d, p); }
esp_err_t AudioPlayer::playMp3File(const char* p) { Mp3Decoder d; return playDecoder(d, p); }

/* ---------- Общий цикл: ничего не знает о форматах ---------- */
esp_err_t AudioPlayer::playDecoder(AudioDecoder& dec, const char* filepath) {
    if (!codec_if_ || !tx_) return ESP_ERR_INVALID_STATE;   // не вызвали init()
    if (state_.load() != State::Idle) return ESP_ERR_INVALID_STATE;

    ESP_RETURN_ON_ERROR(dec.open(filepath), TAG, "open %s", filepath);
    const AudioInfo& info = dec.info();
    ESP_LOGI(TAG, "%s | %lu Hz, %u ch, %lu ms", filepath,
             (unsigned long)info.sample_rate, info.channels, (unsigned long)info.duration_ms);

    esp_err_t ret = ensureFormat(info.sample_rate);
    if (ret != ESP_OK) { dec.close(); return ret; }

    int16_t* pcm = (int16_t*)heap_caps_malloc(BUF_FRAMES * 2 * sizeof(int16_t),
                                              MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!pcm) { dec.close(); return ESP_ERR_NO_MEM; }

    duration_ms_ = info.duration_ms;
    position_ms_ = 0;
    stop_req_ = false;
    pause_req_ = false;
    state_ = State::Playing;

    uint64_t played = 0;
    bool finished = false;
    while (!stop_req_) {
        if (pause_req_) {                       // DMA в это время играет тишину (auto_clear)
            state_ = State::Paused;
            while (pause_req_ && !stop_req_) vTaskDelay(pdMS_TO_TICKS(20));
            state_ = State::Playing;
            continue;
        }
        int frames = dec.read(pcm, BUF_FRAMES);
        if (frames == 0) { finished = true; break; }
        if (frames < 0)  { ret = ESP_FAIL; break; }

        size_t written = 0;
        if (i2s_channel_write(tx_, pcm, (size_t)frames * 4, &written, portMAX_DELAY) != ESP_OK) {
            ret = ESP_FAIL;
            break;
        }
        played += written / 4;                  // стерео-16: 4 байта на фрейм
        position_ms_ = (uint32_t)(played * 1000 / info.sample_rate);
    }

    if (finished) {
        duration_ms_ = position_ms_.load();     // у MP3 длительность оценочная — уточняем по факту
        vTaskDelay(pdMS_TO_TICKS(DMA_DESC_NUM * DMA_FRAME_NUM * 1000 / info.sample_rate + 10));
    }
    heap_caps_free(pcm);
    dec.close();
    state_ = State::Idle;
    ESP_LOGI(TAG, "Playback %s (%llu frames)", finished ? "finished" : "stopped",
             (unsigned long long)played);
    return ret;
}

void AudioPlayer::stop()   { pause_req_ = false; stop_req_  = true; }
void AudioPlayer::pause()  { pause_req_ = true; }
void AudioPlayer::resume() { pause_req_ = false; }