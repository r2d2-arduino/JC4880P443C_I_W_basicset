#pragma once

#include <cstddef>
#include <cstdint>

#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "ST7701_MPI_FB.h"
//#define JPEG_P4_LOG 1

/**
 * How a frame is fitted into the display screen.
 */
enum class JpegFit : uint8_t {
    // Fit into the screen preserving aspect ratio; fill the remainder with letterboxColor.
    // PPA scale is quantized in 1/16 steps, so this mode rounds to the NEAREST
    // quantum: the frame may be center-cropped by a few percent (usually <=7% on
    // one axis) — but no black "picture frame" border appears.
    FIT,
    FILL,     // fill the whole screen, center-cropping the frame
    STRETCH,  // stretch to the whole screen, ignoring aspect ratio
    CENTER,   // 1:1 centered: larger than the screen -> crop, smaller -> margins
};

/**
 * JPEG_P4 — hardware JPEG decoder for ESP32-P4, bound to a specific display.
 * The display is passed ONCE in the constructor; all methods work with it
 * through the stored reference (internal pointer).
 *
 * Fitting the frame to the screen (scale, rotation, crop, margins) is done by
 * the hardware PPA block (SRM engine) in a single pass, with no intermediate
 * full-screen buffer. If PPA is unavailable, the same placement plan is
 * executed in software.
 *
 * Lifecycle:
 *   JPEG_P4 jpeg(tft);          // bind to the display
 *   jpeg.init();                // allocate buffers for the display size
 *   jpeg.showJpegData(buf, n);  // show a picture
 *   jpeg.playMjpegData(buf, n); // play MJPEG
 *   // the destructor releases resources automatically
 *
 * IMPORTANT: the `tft` object must outlive the JPEG_P4 object.
 */
class JPEG_P4 {
public:
    struct Config {
        int intr_priority = 0;    // 0 = default interrupt priority
        int timeout_ms    = 100;  // decode timeout (with margin)

        // --- frame placement on screen ---
        JpegFit  fit       = JpegFit::FIT;          // see JpegFit
        Rotation rotation  = Rotation::DEGREE_0;    // explicit CLOCKWISE rotation
        // Rotate the frame 90 degrees clockwise when its orientation differs from
        // the screen orientation (landscape frame on a portrait screen and vice versa).
        // Square frames are not rotated. Ignored when an explicit rotation != DEGREE_0
        // is set — the explicit setting takes priority.
        bool     autoRotate = true;
        uint16_t letterboxColor = 0x0000;           // margin color (RGB565), black by default
        bool     usePpa    = true;   // hardware PPA; software processing on failure

        // Upper bound of the decoder output buffer, bytes. The hardware JPEG decoder
        // cannot downscale: it must output the full-resolution image, and PPA does
        // the downscaling afterwards. So the buffer grows to fit the largest frame
        // ever shown, starting from one screen. 4 MB is enough for FullHD
        // (1920x1088 in RGB565).
        size_t   maxDecodeBufferBytes = 8 * 1024 * 1024;
    };

    // The display is passed once and kept for the whole object lifetime.
    explicit JPEG_P4(ST7701_MPI_FB<16>& tft) : m_tft(&tft) {}
    JPEG_P4(ST7701_MPI_FB<16>& tft, const Config& cfg)
        : m_cfg(cfg), m_tft(&tft) {}

    ~JPEG_P4();

    // The class owns a hardware resource — copying/moving is forbidden.
    JPEG_P4(const JPEG_P4&)            = delete;
    JPEG_P4& operator=(const JPEG_P4&) = delete;
    JPEG_P4(JPEG_P4&&)                 = delete;
    JPEG_P4& operator=(JPEG_P4&&)      = delete;

    /** Initializes the decoder and buffers for the bound display size. */
    bool init();

    /** Releases the decoder and buffers. Called automatically from the destructor. */
    void deinit();

