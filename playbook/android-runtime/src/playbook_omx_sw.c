/*
 * Clean-room software OpenMAX IL 1.1.2 decoders for BlackBerry PlayBook Android 4.3:
 *   - OMX.playbook.video.decoder.vp9  (video/x-vnd.on2.vp9 via ARMv7 NEON libvpx)
 *   - OMX.playbook.audio.decoder.opus (audio/opus via fixed-point ARMv7 libopus)
 *
 * Linked statically into libstagefrighthw.so alongside playbook_omx_dce.c.
 * VP9 supports both ByteBuffer/I420 and ANativeWindow/GraphicBuffer (RGBA8888
 * via ARM NEON vst4_u8, with automatic 2x half-scale for >720p).
 */

#include <arm_neon.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>
#include <opus/opus.h>

/* ---- Minimal OpenMAX IL 1.1.2 ABI (identical to playbook_omx_dce.c) ---- */

typedef uint8_t  OMX_U8;
typedef uint32_t OMX_U32;
typedef int32_t  OMX_S32;
typedef int64_t  OMX_TICKS;
typedef void    *OMX_PTR;
typedef void    *OMX_HANDLETYPE;
typedef char    *OMX_STRING;
typedef OMX_U32  OMX_BOOL;
typedef OMX_U32  OMX_ERRORTYPE;

#define OMX_FALSE 0u
#define OMX_TRUE  1u

#define OMX_ErrorNone                  0x00000000u
#define OMX_ErrorInsufficientResources 0x80001000u
#define OMX_ErrorBadParameter          0x80001005u
#define OMX_ErrorNotImplemented        0x80001006u
#define OMX_ErrorNoMore                0x80001015u
#define OMX_ErrorUnsupportedIndex      0x8000101au
#define OMX_ErrorBadPortIndex          0x8000101bu
#define OMX_ErrorUnsupportedSetting    0x80001019u

#define OMX_StateLoaded                1u
#define OMX_StateIdle                  2u
#define OMX_StateExecuting             3u
#define OMX_StatePause                 4u

#define OMX_CommandStateSet            0u
#define OMX_CommandFlush               1u
#define OMX_CommandPortDisable         2u
#define OMX_CommandPortEnable          3u

#define OMX_EventCmdComplete           0u
#define OMX_EventError                 1u
#define OMX_EventPortSettingsChanged   3u
#define OMX_EventBufferFlag            4u

#define OMX_DirInput                   0u
#define OMX_DirOutput                  1u

#define OMX_PortDomainAudio            0u
#define OMX_PortDomainVideo            1u

#define OMX_VIDEO_CodingUnused         0u
#define OMX_VIDEO_CodingMPEG4          4u
#define OMX_VIDEO_CodingVPX            9u

#define OMX_COLOR_FormatUnused         0u
#define OMX_COLOR_FormatYUV420Planar   19u

#define OMX_AUDIO_CodingUnused         0u
#define OMX_AUDIO_CodingPCM            2u
#define OMX_AUDIO_CodingVORBIS         24u

#define OMX_BUFFERFLAG_EOS             0x00000001u
#define OMX_BUFFERFLAG_ENDOFFRAME      0x00000010u
#define OMX_BUFFERFLAG_CODECCONFIG     0x00000080u

#define OMX_ALL                        0xFFFFFFFFu

#define OMX_IndexParamAudioInit                 0x01000002u
#define OMX_IndexParamImageInit                 0x01000003u
#define OMX_IndexParamVideoInit                 0x01000004u
#define OMX_IndexParamOtherInit                 0x01000005u
#define OMX_IndexParamStandardComponentRole     0x01000017u
#define OMX_IndexParamPortDefinition            0x02000001u
#define OMX_IndexParamCompBufferSupplier        0x02000002u
#define OMX_IndexParamAudioPortFormat           0x04000001u
#define OMX_IndexParamAudioPcm                  0x04000002u
#define OMX_IndexParamAudioVorbis               0x0400001bu
#define OMX_IndexParamVideoPortFormat           0x06000001u
#define OMX_IndexConfigCommonOutputCrop         0x0700000fu

#define PB_OMX_IndexEnableAndroidNativeBuffers  0x7F000010u
#define PB_OMX_IndexGetAndroidNativeBufferUsage 0x7F000011u
#define PB_OMX_IndexUseAndroidNativeBuffer      0x7F000012u
#define PB_HAL_PIXEL_FORMAT_RGBA_8888           1u
#define PB_GRALLOC_USAGE_SW_WRITE_OFTEN         0x00000030u

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPorts;
    OMX_U32 nStartPortNumber;
} OMX_PORT_PARAM_TYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U8  cRole[128];
} OMX_PARAM_COMPONENTROLETYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 nIndex;
    OMX_U32 eCompressionFormat;
    OMX_U32 eColorFormat;
    OMX_U32 xFramerate;
} OMX_VIDEO_PARAM_PORTFORMATTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 nIndex;
    OMX_U32 eEncoding;
} OMX_AUDIO_PARAM_PORTFORMATTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 nChannels;
    OMX_U32 eNumData;
    OMX_U32 eEndian;
    OMX_U32 bInterleaved;
    OMX_U32 nBitPerSample;
    OMX_U32 nSamplingRate;
    OMX_U32 ePCMMode;
    OMX_U32 eChannelMapping[16];
} OMX_AUDIO_PARAM_PCMMODETYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 nChannels;
    OMX_U32 nBitRate;
    OMX_U32 nMinBitRate;
    OMX_U32 nMaxBitRate;
    OMX_U32 nSampleRate;
    OMX_U32 nAudioBandWidth;
    OMX_S32 nQuality;
    OMX_U32 bManaged;
    OMX_U32 bDownmix;
} OMX_AUDIO_PARAM_VORBISTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_S32 nLeft;
    OMX_S32 nTop;
    OMX_U32 nWidth;
    OMX_U32 nHeight;
} OMX_CONFIG_RECTTYPE;

typedef struct {
    OMX_STRING cMIMEType;
    OMX_PTR    pNativeRender;
    OMX_U32    nFrameWidth;
    OMX_U32    nFrameHeight;
    OMX_S32    nStride;
    OMX_U32    nSliceHeight;
    OMX_U32    nBitrate;
    OMX_U32    xFramerate;
    OMX_BOOL   bFlagErrorConcealment;
    OMX_U32    eCompressionFormat;
    OMX_U32    eColorFormat;
    OMX_PTR    pNativeWindow;
} OMX_VIDEO_PORTDEFINITIONTYPE;

typedef struct {
    OMX_STRING cMIMEType;
    OMX_PTR    pNativeRender;
    OMX_BOOL   bFlagErrorConcealment;
    OMX_U32    eEncoding;
} OMX_AUDIO_PORTDEFINITIONTYPE;

typedef struct {
    OMX_U32  nSize;
    OMX_U32  nVersion;
    OMX_U32  nPortIndex;
    OMX_U32  eDir;
    OMX_U32  nBufferCountActual;
    OMX_U32  nBufferCountMin;
    OMX_U32  nBufferSize;
    OMX_BOOL bEnabled;
    OMX_BOOL bPopulated;
    OMX_U32  eDomain;
    union {
        OMX_AUDIO_PORTDEFINITIONTYPE audio;
        OMX_VIDEO_PORTDEFINITIONTYPE video;
    } format;
    OMX_BOOL bBuffersContiguous;
    OMX_U32  nBufferAlignment;
} OMX_PARAM_PORTDEFINITIONTYPE;

typedef struct OMX_BUFFERHEADERTYPE {
    OMX_U32   nSize;
    OMX_U32   nVersion;
    OMX_U8   *pBuffer;
    OMX_U32   nAllocLen;
    OMX_U32   nFilledLen;
    OMX_U32   nOffset;
    OMX_PTR   pAppPrivate;
    OMX_PTR   pPlatformPrivate;
    OMX_PTR   pInputPortPrivate;
    OMX_PTR   pOutputPortPrivate;
    OMX_HANDLETYPE hMarkTargetComponent;
    OMX_PTR   pMarkData;
    OMX_U32   nTickCount;
    OMX_TICKS nTimeStamp;
    OMX_U32   nFlags;
    OMX_U32   nOutputPortIndex;
    OMX_U32   nInputPortIndex;
} OMX_BUFFERHEADERTYPE;

typedef struct {
    OMX_ERRORTYPE (*EventHandler)(OMX_HANDLETYPE, OMX_PTR, OMX_U32, OMX_U32, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*EmptyBufferDone)(OMX_HANDLETYPE, OMX_PTR, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*FillBufferDone)(OMX_HANDLETYPE, OMX_PTR, OMX_BUFFERHEADERTYPE *);
} OMX_CALLBACKTYPE;

typedef struct OMX_COMPONENTTYPE {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_PTR pComponentPrivate;
    OMX_PTR pApplicationPrivate;
    OMX_ERRORTYPE (*GetComponentVersion)(OMX_HANDLETYPE, OMX_STRING, OMX_U32 *, OMX_U32 *, OMX_U8 *);
    OMX_ERRORTYPE (*SendCommand)(OMX_HANDLETYPE, OMX_U32, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*GetParameter)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*SetParameter)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*GetConfig)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*SetConfig)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*GetExtensionIndex)(OMX_HANDLETYPE, OMX_STRING, OMX_U32 *);
    OMX_ERRORTYPE (*GetState)(OMX_HANDLETYPE, OMX_U32 *);
    OMX_ERRORTYPE (*ComponentTunnelRequest)(OMX_HANDLETYPE, OMX_U32, OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*UseBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **, OMX_U32, OMX_PTR, OMX_U32, OMX_U8 *);
    OMX_ERRORTYPE (*AllocateBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **, OMX_U32, OMX_PTR, OMX_U32);
    OMX_ERRORTYPE (*FreeBuffer)(OMX_HANDLETYPE, OMX_U32, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*EmptyThisBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*FillThisBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*SetCallbacks)(OMX_HANDLETYPE, OMX_CALLBACKTYPE *, OMX_PTR);
    OMX_ERRORTYPE (*ComponentDeInit)(OMX_HANDLETYPE);
    OMX_ERRORTYPE (*UseEGLImage)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **, OMX_U32, OMX_PTR, void *);
    OMX_ERRORTYPE (*ComponentRoleEnum)(OMX_HANDLETYPE, OMX_U8 *, OMX_U32);
} OMX_COMPONENTTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 enable;
} PB_EnableAndroidNativeBuffersParams;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 nUsage;
} PB_GetAndroidNativeBufferUsageParams;

