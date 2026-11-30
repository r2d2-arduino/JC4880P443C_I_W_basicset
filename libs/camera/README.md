# camera — capture and preview scaling

OV02C10 sensor support on ESP32-P4: zero-copy V4L2 capture plus hardware
and software paths for getting frames onto the display.

## Files

| File                | Purpose                                                     |
|---------------------|-------------------------------------------------------------|
| `VideoCapture.*`    | esp_video/V4L2 wrapper: init, DQBUF/QBUF, cache sync, ISP WB |
| `PpaScaler.*`       | hardware RGB565 crop+scale via PPA SRM (preferred path)      |
| `PreviewScaler.*`   | software RGB565 center-crop + bilinear scale with WB         |
| `PreviewConverter.*`| CPU Bayer RAW8 → RGB565 letterbox converter + RAW10 helpers  |

## Capabilities

- **Zero-copy capture** — `acquire_frame()` returns a pointer into the
  driver's mmap buffer; valid until `release_frame()`. CPU readers call
  `sync_frame()` (cache invalidate); DMA consumers (PPA, 2D-DMA) skip it.
  `grab_frame()` is the legacy acquire+copy API.
- **Format negotiation** — tries RGB565 first, falls back to the sensor
  default (Bayer RAW8/RAW10); actual layout is detected from `bytesused`.
- **Hardware white balance** — `set_isp_wb(red, blue)` programs the ISP
  WBG module through `/dev/video20` (live-reconfigure, green = 1.0).
- **Hardware preview** — `PpaScaler` searches 1/16-quantized scale/crop
  combinations that fill the destination exactly (no black bars) with
  minimal aspect distortion; one blocking SRM pass, optional LUT-based WB
  post-pass. Note: PPA SRM is incompatible with flash encryption for
  buffers in external memory.
- **Software fallbacks** — `PreviewScaler` (bilinear, Q8, two-row cache)
  for RGB565 sources; `PreviewConverter` (nearest + simple demosaic) for
  Bayer RAW sources, including packed and 16-bit-container RAW10 inputs.

## Typical pipeline

```cpp
VideoCapture cam;
cam.init(i2c_bus.handle());          // shared I2C as SCCB
cam.set_isp_wb(1.775f, 1.775f);      // hardware white balance

PpaScaler scaler;
scaler.init(cam.width(), cam.height(), tft.phys_width, tft.phys_height);

VideoCapture::Frame f;
if (cam.acquire_frame(f) == ESP_OK) {
    scaler.convert(f.data, tft.get_framebuffer(), fb_bytes);  // zero-copy -> PPA -> FB
    cam.release_frame(f);
    tft.show();
}
```

For JPEG snapshots of a captured RGB565 frame use the static
`JPEG_P4::encodeRgb565ToJpegFile()` (see `libs/JPEG_P4.h`).
