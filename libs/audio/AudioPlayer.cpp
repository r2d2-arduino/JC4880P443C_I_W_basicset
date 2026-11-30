#include "AudioPlayer.h"
#include "WavDecoder.h"
#include "Mp3Decoder.h"
#include "I2cCodecCtrl.h"

#include <cstring>
#include <strings.h>
#include "esp_check.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "AudioPlayer";

/* JC4880P443C pins — order cross-checked against the BSP demo */
#define AUDIO_MCLK_IO   GPIO_NUM_13
#define AUDIO_BCLK_IO   GPIO_NUM_12
#define AUDIO_WS_IO     GPIO_NUM_10
#define AUDIO_DOUT_IO   GPIO_NUM_9
#define AUDIO_DIN_IO    GPIO_NUM_48
#define AUDIO_PA_IO     GPIO_NUM_11
#define ES8311_ADDR     0x18

static constexpr size_t BUF_FRAMES = 2048;

esp_err_t AudioPlayer::initI2C() {
    i2c_if_ = i2c_codec_ctrl_new(i2c_bus_, ES8311_ADDR);      // handle comes from I2CBus — the bus stays shared
    if (!i2c_if_) { ESP_LOGE(TAG, "ctrl_if failed"); return ESP_FAIL; }
    return ESP_OK;
}

AudioPlayer::~AudioPlayer() {
    if (dev_) { esp_codec_dev_close(dev_); dev_ = nullptr; }
    if (codec_if_) codec_if_->enable(codec_if_, false);      // PA -> 0
    if (tx_) { i2s_channel_disable(tx_); i2s_del_channel(tx_); tx_ = nullptr; }
    if (rx_) { i2s_channel_disable(rx_); i2s_del_channel(rx_); rx_ = nullptr; }
}

esp_err_t AudioPlayer::init(I2CBus& bus) {
    if (dev_) return ESP_OK;
    if (!bus.ready()) { ESP_LOGE(TAG, "I2C bus not ready"); return ESP_ERR_INVALID_STATE; }
    i2c_bus_  = bus.handle();
    i2c_port_ = bus.port();

    ESP_LOGW(TAG, "probe before ctrl: %d", (int)i2c_master_probe(i2c_bus_, ES8311_ADDR, 50));
    ESP_RETURN_ON_ERROR(initI2C(), TAG, "i2c ctrl");
    ESP_RETURN_ON_ERROR(initI2S(44100), TAG, "i2s");
    ESP_LOGW(TAG, "probe after i2s : %d", (int)i2c_master_probe(i2c_bus_, ES8311_ADDR, 50));
    ESP_RETURN_ON_ERROR(initCodecDev(44100), TAG, "codec dev");
    setVolume(volume_pct_.load());
    ESP_LOGI(TAG, "init OK");
    return ESP_OK;
}

/* Full-duplex I2S: tx -> codec, rx <- codec (GPIO48). As in the demo. */
esp_err_t AudioPlayer::initI2S(uint32_t rate) {
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&cc, &tx_, &rx_), TAG, "i2s chan");

    i2s_std_config_t sc = {};
    sc.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    sc.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    sc.gpio_cfg.mclk = AUDIO_MCLK_IO;
    sc.gpio_cfg.bclk = AUDIO_BCLK_IO;
    sc.gpio_cfg.ws   = AUDIO_WS_IO;
    sc.gpio_cfg.dout = AUDIO_DOUT_IO;
    sc.gpio_cfg.din  = AUDIO_DIN_IO;
    esp_err_t ret = i2s_channel_init_std_mode(tx_, &sc);
    if (ret == ESP_OK) ret = i2s_channel_init_std_mode(rx_, &sc);
    if (ret == ESP_OK) ret = i2s_channel_enable(tx_);
    if (ret == ESP_OK) ret = i2s_channel_enable(rx_);
    if (ret != ESP_OK) { i2s_del_channel(tx_); i2s_del_channel(rx_); tx_ = rx_ = nullptr; }
    else rate_ = rate;
    return ret;
}

/* Exactly as in the demo: data_if(I2S) + codec_if -> esp_codec_dev */
esp_err_t AudioPlayer::initCodecDev(uint32_t rate) {
    // I2S data interface (both directions)
    audio_codec_i2s_cfg_t i2s_cfg = {};
    i2s_cfg.port      = I2S_NUM_0;
    i2s_cfg.tx_handle = tx_;
    i2s_cfg.rx_handle = rx_;
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    if (!data_if_) return ESP_FAIL;

    esp_codec_dev_hw_gain_t gain = {};
    gain.pa_voltage        = 5.0f;
    gain.codec_dac_voltage = 3.3f;

    // ES8311 codec interface with the PA enable pin
    es8311_codec_cfg_t cfg = {};
    cfg.ctrl_if     = i2c_if_;
    cfg.gpio_if     = audio_codec_new_gpio();
    cfg.codec_mode  = ESP_CODEC_DEV_WORK_MODE_BOTH;   // effective mode of the working demo
    cfg.pa_pin      = AUDIO_PA_IO;
    cfg.pa_reverted = false;
    cfg.master_mode = false;
    cfg.use_mclk    = true;
    cfg.digital_mic = false;
    cfg.invert_mclk = false;
    cfg.invert_sclk = false;
    cfg.hw_gain     = gain;
    codec_if_ = es8311_codec_new(&cfg);
    if (!codec_if_) return ESP_FAIL;

    // Combine both interfaces into one codec device and open it
    esp_codec_dev_cfg_t dev_cfg = {};
    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_IN_OUT;     // as in the speaker branch of the demo
    dev_cfg.codec_if = codec_if_;
    dev_cfg.data_if  = data_if_;
    dev_ = esp_codec_dev_new(&dev_cfg);
    if (!dev_) return ESP_FAIL;

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel         = 2;
    fs.sample_rate     = rate;
    return esp_codec_dev_open(dev_, &fs);
}

