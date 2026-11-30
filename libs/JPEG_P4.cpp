
#include "JPEG_P4.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cerrno>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "freertos/semphr.h"
#include "driver/sdmmc_host.h"

static const char* TAG = "JPEG_P4";

// The PPA register stores scale as int(8 bits) + frac(4 bits): range [1/16, 256).
static constexpr uint32_t PPA_SCALE16_MIN = 1;
static constexpr uint32_t PPA_SCALE16_MAX = 4095;

static inline uint32_t alignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
static inline uint32_t ceilDiv(uint32_t a, uint32_t b)  { return (a + b - 1) / b; }
static inline uint32_t roundDiv(uint32_t a, uint32_t b) { return (a + b / 2) / b; }

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
static bool freadTag(FILE* f, char tag[4]) {
    return fread(tag, 1, 4, f) == 4;
}

static uint32_t freadU32(FILE* f) {
    uint8_t b[4];
    if (fread(b, 1, 4, f) != 4) return 0;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

JPEG_P4::~JPEG_P4() {
    deinit();
}

bool JPEG_P4::init() {
    if (m_ready) {
        ESP_LOGW(TAG, "Уже инициализирован");
        return true;
    }
    if (!m_tft) {
        ESP_LOGE(TAG, "Дисплей не привязан");
        return false;
    }

    // 1. Hardware decoder engine.
    jpeg_decode_engine_cfg_t engCfg = {
        .intr_priority = m_cfg.intr_priority,
        .timeout_ms    = m_cfg.timeout_ms,
    };
    esp_err_t ret = jpeg_new_decoder_engine(&engCfg, &m_decoder);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось создать декодер: %s", esp_err_to_name(ret));
        return false;
    }

    const uint16_t fbW = m_tft->phys_width;
    const uint16_t fbH = m_tft->phys_height;

    // 2. Base decoder output buffer: one display frame + 16-pixel padding
    //    (YUV420/422). It grows when a larger photo is shown — see ensureDecodeBuffer.
    const size_t paddedW = ((size_t)fbW + 15) & ~15u;
    const size_t paddedH = ((size_t)fbH + 15) & ~15u;
    if (!ensureDecodeBuffer(paddedW * paddedH * sizeof(uint16_t))) {
        deinit();
        return false;
    }

    // 3. PPA: scale/rotate/crop in one pass, straight into the framebuffer.
    //    No full-screen temporary buffer is needed at all — it is allocated
    //    lazily and only if PPA did not come up (see ensureRotateBuffer).
    if (m_cfg.usePpa) {
        ppaInit();
    }

    m_ready = true;
    ESP_LOGI(TAG, "Инициализирован: дисплей %ux%u, буфер декодера %u байт, PPA %s",
             fbW, fbH, (unsigned)m_decodeBufferSize,
             m_ppaSrm ? "активен" : "недоступен (программный путь)");
    return true;
}

void JPEG_P4::deinit() {
    // The ONLY place where persistent buffers are freed.
    ppaDeinit();
    if (m_rotateBuffer) {
        heap_caps_free(m_rotateBuffer);
        m_rotateBuffer     = nullptr;
        m_rotateBufferSize = 0;
    }
    if (m_decodeBuffer) {
        heap_caps_free(m_decodeBuffer);
        m_decodeBuffer     = nullptr;
        m_decodeBufferSize = 0;
    }
    if (m_decoder) {
        jpeg_del_decoder_engine(m_decoder);
        m_decoder = nullptr;
    }
    m_ready = false;
}

bool JPEG_P4::ppaInit() {
    // SRM client: scale/rotate/mirror of the decoded frame
    ppa_client_config_t srmCfg = {
        .oper_type             = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
        .data_burst_length     = PPA_DATA_BURST_LENGTH_128,
    };
    esp_err_t err = ppa_register_client(&srmCfg, &m_ppaSrm);
    if (err != ESP_OK) {
        m_ppaSrm = nullptr;
        ESP_LOGW(TAG, "PPA SRM недоступен (%s) — обработка программная",
                 esp_err_to_name(err));
        return false;
    }

    // FILL client: letterbox margins (optional)
    ppa_client_config_t fillCfg = {
        .oper_type             = PPA_OPERATION_FILL,
        .max_pending_trans_num = 1,
        .data_burst_length     = PPA_DATA_BURST_LENGTH_128,
    };
    err = ppa_register_client(&fillCfg, &m_ppaFill);
    if (err != ESP_OK) {
        // Not fatal: the CPU will fill the margins.
        m_ppaFill = nullptr;
        ESP_LOGW(TAG, "PPA FILL недоступен (%s) — поля заливает CPU",
                 esp_err_to_name(err));
    }
    return true;
}

void JPEG_P4::ppaDeinit() {
    if (m_ppaFill) { ppa_unregister_client(m_ppaFill); m_ppaFill = nullptr; }
    if (m_ppaSrm)  { ppa_unregister_client(m_ppaSrm);  m_ppaSrm  = nullptr; }
}

bool JPEG_P4::ensureDecodeBuffer(size_t need) {
    if (m_decodeBufferSize >= need) return true;

    if (need > m_cfg.maxDecodeBufferBytes) {
        ESP_LOGE(TAG, "Кадр требует %u байт выхода декодера, потолок %u байт. "
                      "Аппаратный декодер не умеет уменьшать изображение, поэтому ему "
                      "нужен буфер полного разрешения; поднимите Config::maxDecodeBufferBytes.",
                 (unsigned)need, (unsigned)m_cfg.maxDecodeBufferBytes);
        return false;
    }

    jpeg_decode_memory_alloc_cfg_t memCfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    // Allocate the new buffer first and only then free the old one: if PSRAM
    // cannot provide the chunk, the working buffer stays intact.
    size_t allocated = 0;
    uint8_t* p = (uint8_t*)jpeg_alloc_decoder_mem(need, &memCfg, &allocated);
    if (!p) {
        ESP_LOGE(TAG, "Не удалось выделить буфер декодера на %u байт", (unsigned)need);
        return false;
    }
    if (m_decodeBuffer) heap_caps_free(m_decodeBuffer);
    m_decodeBuffer     = p;
    m_decodeBufferSize = allocated;
    ESP_LOGI(TAG, "Буфер декодера вырос до %u байт", (unsigned)allocated);
    return true;
}