    bool isReady() const { return m_ready; }

    /** Whether frame fitting runs through the hardware PPA (otherwise software). */
    bool isPpaActive() const { return m_ppaSrm != nullptr; }

    // --- placement settings, apply to all subsequent calls ---
    void setFit(JpegFit fit)              { m_cfg.fit = fit; }
    void setLetterboxColor(uint16_t rgb565) { m_cfg.letterboxColor = rgb565; }

    /** Explicit CLOCKWISE rotation. Disables automatic orientation detection. */
    void setRotation(Rotation rot) {
        m_cfg.rotation   = rot;
        m_cfg.autoRotate = false;
    }
    /** Automatic orientation detection. Enabling it clears the explicit rotation,
     *  otherwise the explicit value would take priority and auto-detection would
     *  never fire. */
    void setAutoRotate(bool enable) {
        m_cfg.autoRotate = enable;
        if (enable) m_cfg.rotation = Rotation::DEGREE_0;
    }

    JpegFit  fit()      const { return m_cfg.fit; }
    Rotation rotation() const { return m_cfg.rotation; }

    /** Shows a single JPEG from a memory buffer. */
    bool showJpegData(const uint8_t* jpegData, size_t jpegSize,
                      bool forceRotate = false);

    /** Plays MJPEG from a memory buffer. Returns the number of frames shown. */
    size_t playMjpegData(const uint8_t* mjpegData, size_t mjpegSize,
                         uint8_t fps = 10, size_t maxFrames = 0,
                         bool loop = false, bool forceRotate = false);


                         // --- public section ---
    /** Plays AVI (MJPEG) from an SD card. Returns the number of frames shown. */
    size_t playAviFile(const char* path,  bool loop = false,
                    size_t maxFrames = 0, bool forceRotate = false);

    /** Encodes an RGB565 frame into a JPEG file with the P4 hardware encoder.
     *  Static: no display binding or init() needed — the encoder engine is
     *  created and destroyed inside the call.
     *  The input buffer may be unaligned (the driver does msync itself);
     *  the output is allocated via jpeg_alloc_encoder_mem.
     *  pixelReverse swaps R/B if the photo colors come out inverted. */
    static bool encodeRgb565ToJpegFile(const uint16_t* rgb565, int width, int height,
                                       const char* path, uint8_t quality = 90,
                                       bool pixelReverse = false);

    // --- private section ---
private:
    // Frame placement plan: what we take from the decoder buffer and where it goes
    // on screen. Output block sizes are computed with exactly the same formula the
    // PPA driver uses (scale_int * n + scale_frag * n / 16), so there can be no divergence.
    struct FramePlan {
        Rotation rot = Rotation::DEGREE_0;   // clockwise rotation (public semantics)
        ppa_srm_rotation_angle_t angle = PPA_SRM_ROTATION_ANGLE_0;  // same for PPA (counter-clockwise)
        bool     swapped  = false;  // at 90/270 the output axes are swapped
        uint32_t picW = 0, picH = 0;        // actual decoder buffer size (MCU-aligned)
        uint32_t blockX = 0, blockY = 0;    // source crop
        uint32_t blockW = 0, blockH = 0;
        uint32_t scaleX16 = 16, scaleY16 = 16;  // scale in 1/16 units
        uint32_t preW = 0, preH = 0;        // size after scaling, BEFORE rotation
        uint32_t outX = 0, outY = 0;        // rectangle on screen
        uint32_t outW = 0, outH = 0;
    };

    bool decodeAndShowFrame(const uint8_t* jpegData, size_t jpegSize,
                            bool forceRotate);

    bool getJpegInfo(const uint8_t* jpegData, size_t jpegSize,
                     jpeg_decode_picture_info_t* info);

    /** Grows the decoder output buffer to `need` bytes (grow-only, within
     *  Config::maxDecodeBufferBytes). */
    bool ensureDecodeBuffer(size_t need);