typedef struct {
    int magic;
    int version;
    int reserved[4];
    void (*incRef)(void *);
    void (*decRef)(void *);
    int width;
    int height;
    int stride;
    int format;
    int usage;
    void *reserved2[2];
    const void *handle;
} PB_ANativeWindowBuffer;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_PTR pAppPrivate;
    OMX_BUFFERHEADERTYPE **bufferHeader;
    const PB_ANativeWindowBuffer *const *nativeBuffer;
} PB_UseAndroidNativeBufferParams;

typedef struct {
    int32_t left, top, right, bottom;
} PB_Rect;

static void sw_log(const char *fmt, ...) {
    FILE *f = fopen("/var/bb10rt/logs/slog2.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "[%d:pb_omx_sw] ", (int)getpid());
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

static double sw_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int sw_gb_lock(const void *handle, int w, int h, void **vaddr) {
    typedef void *(*get_inst_fn_t)(void);
    typedef int (*lock_fn_t)(void *, const void *, int, const PB_Rect *, void **);
    static get_inst_fn_t fn_inst = NULL;
    static lock_fn_t fn_lock = NULL;
    if (!fn_inst || !fn_lock) {
        void *ui = dlopen("/system/lib/libui.so", RTLD_LAZY | RTLD_LOCAL);
        if (!ui) ui = dlopen("libui.so", RTLD_LAZY | RTLD_LOCAL);
        fn_inst = (get_inst_fn_t)dlsym(ui ? ui : RTLD_DEFAULT,
                                       "_ZN7android9SingletonINS_19GraphicBufferMapperEE11getInstanceEv");
        fn_lock = (lock_fn_t)dlsym(ui ? ui : RTLD_DEFAULT,
                                   "_ZN7android19GraphicBufferMapper4lockEPK13native_handleiRKNS_4RectEPPv");
    }
    if (!fn_inst || !fn_lock || !handle || !vaddr) return -1;
    void *mapper = fn_inst();
    if (!mapper) return -1;
    PB_Rect rect = {0, 0, w, h};
    return fn_lock(mapper, handle, (int)PB_GRALLOC_USAGE_SW_WRITE_OFTEN, &rect, vaddr);
}

static int sw_gb_unlock(const void *handle) {
    typedef void *(*get_inst_fn_t)(void);
    typedef int (*unlock_fn_t)(void *, const void *);
    static get_inst_fn_t fn_inst = NULL;
    static unlock_fn_t fn_unlock = NULL;
    if (!fn_inst || !fn_unlock) {
        void *ui = dlopen("/system/lib/libui.so", RTLD_LAZY | RTLD_LOCAL);
        if (!ui) ui = dlopen("libui.so", RTLD_LAZY | RTLD_LOCAL);
        fn_inst = (get_inst_fn_t)dlsym(ui ? ui : RTLD_DEFAULT,
                                       "_ZN7android9SingletonINS_19GraphicBufferMapperEE11getInstanceEv");
        fn_unlock = (unlock_fn_t)dlsym(ui ? ui : RTLD_DEFAULT,
                                       "_ZN7android19GraphicBufferMapper6unlockEPK13native_handle");
    }
    if (!fn_inst || !fn_unlock || !handle) return -1;
    void *mapper = fn_inst();
    if (!mapper) return -1;
    return fn_unlock(mapper, handle);
}

static inline uint8_t sw_clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline void sw_neon_yuv8_to_bgra8(uint8x8_t y, uint8x8_t u, uint8x8_t v, uint8_t *dst) {
    int16x8_t y16 = vreinterpretq_s16_u16(vmovl_u8(y));
    int16x8_t u16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(u)), vdupq_n_s16(128));
    int16x8_t v16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v)), vdupq_n_s16(128));

    int16x8_t r_off = vshrq_n_s16(vmulq_n_s16(v16, 90), 6);
    int16x8_t g_off = vshrq_n_s16(vaddq_s16(vmulq_n_s16(u16, -22), vmulq_n_s16(v16, -46)), 6);
    int16x8_t b_off = vshrq_n_s16(vmulq_n_s16(u16, 113), 6);

    uint8x8x4_t rgba;
    rgba.val[0] = vqmovun_s16(vaddq_s16(y16, r_off));
    rgba.val[1] = vqmovun_s16(vaddq_s16(y16, g_off));
    rgba.val[2] = vqmovun_s16(vaddq_s16(y16, b_off));
    rgba.val[3] = vdup_n_u8(255);
    vst4_u8(dst, rgba);
}

static void sw_i420_to_bgra_slice(
    const uint8_t *srcY, int sy_stride,
    const uint8_t *srcU, int su_stride,
    const uint8_t *srcV, int sv_stride,
    int outW, int half,
    uint8_t *dstBgra, int dstPixelStride,
    int r0, int r1)
{
    int dstRowBytes = dstPixelStride * 4;
    for (int r = r0; r < r1; r++) {
        int sy_row = half ? (r * 2) : r;
        int suv_row = half ? r : (r / 2);
        const uint8_t *yp = srcY + sy_row * sy_stride;
        const uint8_t *up = srcU + suv_row * su_stride;
        const uint8_t *vp = srcV + suv_row * sv_stride;
        uint8_t *dp = dstBgra + r * dstRowBytes;
        int x = 0;
        if (!half) {
            for (; x + 16 <= outW; x += 16) {
                uint8x16_t y16 = vld1q_u8(yp + x);
                uint8x8_t u8 = vld1_u8(up + (x >> 1));
                uint8x8_t v8 = vld1_u8(vp + (x >> 1));
                uint8x8x2_t u_dup = vzip_u8(u8, u8);
                uint8x8x2_t v_dup = vzip_u8(v8, v8);
                sw_neon_yuv8_to_bgra8(vget_low_u8(y16), u_dup.val[0], v_dup.val[0], dp);
                sw_neon_yuv8_to_bgra8(vget_high_u8(y16), u_dup.val[1], v_dup.val[1], dp + 32);
                dp += 64;
            }
            for (; x < outW; x += 2) {
                int u = (int)up[x >> 1] - 128;
                int v = (int)vp[x >> 1] - 128;
                int r_off = (359 * v) >> 8;
                int g_off = (-88 * u - 183 * v) >> 8;
                int b_off = (454 * u) >> 8;
                int y0 = (int)yp[x];
                dp[0] = sw_clamp_u8(y0 + r_off);
                dp[1] = sw_clamp_u8(y0 + g_off);
                dp[2] = sw_clamp_u8(y0 + b_off);
                dp[3] = 255;
                if (x + 1 < outW) {
                    int y1 = (int)yp[x + 1];
                    dp[4] = sw_clamp_u8(y1 + r_off);
                    dp[5] = sw_clamp_u8(y1 + g_off);
                    dp[6] = sw_clamp_u8(y1 + b_off);
                    dp[7] = 255;
                }
                dp += 8;
            }
        } else {
            for (; x + 16 <= outW; x += 16) {
                uint8x16x2_t y_pair = vld2q_u8(yp + x * 2);
                uint8x16_t y16 = vhaddq_u8(y_pair.val[0], y_pair.val[1]);
                uint8x8x2_t u_pair = vld2_u8(up + x);
                uint8x8x2_t v_pair = vld2_u8(vp + x);
                uint8x8_t u8 = vhadd_u8(u_pair.val[0], u_pair.val[1]);
                uint8x8_t v8 = vhadd_u8(v_pair.val[0], v_pair.val[1]);
                uint8x8x2_t u_dup = vzip_u8(u8, u8);
                uint8x8x2_t v_dup = vzip_u8(v8, v8);
                sw_neon_yuv8_to_bgra8(vget_low_u8(y16), u_dup.val[0], v_dup.val[0], dp);
                sw_neon_yuv8_to_bgra8(vget_high_u8(y16), u_dup.val[1], v_dup.val[1], dp + 32);
                dp += 64;
            }
            for (; x < outW; x += 2) {
                int sx = x * 2;
                int u = (((int)up[x] + (int)up[x + 1]) >> 1) - 128;
                int v = (((int)vp[x] + (int)vp[x + 1]) >> 1) - 128;
                int r_off = (359 * v) >> 8;
                int g_off = (-88 * u - 183 * v) >> 8;
                int b_off = (454 * u) >> 8;
                int y0 = ((int)yp[sx] + (int)yp[sx + 1]) >> 1;
                dp[0] = sw_clamp_u8(y0 + r_off);
                dp[1] = sw_clamp_u8(y0 + g_off);
                dp[2] = sw_clamp_u8(y0 + b_off);
                dp[3] = 255;
                if (x + 1 < outW) {
                    int y1 = ((int)yp[sx + 2] + (int)yp[sx + 3]) >> 1;
                    dp[4] = sw_clamp_u8(y1 + r_off);
                    dp[5] = sw_clamp_u8(y1 + g_off);
                    dp[6] = sw_clamp_u8(y1 + b_off);
                    dp[7] = 255;
                }
                dp += 8;
            }
        }
    }
}