// ---------------------------------------------------------------------------
// Frame placement math
// ---------------------------------------------------------------------------

bool JPEG_P4::getJpegInfo(const uint8_t* jpegData, size_t jpegSize,
                          jpeg_decode_picture_info_t* info) {
    esp_err_t ret = jpeg_decoder_get_info(jpegData, jpegSize, info);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось разобрать заголовок JPEG: %s",
                 esp_err_to_name(ret));
        return false;
    }
    #ifdef JPEG_P4_LOG
    ESP_LOGI(TAG, "JPEG: %lux%lu, sample: %d",
             (unsigned long)info->width, (unsigned long)info->height,
             info->sample_method);
    #endif
    return true;
}

ppa_srm_rotation_angle_t JPEG_P4::toPpaAngle(Rotation rot) {
    // Public semantics are CLOCKWISE rotation; PPA rotates COUNTER-clockwise.
    switch (rot) {
        case Rotation::DEGREE_90:  return PPA_SRM_ROTATION_ANGLE_270;
        case Rotation::DEGREE_180: return PPA_SRM_ROTATION_ANGLE_180;
        case Rotation::DEGREE_270: return PPA_SRM_ROTATION_ANGLE_90;
        default:                   return PPA_SRM_ROTATION_ANGLE_0;
    }
}

void JPEG_P4::resolveDecodedSize(const jpeg_decode_picture_info_t& info,
                                 uint32_t outSize, uint32_t bytesPerPixel,
                                 uint32_t& picW, uint32_t& picH) {
    // The hardware decoder pads the frame up to the MCU boundary, so the row stride
    // can be larger than info.width (jpeg_parse_marker.c: mcux = hi[0]*8, mcuy = vi[0]*8;
    // jpeg_decode.c: out_size = process_h * process_v * bpp / 8).
    // Exact mcux/mcuy are not exposed — we derive them from the subsampling method
    // and cross-check against the actual out_size.
    uint32_t mcuX = 16, mcuY = 16;
    switch (info.sample_method) {
        case JPEG_DOWN_SAMPLING_YUV444: mcuX = 8;  mcuY = 8;  break;
        case JPEG_DOWN_SAMPLING_YUV422: mcuX = 16; mcuY = 8;  break;
        case JPEG_DOWN_SAMPLING_YUV420: mcuX = 16; mcuY = 16; break;
        case JPEG_DOWN_SAMPLING_GRAY:   mcuX = 8;  mcuY = 8;  break;
        default: break;
    }

    picW = alignUp(info.width,  mcuX);
    picH = alignUp(info.height, mcuY);
    if ((uint64_t)picW * picH * bytesPerPixel == outSize) {
        return;
    }

    // Mismatch — try the possible alignments (8/16) against the actual size.
    const uint32_t wCand[3] = { info.width,  alignUp(info.width,  8), alignUp(info.width,  16) };
    const uint32_t hCand[3] = { info.height, alignUp(info.height, 8), alignUp(info.height, 16) };
    for (uint32_t w : wCand) {
        for (uint32_t h : hCand) {
            if ((uint64_t)w * h * bytesPerPixel == outSize) {
                picW = w;
                picH = h;
                return;
            }
        }
    }

    ESP_LOGW(TAG, "Не удалось вывести MCU-размер кадра (out_size=%lu), беру выравнивание 16",
             (unsigned long)outSize);
    picW = alignUp(info.width,  16);
    picH = alignUp(info.height, 16);
}

void JPEG_P4::solveAxis(uint32_t scale16, uint32_t target, uint32_t srcN,
                        uint32_t& blockN, uint32_t& outN) {
    // Largest n such that floor(scale16 * n / 16) <= target.
    // The formula is identical to the one the PPA driver uses for the output block
    // (scale_int * n + scale_frag * n / 16 == floor(scale16 * n / 16)),
    // so the output can never overshoot the screen.
    uint32_t n = (uint32_t)(((uint64_t)target * 16 + 15) / scale16);
    if (n > srcN) n = srcN;
    if (n == 0)   n = 1;
    blockN = n;
    outN   = (uint32_t)((uint64_t)scale16 * n / 16);
}

uint32_t JPEG_P4::refineScale(uint32_t start, uint32_t target, uint32_t srcN) {
    // An exact hit on target is not possible at every 1/16 quantum: when upscaling,
    // the quantum step is larger than a pixel and a strip remains at the edge.
    // Search a neighboring quantum that yields exactly target; the price is a
    // slightly larger input crop.
    for (uint32_t s = start; s <= start + 16 && s <= PPA_SCALE16_MAX; ++s) {
        uint32_t blockN = 0, outN = 0;
        solveAxis(s, target, srcN, blockN, outN);
        if (outN == target) return s;
    }
    return start;
}

uint32_t JPEG_P4::refineScaleBoth(uint32_t start, uint32_t tgtX, uint32_t srcW,
                                  uint32_t tgtY, uint32_t srcH) {
    // Same, but one scale for both axes (aspect ratio preserved) — find a quantum
    // where both axes hit their targets simultaneously.
    for (uint32_t s = start; s <= start + 16 && s <= PPA_SCALE16_MAX; ++s) {
        uint32_t bw = 0, ow = 0, bh = 0, oh = 0;
        solveAxis(s, tgtX, srcW, bw, ow);
        solveAxis(s, tgtY, srcH, bh, oh);
        if (ow == tgtX && oh == tgtY) return s;
    }
    return start;
}

