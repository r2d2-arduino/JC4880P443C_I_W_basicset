# audio — playback pipeline

File → decoder (WAV/MP3, PCM16 stereo) → `esp_codec_dev` (I2S) → **ES8311**
codec → **NS4150** amplifier. All classes are plain C++ wrappers over
ESP-IDF / managed-component drivers, sharing the board I2C bus owned by
`libs/I2CBus`.

## Files

| File             | Purpose                                                        |
|------------------|----------------------------------------------------------------|
| `AudioPlayer.*`  | playback engine: I2S + codec bring-up, streaming loop, volume, pause/stop |
| `AudioDecoder.h` | decoder interface (always PCM16 stereo out) + mono→stereo helper |
| `WavDecoder.*`   | WAV parser: RIFF chunk walk, PCM 16-bit, 1–2 channels          |
| `Mp3Decoder.*`   | MP3 (Layer III) via minimp3: ID3v2 skip, Xing/Info duration    |
| `I2cCodecCtrl.*` | I2C → `audio_codec_ctrl_if_t` adapter on a shared bus handle   |
| `minimp3.h`      | third-party single-header MP3 decoder (implementation in `Mp3Decoder.cpp`) |

## Capabilities

- `playFile()` picks the decoder by extension (`.wav` / `.mp3`);
  `playWavFile()` / `playMp3File()` are also available directly.
- Playback is synchronous in the calling task; `stop()`, `pause()` and
  `resume()` are asynchronous requests honored between chunks.
- Sample rate is reconfigured per track (close → I2S clock reconfig → open).
- Hardware volume 0..100 via `esp_codec_dev_set_out_vol()`.
- Full-duplex I2S (tx + rx) as in the board BSP demo; PA enable on GPIO11.
- Position/duration reporting in milliseconds (`getPositionMs()` /
  `getDurationMs()`).

## Usage

```cpp
#include "libs/audio/AudioPlayer.h"

AudioPlayer player;
player.init(i2c_bus);              // I2CBus must be initialized first
player.setVolume(30);
player.playMp3File("/sdcard/music/track.mp3");   // blocks until done or stop()
```

Decoders can also be used standalone through the `AudioDecoder` interface:
output is always interleaved 16-bit stereo; `read()` buffers must hold at
least `AUDIO_MIN_READ_FRAMES` (1152) stereo frames.