static void sw_copy_i420(
    const uint8_t *srcY, int sy_stride,
    const uint8_t *srcU, int su_stride,
    const uint8_t *srcV, int sv_stride,
    int outW, int outH, int half,
    uint8_t *dstI420, int dstStride, int dstSliceH)
{
    uint8_t *dstY = dstI420;
    uint8_t *dstU = dstY + dstStride * dstSliceH;
    uint8_t *dstV = dstU + (dstStride / 2) * (dstSliceH / 2);
    int uvDstStride = dstStride / 2;
    int cw = outW / 2;
    int ch = outH / 2;

    if (!half) {
        for (int r = 0; r < outH; r++) {
            memcpy(dstY + r * dstStride, srcY + r * sy_stride, (size_t)outW);
        }
        for (int r = 0; r < ch; r++) {
            memcpy(dstU + r * uvDstStride, srcU + r * su_stride, (size_t)cw);
            memcpy(dstV + r * uvDstStride, srcV + r * sv_stride, (size_t)cw);
        }
    } else {
        for (int r = 0; r < outH; r++) {
            const uint8_t *s = srcY + (r * 2) * sy_stride;
            uint8_t *d = dstY + r * dstStride;
            int x = 0;
            for (; x + 16 <= outW; x += 16) {
                uint8x16x2_t y = vld2q_u8(s + x * 2);
                vst1q_u8(d + x, vhaddq_u8(y.val[0], y.val[1]));
            }
            for (; x < outW; x++) d[x] = (uint8_t)(((unsigned)s[x * 2] + (unsigned)s[x * 2 + 1]) >> 1);
        }
        for (int r = 0; r < ch; r++) {
            const uint8_t *su = srcU + (r * 2) * su_stride;
            const uint8_t *sv = srcV + (r * 2) * sv_stride;
            uint8_t *du = dstU + r * uvDstStride;
            uint8_t *dv = dstV + r * uvDstStride;
            for (int x = 0; x < cw; x++) {
                du[x] = (uint8_t)(((unsigned)su[x * 2] + (unsigned)su[x * 2 + 1]) >> 1);
                dv[x] = (uint8_t)(((unsigned)sv[x * 2] + (unsigned)sv[x * 2 + 1]) >> 1);
            }
        }
    }
}

/* ---- Generic tiny buffer queue ---- */

#define SW_MAX_BUFS 16
#define SW_MAX_Q    32

typedef struct {
    OMX_BUFFERHEADERTYPE *items[SW_MAX_Q];
    int head, tail, count;
} SwBufQ;

static void swq_push(SwBufQ *q, OMX_BUFFERHEADERTYPE *b) {
    if (q->count >= SW_MAX_Q) return;
    q->items[q->tail] = b;
    q->tail = (q->tail + 1) % SW_MAX_Q;
    q->count++;
}

static OMX_BUFFERHEADERTYPE *swq_pop(SwBufQ *q) {
    if (q->count <= 0) return NULL;
    OMX_BUFFERHEADERTYPE *b = q->items[q->head];
    q->head = (q->head + 1) % SW_MAX_Q;
    q->count--;
    return b;
}

static void swq_remove(SwBufQ *q, OMX_BUFFERHEADERTYPE *target) {
    int n = q->count;
    for (int i = 0; i < n; i++) {
        OMX_BUFFERHEADERTYPE *b = swq_pop(q);
        if (b != target) swq_push(q, b);
    }
}

/* =========================================================================
 * 1. OMX.playbook.video.decoder.vp9 (libvpx ARMv7 NEON, 2 threads)
 * ========================================================================= */

typedef struct {
    OMX_COMPONENTTYPE comp; /* MUST be first */
    OMX_CALLBACKTYPE cbs;
    OMX_PTR appData;

    pthread_mutex_t lock;
    pthread_cond_t  cond;
    pthread_t       worker;
    int             worker_started;
    int             stopping;

    OMX_U32 state;
    OMX_U32 target_state;
    int     state_pending;
    int     flush_mask;
    int     disable_mask;
    int     enable_mask;

    OMX_PARAM_PORTDEFINITIONTYPE port[2];
    OMX_BUFFERHEADERTYPE *port_bufs[2][SW_MAX_BUFS];
    int     port_buf_owned[2][SW_MAX_BUFS];
    int     port_buf_count[2];
    SwBufQ  in_q;
    SwBufQ  out_q;

    int     native_buffers;
    int     port1_reconfig_sent;

    vpx_codec_ctx_t vpx;
    int             vpx_init;
    vpx_image_t    *pending_img;
    OMX_TICKS       pending_pts;

    int     frames_decoded;
    int     frames_fed;
    double  first_frame_ms;
    double  last_frame_ms;
    double  total_dec_ms;
    double  total_conv_ms;
} PbVp9Dec;

static void vp9_update_geom(PbVp9Dec *d, OMX_U32 w, OMX_U32 h) {
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    w = (w + 1u) & ~1u;
    h = (h + 1u) & ~1u;
    d->port[0].format.video.nFrameWidth  = w;
    d->port[0].format.video.nFrameHeight = h;
    d->port[1].format.video.nFrameWidth  = w;
    d->port[1].format.video.nFrameHeight = h;
    d->port[1].format.video.nStride      = (OMX_S32)w;
    d->port[1].format.video.nSliceHeight = h;
    d->port[1].nBufferSize = d->native_buffers ? (w * h * 4u) : ((w * h * 3u) / 2u);
}

static OMX_ERRORTYPE vp9_alloc_or_use_locked(
    PbVp9Dec *d, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes, OMX_U8 *extBuf, OMX_PTR platformPriv)
{
    if (port >= 2 || !ppBuf) return OMX_ErrorBadParameter;
    if (d->port_buf_count[port] >= SW_MAX_BUFS) return OMX_ErrorInsufficientResources;
    OMX_BUFFERHEADERTYPE *hdr = (OMX_BUFFERHEADERTYPE *)calloc(1, sizeof(*hdr));
    if (!hdr) return OMX_ErrorInsufficientResources;
    OMX_U8 *mem = extBuf;
    int owned = 0;
    if (!mem) {
        mem = (OMX_U8 *)malloc(sizeBytes > 0 ? sizeBytes : 16);
        if (!mem) { free(hdr); return OMX_ErrorInsufficientResources; }
        owned = 1;
    }
    hdr->nSize = sizeof(*hdr);
    hdr->nVersion = 0x00000101u;
    hdr->pBuffer = mem;
    hdr->nAllocLen = sizeBytes;
    hdr->pAppPrivate = appPriv;
    hdr->pPlatformPrivate = platformPriv;
    if (port == 0) hdr->nInputPortIndex = 0;
    else           hdr->nOutputPortIndex = 1;
    int idx = d->port_buf_count[port]++;
    d->port_bufs[port][idx] = hdr;
    d->port_buf_owned[port][idx] = owned;
    if ((OMX_U32)d->port_buf_count[port] >= d->port[port].nBufferCountActual)
        d->port[port].bPopulated = OMX_TRUE;
    *ppBuf = hdr;
    pthread_cond_broadcast(&d->cond);
    return OMX_ErrorNone;
}

static void vp9_deliver_image(PbVp9Dec *d, vpx_image_t *img, OMX_TICKS pts, OMX_BUFFERHEADERTYPE *out) {
    int iw = (int)img->d_w;
    int ih = (int)img->d_h;
    int half = (iw > 1280 || ih > 720) ? 1 : 0;
    int out_w = half ? ((iw / 2) & ~1) : ((iw + 1) & ~1);
    int out_h = half ? ((ih / 2) & ~1) : ((ih + 1) & ~1);

    int use_native = d->native_buffers;
    int dst_stride = (int)d->port[1].format.video.nStride;
    int dst_slice  = (int)d->port[1].format.video.nSliceHeight;
    uint32_t need  = (uint32_t)(dst_stride * dst_slice * 3 / 2);

    const uint8_t *srcY = img->planes[VPX_PLANE_Y];
    const uint8_t *srcU = img->planes[VPX_PLANE_U];
    const uint8_t *srcV = img->planes[VPX_PLANE_V];
    int sy = img->stride[VPX_PLANE_Y];
    int su = img->stride[VPX_PLANE_U];
    int sv = img->stride[VPX_PLANE_V];

    pthread_mutex_unlock(&d->lock);
    double t0 = sw_now_ms();
    if (use_native && out->pPlatformPrivate) {
        const PB_ANativeWindowBuffer *nb = (const PB_ANativeWindowBuffer *)out->pPlatformPrivate;
        void *vaddr = NULL;
        if (nb->handle && nb->width > 0 && nb->height > 0 &&
            sw_gb_lock(nb->handle, nb->width, nb->height, &vaddr) == 0 && vaddr) {
            int cw = (out_w < nb->width) ? out_w : nb->width;
            int ch = (out_h < nb->height) ? out_h : nb->height;
            int px_stride = (nb->stride >= cw) ? nb->stride : nb->width;
            sw_i420_to_bgra_slice(srcY, sy, srcU, su, srcV, sv, cw, half, (uint8_t *)vaddr, px_stride, 0, ch);
            sw_gb_unlock(nb->handle);
            OMX_U32 flen = (OMX_U32)(cw * ch * 4);
            if (flen > out->nAllocLen) flen = out->nAllocLen;
            out->nFilledLen = flen;
        } else {
            out->nFilledLen = 0;
        }
    } else if (out->pBuffer && out->nAllocLen >= need) {
        int cw = (out_w < dst_stride) ? out_w : dst_stride;
        int ch = (out_h < dst_slice) ? out_h : dst_slice;
        sw_copy_i420(srcY, sy, srcU, su, srcV, sv, cw, ch, half, out->pBuffer, dst_stride, dst_slice);
        out->nFilledLen = need;
    } else {
        out->nFilledLen = 0;
    }
    double t1 = sw_now_ms();
    out->nOffset = 0;
    out->nTimeStamp = pts;
    out->nFlags = OMX_BUFFERFLAG_ENDOFFRAME;

    pthread_mutex_lock(&d->lock);
    if (d->frames_decoded == 0) d->first_frame_ms = t1;
    d->last_frame_ms = t1;
    d->total_conv_ms += (t1 - t0);
    d->frames_decoded++;
    int stopping = d->stopping;
    pthread_mutex_unlock(&d->lock);

    if (!stopping && d->cbs.FillBufferDone) {
        d->cbs.FillBufferDone(&d->comp, d->appData, out);
    }
    pthread_mutex_lock(&d->lock);
}