bool JPEG_P4::buildPlan(const jpeg_decode_picture_info_t& info,
                        uint32_t picW, uint32_t picH, Rotation rot, JpegFit fit,
                        uint32_t fbW, uint32_t fbH, FramePlan& plan) {
    // Validate the source against the decoded buffer
    const uint32_t srcW = info.width;
    const uint32_t srcH = info.height;
    if (!srcW || !srcH || !fbW || !fbH) return false;
    if (srcW > picW || srcH > picH) {
        ESP_LOGE(TAG, "Полезная область %lux%lu больше буфера %lux%lu",
                 (unsigned long)srcW, (unsigned long)srcH,
                 (unsigned long)picW, (unsigned long)picH);
        return false;
    }

    const bool swapped = (rot == Rotation::DEGREE_90 || rot == Rotation::DEGREE_270);
    // tgtX is the output axis size produced by scale_x * block_w (input WIDTH);
    // tgtY is produced by scale_y * block_h. At 90/270 the driver swaps them.
    const uint32_t tgtX = swapped ? fbH : fbW;
    const uint32_t tgtY = swapped ? fbW : fbH;
    // frame dimensions already after rotation
    const uint32_t effW = swapped ? srcH : srcW;
    const uint32_t effH = swapped ? srcW : srcH;

    // Pick the scale quanta for the requested fit mode
    uint32_t sx16, sy16;
    switch (fit) {
        case JpegFit::FILL:
            // Scale UP to a 1/16 step: the frame is guaranteed to cover the screen,
            // the excess is cut by the central crop of the input block.
            sx16 = sy16 = std::max(ceilDiv(fbW * 16, effW), ceilDiv(fbH * 16, effH));
            break;
        case JpegFit::STRETCH:
            sx16 = roundDiv(tgtX * 16, srcW);
            sy16 = roundDiv(tgtY * 16, srcH);
            break;
        case JpegFit::CENTER:
            sx16 = sy16 = 16;
            break;
        case JpegFit::FIT:
        default:
            // Scale is quantized in 1/16 steps. Rounding DOWN would leave a visible
            // black border (frame up to 6% smaller than possible), so we round to the
            // NEAREST quantum: the excess on the limiting axis is cut by the central
            // crop — usually a few percent, but the picture fills the whole frame.
            sx16 = sy16 = std::min(roundDiv(fbW * 16, effW), roundDiv(fbH * 16, effH));
            break;
    }

    if (sx16 < PPA_SCALE16_MIN || sy16 < PPA_SCALE16_MIN ||
        sx16 > PPA_SCALE16_MAX || sy16 > PPA_SCALE16_MAX) {
        ESP_LOGE(TAG, "Кадр %lux%lu не вписывается в экран %lux%lu: нужный масштаб "
                      "%lu/16 x %lu/16 вне диапазона PPA [1/16, 256)",
                 (unsigned long)srcW, (unsigned long)srcH,
                 (unsigned long)fbW, (unsigned long)fbH,
                 (unsigned long)sx16, (unsigned long)sy16);
        return false;
    }

    // Refine to an exact screen-size hit where it matters.
    if (fit == JpegFit::FILL) {
        sx16 = sy16 = refineScaleBoth(sx16, tgtX, srcW, tgtY, srcH);
    } else if (fit == JpegFit::STRETCH) {
        sx16 = refineScale(sx16, tgtX, srcW);
        sy16 = refineScale(sy16, tgtY, srcH);
    }

    plan.rot      = rot;
    plan.angle    = toPpaAngle(rot);
    plan.swapped  = swapped;
    plan.picW     = picW;
    plan.picH     = picH;
    plan.scaleX16 = sx16;
    plan.scaleY16 = sy16;

    // Solve the source crop and the centered output rectangle
    solveAxis(sx16, tgtX, srcW, plan.blockW, plan.preW);
    solveAxis(sy16, tgtY, srcH, plan.blockH, plan.preH);
    plan.blockX = (srcW - plan.blockW) / 2;
    plan.blockY = (srcH - plan.blockH) / 2;

    plan.outW = swapped ? plan.preH : plan.preW;
    plan.outH = swapped ? plan.preW : plan.preH;
    if (plan.outW == 0 || plan.outH == 0 || plan.outW > fbW || plan.outH > fbH) {
        ESP_LOGE(TAG, "Не удалось разместить кадр: выход %lux%lu при экране %lux%lu",
                 (unsigned long)plan.outW, (unsigned long)plan.outH,
                 (unsigned long)fbW, (unsigned long)fbH);
        return false;
    }
    plan.outX = (fbW - plan.outW) / 2;
    plan.outY = (fbH - plan.outH) / 2;

    #ifdef JPEG_P4_LOG
    ESP_LOGI(TAG, "План: src %lux%lu (буфер %lux%lu) rot %d fit %d -> scale %lu/16 x %lu/16, "
                  "блок %lux%lu +%lu+%lu, на экране %lux%lu +%lu+%lu",
             (unsigned long)srcW, (unsigned long)srcH,
             (unsigned long)picW, (unsigned long)picH,
             (int)rot, (int)fit,
             (unsigned long)sx16, (unsigned long)sy16,
             (unsigned long)plan.blockW, (unsigned long)plan.blockH,
             (unsigned long)plan.blockX, (unsigned long)plan.blockY,
             (unsigned long)plan.outW, (unsigned long)plan.outH,
             (unsigned long)plan.outX, (unsigned long)plan.outY);
    #endif
    return true;
}

// ---------------------------------------------------------------------------
// Hardware presentation via PPA
// ---------------------------------------------------------------------------