/* Track sample-rate change: close -> reconfig clock -> open (like bsp_extra_codec_set_fs) */
esp_err_t AudioPlayer::ensureFormat(uint32_t rate) {
    if (rate_ == rate) return ESP_OK;
    esp_codec_dev_close(dev_);
    i2s_channel_disable(tx_); i2s_channel_disable(rx_);
    i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    clk.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    esp_err_t ret = i2s_channel_reconfig_std_clock(tx_, &clk);
    i2s_channel_enable(tx_); i2s_channel_enable(rx_);
    if (ret != ESP_OK) return ret;
    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample = 16;
    fs.channel         = 2;
    fs.sample_rate     = rate;
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(dev_, &fs), TAG, "dev reopen");
    rate_ = rate;
    return ESP_OK;
}

void AudioPlayer::setVolume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    volume_pct_ = percent;
    if (dev_) esp_codec_dev_set_out_vol(dev_, percent);   // demo approach, percent directly
}

static bool hasExtension(const char* p, const char* e) {
    const char* d = strrchr(p, '.');
    return d && strcasecmp(d, e) == 0;
}
esp_err_t AudioPlayer::playFile(const char* p) {
    if (!p || !p[0]) return ESP_ERR_INVALID_ARG;
    if (hasExtension(p, ".wav")) return playWavFile(p);
    if (hasExtension(p, ".mp3")) return playMp3File(p);
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t AudioPlayer::playWavFile(const char* p) { WavDecoder d; return playDecoder(d, p); }
esp_err_t AudioPlayer::playMp3File(const char* p) { Mp3Decoder d; return playDecoder(d, p); }

esp_err_t AudioPlayer::playDecoder(AudioDecoder& dec, const char* filepath) {
    if (!dev_) return ESP_ERR_INVALID_STATE;              // init() was not called
    if (state_.load() != State::Idle) return ESP_ERR_INVALID_STATE;

    // Open the source and match the I2S/codec sample rate to it
    ESP_RETURN_ON_ERROR(dec.open(filepath), TAG, "open %s", filepath);
    const AudioInfo& info = dec.info();
    ESP_LOGI(TAG, "%s | %lu Hz, %u ch, %lu ms", filepath,
             (unsigned long)info.sample_rate, info.channels, (unsigned long)info.duration_ms);
    esp_err_t ret = ensureFormat(info.sample_rate);
    if (ret != ESP_OK) { dec.close(); return ret; }

    // DMA-friendly PCM chunk buffer in internal RAM
    int16_t* pcm = (int16_t*)heap_caps_malloc(BUF_FRAMES * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!pcm) { dec.close(); return ESP_ERR_NO_MEM; }

    duration_ms_ = info.duration_ms;
    position_ms_ = 0;
    stop_req_ = false; pause_req_ = false;
    state_ = State::Playing;

    // Streaming loop: decode a chunk, write it to the codec, track position;
    // pause/stop requests are honored between chunks
    uint64_t played = 0;
    bool finished = false;
    while (!stop_req_) {
        if (pause_req_) {
            state_ = State::Paused;
            while (pause_req_ && !stop_req_) vTaskDelay(pdMS_TO_TICKS(20));
            state_ = State::Playing;
            continue;
        }
        int frames = dec.read(pcm, BUF_FRAMES);
        if (frames == 0) { finished = true; break; }
        if (frames < 0)  { ret = ESP_FAIL; break; }
        if (esp_codec_dev_write(dev_, pcm, (size_t)frames * 4) != ESP_OK) { ret = ESP_FAIL; break; }
        played += frames;
        position_ms_ = (uint32_t)(played * 1000 / info.sample_rate);
    }
    if (finished) {
        duration_ms_ = position_ms_.load();
        vTaskDelay(pdMS_TO_TICKS(60));                    // DMA tail
    }
    heap_caps_free(pcm);
    dec.close();
    state_ = State::Idle;
    ESP_LOGI(TAG, "Playback %s (%llu frames)", finished ? "finished" : "stopped",
             (unsigned long long)played);
    return ret;
}

void AudioPlayer::stop()   { pause_req_ = false; stop_req_ = true; }
void AudioPlayer::pause()  { pause_req_ = true; }
void AudioPlayer::resume() { pause_req_ = false; }