static void *vp9_worker_main(void *arg) {
    PbVp9Dec *d = (PbVp9Dec *)arg;
    /* Run SW VP9 decode 1 QNX priority below AudioFlinger/SurfaceFlinger so
     * heavy 720p60 VP9 streams never starve audio output or UI input. */
    {
        int pol = 0;
        struct sched_param sp;
        if (pthread_getschedparam(pthread_self(), &pol, &sp) == 0 && sp.sched_priority > 2) {
            sp.sched_priority -= 1;
            pthread_setschedparam(pthread_self(), pol, &sp);
        }
    }
    pthread_mutex_lock(&d->lock);

    while (!d->stopping) {
        /* 1. Port disable/enable */
        for (int p = 0; p < 2; p++) {
            if (d->disable_mask & (1 << p)) {
                d->disable_mask &= ~(1 << p);
                d->port[p].bEnabled = OMX_FALSE;
                SwBufQ *q = (p == 0) ? &d->in_q : &d->out_q;
                while (q->count > 0) {
                    OMX_BUFFERHEADERTYPE *b = swq_pop(q);
                    if (p == 1) b->nFilledLen = 0;
                    pthread_mutex_unlock(&d->lock);
                    if (p == 0 && d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                    if (p == 1 && d->cbs.FillBufferDone)  d->cbs.FillBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
                while (d->port_buf_count[p] > 0 && !d->stopping) pthread_cond_wait(&d->cond, &d->lock);
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler)
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandPortDisable, (OMX_U32)p, NULL);
                pthread_mutex_lock(&d->lock);
            }
            if (d->enable_mask & (1 << p)) {
                d->enable_mask &= ~(1 << p);
                d->port[p].bEnabled = OMX_TRUE;
                while ((OMX_U32)d->port_buf_count[p] < d->port[p].nBufferCountActual && !d->stopping)
                    pthread_cond_wait(&d->cond, &d->lock);
                d->port[p].bPopulated = OMX_TRUE;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler)
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandPortEnable, (OMX_U32)p, NULL);
                pthread_mutex_lock(&d->lock);
                if (p == 1) d->port1_reconfig_sent = 0;
                pthread_cond_broadcast(&d->cond);
            }
        }

        /* 2. State transition */
        if (d->state_pending) {
            OMX_U32 tgt = d->target_state;
            int ready = 1;
            if (d->state == OMX_StateLoaded && tgt == OMX_StateIdle) {
                if ((d->port[0].bEnabled && (OMX_U32)d->port_buf_count[0] < d->port[0].nBufferCountActual) ||
                    (d->port[1].bEnabled && (OMX_U32)d->port_buf_count[1] < d->port[1].nBufferCountActual))
                    ready = 0;
            } else if ((d->state == OMX_StateIdle || d->state == OMX_StateExecuting) && tgt == OMX_StateLoaded) {
                if (d->port_buf_count[0] > 0 || d->port_buf_count[1] > 0) ready = 0;
            }
            if (ready) {
                if (d->state == OMX_StateExecuting && tgt == OMX_StateIdle) {
                    while (d->in_q.count > 0) {
                        OMX_BUFFERHEADERTYPE *b = swq_pop(&d->in_q);
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                        pthread_mutex_lock(&d->lock);
                    }
                    while (d->out_q.count > 0) {
                        OMX_BUFFERHEADERTYPE *b = swq_pop(&d->out_q);
                        b->nFilledLen = 0;
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, b);
                        pthread_mutex_lock(&d->lock);
                    }
                    d->pending_img = NULL;
                }
                d->state = tgt;
                d->state_pending = 0;
                pthread_cond_broadcast(&d->cond);
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler)
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandStateSet, tgt, NULL);
                pthread_mutex_lock(&d->lock);
                continue;
            }
        }

        /* 3. Flush */
        if (d->flush_mask) {
            int mask = d->flush_mask;
            d->flush_mask = 0;
            if (mask & 1) {
                while (d->in_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *b = swq_pop(&d->in_q);
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
            }
            if (mask & 2) {
                while (d->out_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *b = swq_pop(&d->out_q);
                    b->nFilledLen = 0;
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
                d->pending_img = NULL;
            }
            pthread_mutex_unlock(&d->lock);
            if ((mask & 1) && d->cbs.EventHandler)
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandFlush, 0, NULL);
            if ((mask & 2) && d->cbs.EventHandler)
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandFlush, 1, NULL);
            pthread_mutex_lock(&d->lock);
            continue;
        }

        /* 4. Deliver pending decoded image after port 1 reconfig */
        if (d->state == OMX_StateExecuting && !d->port1_reconfig_sent &&
            d->port[1].bEnabled && d->pending_img && d->out_q.count > 0) {
            vpx_image_t *img = d->pending_img;
            OMX_TICKS pts = d->pending_pts;
            d->pending_img = NULL;
            OMX_BUFFERHEADERTYPE *out = swq_pop(&d->out_q);
            vp9_deliver_image(d, img, pts, out);
            continue;
        }

        /* 5. Decode next VP9 input buffer */
        if (d->state == OMX_StateExecuting && !d->port1_reconfig_sent &&
            !d->pending_img && d->in_q.count > 0 && d->out_q.count > 0) {
            OMX_BUFFERHEADERTYPE *in = swq_pop(&d->in_q);
            if (in->nFlags & OMX_BUFFERFLAG_CODECCONFIG) {
                in->nFilledLen = 0;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                pthread_mutex_lock(&d->lock);
                continue;
            }
            int is_eos = (in->nFlags & OMX_BUFFERFLAG_EOS) ? 1 : 0;
            OMX_TICKS pts = in->nTimeStamp;
            const uint8_t *data = (in->pBuffer && in->nFilledLen > 0) ? (in->pBuffer + in->nOffset) : NULL;
            unsigned int data_len = in->nFilledLen;

            vpx_image_t *img = NULL;
            if (data && data_len > 0 && d->vpx_init) {
                d->frames_fed++;
                pthread_mutex_unlock(&d->lock);
                double td0 = sw_now_ms();
                vpx_codec_err_t rc = vpx_codec_decode(&d->vpx, data, data_len, NULL, 0);
                double td1 = sw_now_ms();
                if (rc == VPX_CODEC_OK) {
                    vpx_codec_iter_t iter = NULL;
                    img = vpx_codec_get_frame(&d->vpx, &iter);
                }
                pthread_mutex_lock(&d->lock);
                d->total_dec_ms += (td1 - td0);
            }

            in->nFilledLen = 0;
            pthread_mutex_unlock(&d->lock);
            if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
            pthread_mutex_lock(&d->lock);

            if (img && img->d_w >= 16 && img->d_h >= 16) {
                int iw = (int)img->d_w, ih = (int)img->d_h;
                int half = (iw > 1280 || ih > 720) ? 1 : 0;
                OMX_U32 want_w = (OMX_U32)(half ? ((iw / 2) & ~1) : ((iw + 1) & ~1));
                OMX_U32 want_h = (OMX_U32)(half ? ((ih / 2) & ~1) : ((ih + 1) & ~1));
                if (want_w != d->port[1].format.video.nFrameWidth ||
                    want_h != d->port[1].format.video.nFrameHeight) {
                    sw_log("VP9 Port 1 resolution update: %ux%u -> %ux%u (src=%dx%d)",
                           d->port[1].format.video.nFrameWidth, d->port[1].format.video.nFrameHeight,
                           want_w, want_h, iw, ih);
                    vp9_update_geom(d, want_w, want_h);
                    d->port1_reconfig_sent = 1;
                    d->pending_img = img;
                    d->pending_pts = pts;
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.EventHandler)
                        d->cbs.EventHandler(&d->comp, d->appData, OMX_EventPortSettingsChanged, 1, 0, NULL);
                    pthread_mutex_lock(&d->lock);
                    continue;
                }
                if (d->out_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *out = swq_pop(&d->out_q);
                    vp9_deliver_image(d, img, pts, out);
                }
            }

            if (is_eos && d->out_q.count > 0) {
                OMX_BUFFERHEADERTYPE *out = swq_pop(&d->out_q);
                out->nFilledLen = 0;
                out->nOffset = 0;
                out->nTimeStamp = 0;
                out->nFlags = OMX_BUFFERFLAG_EOS;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, out);
                pthread_mutex_lock(&d->lock);
            }
            continue;
        }

        pthread_cond_wait(&d->cond, &d->lock);
    }

    pthread_mutex_unlock(&d->lock);
    return NULL;
}