void JPEG_P4::fillRect(uint16_t* fb, size_t fbBytes, uint32_t fbW, uint32_t fbH,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return;

    // Hardware fill when the FILL client is available
    if (m_ppaFill) {
        const uint16_t c = m_cfg.letterboxColor;
        ppa_fill_oper_config_t cfg{};
        cfg.out.buffer         = fb;
        cfg.out.buffer_size    = (uint32_t)fbBytes;
        cfg.out.pic_w          = fbW;
        cfg.out.pic_h          = fbH;
        cfg.out.block_offset_x = x;
        cfg.out.block_offset_y = y;
        cfg.out.fill_cm        = PPA_FILL_COLOR_MODE_RGB565;
        cfg.fill_block_w       = w;
        cfg.fill_block_h       = h;
        cfg.fill_argb_color.a  = 0xFF;
        cfg.fill_argb_color.r  = (uint8_t)(((c >> 11) & 0x1F) << 3);
        cfg.fill_argb_color.g  = (uint8_t)(((c >> 5)  & 0x3F) << 2);
        cfg.fill_argb_color.b  = (uint8_t)(( c        & 0x1F) << 3);
        cfg.mode               = PPA_TRANS_MODE_BLOCKING;

        if (ppa_do_fill(m_ppaFill, &cfg) == ESP_OK) {
            return;
        }
        if (!m_fillWarned) {
            m_fillWarned = true;
            ESP_LOGW(TAG, "PPA FILL не сработал — поля заливает CPU");
        }
    }

    // CPU fallback
    for (uint32_t row = y; row < y + h && row < fbH; ++row) {
        uint16_t* p = fb + (size_t)row * fbW + x;
        for (uint32_t i = 0; i < w; ++i) p[i] = m_cfg.letterboxColor;
    }
}

void JPEG_P4::fillBars(uint16_t* fb, size_t fbBytes, uint32_t fbW, uint32_t fbH,
                       const FramePlan& plan) {
    const uint32_t x0 = plan.outX;
    const uint32_t y0 = plan.outY;
    const uint32_t x1 = x0 + plan.outW;
    const uint32_t y1 = y0 + plan.outH;

    fillRect(fb, fbBytes, fbW, fbH, 0,  0,  fbW,      y0);        // top
    fillRect(fb, fbBytes, fbW, fbH, 0,  y1, fbW,      fbH - y1);  // bottom
    fillRect(fb, fbBytes, fbW, fbH, 0,  y0, x0,       plan.outH); // left
    fillRect(fb, fbBytes, fbW, fbH, x1, y0, fbW - x1, plan.outH); // right
}