    // --- PPA ---
    bool ppaInit();
    void ppaDeinit();
    bool presentViaPpa(const FramePlan& plan, uint16_t* fb, size_t fbBytes,
                       uint32_t fbW, uint32_t fbH);
    void fillRect(uint16_t* fb, size_t fbBytes, uint32_t fbW, uint32_t fbH,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    void fillBars(uint16_t* fb, size_t fbBytes, uint32_t fbW, uint32_t fbH,
                  const FramePlan& plan);

    // --- software fallback path ---
    bool ensureRotateBuffer();
    bool presentViaCpu(const FramePlan& plan, uint16_t* fb, uint32_t fbW, uint32_t fbH);

    // --- placement math (pure functions) ---
    static ppa_srm_rotation_angle_t toPpaAngle(Rotation rot);
    static void solveAxis(uint32_t scale16, uint32_t target, uint32_t srcN,
                          uint32_t& blockN, uint32_t& outN);
    static uint32_t refineScale(uint32_t start, uint32_t target, uint32_t srcN);
    static uint32_t refineScaleBoth(uint32_t start, uint32_t tgtX, uint32_t srcW,
                                    uint32_t tgtY, uint32_t srcH);
    static bool buildPlan(const jpeg_decode_picture_info_t& info,
                          uint32_t picW, uint32_t picH, Rotation rot, JpegFit fit,
                          uint32_t fbW, uint32_t fbH, FramePlan& plan);
    static void resolveDecodedSize(const jpeg_decode_picture_info_t& info,
                                   uint32_t outSize, uint32_t bytesPerPixel,
                                   uint32_t& picW, uint32_t& picH);

    // Software scaling and rotation (fallback path only).
    static void rotateRgb565(const uint16_t* src, uint32_t srcW, uint32_t srcH,
                             uint16_t* dst, uint32_t dstW, uint32_t dstH,
                             int32_t dstX, int32_t dstY, Rotation rot);
    static void scaleRgb565(const uint16_t* src, uint32_t srcStride,
                            uint32_t srcW, uint32_t srcH,
                            uint16_t* dst, uint32_t dstStride,
                            uint32_t dstW, uint32_t dstH);

    Config m_cfg{};

    ST7701_MPI_FB<16>* m_tft = nullptr;   // display passed in the constructor

    jpeg_decoder_handle_t m_decoder = nullptr;

    ppa_client_handle_t m_ppaSrm  = nullptr;  // PPA: scale/rotate/mirror
    ppa_client_handle_t m_ppaFill = nullptr;  // PPA: margin fill (may be null)
    bool m_fillWarned = false;                // don't spam the log on every video frame

    uint8_t*  m_decodeBuffer     = nullptr;  // decoder output, grows on demand
    size_t    m_decodeBufferSize = 0;

    // Temporary buffer of the software path. Not allocated at all when PPA works.
    uint16_t* m_rotateBuffer     = nullptr;
    size_t    m_rotateBufferSize = 0;

    bool m_ready = false;

    // --- AVI: read pipeline ---
    struct AviSlot {
        uint8_t* buf;
        size_t   size;
        size_t   cap;
    };
    struct AviReadCtx {
        FILE*       f;
        long        pos;          // current read position
        long        end;          // end of the 'movi' body
        AviSlot*    slots;
        uint8_t     nSlots;
        volatile bool stop;       // +++ stop request
        SemaphoreHandle_t fillSem; // slot filled
        SemaphoreHandle_t freeSem; // slot free
        SemaphoreHandle_t doneSem; // +++ task has finished
    };

    static void aviReadTask(void* arg);
    static bool findNextAviVideoChunk(FILE* f, long& pos, long end, uint32_t& sz);
    static bool aviGrowSlot(AviSlot& s, size_t need);

    size_t playMoviList(FILE* f, long bodyLen, uint32_t uspFrame,
                        size_t budget, bool forceRotate);
};