static OMX_ERRORTYPE vp9_get_ver(OMX_HANDLETYPE h, OMX_STRING name, OMX_U32 *cv, OMX_U32 *sv, OMX_U8 *uuid) {
    (void)h;
    if (name) strcpy(name, "OMX.playbook.video.decoder.vp9");
    if (cv) *cv = 0x00000101u;
    if (sv) *sv = 0x00000101u;
    if (uuid) memset(uuid, 0, 128);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE vp9_send_cmd(OMX_HANDLETYPE h, OMX_U32 cmd, OMX_U32 param, OMX_PTR data) {
    (void)data;
    PbVp9Dec *d = (PbVp9Dec *)h;
    pthread_mutex_lock(&d->lock);
    if (cmd == OMX_CommandStateSet) {
        d->target_state = param;
        d->state_pending = 1;
    } else if (cmd == OMX_CommandFlush) {
        if (param == 0 || param == OMX_ALL) d->flush_mask |= 1;
        if (param == 1 || param == OMX_ALL) d->flush_mask |= 2;
    } else if (cmd == OMX_CommandPortDisable) {
        if (param == 0 || param == OMX_ALL) d->disable_mask |= 1;
        if (param == 1 || param == OMX_ALL) d->disable_mask |= 2;
    } else if (cmd == OMX_CommandPortEnable) {
        if (param == 0 || param == OMX_ALL) d->enable_mask |= 1;
        if (param == 1 || param == OMX_ALL) d->enable_mask |= 2;
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE vp9_get_param(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR params) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!params) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = OMX_ErrorNone;
    switch (index) {
    case OMX_IndexParamVideoInit: {
        OMX_PORT_PARAM_TYPE *p = (OMX_PORT_PARAM_TYPE *)params;
        p->nPorts = 2; p->nStartPortNumber = 0;
        break;
    }
    case OMX_IndexParamAudioInit:
    case OMX_IndexParamImageInit:
    case OMX_IndexParamOtherInit: {
        OMX_PORT_PARAM_TYPE *p = (OMX_PORT_PARAM_TYPE *)params;
        p->nPorts = 0; p->nStartPortNumber = 0;
        break;
    }
    case OMX_IndexParamStandardComponentRole: {
        OMX_PARAM_COMPONENTROLETYPE *r = (OMX_PARAM_COMPONENTROLETYPE *)params;
        strcpy((char *)r->cRole, "video_decoder.vp9");
        break;
    }
    case OMX_IndexParamPortDefinition: {
        OMX_PARAM_PORTDEFINITIONTYPE *p = (OMX_PARAM_PORTDEFINITIONTYPE *)params;
        if (p->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        OMX_U32 sz = p->nSize, ver = p->nVersion;
        *p = d->port[p->nPortIndex];
        p->nSize = sz; p->nVersion = ver;
        break;
    }
    case OMX_IndexParamVideoPortFormat: {
        OMX_VIDEO_PARAM_PORTFORMATTYPE *f = (OMX_VIDEO_PARAM_PORTFORMATTYPE *)params;
        if (f->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        if (f->nPortIndex == 0) {
            if (f->nIndex == 0) f->eCompressionFormat = OMX_VIDEO_CodingVPX;
            else if (f->nIndex == 1) f->eCompressionFormat = OMX_VIDEO_CodingMPEG4;
            else { err = OMX_ErrorNoMore; break; }
            f->eColorFormat = OMX_COLOR_FormatUnused;
            f->xFramerate = 0;
        } else {
            if (f->nIndex > 0) { err = OMX_ErrorNoMore; break; }
            f->eCompressionFormat = OMX_VIDEO_CodingUnused;
            f->eColorFormat = d->native_buffers ? PB_HAL_PIXEL_FORMAT_RGBA_8888 : OMX_COLOR_FormatYUV420Planar;
            f->xFramerate = 0;
        }
        break;
    }
    case PB_OMX_IndexGetAndroidNativeBufferUsage: {
        PB_GetAndroidNativeBufferUsageParams *u = (PB_GetAndroidNativeBufferUsageParams *)params;
        if (u->nPortIndex != 1) { err = OMX_ErrorBadPortIndex; break; }
        u->nUsage = PB_GRALLOC_USAGE_SW_WRITE_OFTEN;
        break;
    }
    default:
        err = OMX_ErrorUnsupportedIndex;
        break;
    }
    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE vp9_set_param(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR params) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!params) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = OMX_ErrorNone;
    switch (index) {
    case PB_OMX_IndexEnableAndroidNativeBuffers: {
        PB_EnableAndroidNativeBuffersParams *p = (PB_EnableAndroidNativeBuffersParams *)params;
        if (p->nPortIndex != 1) { err = OMX_ErrorBadPortIndex; break; }
        d->native_buffers = (p->enable != 0);
        d->port[1].format.video.eColorFormat = d->native_buffers ? PB_HAL_PIXEL_FORMAT_RGBA_8888 : OMX_COLOR_FormatYUV420Planar;
        vp9_update_geom(d, d->port[1].format.video.nFrameWidth, d->port[1].format.video.nFrameHeight);
        sw_log("VP9 enableAndroidNativeBuffers(enable=%u) -> colorFmt=0x%x",
               p->enable, d->port[1].format.video.eColorFormat);
        break;
    }
    case PB_OMX_IndexUseAndroidNativeBuffer: {
        PB_UseAndroidNativeBufferParams *p = (PB_UseAndroidNativeBufferParams *)params;
        if (p->nPortIndex != 1 || !p->bufferHeader || !p->nativeBuffer || !(*p->nativeBuffer)) {
            err = OMX_ErrorBadParameter;
            break;
        }
        const PB_ANativeWindowBuffer *nb = *p->nativeBuffer;
        if (nb->magic != 0x5f626672 && ((const PB_ANativeWindowBuffer *)p->nativeBuffer)->magic == 0x5f626672) {
            nb = (const PB_ANativeWindowBuffer *)p->nativeBuffer;
        }
        OMX_U32 alloc_len = d->port[1].nBufferSize;
        if (alloc_len == 0) alloc_len = (OMX_U32)(nb->width * nb->height * 4);
        err = vp9_alloc_or_use_locked(d, p->bufferHeader, 1, p->pAppPrivate, alloc_len,
                                      (OMX_U8 *)(uintptr_t)nb->handle, (OMX_PTR)nb);
        if (err == OMX_ErrorNone && d->port_buf_count[1] == 1) {
            sw_log("VP9 useAndroidNativeBuffer: magic=0x%x %dx%d stride=%d fmt=0x%x handle=%p",
                   nb->magic, nb->width, nb->height, nb->stride, nb->format, nb->handle);
        }
        break;
    }
    case OMX_IndexParamStandardComponentRole:
    case OMX_IndexParamCompBufferSupplier:
        break;
    case OMX_IndexParamPortDefinition: {
        OMX_PARAM_PORTDEFINITIONTYPE *p = (OMX_PARAM_PORTDEFINITIONTYPE *)params;
        if (p->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        if (p->nBufferCountActual >= d->port[p->nPortIndex].nBufferCountMin &&
            p->nBufferCountActual <= SW_MAX_BUFS) {
            d->port[p->nPortIndex].nBufferCountActual = p->nBufferCountActual;
        }
        if (p->nPortIndex == 0 && p->nBufferSize > d->port[0].nBufferSize && p->nBufferSize <= 4u * 1024u * 1024u) {
            d->port[0].nBufferSize = p->nBufferSize;
        }
        if (p->format.video.nFrameWidth > 0 && p->format.video.nFrameHeight > 0) {
            vp9_update_geom(d, p->format.video.nFrameWidth, p->format.video.nFrameHeight);
        }
        break;
    }
    case OMX_IndexParamVideoPortFormat: {
        OMX_VIDEO_PARAM_PORTFORMATTYPE *f = (OMX_VIDEO_PARAM_PORTFORMATTYPE *)params;
        if (f->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        if (f->nPortIndex == 1 &&
            f->eColorFormat != OMX_COLOR_FormatYUV420Planar &&
            f->eColorFormat != PB_HAL_PIXEL_FORMAT_RGBA_8888 &&
            f->eColorFormat != OMX_COLOR_FormatUnused) {
            err = OMX_ErrorUnsupportedSetting;
        }
        break;
    }
    default:
        err = OMX_ErrorUnsupportedIndex;
        break;
    }
    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE vp9_get_cfg(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR cfg) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!cfg) return OMX_ErrorBadParameter;
    if (index == OMX_IndexConfigCommonOutputCrop) {
        OMX_CONFIG_RECTTYPE *r = (OMX_CONFIG_RECTTYPE *)cfg;
        pthread_mutex_lock(&d->lock);
        r->nLeft = 0; r->nTop = 0;
        r->nWidth = d->port[1].format.video.nFrameWidth;
        r->nHeight = d->port[1].format.video.nFrameHeight;
        pthread_mutex_unlock(&d->lock);
        return OMX_ErrorNone;
    }
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE vp9_set_cfg(OMX_HANDLETYPE h, OMX_U32 i, OMX_PTR c) {
    (void)h; (void)i; (void)c;
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE vp9_get_ext(OMX_HANDLETYPE h, OMX_STRING name, OMX_U32 *index) {
    (void)h;
    if (!name || !index) return OMX_ErrorBadParameter;
    if (strcmp(name, "OMX.google.android.index.enableAndroidNativeBuffers") == 0) {
        *index = PB_OMX_IndexEnableAndroidNativeBuffers; return OMX_ErrorNone;
    }
    if (strcmp(name, "OMX.google.android.index.getAndroidNativeBufferUsage") == 0) {
        *index = PB_OMX_IndexGetAndroidNativeBufferUsage; return OMX_ErrorNone;
    }
    if (strcmp(name, "OMX.google.android.index.useAndroidNativeBuffer") == 0) {
        *index = PB_OMX_IndexUseAndroidNativeBuffer; return OMX_ErrorNone;
    }
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE vp9_get_state(OMX_HANDLETYPE h, OMX_U32 *st) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!st) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    *st = d->state;
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE vp9_use_buf(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **pp, OMX_U32 port, OMX_PTR priv, OMX_U32 sz, OMX_U8 *buf) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE e = vp9_alloc_or_use_locked(d, pp, port, priv, sz, buf, NULL);
    pthread_mutex_unlock(&d->lock);
    return e;
}

static OMX_ERRORTYPE vp9_alloc_buf(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **pp, OMX_U32 port, OMX_PTR priv, OMX_U32 sz) {
    return vp9_use_buf(h, pp, port, priv, sz, NULL);
}

static OMX_ERRORTYPE vp9_free_buf(OMX_HANDLETYPE h, OMX_U32 port, OMX_BUFFERHEADERTYPE *hdr) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (port >= 2 || !hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    swq_remove(port == 0 ? &d->in_q : &d->out_q, hdr);
    for (int i = 0; i < d->port_buf_count[port]; i++) {
        if (d->port_bufs[port][i] == hdr) {
            if (d->port_buf_owned[port][i] && hdr->pBuffer) free(hdr->pBuffer);
            free(hdr);
            int last = --d->port_buf_count[port];
            d->port_bufs[port][i] = d->port_bufs[port][last];
            d->port_buf_owned[port][i] = d->port_buf_owned[port][last];
            d->port_bufs[port][last] = NULL;
            d->port_buf_owned[port][last] = 0;
            if ((OMX_U32)d->port_buf_count[port] < d->port[port].nBufferCountActual)
                d->port[port].bPopulated = OMX_FALSE;
            pthread_cond_broadcast(&d->cond);
            pthread_mutex_unlock(&d->lock);
            return OMX_ErrorNone;
        }
    }
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorBadParameter;
}

static OMX_ERRORTYPE vp9_etb(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE *hdr) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    swq_push(&d->in_q, hdr);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE vp9_ftb(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE *hdr) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    swq_push(&d->out_q, hdr);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE vp9_set_cbs(OMX_HANDLETYPE h, OMX_CALLBACKTYPE *cbs, OMX_PTR appData) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    if (!cbs) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    d->cbs = *cbs;
    d->appData = appData;
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE vp9_deinit(OMX_HANDLETYPE h) {
    PbVp9Dec *d = (PbVp9Dec *)h;
    pthread_mutex_lock(&d->lock);
    d->stopping = 1;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    if (d->worker_started) {
        pthread_join(d->worker, NULL);
        d->worker_started = 0;
    }
    if (d->vpx_init) {
        vpx_codec_destroy(&d->vpx);
        d->vpx_init = 0;
    }
    for (int p = 0; p < 2; p++) {
        for (int i = 0; i < d->port_buf_count[p]; i++) {
            if (d->port_buf_owned[p][i] && d->port_bufs[p][i]->pBuffer) free(d->port_bufs[p][i]->pBuffer);
            free(d->port_bufs[p][i]);
        }
        d->port_buf_count[p] = 0;
    }
    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->lock);
    double span_s = (d->frames_decoded > 1 && d->last_frame_ms > d->first_frame_ms)
                    ? ((d->last_frame_ms - d->first_frame_ms) / 1000.0) : 0.0;
    double fps = (span_s > 0.0) ? ((double)(d->frames_decoded - 1) / span_s) : 0.0;
    double avg_dec = (d->frames_fed > 0) ? (d->total_dec_ms / (double)d->frames_fed) : 0.0;
    double avg_conv = (d->frames_decoded > 0) ? (d->total_conv_ms / (double)d->frames_decoded) : 0.0;
    sw_log("Destroyed OMX.playbook.video.decoder.vp9 (decoded=%d/%d in %.2fs = %.1f fps, avg dec=%.2fms conv=%.2fms)",
           d->frames_decoded, d->frames_fed, span_s, fps, avg_dec, avg_conv);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE sw_tunnel_unimpl(OMX_HANDLETYPE h, OMX_U32 p, OMX_HANDLETYPE h2, OMX_U32 p2, OMX_PTR s) {
    (void)h; (void)p; (void)h2; (void)p2; (void)s;
    return OMX_ErrorNotImplemented;
}

static OMX_ERRORTYPE sw_egl_unimpl(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **b, OMX_U32 p, OMX_PTR a, void *e) {
    (void)h; (void)b; (void)p; (void)a; (void)e;
    return OMX_ErrorNotImplemented;
}

static OMX_ERRORTYPE vp9_role_enum(OMX_HANDLETYPE h, OMX_U8 *role, OMX_U32 idx) {
    (void)h;
    if (idx > 0) return OMX_ErrorNoMore;
    if (role) strcpy((char *)role, "video_decoder.vp9");
    return OMX_ErrorNone;
}

OMX_ERRORTYPE pb_sw_vp9_create(OMX_COMPONENTTYPE **out_comp, OMX_PTR appData, OMX_CALLBACKTYPE *cbs) {
    PbVp9Dec *d = (PbVp9Dec *)calloc(1, sizeof(*d));
    if (!d) return OMX_ErrorInsufficientResources;

    vpx_codec_dec_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.threads = 2;
    if (vpx_codec_dec_init(&d->vpx, vpx_codec_vp9_dx(), &cfg, 0) != VPX_CODEC_OK) {
        sw_log("vpx_codec_dec_init(vp9) failed");
        free(d);
        return OMX_ErrorInsufficientResources;
    }
    d->vpx_init = 1;

    d->comp.nSize = sizeof(OMX_COMPONENTTYPE);
    d->comp.nVersion = 0x00000101u;
    d->comp.pComponentPrivate = d;
    d->comp.pApplicationPrivate = appData;
    d->comp.GetComponentVersion = vp9_get_ver;
    d->comp.SendCommand = vp9_send_cmd;
    d->comp.GetParameter = vp9_get_param;
    d->comp.SetParameter = vp9_set_param;
    d->comp.GetConfig = vp9_get_cfg;
    d->comp.SetConfig = vp9_set_cfg;
    d->comp.GetExtensionIndex = vp9_get_ext;
    d->comp.GetState = vp9_get_state;
    d->comp.ComponentTunnelRequest = sw_tunnel_unimpl;
    d->comp.UseBuffer = vp9_use_buf;
    d->comp.AllocateBuffer = vp9_alloc_buf;
    d->comp.FreeBuffer = vp9_free_buf;
    d->comp.EmptyThisBuffer = vp9_etb;
    d->comp.FillThisBuffer = vp9_ftb;
    d->comp.SetCallbacks = vp9_set_cbs;
    d->comp.ComponentDeInit = vp9_deinit;
    d->comp.UseEGLImage = sw_egl_unimpl;
    d->comp.ComponentRoleEnum = vp9_role_enum;
    if (cbs) d->cbs = *cbs;
    d->appData = appData;
    d->state = OMX_StateLoaded;

    d->port[0].nSize = sizeof(OMX_PARAM_PORTDEFINITIONTYPE);
    d->port[0].nVersion = 0x00000101u;
    d->port[0].nPortIndex = 0;
    d->port[0].eDir = OMX_DirInput;
    d->port[0].nBufferCountMin = 2;
    d->port[0].nBufferCountActual = 4;
    d->port[0].nBufferSize = 1024u * 1024u;
    d->port[0].bEnabled = OMX_TRUE;
    d->port[0].eDomain = OMX_PortDomainVideo;
    d->port[0].format.video.eCompressionFormat = OMX_VIDEO_CodingVPX;
    d->port[0].format.video.eColorFormat = OMX_COLOR_FormatUnused;
    d->port[0].nBufferAlignment = 16;

    d->port[1].nSize = sizeof(OMX_PARAM_PORTDEFINITIONTYPE);
    d->port[1].nVersion = 0x00000101u;
    d->port[1].nPortIndex = 1;
    d->port[1].eDir = OMX_DirOutput;
    d->port[1].nBufferCountMin = 2;
    d->port[1].nBufferCountActual = 4;
    d->port[1].bEnabled = OMX_TRUE;
    d->port[1].eDomain = OMX_PortDomainVideo;
    d->port[1].format.video.eCompressionFormat = OMX_VIDEO_CodingUnused;
    d->port[1].format.video.eColorFormat = OMX_COLOR_FormatYUV420Planar;
    d->port[1].nBufferAlignment = 16;
    vp9_update_geom(d, 640, 360);

    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->cond, NULL);
    if (pthread_create(&d->worker, NULL, vp9_worker_main, d) != 0) {
        vpx_codec_destroy(&d->vpx);
        pthread_cond_destroy(&d->cond);
        pthread_mutex_destroy(&d->lock);
        free(d);
        return OMX_ErrorInsufficientResources;
    }
    d->worker_started = 1;
    *out_comp = &d->comp;
    sw_log("Created OMX.playbook.video.decoder.vp9 (%p)", d);
    return OMX_ErrorNone;
}

/* =========================================================================
 * 2. OMX.playbook.audio.decoder.opus (libopus fixed-point ARMv7)
 * ========================================================================= */

typedef struct {
    OMX_COMPONENTTYPE comp; /* MUST be first */
    OMX_CALLBACKTYPE cbs;
    OMX_PTR appData;

    pthread_mutex_t lock;
    pthread_cond_t  cond;
    pthread_t       worker;
    int             worker_started;
    int             stopping;

    OMX_U32 state;
    OMX_U32 target_state;
    int     state_pending;
    int     flush_mask;
    int     disable_mask;
    int     enable_mask;

    OMX_PARAM_PORTDEFINITIONTYPE port[2];
    OMX_BUFFERHEADERTYPE *port_bufs[2][SW_MAX_BUFS];
    int     port_buf_owned[2][SW_MAX_BUFS];
    int     port_buf_count[2];
    SwBufQ  in_q;
    SwBufQ  out_q;

    OpusDecoder *dec;
    int          channels;
    int          sample_rate;
    int          pre_skip;
    int          skip_remaining;
    int          packets_decoded;
    int          samples_out;
} PbOpusDec;

static int opus_ensure_decoder(PbOpusDec *d, int ch) {
    if (ch < 1 || ch > 2) ch = 2;
    if (d->dec && d->channels == ch) return 0;
    if (d->dec) {
        opus_decoder_destroy(d->dec);
        d->dec = NULL;
    }
    int err = 0;
    d->dec = opus_decoder_create(48000, ch, &err);
    if (!d->dec || err != OPUS_OK) {
        sw_log("opus_decoder_create(48000, ch=%d) failed: %d", ch, err);
        d->dec = NULL;
        return -1;
    }
    d->channels = ch;
    d->sample_rate = 48000;
    return 0;
}

static void *opus_worker_main(void *arg) {
    PbOpusDec *d = (PbOpusDec *)arg;
    int16_t pcm_tmp[5760 * 2];
    pthread_mutex_lock(&d->lock);

    while (!d->stopping) {
        for (int p = 0; p < 2; p++) {
            if (d->disable_mask & (1 << p)) {
                d->disable_mask &= ~(1 << p);
                d->port[p].bEnabled = OMX_FALSE;
                SwBufQ *q = (p == 0) ? &d->in_q : &d->out_q;
                while (q->count > 0) {
                    OMX_BUFFERHEADERTYPE *b = swq_pop(q);
                    if (p == 1) b->nFilledLen = 0;
                    pthread_mutex_unlock(&d->lock);
                    if (p == 0 && d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                    if (p == 1 && d->cbs.FillBufferDone)  d->cbs.FillBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
                while (d->port_buf_count[p] > 0 && !d->stopping) pthread_cond_wait(&d->cond, &d->lock);
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler)
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandPortDisable, (OMX_U32)p, NULL);
                pthread_mutex_lock(&d->lock);
            }
            if (d->enable_mask & (1 << p)) {
                d->enable_mask &= ~(1 << p);
                d->port[p].bEnabled = OMX_TRUE;
                while ((OMX_U32)d->port_buf_count[p] < d->port[p].nBufferCountActual && !d->stopping)
                    pthread_cond_wait(&d->cond, &d->lock);
                d->port[p].bPopulated = OMX_TRUE;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler)
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandPortEnable, (OMX_U32)p, NULL);
                pthread_mutex_lock(&d->lock);
                pthread_cond_broadcast(&d->cond);
            }
        }

        if (d->state_pending) {
            OMX_U32 tgt = d->target_state;
            int ready = 1;
            if (d->state == OMX_StateLoaded && tgt == OMX_StateIdle) {
                if ((d->port[0].bEnabled && (OMX_U32)d->port_buf_count[0] < d->port[0].nBufferCountActual) ||
                    (d->port[1].bEnabled && (OMX_U32)d->port_buf_count[1] < d->port[1].nBufferCountActual))
                    ready = 0;
            } else if ((d->state == OMX_StateIdle || d->state == OMX_StateExecuting) && tgt == OMX_StateLoaded) {
                if (d->port_buf_count[0] > 0 || d->port_buf_count[1] > 0) ready = 0;
            }
            if (ready) {
                if (d->state == OMX_StateExecuting && tgt == OMX_StateIdle) {
                    while (d->in_q.count > 0) {
                        OMX_BUFFERHEADERTYPE *b = swq_pop(&d->in_q);
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                        pthread_mutex_lock(&d->lock);
                    }
                    while (d->out_q.count > 0) {
                        OMX_BUFFERHEADERTYPE *b = swq_pop(&d->out_q);
                        b->nFilledLen = 0;
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, b);
                        pthread_mutex_lock(&d->lock);
                    }
                }
                d->state = tgt;
                d->state_pending = 0;
                pthread_cond_broadcast(&d->cond);
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler)
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandStateSet, tgt, NULL);
                pthread_mutex_lock(&d->lock);
                continue;
            }
        }

        if (d->flush_mask) {
            int mask = d->flush_mask;
            d->flush_mask = 0;
            if (mask & 1) {
                while (d->in_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *b = swq_pop(&d->in_q);
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
            }
            if (mask & 2) {
                while (d->out_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *b = swq_pop(&d->out_q);
                    b->nFilledLen = 0;
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
            }
            if (d->dec) opus_decoder_ctl(d->dec, OPUS_RESET_STATE);
            d->skip_remaining = d->pre_skip;
            pthread_mutex_unlock(&d->lock);
            if ((mask & 1) && d->cbs.EventHandler)
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandFlush, 0, NULL);
            if ((mask & 2) && d->cbs.EventHandler)
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandFlush, 1, NULL);
            pthread_mutex_lock(&d->lock);
            continue;
        }

        if (d->state == OMX_StateExecuting && d->in_q.count > 0 && d->out_q.count > 0) {
            OMX_BUFFERHEADERTYPE *in = swq_pop(&d->in_q);
            const uint8_t *data = (in->pBuffer && in->nFilledLen > 0) ? (in->pBuffer + in->nOffset) : NULL;
            uint32_t len = in->nFilledLen;
            int is_eos = (in->nFlags & OMX_BUFFERFLAG_EOS) ? 1 : 0;
            int is_csd = (in->nFlags & OMX_BUFFERFLAG_CODECCONFIG) ? 1 : 0;
            OMX_TICKS pts = in->nTimeStamp;

            /* Parse OpusHead (RFC 7845) if passed in CSD-0 or first packet */
            if (data && len >= 19 && memcmp(data, "OpusHead", 8) == 0) {
                int ch = (int)data[9];
                int pre = (int)(data[10] | ((unsigned)data[11] << 8));
                d->pre_skip = pre;
                d->skip_remaining = pre;
                opus_ensure_decoder(d, ch);
                sw_log("OpusHead parsed: ch=%d pre_skip=%d", d->channels, d->pre_skip);
                in->nFilledLen = 0;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                pthread_mutex_lock(&d->lock);
                continue;
            }
            if (is_csd) {
                /* Ignore ExoPlayer csd-1 (codec delay ns) and csd-2 (seek pre-roll ns) */
                in->nFilledLen = 0;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                pthread_mutex_lock(&d->lock);
                continue;
            }

            int decoded_frames = 0;
            if (data && len > 0 && opus_ensure_decoder(d, d->channels) == 0) {
                int ch = d->channels;
                OpusDecoder *dec = d->dec;
                pthread_mutex_unlock(&d->lock);
                decoded_frames = opus_decode(dec, data, (opus_int32)len, pcm_tmp, 5760, 0);
                pthread_mutex_lock(&d->lock);
                if (decoded_frames > 0) {
                    d->packets_decoded++;
                    int skip = (d->skip_remaining > 0) ? d->skip_remaining : 0;
                    if (skip >= decoded_frames) {
                        d->skip_remaining -= decoded_frames;
                        decoded_frames = 0;
                    } else if (skip > 0) {
                        d->skip_remaining = 0;
                        int keep = decoded_frames - skip;
                        memmove(pcm_tmp, pcm_tmp + skip * ch, (size_t)keep * (size_t)ch * sizeof(int16_t));
                        decoded_frames = keep;
                    }
                }
            }

            in->nFilledLen = 0;
            pthread_mutex_unlock(&d->lock);
            if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
            pthread_mutex_lock(&d->lock);

            if (decoded_frames > 0 && d->out_q.count > 0) {
                OMX_BUFFERHEADERTYPE *out = swq_pop(&d->out_q);
                uint32_t bytes = (uint32_t)(decoded_frames * d->channels * 2);
                if (out->pBuffer && out->nAllocLen > 0) {
                    if (bytes > out->nAllocLen) bytes = out->nAllocLen;
                    memcpy(out->pBuffer, pcm_tmp, bytes);
                    out->nFilledLen = bytes;
                } else {
                    out->nFilledLen = 0;
                }
                out->nOffset = 0;
                out->nTimeStamp = pts;
                out->nFlags = is_eos ? OMX_BUFFERFLAG_EOS : 0;
                d->samples_out += decoded_frames;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, out);
                pthread_mutex_lock(&d->lock);
            } else if (is_eos && d->out_q.count > 0) {
                OMX_BUFFERHEADERTYPE *out = swq_pop(&d->out_q);
                out->nFilledLen = 0;
                out->nOffset = 0;
                out->nTimeStamp = 0;
                out->nFlags = OMX_BUFFERFLAG_EOS;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, out);
                pthread_mutex_lock(&d->lock);
            }
            continue;
        }

        pthread_cond_wait(&d->cond, &d->lock);
    }

    pthread_mutex_unlock(&d->lock);
    return NULL;
}