bool JPEG_P4::presentViaPpa(const FramePlan& plan, uint16_t* fb, size_t fbBytes,
                            uint32_t fbW, uint32_t fbH) {
    // Otherwise the margins would keep the previous frame.
    if (plan.outW < fbW || plan.outH < fbH) {
        fillBars(fb, fbBytes, fbW, fbH, plan);
    }

    // One SRM pass: input block crop + scale + rotation + placement on screen.
    ppa_srm_oper_config_t cfg{};
    cfg.in.buffer         = m_decodeBuffer;
    cfg.in.pic_w          = plan.picW;
    cfg.in.pic_h          = plan.picH;
    cfg.in.block_w        = plan.blockW;
    cfg.in.block_h        = plan.blockH;
    cfg.in.block_offset_x = plan.blockX;
    cfg.in.block_offset_y = plan.blockY;
    cfg.in.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;

    cfg.out.buffer         = fb;
    cfg.out.buffer_size    = (uint32_t)fbBytes;
    cfg.out.pic_w          = fbW;
    cfg.out.pic_h          = fbH;
    cfg.out.block_offset_x = plan.outX;
    cfg.out.block_offset_y = plan.outY;
    cfg.out.srm_cm         = PPA_SRM_COLOR_MODE_RGB565;

    cfg.rotation_angle    = plan.angle;
    // scale16 / 16 is exactly representable in float (denominator is a power of two),
    // so the driver reconstructs the same int/frac we computed.
    cfg.scale_x           = (float)plan.scaleX16 / 16.0f;
    cfg.scale_y           = (float)plan.scaleY16 / 16.0f;
    cfg.alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    cfg.mode              = PPA_TRANS_MODE_BLOCKING;

    esp_err_t err = ppa_do_scale_rotate_mirror(m_ppaSrm, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PPA SRM: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Software fallback path (when PPA is unavailable)
// ---------------------------------------------------------------------------

bool JPEG_P4::ensureRotateBuffer() {
    if (m_rotateBuffer) return true;
    const size_t bytes = (size_t)m_tft->phys_width * m_tft->phys_height * sizeof(uint16_t);
    m_rotateBuffer = (uint16_t*)heap_caps_aligned_alloc(
        16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!m_rotateBuffer) {
        ESP_LOGE(TAG, "Не удалось выделить буфер поворота (%u байт)", (unsigned)bytes);
        m_rotateBufferSize = 0;
        return false;
    }
    m_rotateBufferSize = bytes;
    return true;
}

void JPEG_P4::rotateRgb565(const uint16_t* src, uint32_t srcW, uint32_t srcH,
                           uint16_t* dst, uint32_t dstW, uint32_t dstH,
                           int32_t dstX, int32_t dstY, Rotation rot) {
    for (uint32_t y = 0; y < srcH; ++y) {
        for (uint32_t x = 0; x < srcW; ++x) {
            int32_t tx, ty;
            switch (rot) {
                case Rotation::DEGREE_90:                       // 90 degrees clockwise
                    tx = (int32_t)(srcH - 1 - y); ty = (int32_t)x; break;
                case Rotation::DEGREE_180:
                    tx = (int32_t)(srcW - 1 - x); ty = (int32_t)(srcH - 1 - y); break;
                case Rotation::DEGREE_270:                      // 270 degrees clockwise
                    tx = (int32_t)y; ty = (int32_t)(srcW - 1 - x); break;
                default:
                    tx = (int32_t)x; ty = (int32_t)y; break;
            }
            const int32_t px = dstX + tx;
            const int32_t py = dstY + ty;
            if (px < 0 || py < 0 || (uint32_t)px >= dstW || (uint32_t)py >= dstH) continue;
            dst[(size_t)py * dstW + px] = src[(size_t)y * srcW + x];
        }
    }
}

void JPEG_P4::scaleRgb565(const uint16_t* src, uint32_t srcStride,
                          uint32_t srcW, uint32_t srcH,
                          uint16_t* dst, uint32_t dstStride,
                          uint32_t dstW, uint32_t dstH) {
    if (!dstW || !dstH) return;

    // Same size and stride: plain row-by-row copy
    if (dstW == srcW && dstH == srcH && dstStride == srcStride) {
        for (uint32_t y = 0; y < srcH; ++y) {
            memcpy(dst + (size_t)y * dstStride, src + (size_t)y * srcStride,
                   dstW * sizeof(uint16_t));
        }
        return;
    }

    // Nearest neighbor, integer math — as before, but honoring the real stride.
    for (uint32_t y = 0; y < dstH; ++y) {
        uint32_t sy = (uint32_t)((uint64_t)y * srcH / dstH);
        if (sy >= srcH) sy = srcH - 1;
        const uint16_t* srow = src + (size_t)sy * srcStride;
        uint16_t*       drow = dst + (size_t)y * dstStride;
        for (uint32_t x = 0; x < dstW; ++x) {
            uint32_t sx = (uint32_t)((uint64_t)x * srcW / dstW);
            if (sx >= srcW) sx = srcW - 1;
            drow[x] = srow[sx];
        }
    }
}

bool JPEG_P4::presentViaCpu(const FramePlan& plan, uint16_t* fb, uint32_t fbW, uint32_t fbH) {
    const size_t fbBytes = (size_t)fbW * fbH * sizeof(uint16_t);
    if (plan.outW < fbW || plan.outH < fbH) {
        fillBars(fb, fbBytes, fbW, fbH, plan);
    }

    const uint16_t* src = (const uint16_t*)m_decodeBuffer +
                          (size_t)plan.blockY * plan.picW + plan.blockX;

    // Without rotation no temporary buffer is needed — scale straight into place.
    if (plan.rot == Rotation::DEGREE_0) {
        scaleRgb565(src, plan.picW, plan.blockW, plan.blockH,
                    fb + (size_t)plan.outY * fbW + plan.outX, fbW,
                    plan.preW, plan.preH);
        return true;
    }

    if (!ensureRotateBuffer()) return false;
    if ((size_t)plan.preW * plan.preH * sizeof(uint16_t) > m_rotateBufferSize) {
        ESP_LOGE(TAG, "Временный буфер мал: нужно %u, есть %u",
                 (unsigned)(plan.preW * plan.preH * sizeof(uint16_t)),
                 (unsigned)m_rotateBufferSize);
        return false;
    }

    // 1) scale the input block into the temporary buffer (source orientation),
    // 2) rotate and place straight into the framebuffer.
    scaleRgb565(src, plan.picW, plan.blockW, plan.blockH,
                m_rotateBuffer, plan.preW, plan.preW, plan.preH);
    rotateRgb565(m_rotateBuffer, plan.preW, plan.preH,
                 fb, fbW, fbH, (int32_t)plan.outX, (int32_t)plan.outY, plan.rot);
    return true;
}

// ---------------------------------------------------------------------------
// Decoding and presenting a single frame
// ---------------------------------------------------------------------------

bool JPEG_P4::decodeAndShowFrame(const uint8_t* jpegData, size_t jpegSize,
                                 bool forceRotate) {
    if (!m_ready || !m_decoder || !m_tft || !jpegData || jpegSize == 0) {
        ESP_LOGE(TAG, "Некорректное состояние или входные данные");
        return false;
    }

    jpeg_decode_picture_info_t headerInfo{};
    if (!getJpegInfo(jpegData, jpegSize, &headerInfo)) {
        return false;
    }

    const uint32_t fbW = m_tft->phys_width;
    const uint32_t fbH = m_tft->phys_height;
    const size_t   fbBytes = (size_t)fbW * fbH * sizeof(uint16_t);
    const uint32_t srcW = headerInfo.width;
    const uint32_t srcH = headerInfo.height;

    // Rotation: explicit request -> setting -> auto-detection by orientation.
    Rotation rot = m_cfg.rotation;
    if (forceRotate) {
        rot = Rotation::DEGREE_90;
    } else if (m_cfg.autoRotate && rot == Rotation::DEGREE_0 &&
               (srcW > srcH) != (fbW > fbH)) {
        // Frame orientation differs from the screen orientation — without rotation
        // the picture would occupy only part of the screen. Square frames
        // (srcW == srcH) are left alone.
        rot = Rotation::DEGREE_90;
    }

    // Fast path: the frame is exactly screen-sized and needs no processing —
    // decode straight into the framebuffer, zero copies.
    const bool directToFb = (rot == Rotation::DEGREE_0 && srcW == fbW && srcH == fbH &&
                             (srcW % 16) == 0 && (srcH % 16) == 0);

    // Upper bound of the decoder output size (MCU is never larger than 16).
    // For directToFb it equals fbBytes, so one check covers both paths.
    // The hardware decoder cannot downscale, so the buffer must hold the
    // full-resolution image — grow it when needed.
    const size_t requiredSize = (size_t)alignUp(srcW, 16) * alignUp(srcH, 16) * sizeof(uint16_t);
    if (!ensureDecodeBuffer(requiredSize)) {
        return false;
    }

    uint8_t* outBuf = directToFb ? (uint8_t*)m_tft->get_framebuffer() : m_decodeBuffer;
    size_t   outCap = directToFb ? fbBytes : m_decodeBufferSize;

    jpeg_decode_cfg_t decodeCfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order     = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std      = JPEG_YUV_RGB_CONV_STD_BT601,
    };

    uint64_t t0 = esp_timer_get_time();
    uint32_t outSize = 0;
    esp_err_t ret = jpeg_decoder_process(m_decoder, &decodeCfg,
                                        jpegData, jpegSize,
                                        outBuf, outCap, &outSize);

    bool decodedToFb = directToFb;
    if (ret != ESP_OK && directToFb) {
        // The hardware decoder rejected the framebuffer — fall back to the decode buffer.
        decodedToFb = false;
        ret = jpeg_decoder_process(m_decoder, &decodeCfg,
                                jpegData, jpegSize,
                                m_decodeBuffer, m_decodeBufferSize, &outSize);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Ошибка декодирования: %s", esp_err_to_name(ret));
        return false;
    }

    #ifdef JPEG_P4_LOG
    ESP_LOGI(TAG, "Декодирование: %.1f мс, выход: %lu байт",
             (esp_timer_get_time() - t0) / 1000.0f, (unsigned long)outSize);
    #endif

    if (decodedToFb) {
        // IMPORTANT: buffers are NOT freed here — only in deinit().
        m_tft->show();
        return true;
    }

    uint32_t picW = 0, picH = 0;
    resolveDecodedSize(headerInfo, outSize, sizeof(uint16_t), picW, picH);

    FramePlan plan;
    if (!buildPlan(headerInfo, picW, picH, rot, m_cfg.fit, fbW, fbH, plan)) {
        return false;
    }

    t0 = esp_timer_get_time();
    uint16_t* fb = (uint16_t*)m_tft->get_framebuffer();
    const bool ok = (m_ppaSrm && m_cfg.usePpa)
                        ? presentViaPpa(plan, fb, fbBytes, fbW, fbH)
                        : presentViaCpu(plan, fb, fbW, fbH);
    if (!ok) {
        return false;
    }

    #ifdef JPEG_P4_LOG
    ESP_LOGI(TAG, "Обработка (%s): %.1f мс", m_ppaSrm ? "PPA" : "CPU",
             (esp_timer_get_time() - t0) / 1000.0f);
    #endif

    // IMPORTANT: buffers are NOT freed here — only in deinit().
    m_tft->show();
    return true;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool JPEG_P4::showJpegData(const uint8_t* jpegData, size_t jpegSize,
                           bool forceRotate) {
    return decodeAndShowFrame(jpegData, jpegSize, forceRotate);
}

size_t JPEG_P4::playMjpegData(const uint8_t* mjpegData, size_t mjpegSize,
                              uint8_t fps, size_t maxFrames,
                              bool loop, bool forceRotate) {
    if (!mjpegData || mjpegSize < 4) {
        ESP_LOGE(TAG, "Пустые или слишком маленькие данные");
        return 0;
    }

    const uint32_t frameDelayMs = (fps > 0) ? (1000u / fps) : 0;
    size_t framesShown = 0;

    do {
        size_t pos = 0;
        bool firstFrame = true;

        // Scan the buffer for SOI (FFD8) markers
        while (pos + 4 < mjpegSize) {
            if (mjpegData[pos] != 0xFF || mjpegData[pos + 1] != 0xD8) {
                ++pos;
                continue;
            }

            const size_t frameStart = pos;
            size_t frameEnd = 0;

            // Find the matching EOI (FFD9); stop early if the next SOI follows
            for (size_t i = pos + 2; i + 1 < mjpegSize; ++i) {
                if (mjpegData[i] == 0xFF && mjpegData[i + 1] == 0xD9) {
                    frameEnd = i + 2;
                    if (frameEnd + 1 < mjpegSize) {
                        if (mjpegData[frameEnd] == 0xFF &&
                            mjpegData[frameEnd + 1] == 0xD8) {
                            break;
                        }
                    } else {
                        break;
                    }
                }
            }

            if (frameEnd == 0 || frameEnd <= frameStart) {
                ++pos;
                continue;
            }

            const size_t frameSize = frameEnd - frameStart;
            if (firstFrame) {
                ESP_LOGI(TAG, "Первый кадр: %u байт", (unsigned)frameSize);
                firstFrame = false;
            }

            // Decode/show the frame and pace to the requested fps
            const uint64_t t0 = esp_timer_get_time();
            const bool ok = decodeAndShowFrame(mjpegData + frameStart, frameSize,
                                               forceRotate);
            if (ok) {
                ++framesShown;
                if (frameDelayMs > 0) {
                    const uint32_t elapsedMs =
                        (uint32_t)((esp_timer_get_time() - t0) / 1000);
                    if (elapsedMs < frameDelayMs) {
                        vTaskDelay(pdMS_TO_TICKS(frameDelayMs - elapsedMs));
                    }
                }
            }

            if (maxFrames > 0 && framesShown >= maxFrames) {
                return framesShown;
            }

            pos = frameEnd;
        }
    } while (loop);

    ESP_LOGI(TAG, "Проиграно кадров: %u", (unsigned)framesShown);
    return framesShown;
}


// Finds the next video chunk ('##dc') inside the 'movi' body, skipping
// 'JUNK', 'rec ', audio chunks etc. The data position is returned in pos.
bool JPEG_P4::findNextAviVideoChunk(FILE* f, long& pos, long end, uint32_t& sz) {
    while (pos + 8 <= end) {
        fseek(f, pos, SEEK_SET);
        char t[4];
        if (!freadTag(f, t)) return false;
        uint32_t csz = freadU32(f);
        if (csz == 0 && memcmp(t, "LIST", 4) != 0) return false;

        if (memcmp(t, "LIST", 4) == 0) {
            char lt[4];
            if (!freadTag(f, lt)) return false;
            if (memcmp(lt, "rec ", 4) == 0) {
                pos += 12;                 // descend into 'rec '
            } else {
                pos += 8 + csz + (csz & 1);
            }
            continue;
        }
        if (t[2] == 'd' && t[3] == 'c') {  // video frame
            pos += 8;                      // now points at the data
            sz = csz;
            return true;
        }
        pos += 8 + csz + (csz & 1);        // JUNK / audio / other
    }
    return false;
}

bool JPEG_P4::aviGrowSlot(AviSlot& s, size_t need) {
    if (s.cap >= need) return true;
    size_t newSize = need < 0x40000 ? 0x40000 : need;  // at least 256 KB
    newSize = (newSize + 15) & ~15u;
    uint8_t* p = (uint8_t*)heap_caps_aligned_alloc(
        16, newSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        ESP_LOGE(TAG, "нет буфера AVI (%u байт)", (unsigned)newSize);
        return false;
    }
    if (s.buf) heap_caps_free(s.buf);
    s.buf = p;
    s.cap = newSize;
    return true;
}

// Prefetch task: finds chunks and reads JPEG frames from SD while
// the main thread decodes/shows the previous ones.
void JPEG_P4::aviReadTask(void* arg) {
    AviReadCtx* c = (AviReadCtx*)arg;
    uint8_t i = 0;

    while (!c->stop) {
        // 1. Wait for a free slot (timeout so we can observe stop).
        if (xSemaphoreTake(c->freeSem, pdMS_TO_TICKS(100)) != pdTRUE) continue;
        if (c->stop) { xSemaphoreGive(c->freeSem); break; }
        AviSlot& s = c->slots[i];

        // 2. Find the next video chunk.
        uint32_t sz = 0;
        long dataPos = 0;
        bool found = false;
        while (!c->stop && findNextAviVideoChunk(c->f, c->pos, c->end, sz)) {
            dataPos = c->pos;
            c->pos += (long)sz + (sz & 1);
            if (sz < 4) continue;
            found = true;
            break;
        }
        if (c->stop) { xSemaphoreGive(c->freeSem); break; }
        if (!found) {
            s.size = 0;                    // end-of-data marker
            xSemaphoreGive(c->fillSem);
            break;
        }

        // 3. Read the frame into the slot.
        bool ok = aviGrowSlot(s, sz);
        if (ok && !c->stop) {
            fseek(c->f, dataPos, SEEK_SET);
            ok = (fread(s.buf, 1, sz, c->f) == sz);
        }
        s.size = ok ? sz : 0;
        xSemaphoreGive(c->fillSem);
        if (!ok) break;

        i = (uint8_t)((i + 1) % c->nSlots);

        // 4. Wait until the consumer releases this slot.
        bool got = false;
        while (!c->stop) {
            if (xSemaphoreTake(c->freeSem, pdMS_TO_TICKS(100)) == pdTRUE) {
                got = true;
                break;
            }
        }
        if (!got) break;                   // stop: counter not taken — nothing to return
        xSemaphoreGive(c->freeSem);        // return the counter to the pool
    }

    xSemaphoreGive(c->doneSem);            // notify the owner
    vTaskSuspend(NULL);                    // sleep until the owner deletes us
}

size_t JPEG_P4::playMoviList(FILE* f, long bodyLen, uint32_t uspFrame,
                             size_t budget, bool forceRotate) {
    const long bodyStart = ftell(f);
    const long bodyEnd   = bodyStart + bodyLen;

    // Three-slot ring buffer + counting semaphores for the prefetch pipeline
    static const uint8_t NSLOTS = 3;
    AviSlot slots[NSLOTS] = {};
    AviReadCtx ctx{};
    ctx.f = f;
    ctx.pos = bodyStart;
    ctx.end = bodyEnd;
    ctx.slots = slots;
    ctx.nSlots = NSLOTS;
    ctx.stop = false;
    ctx.fillSem = xSemaphoreCreateCounting(NSLOTS, 0);
    ctx.freeSem = xSemaphoreCreateCounting(NSLOTS, NSLOTS);
    ctx.doneSem = xSemaphoreCreateBinary();
    if (!ctx.fillSem || !ctx.freeSem || !ctx.doneSem) return 0;

    TaskHandle_t task = nullptr;
    xTaskCreatePinnedToCore(aviReadTask, "avi_read", 6144, &ctx,
                            tskIDLE_PRIORITY + 3, &task, 0);

    size_t shown = 0;
    uint8_t slotIdx = 0;
    int64_t nextUs = esp_timer_get_time();

    // Consumer loop: decode filled slots, pace to the AVI frame period
    for (;;) {
        if (budget > 0 && shown >= budget) break;
        if (xSemaphoreTake(ctx.fillSem, pdMS_TO_TICKS(5000)) != pdTRUE) {
            ESP_LOGE(TAG, "AVI: таймаут чтения");
            break;
        }
        AviSlot& s = slots[slotIdx];
        if (s.size == 0) break;

        decodeAndShowFrame(s.buf, s.size, forceRotate);
        ++shown;

        nextUs += (int64_t)uspFrame;
        int64_t waitUs = nextUs - esp_timer_get_time();
        if (waitUs > 0) {
            if (waitUs > 2000) vTaskDelay(pdMS_TO_TICKS((waitUs - 1500) / 1000));
            while (esp_timer_get_time() < nextUs) { }
        } else if (waitUs < -(int64_t)uspFrame * 4) {
            nextUs = esp_timer_get_time();
        }

        xSemaphoreGive(ctx.freeSem);
        slotIdx = (uint8_t)((slotIdx + 1) % NSLOTS);
    }

    // --- clean shutdown of the read task ---
    ctx.stop = true;
    xSemaphoreGive(ctx.freeSem);            // push through a possible wait
    if (xSemaphoreTake(ctx.doneSem, pdMS_TO_TICKS(3000)) != pdTRUE) {
        ESP_LOGE(TAG, "AVI: задача чтения не ответила на остановку");
    }
    if (task) {
        vTaskDelete(task);                  // task is suspended — deletion is safe
        task = nullptr;
    }

    vSemaphoreDelete(ctx.fillSem);
    vSemaphoreDelete(ctx.freeSem);
    vSemaphoreDelete(ctx.doneSem);
    for (auto& s : slots) {
        if (s.buf) heap_caps_free(s.buf);
    }
    fseek(f, bodyEnd, SEEK_SET);
    return shown;
}

size_t JPEG_P4::playAviFile(const char* path, bool loop,
                            size_t maxFrames, bool forceRotate) {
    if (!m_ready) { ESP_LOGE(TAG, "декодер не инициализирован"); return 0; }
    size_t totalShown = 0;

    // Large stdio buffer to keep SD reads efficient
    const size_t IOBUF_SZ = 0x40000;                 // 256 KB
    uint8_t* ioBuf = (uint8_t*)heap_caps_aligned_alloc(
                        512, IOBUF_SZ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ioBuf) ESP_LOGW(TAG, "нет буфера под setvbuf — будет медленно");

    do {
        FILE* f = fopen(path, "rb");
        if (!f) { ESP_LOGE(TAG, "не открыть %s", path); break; }
        if (ioBuf) setvbuf(f, (char*)ioBuf, _IOFBF, IOBUF_SZ);

        char tag[4];
        uint32_t uspFrame = 40000;              // fallback 25 fps
        size_t shownThisPass = 0;

        // Validate the RIFF/AVI container
        if (freadTag(f, tag) && memcmp(tag, "RIFF", 4) == 0) {
            uint32_t riffSize = freadU32(f);
            if (freadTag(f, tag) && memcmp(tag, "AVI ", 4) == 0) {
                const long aviEnd = 12 + (long)riffSize;

                // Walk top-level chunks: hdrl gives the frame period, movi the frames
                while (ftell(f) + 8 <= aviEnd) {
                    if (!freadTag(f, tag)) break;
                    uint32_t sz = freadU32(f);

                    if (memcmp(tag, "LIST", 4) == 0) {
                        char lt[4];
                        if (!freadTag(f, lt)) break;

                        if (memcmp(lt, "hdrl", 4) == 0) {
                            // find 'avih' -> dwMicroSecPerFrame (frame period, us)
                            const long listEnd = ftell(f) + (long)sz - 4;
                            while (ftell(f) + 8 <= listEnd) {
                                char st[4];
                                if (!freadTag(f, st)) break;
                                uint32_t ssz = freadU32(f);
                                if (memcmp(st, "avih", 4) == 0) {
                                    uint32_t usp = freadU32(f);
                                    if (usp > 0) uspFrame = usp;
                                    fseek(f, (long)ssz - 4, SEEK_CUR);
                                } else {
                                    fseek(f, (long)ssz + (ssz & 1), SEEK_CUR);
                                }
                            }
                        }
                        else if (memcmp(lt, "movi", 4) == 0) {
                            size_t budget = (maxFrames == 0) ? 0
                                            : (maxFrames - totalShown);
                            shownThisPass += playMoviList(f, (long)sz - 4,
                                                          uspFrame, budget,
                                                          forceRotate);
                        }
                        else {
                            fseek(f, (long)sz - 4 + ((sz - 4) & 1), SEEK_CUR);
                        }
                    }
                    else {
                        fseek(f, (long)sz + (sz & 1), SEEK_CUR);
                    }
                }
                ESP_LOGI(TAG, "AVI: период кадра %lu мкс => ~%lu.%02lu fps",
                    (unsigned long)uspFrame,
                    (unsigned long)(1000000UL / uspFrame),
                    (unsigned long)((100000000UL / uspFrame) % 100));
            }
        }
        fclose(f);

        totalShown += shownThisPass;
        if (maxFrames > 0 && totalShown >= maxFrames) break;
        if (shownThisPass == 0) break;   // empty/broken file — don't spin the loop
    } while (loop);

    if (ioBuf) heap_caps_free(ioBuf);
    ESP_LOGI(TAG, "AVI: показано кадров %u", (unsigned)totalShown);
    return totalShown;
}

// ---------------------------------------------------------------------------
// Hardware encoding RGB565 -> JPEG file (P4 encoder)
// ---------------------------------------------------------------------------
bool JPEG_P4::encodeRgb565ToJpegFile(const uint16_t* rgb565, int width, int height,
                                     const char* path, uint8_t quality, bool pixelReverse) {
    if (!rgb565 || width <= 0 || height <= 0 || !path) {
        ESP_LOGE(TAG, "encodeRgb565ToJpegFile: неверные аргументы");
        return false;
    }

    // Create a one-shot encoder engine
    jpeg_encoder_handle_t enc = nullptr;
    jpeg_encode_engine_cfg_t engCfg = {
        .intr_priority = 0,
        .timeout_ms    = 1000,
    };
    esp_err_t ret = jpeg_new_encoder_engine(&engCfg, &enc);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Не удалось создать энкодер: %s", esp_err_to_name(ret));
        return false;
    }

    // Output buffer with margin (worst case ~ the source frame size).
    // Cache-line alignment is handled by the allocator itself.
    const size_t inSize = (size_t)width * height * sizeof(uint16_t);
    jpeg_encode_memory_alloc_cfg_t memCfg = {
        .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER,
    };
    size_t bsSize = 0;
    uint8_t* bs = (uint8_t*)jpeg_alloc_encoder_mem(inSize, &memCfg, &bsSize);
    if (!bs) {
        ESP_LOGE(TAG, "Нет памяти под битстрим JPEG (%u байт)", (unsigned)inSize);
        jpeg_del_encoder_engine(enc);
        return false;
    }

    // Encode RGB565 -> YUV420 JPEG
    jpeg_encode_cfg_t cfg = {
        .height        = (uint32_t)height,
        .width         = (uint32_t)width,
        .src_type      = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample    = JPEG_DOWN_SAMPLING_YUV420,
        .image_quality = quality,
        .pixel_reverse = pixelReverse,
    };

    uint32_t jpegSize = 0;
    const int64_t t0 = esp_timer_get_time();
    ret = jpeg_encoder_process(enc, &cfg, (const uint8_t*)rgb565, inSize,
                               bs, bsSize, &jpegSize);

    // Write the bitstream to the file
    bool ok = false;
    if (ret == ESP_OK) {
        FILE* f = fopen(path, "wb");
        if (f) {
            ok = (fwrite(bs, 1, jpegSize, f) == jpegSize);
            fclose(f);
        } else {
            ESP_LOGE(TAG, "fopen(%s) не удался: errno=%d", path, errno);
        }
        ESP_LOGI(TAG, "JPEG %dx%d q=%u: %u байт за %.1f мс -> %s%s",
                 width, height, quality, (unsigned)jpegSize,
                 (esp_timer_get_time() - t0) / 1000.0, path,
                 ok ? "" : " (ОШИБКА ЗАПИСИ)");
    } else {
        ESP_LOGE(TAG, "jpeg_encoder_process: %s", esp_err_to_name(ret));
    }

    heap_caps_free(bs);
    jpeg_del_encoder_engine(enc);
    return ok;
}