static OMX_ERRORTYPE opus_get_ver(OMX_HANDLETYPE h, OMX_STRING name, OMX_U32 *cv, OMX_U32 *sv, OMX_U8 *uuid) {
    (void)h;
    if (name) strcpy(name, "OMX.playbook.audio.decoder.opus");
    if (cv) *cv = 0x00000101u;
    if (sv) *sv = 0x00000101u;
    if (uuid) memset(uuid, 0, 128);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_send_cmd(OMX_HANDLETYPE h, OMX_U32 cmd, OMX_U32 param, OMX_PTR data) {
    (void)data;
    PbOpusDec *d = (PbOpusDec *)h;
    pthread_mutex_lock(&d->lock);
    if (cmd == OMX_CommandStateSet) {
        d->target_state = param;
        d->state_pending = 1;
    } else if (cmd == OMX_CommandFlush) {
        if (param == 0 || param == OMX_ALL) d->flush_mask |= 1;
        if (param == 1 || param == OMX_ALL) d->flush_mask |= 2;
    } else if (cmd == OMX_CommandPortDisable) {
        if (param == 0 || param == OMX_ALL) d->disable_mask |= 1;
        if (param == 1 || param == OMX_ALL) d->disable_mask |= 2;
    } else if (cmd == OMX_CommandPortEnable) {
        if (param == 0 || param == OMX_ALL) d->enable_mask |= 1;
        if (param == 1 || param == OMX_ALL) d->enable_mask |= 2;
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_get_param(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR params) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (!params) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = OMX_ErrorNone;
    switch (index) {
    case OMX_IndexParamAudioInit: {
        OMX_PORT_PARAM_TYPE *p = (OMX_PORT_PARAM_TYPE *)params;
        p->nPorts = 2; p->nStartPortNumber = 0;
        break;
    }
    case OMX_IndexParamVideoInit:
    case OMX_IndexParamImageInit:
    case OMX_IndexParamOtherInit: {
        OMX_PORT_PARAM_TYPE *p = (OMX_PORT_PARAM_TYPE *)params;
        p->nPorts = 0; p->nStartPortNumber = 0;
        break;
    }
    case OMX_IndexParamStandardComponentRole: {
        OMX_PARAM_COMPONENTROLETYPE *r = (OMX_PARAM_COMPONENTROLETYPE *)params;
        strcpy((char *)r->cRole, "audio_decoder.opus");
        break;
    }
    case OMX_IndexParamPortDefinition: {
        OMX_PARAM_PORTDEFINITIONTYPE *p = (OMX_PARAM_PORTDEFINITIONTYPE *)params;
        if (p->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        OMX_U32 sz = p->nSize, ver = p->nVersion;
        *p = d->port[p->nPortIndex];
        p->nSize = sz; p->nVersion = ver;
        break;
    }
    case OMX_IndexParamAudioPortFormat: {
        OMX_AUDIO_PARAM_PORTFORMATTYPE *f = (OMX_AUDIO_PARAM_PORTFORMATTYPE *)params;
        if (f->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        if (f->nIndex > 0) { err = OMX_ErrorNoMore; break; }
        f->eEncoding = (f->nPortIndex == 0) ? OMX_AUDIO_CodingVORBIS : OMX_AUDIO_CodingPCM;
        break;
    }
    case OMX_IndexParamAudioVorbis: {
        OMX_AUDIO_PARAM_VORBISTYPE *v = (OMX_AUDIO_PARAM_VORBISTYPE *)params;
        if (v->nPortIndex != 0) { err = OMX_ErrorBadPortIndex; break; }
        v->nChannels = (OMX_U32)d->channels;
        v->nSampleRate = (OMX_U32)d->sample_rate;
        v->nBitRate = 0;
        v->nMinBitRate = 0;
        v->nMaxBitRate = 0;
        v->nAudioBandWidth = 0;
        v->nQuality = 3;
        v->bManaged = OMX_FALSE;
        v->bDownmix = OMX_FALSE;
        break;
    }
    case OMX_IndexParamAudioPcm: {
        OMX_AUDIO_PARAM_PCMMODETYPE *p = (OMX_AUDIO_PARAM_PCMMODETYPE *)params;
        if (p->nPortIndex != 1) { err = OMX_ErrorBadPortIndex; break; }
        p->nChannels = (OMX_U32)d->channels;
        p->eNumData = 0; /* OMX_NumericalDataSigned */
        p->eEndian = 1;  /* OMX_EndianLittle */
        p->bInterleaved = OMX_TRUE;
        p->nBitPerSample = 16;
        p->nSamplingRate = (OMX_U32)d->sample_rate;
        p->ePCMMode = 0; /* OMX_AUDIO_PCMModeLinear */
        memset(p->eChannelMapping, 0, sizeof(p->eChannelMapping));
        p->eChannelMapping[0] = 1;
        p->eChannelMapping[1] = 2;
        break;
    }
    default:
        err = OMX_ErrorUnsupportedIndex;
        break;
    }
    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE opus_set_param(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR params) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (!params) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = OMX_ErrorNone;
    switch (index) {
    case OMX_IndexParamStandardComponentRole:
    case OMX_IndexParamCompBufferSupplier:
    case OMX_IndexParamAudioPortFormat:
        break;
    case OMX_IndexParamPortDefinition: {
        OMX_PARAM_PORTDEFINITIONTYPE *p = (OMX_PARAM_PORTDEFINITIONTYPE *)params;
        if (p->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        if (p->nBufferCountActual >= d->port[p->nPortIndex].nBufferCountMin &&
            p->nBufferCountActual <= SW_MAX_BUFS) {
            d->port[p->nPortIndex].nBufferCountActual = p->nBufferCountActual;
        }
        if (p->nBufferSize > d->port[p->nPortIndex].nBufferSize && p->nBufferSize <= 256u * 1024u) {
            d->port[p->nPortIndex].nBufferSize = p->nBufferSize;
        }
        break;
    }
    case OMX_IndexParamAudioVorbis: {
        OMX_AUDIO_PARAM_VORBISTYPE *v = (OMX_AUDIO_PARAM_VORBISTYPE *)params;
        if (v->nPortIndex != 0) { err = OMX_ErrorBadPortIndex; break; }
        if (v->nChannels >= 1 && v->nChannels <= 2) d->channels = (int)v->nChannels;
        break;
    }
    case OMX_IndexParamAudioPcm: {
        OMX_AUDIO_PARAM_PCMMODETYPE *p = (OMX_AUDIO_PARAM_PCMMODETYPE *)params;
        if (p->nPortIndex != 1) { err = OMX_ErrorBadPortIndex; break; }
        if (p->nChannels >= 1 && p->nChannels <= 2) d->channels = (int)p->nChannels;
        break;
    }
    default:
        err = OMX_ErrorUnsupportedIndex;
        break;
    }
    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE opus_get_cfg(OMX_HANDLETYPE h, OMX_U32 i, OMX_PTR c) {
    (void)h; (void)i; (void)c;
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE opus_get_ext(OMX_HANDLETYPE h, OMX_STRING n, OMX_U32 *i) {
    (void)h; (void)n; (void)i;
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE opus_get_state(OMX_HANDLETYPE h, OMX_U32 *st) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (!st) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    *st = d->state;
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_alloc_or_use(
    OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes, OMX_U8 *extBuf)
{
    PbOpusDec *d = (PbOpusDec *)h;
    if (port >= 2 || !ppBuf) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    if (d->port_buf_count[port] >= SW_MAX_BUFS) {
        pthread_mutex_unlock(&d->lock);
        return OMX_ErrorInsufficientResources;
    }
    OMX_BUFFERHEADERTYPE *hdr = (OMX_BUFFERHEADERTYPE *)calloc(1, sizeof(*hdr));
    if (!hdr) { pthread_mutex_unlock(&d->lock); return OMX_ErrorInsufficientResources; }
    OMX_U8 *mem = extBuf;
    int owned = 0;
    if (!mem) {
        mem = (OMX_U8 *)malloc(sizeBytes > 0 ? sizeBytes : 16);
        if (!mem) { free(hdr); pthread_mutex_unlock(&d->lock); return OMX_ErrorInsufficientResources; }
        owned = 1;
    }
    hdr->nSize = sizeof(*hdr);
    hdr->nVersion = 0x00000101u;
    hdr->pBuffer = mem;
    hdr->nAllocLen = sizeBytes;
    hdr->pAppPrivate = appPriv;
    if (port == 0) hdr->nInputPortIndex = 0;
    else           hdr->nOutputPortIndex = 1;
    int idx = d->port_buf_count[port]++;
    d->port_bufs[port][idx] = hdr;
    d->port_buf_owned[port][idx] = owned;
    if ((OMX_U32)d->port_buf_count[port] >= d->port[port].nBufferCountActual)
        d->port[port].bPopulated = OMX_TRUE;
    *ppBuf = hdr;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_alloc_buf(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **pp, OMX_U32 port, OMX_PTR priv, OMX_U32 sz) {
    return opus_alloc_or_use(h, pp, port, priv, sz, NULL);
}

static OMX_ERRORTYPE opus_free_buf(OMX_HANDLETYPE h, OMX_U32 port, OMX_BUFFERHEADERTYPE *hdr) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (port >= 2 || !hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    swq_remove(port == 0 ? &d->in_q : &d->out_q, hdr);
    for (int i = 0; i < d->port_buf_count[port]; i++) {
        if (d->port_bufs[port][i] == hdr) {
            if (d->port_buf_owned[port][i] && hdr->pBuffer) free(hdr->pBuffer);
            free(hdr);
            int last = --d->port_buf_count[port];
            d->port_bufs[port][i] = d->port_bufs[port][last];
            d->port_buf_owned[port][i] = d->port_buf_owned[port][last];
            d->port_bufs[port][last] = NULL;
            d->port_buf_owned[port][last] = 0;
            if ((OMX_U32)d->port_buf_count[port] < d->port[port].nBufferCountActual)
                d->port[port].bPopulated = OMX_FALSE;
            pthread_cond_broadcast(&d->cond);
            pthread_mutex_unlock(&d->lock);
            return OMX_ErrorNone;
        }
    }
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorBadParameter;
}

static OMX_ERRORTYPE opus_etb(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE *hdr) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (!hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    swq_push(&d->in_q, hdr);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_ftb(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE *hdr) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (!hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    swq_push(&d->out_q, hdr);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_set_cbs(OMX_HANDLETYPE h, OMX_CALLBACKTYPE *cbs, OMX_PTR appData) {
    PbOpusDec *d = (PbOpusDec *)h;
    if (!cbs) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    d->cbs = *cbs;
    d->appData = appData;
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_deinit(OMX_HANDLETYPE h) {
    PbOpusDec *d = (PbOpusDec *)h;
    pthread_mutex_lock(&d->lock);
    d->stopping = 1;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    if (d->worker_started) {
        pthread_join(d->worker, NULL);
        d->worker_started = 0;
    }
    if (d->dec) {
        opus_decoder_destroy(d->dec);
        d->dec = NULL;
    }
    for (int p = 0; p < 2; p++) {
        for (int i = 0; i < d->port_buf_count[p]; i++) {
            if (d->port_buf_owned[p][i] && d->port_bufs[p][i]->pBuffer) free(d->port_bufs[p][i]->pBuffer);
            free(d->port_bufs[p][i]);
        }
        d->port_buf_count[p] = 0;
    }
    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->lock);
    sw_log("Destroyed OMX.playbook.audio.decoder.opus (packets=%d samples=%d ch=%d)",
           d->packets_decoded, d->samples_out, d->channels);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE opus_role_enum(OMX_HANDLETYPE h, OMX_U8 *role, OMX_U32 idx) {
    (void)h;
    if (idx > 0) return OMX_ErrorNoMore;
    if (role) strcpy((char *)role, "audio_decoder.opus");
    return OMX_ErrorNone;
}

OMX_ERRORTYPE pb_sw_opus_create(OMX_COMPONENTTYPE **out_comp, OMX_PTR appData, OMX_CALLBACKTYPE *cbs) {
    PbOpusDec *d = (PbOpusDec *)calloc(1, sizeof(*d));
    if (!d) return OMX_ErrorInsufficientResources;

    d->channels = 2;
    d->sample_rate = 48000;
    d->comp.nSize = sizeof(OMX_COMPONENTTYPE);
    d->comp.nVersion = 0x00000101u;
    d->comp.pComponentPrivate = d;
    d->comp.pApplicationPrivate = appData;
    d->comp.GetComponentVersion = opus_get_ver;
    d->comp.SendCommand = opus_send_cmd;
    d->comp.GetParameter = opus_get_param;
    d->comp.SetParameter = opus_set_param;
    d->comp.GetConfig = opus_get_cfg;
    d->comp.SetConfig = opus_get_cfg;
    d->comp.GetExtensionIndex = opus_get_ext;
    d->comp.GetState = opus_get_state;
    d->comp.ComponentTunnelRequest = sw_tunnel_unimpl;
    d->comp.UseBuffer = opus_alloc_or_use;
    d->comp.AllocateBuffer = opus_alloc_buf;
    d->comp.FreeBuffer = opus_free_buf;
    d->comp.EmptyThisBuffer = opus_etb;
    d->comp.FillThisBuffer = opus_ftb;
    d->comp.SetCallbacks = opus_set_cbs;
    d->comp.ComponentDeInit = opus_deinit;
    d->comp.UseEGLImage = sw_egl_unimpl;
    d->comp.ComponentRoleEnum = opus_role_enum;
    if (cbs) d->cbs = *cbs;
    d->appData = appData;
    d->state = OMX_StateLoaded;

    d->port[0].nSize = sizeof(OMX_PARAM_PORTDEFINITIONTYPE);
    d->port[0].nVersion = 0x00000101u;
    d->port[0].nPortIndex = 0;
    d->port[0].eDir = OMX_DirInput;
    d->port[0].nBufferCountMin = 2;
    d->port[0].nBufferCountActual = 4;
    d->port[0].nBufferSize = 8192u;
    d->port[0].bEnabled = OMX_TRUE;
    d->port[0].eDomain = OMX_PortDomainAudio;
    d->port[0].format.audio.eEncoding = OMX_AUDIO_CodingVORBIS;
    d->port[0].nBufferAlignment = 16;

    d->port[1].nSize = sizeof(OMX_PARAM_PORTDEFINITIONTYPE);
    d->port[1].nVersion = 0x00000101u;
    d->port[1].nPortIndex = 1;
    d->port[1].eDir = OMX_DirOutput;
    d->port[1].nBufferCountMin = 2;
    d->port[1].nBufferCountActual = 4;
    d->port[1].nBufferSize = 32768u;
    d->port[1].bEnabled = OMX_TRUE;
    d->port[1].eDomain = OMX_PortDomainAudio;
    d->port[1].format.audio.eEncoding = OMX_AUDIO_CodingPCM;
    d->port[1].nBufferAlignment = 16;

    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->cond, NULL);
    if (pthread_create(&d->worker, NULL, opus_worker_main, d) != 0) {
        pthread_cond_destroy(&d->cond);
        pthread_mutex_destroy(&d->lock);
        free(d);
        return OMX_ErrorInsufficientResources;
    }
    d->worker_started = 1;
    *out_comp = &d->comp;
    sw_log("Created OMX.playbook.audio.decoder.opus (%p)", d);
    return OMX_ErrorNone;
}
