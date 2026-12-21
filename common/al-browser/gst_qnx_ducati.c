/*
 * Native PlayBook OMAP4430 Ducati IVA-HD Hardware H.264 GStreamer 1.0 Decoder
 * (qnxducatih264dec, compiled into libgstqnxmedia.so).
 *
 * Uses PlayBook's native QNX 6.5 /usr/lib/libdce.so.1 (VIDDEC3 / ivahd_h264dec)
 * and /usr/lib/libmemmgr.so.1 (2D TILER NV12) via dlopen, plus ARMv7 NEON
 * TILER NV12 -> BGRx / BGRA / I420 conversion directly into WebKit's Cairo
 * video frame buffers (zero videoconvert CPU overhead on PlayBook).
 *
 * Only registers when /usr/lib/libdce.so.1 and /usr/lib/libmemmgr.so.1 exist
 * (PlayBook QNX 6.5). On BlackBerry 10 or unsupported streams (>1080p or DPB
 * exceeding Level 4.1), GStreamer falls back cleanly to avdec_h264.
 */

#include <arm_neon.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/gstvideodecoder.h>
#include <gst/video/video.h>

/* ---- PlayBook TI libdce.so.1 & libmemmgr.so.1 ABI ---- */

typedef struct {
    int32_t pixelFormat; /* 1=8BIT, 2=16BIT, 3=32BIT, 4=PAGE */
    union {
        struct { uint16_t width, height; } area;
        uint32_t len;
    } dim;
    uint32_t stride;
    void    *ptr;
    uint32_t reserved;
} DucMemAllocBlock;

typedef struct {
    void   *buf;
    int16_t memType;
    int16_t usageMode;
    union {
        struct { int32_t width, height; } tileMem;
        int32_t bytes;
    } bufSize;
    int32_t accessMask;
} DucXdm2SingleBufDesc;

typedef struct {
    int32_t numBufs;
    DucXdm2SingleBufDesc descs[16];
} DucXdm2BufDesc;

typedef struct {
    int32_t size;
    int32_t numBytes;
    int32_t inputID;
} DucIviddec3InArgs;

typedef struct {
    int32_t size;               /* +0x00 = 144 */
    int32_t maxHeight;          /* +0x04 */
    int32_t maxWidth;           /* +0x08 */
    int32_t maxFrameRate;       /* +0x0c = 60000 */
    int32_t maxBitRate;         /* +0x10 = 20000000 */
    int32_t dataEndianness;     /* +0x14 = 1 */
    int32_t forceChromaFormat;  /* +0x18 = 9 (XDM_YUV_420SP) */
    int32_t operatingMode;      /* +0x1c = 0 */
    int32_t displayDelay;       /* +0x20 */
    int32_t inputDataMode;      /* +0x24 = 3 */
    int32_t outputDataMode;     /* +0x28 = 3 */
    int32_t numInputDataUnits;  /* +0x2c = 0 */
    int32_t numOutputDataUnits; /* +0x30 = 0 */
    int32_t errorInfoMode;      /* +0x34 = 0 */
    int32_t displayBufsMode;    /* +0x38 = 1 */
    int32_t metadataType[3];    /* +0x3c..0x44 = -1 */
    int32_t dpbSizeInFrames;    /* +0x48 = -1 */
    int32_t pConstantMemory;    /* +0x4c = 0 */
    int32_t bitStreamFormat;    /* +0x50 = 0 */
    int32_t errConcealmentMode; /* +0x54 = 1 */
    int32_t temporalDirModePred;/* +0x58 = 1 */
    int32_t pad1[4];            /* +0x5c..0x68 */
    int32_t presetLevelIdc;     /* +0x6c = 13 (L4.2) / 12 (L4.1) */
    int32_t presetProfileIdc;   /* +0x70 = 0 */
    int32_t detectCabacAlignErr;/* +0x74 = 0 */
    int32_t pad2[6];            /* +0x78..0x8f */
} DucIh264Params;

typedef struct {
    int32_t size;          /* +0x00 = 80 */
    int32_t decodeHeader;  /* +0x04 = 0 */
    int32_t displayWidth;  /* +0x08 = 0 */
    int32_t frameSkipMode; /* +0x0c = 0 */
    int32_t newFrameFlag;  /* +0x10 = 1 */
    int32_t pad[15];       /* +0x14..0x4f */
} DucIh264DynParams;

typedef struct {
    int32_t size;          /* +0x00 = 684 */
    int32_t extendedError; /* +0x04 */
    int32_t bytesConsumed; /* +0x08 */
    int32_t outputID[20];  /* +0x0c..0x5b */
    int32_t rest[148];     /* +0x5c..0x2ab */
} DucIviddec3OutArgs;

#define DUC_MAX_SLOTS 16

static pthread_mutex_t g_duc_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_duc_cond = PTHREAD_COND_INITIALIZER;
static int g_duc_loaded = 0;   /* 0=unloaded, 1=loaded, -1=unavailable */
static int g_duc_state  = 0;   /* 0=idle, 1=opening, 2=ready, -1=failed, -2=timed_out */
static void *g_duc_engine = NULL;

static void   *(*p_Engine_open)(char *, void *, int *) = NULL;
static void    (*p_Engine_close)(void *) = NULL;
static void   *(*p_dce_alloc)(int) = NULL;
static void    (*p_dce_free)(void *) = NULL;
static void   *(*p_VIDDEC3_create)(void *, char *, void *) = NULL;
static int32_t (*p_VIDDEC3_control)(void *, int, void *, void *) = NULL;
static int32_t (*p_VIDDEC3_process)(void *, void *, void *, void *, void *) = NULL;
static void    (*p_VIDDEC3_delete)(void *) = NULL;

static void    *(*p_MemMgr_Alloc)(DucMemAllocBlock *, int) = NULL;
static int      (*p_MemMgr_Free)(void *) = NULL;
static uint32_t (*p_TilerMem_VirtToPhys)(void *) = NULL;

static void *duc_engine_open_thread(void *arg)
{
    int reopen = (int)(intptr_t)arg;
    if (reopen) {
        void *old_eng = NULL;
        pthread_mutex_lock(&g_duc_lock);
        old_eng = g_duc_engine;
        g_duc_engine = NULL;
        pthread_mutex_unlock(&g_duc_lock);
        if (old_eng && p_Engine_close)
            p_Engine_close(old_eng);
    }

    int ec = 0;
    void *eng = p_Engine_open ? p_Engine_open((char *)"ivahd_vidsvr", NULL, &ec) : NULL;

    pthread_mutex_lock(&g_duc_lock);
    g_duc_engine = eng;
    g_duc_state = (eng != NULL) ? 2 : -1;
    pthread_cond_broadcast(&g_duc_cond);
    pthread_mutex_unlock(&g_duc_lock);
    return NULL;
}

static int duc_open_engine_locked(int reopen)
{
    /* Wait up to 1.5s for Engine_open("ivahd_vidsvr"). On PlayBook QNX 6.5,
     * syslink can wedge after an Ipu_pm.c M3 hibernation error, making
     * Engine_open block indefinitely; timing out lets GStreamer fall back
     * cleanly to NEON avdec_h264 instead of hanging every video at 0:00. */
    if (!reopen && g_duc_state == 2 && g_duc_engine)
        return 0;
    if (g_duc_state == -2)
        return -1; /* Previous Engine_open thread is still blocked inside syslink */

    if (g_duc_state != 1) {
        g_duc_state = 1;
        pthread_attr_t attr;
        pthread_t th;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, duc_engine_open_thread, (void *)(intptr_t)reopen) != 0) {
            pthread_attr_destroy(&attr);
            g_duc_state = -1;
            return -1;
        }
        pthread_attr_destroy(&attr);
    }

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 1;
    ts.tv_nsec += 500000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    while (g_duc_state == 1) {
        int rc = pthread_cond_timedwait(&g_duc_cond, &g_duc_lock, &ts);
        if (rc != 0)
            break;
    }
    if (g_duc_state == 1) {
        g_duc_state = -2;
        fprintf(stderr, "[ducati] Engine_open(ivahd_vidsvr) timed out (syslink busy/wedged); falling back to software H.264\n");
        fflush(stderr);
        return -1;
    }
    return (g_duc_state == 2 && g_duc_engine != NULL) ? 0 : -1;
}

static int duc_ensure_engine(void)
{
    pthread_mutex_lock(&g_duc_lock);
    if (!g_duc_loaded) {
        void *hdce = dlopen("/usr/lib/libdce.so.1", RTLD_NOW | RTLD_LOCAL);
        void *hmem = dlopen("/usr/lib/libmemmgr.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!hdce || !hmem) {
            g_duc_loaded = -1;
            g_duc_state = -1;
            pthread_mutex_unlock(&g_duc_lock);
            return -1;
        }
        p_Engine_open         = dlsym(hdce, "Engine_open");
        p_Engine_close        = dlsym(hdce, "Engine_close");
        p_dce_alloc           = dlsym(hdce, "dce_alloc");
        p_dce_free            = dlsym(hdce, "dce_free");
        p_VIDDEC3_create      = dlsym(hdce, "VIDDEC3_create");
        p_VIDDEC3_control     = dlsym(hdce, "VIDDEC3_control");
        p_VIDDEC3_process     = dlsym(hdce, "VIDDEC3_process");
        p_VIDDEC3_delete      = dlsym(hdce, "VIDDEC3_delete");
        p_MemMgr_Alloc        = dlsym(hmem, "MemMgr_Alloc");
        p_MemMgr_Free         = dlsym(hmem, "MemMgr_Free");
        p_TilerMem_VirtToPhys = dlsym(hmem, "TilerMem_VirtToPhys");
        g_duc_loaded = (p_Engine_open && p_dce_alloc && p_dce_free &&
                        p_VIDDEC3_create && p_VIDDEC3_control &&
                        p_VIDDEC3_process && p_VIDDEC3_delete &&
                        p_MemMgr_Alloc && p_MemMgr_Free && p_TilerMem_VirtToPhys) ? 1 : -1;
    }
    int ok = (g_duc_loaded == 1) ? duc_open_engine_locked(0) : -1;
    pthread_mutex_unlock(&g_duc_lock);
    return ok;
}

static int duc_reopen_engine(void)
{
    pthread_mutex_lock(&g_duc_lock);
    if (g_duc_loaded != 1) {
        pthread_mutex_unlock(&g_duc_lock);
        return -1;
    }
    int ok = duc_open_engine_locked(1);
    pthread_mutex_unlock(&g_duc_lock);
    return ok;
}

static int16_t duc_phys_to_memtype(uint32_t p)
{
    if (p >= 0x60000000u && p < 0x68000000u) return 1;
    if (p >= 0x68000000u && p < 0x70000000u) return 2;
    if (p >= 0x70000000u && p < 0x78000000u) return 3;
    return 0;
}

/* ---- Minimal H.264 SPS parser + level_idc clamp ---- */

typedef struct {
    int valid;
    int profile_idc;
    int level_idc;
    int max_num_ref_frames;
    int width;
    int height;
} DucSpsInfo;

typedef struct {
    const uint8_t *data;
    int bit_len;
    int pos;
} DucBitReader;

static uint32_t dbr_u(DucBitReader *br, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (br->pos >= br->bit_len) return v;
        v = (v << 1) | ((br->data[br->pos >> 3] >> (7 - (br->pos & 7))) & 1u);
        br->pos++;
    }
    return v;
}

static uint32_t dbr_ue(DucBitReader *br)
{
    int zeros = 0;
    while (br->pos < br->bit_len && dbr_u(br, 1) == 0) {
        zeros++;
        if (zeros > 30) return 0;
    }
    return zeros == 0 ? 0 : ((1u << zeros) - 1u) + dbr_u(br, zeros);
}

static int32_t dbr_se(DucBitReader *br)
{
    uint32_t v = dbr_ue(br);
    return (v & 1u) ? (int32_t)((v + 1u) >> 1) : -(int32_t)(v >> 1);
}

static void dbr_skip_scaling_list(DucBitReader *br, int size)
{
    int last_scale = 8, next_scale = 8;
    for (int j = 0; j < size; j++) {
        if (next_scale != 0) {
            int delta = dbr_se(br);
            next_scale = (last_scale + delta + 256) % 256;
        }
        last_scale = (next_scale == 0) ? last_scale : next_scale;
    }
}

static int duc_parse_sps(const uint8_t *buf, uint32_t len, DucSpsInfo *out)
{
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i + 7 < len; i++) {
        if (buf[i] != 0 || buf[i + 1] != 0) continue;
        uint32_t nal = 0;
        if (buf[i + 2] == 1) nal = i + 3;
        else if (buf[i + 2] == 0 && buf[i + 3] == 1) nal = i + 4;
        if (nal == 0 || nal + 4 >= len) continue;
        if ((buf[nal] & 0x1fu) != 7u) continue;

        uint32_t end = len;
        for (uint32_t j = nal + 1; j + 2 < len; j++) {
            if (buf[j] == 0 && buf[j + 1] == 0 &&
                (buf[j + 2] == 1 || (j + 3 < len && buf[j + 2] == 0 && buf[j + 3] == 1))) {
                end = j;
                break;
            }
        }
        uint8_t rbsp[256];
        int rlen = 0;
        for (uint32_t j = nal + 1; j < end && rlen < (int)sizeof(rbsp); j++) {
            if (j + 2 < end && buf[j] == 0 && buf[j + 1] == 0 && buf[j + 2] == 3) {
                rbsp[rlen++] = 0;
                if (rlen < (int)sizeof(rbsp)) rbsp[rlen++] = 0;
                j += 2;
            } else {
                rbsp[rlen++] = buf[j];
            }
        }
        if (rlen < 4) continue;

        out->profile_idc = rbsp[0];
        out->level_idc = rbsp[2];
        DucBitReader br = { rbsp, rlen * 8, 24 };
        (void)dbr_ue(&br);
        int chroma = 1;
        int p = out->profile_idc;
        if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 ||
            p == 83 || p == 86 || p == 118 || p == 128 || p == 138 || p == 139 || p == 134) {
            chroma = (int)dbr_ue(&br);
            if (chroma == 3) (void)dbr_u(&br, 1);
            (void)dbr_ue(&br);
            (void)dbr_ue(&br);
            (void)dbr_u(&br, 1);
            if (dbr_u(&br, 1)) {
                int cnt = (chroma != 3) ? 8 : 12;
                for (int k = 0; k < cnt; k++)
                    if (dbr_u(&br, 1)) dbr_skip_scaling_list(&br, k < 6 ? 16 : 64);
            }
        }
        (void)dbr_ue(&br);
        uint32_t poc = dbr_ue(&br);
        if (poc == 0) {
            (void)dbr_ue(&br);
        } else if (poc == 1) {
            (void)dbr_u(&br, 1);
            (void)dbr_se(&br);
            (void)dbr_se(&br);
            uint32_t n = dbr_ue(&br);
            for (uint32_t k = 0; k < n && k < 256; k++) (void)dbr_se(&br);
        }
        out->max_num_ref_frames = (int)dbr_ue(&br);
        (void)dbr_u(&br, 1);
        uint32_t mb_w = dbr_ue(&br) + 1u;
        uint32_t mb_h = dbr_ue(&br) + 1u;
        uint32_t fmbs = dbr_u(&br, 1);
        if (!fmbs) (void)dbr_u(&br, 1);
        (void)dbr_u(&br, 1);
        uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
        if (dbr_u(&br, 1)) {
            cl = dbr_ue(&br);
            cr = dbr_ue(&br);
            ct = dbr_ue(&br);
            cb = dbr_ue(&br);
        }
        uint32_t sx = (chroma == 1 || chroma == 2) ? 2u : 1u;
        uint32_t sy = (chroma == 1) ? 2u : 1u;
        int w = (int)(mb_w * 16u - sx * (cl + cr));
        int h = (int)((2u - fmbs) * mb_h * 16u - sy * (2u - fmbs) * (ct + cb));
        if (w >= 16 && w <= 4096 && h >= 16 && h <= 2304) {
            out->width = w;
            out->height = h;
            out->valid = 1;
            return 1;
        }
    }
    return 0;
}

static void duc_clamp_sps_level(uint8_t *buf, uint32_t len, uint8_t max_level)
{
    for (uint32_t i = 0; i + 7 < len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0) {
            uint32_t nal = 0;
            if (buf[i + 2] == 1) nal = i + 3;
            else if (buf[i + 2] == 0 && buf[i + 3] == 1) nal = i + 4;
            if (nal > 0 && nal + 3 < len && (buf[nal] & 0x1fu) == 7u) {
                if (buf[nal + 3] > max_level)
                    buf[nal + 3] = max_level;
                i = nal + 3;
            }
        }
    }
}

/* ---- ARMv7 NEON 2D TILER NV12 -> BGRx / BGRA / I420 ---- */

static inline uint8_t duc_clamp_u8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline void duc_neon_uv8(uint8x8_t u, uint8x8_t v,
                                int16x8_t *r_off, int16x8_t *g_off, int16x8_t *b_off)
{
    int16x8_t u16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(u)), vdupq_n_s16(128));
    int16x8_t v16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v)), vdupq_n_s16(128));
    *r_off = vshrq_n_s16(vmulq_n_s16(v16, 90), 6);
    *g_off = vshrq_n_s16(vaddq_s16(vmulq_n_s16(u16, -22), vmulq_n_s16(v16, -46)), 6);
    *b_off = vshrq_n_s16(vmulq_n_s16(u16, 113), 6);
}

/* Store 8 pixels in GStreamer BGRx / BGRA (little-endian Cairo CAIRO_FORMAT_ARGB32): B, G, R, A */
static inline void duc_neon_store_bgra8(uint8x8_t y,
                                        int16x8_t r_off, int16x8_t g_off, int16x8_t b_off,
                                        uint8x8_t alpha, uint8_t *dst)
{
    int16x8_t y16 = vreinterpretq_s16_u16(vmovl_u8(y));
    uint8x8x4_t bgra;
    bgra.val[0] = vqmovun_s16(vaddq_s16(y16, b_off));
    bgra.val[1] = vqmovun_s16(vaddq_s16(y16, g_off));
    bgra.val[2] = vqmovun_s16(vaddq_s16(y16, r_off));
    bgra.val[3] = alpha;
    vst4_u8(dst, bgra);
}

static void duc_tiler_nv12_to_bgra_slice(const uint8_t *srcY, const uint8_t *srcUV,
                                         int ox, int oy, int outW, int outH, int half,
                                         uint8_t *dst, int dstRowBytes,
                                         int r0, int r1)
{
    const uint8x8_t alpha = vdup_n_u8(255);
    if (r1 > outH) r1 = outH;
    int r = r0;
    for (; r + 1 < r1; r += 2) {
        int sy0 = half ? (oy + r * 2) : (oy + r);
        int sy1 = half ? (oy + (r + 1) * 2) : (oy + r + 1);
        int suv = half ? ((oy / 2) + r) : ((oy / 2) + (r / 2));
        const uint8_t *yp0 = srcY + sy0 * 4096 + ox;
        const uint8_t *yp1 = srcY + sy1 * 4096 + ox;
        const uint8_t *uvp = srcUV + suv * 4096 + ox;
        uint8_t *dp0 = dst + r * dstRowBytes;
        uint8_t *dp1 = dp0 + dstRowBytes;
        int x = 0;
        if (!half) {
            for (; x + 16 <= outW; x += 16) {
                uint8x8x2_t uv8 = vld2_u8(uvp + x);
                uint8x8x2_t u_dup = vzip_u8(uv8.val[0], uv8.val[0]);
                uint8x8x2_t v_dup = vzip_u8(uv8.val[1], uv8.val[1]);
                int16x8_t r0o, g0o, b0o, r1o, g1o, b1o;
                duc_neon_uv8(u_dup.val[0], v_dup.val[0], &r0o, &g0o, &b0o);
                duc_neon_uv8(u_dup.val[1], v_dup.val[1], &r1o, &g1o, &b1o);

                uint8x16_t y0 = vld1q_u8(yp0 + x);
                duc_neon_store_bgra8(vget_low_u8(y0),  r0o, g0o, b0o, alpha, dp0);
                duc_neon_store_bgra8(vget_high_u8(y0), r1o, g1o, b1o, alpha, dp0 + 32);

                uint8x16_t y1 = vld1q_u8(yp1 + x);
                duc_neon_store_bgra8(vget_low_u8(y1),  r0o, g0o, b0o, alpha, dp1);
                duc_neon_store_bgra8(vget_high_u8(y1), r1o, g1o, b1o, alpha, dp1 + 32);

                dp0 += 64;
                dp1 += 64;
            }
            for (; x < outW; x += 2) {
                int u = (int)uvp[x] - 128;
                int v = (int)uvp[x + 1] - 128;
                int ro = (359 * v) >> 8;
                int go = (-88 * u - 183 * v) >> 8;
                int bo = (454 * u) >> 8;
                int y0a = (int)yp0[x], y1a = (int)yp1[x];
                dp0[0] = duc_clamp_u8(y0a + bo); dp0[1] = duc_clamp_u8(y0a + go); dp0[2] = duc_clamp_u8(y0a + ro); dp0[3] = 255;
                dp1[0] = duc_clamp_u8(y1a + bo); dp1[1] = duc_clamp_u8(y1a + go); dp1[2] = duc_clamp_u8(y1a + ro); dp1[3] = 255;
                if (x + 1 < outW) {
                    int y0b = (int)yp0[x + 1], y1b = (int)yp1[x + 1];
                    dp0[4] = duc_clamp_u8(y0b + bo); dp0[5] = duc_clamp_u8(y0b + go); dp0[6] = duc_clamp_u8(y0b + ro); dp0[7] = 255;
                    dp1[4] = duc_clamp_u8(y1b + bo); dp1[5] = duc_clamp_u8(y1b + go); dp1[6] = duc_clamp_u8(y1b + ro); dp1[7] = 255;
                }
                dp0 += 8; dp1 += 8;
            }
        } else {
            for (; x + 16 <= outW; x += 16) {
                uint8x8x4_t uv_q = vld4_u8(uvp + x * 2);
                uint8x8_t u8 = vhadd_u8(uv_q.val[0], uv_q.val[2]);
                uint8x8_t v8 = vhadd_u8(uv_q.val[1], uv_q.val[3]);
                uint8x8x2_t u_dup = vzip_u8(u8, u8);
                uint8x8x2_t v_dup = vzip_u8(v8, v8);
                int16x8_t r0o, g0o, b0o, r1o, g1o, b1o;
                duc_neon_uv8(u_dup.val[0], v_dup.val[0], &r0o, &g0o, &b0o);
                duc_neon_uv8(u_dup.val[1], v_dup.val[1], &r1o, &g1o, &b1o);

                uint8x16x2_t y0p = vld2q_u8(yp0 + x * 2);
                uint8x16_t y0 = vhaddq_u8(y0p.val[0], y0p.val[1]);
                duc_neon_store_bgra8(vget_low_u8(y0),  r0o, g0o, b0o, alpha, dp0);
                duc_neon_store_bgra8(vget_high_u8(y0), r1o, g1o, b1o, alpha, dp0 + 32);

                uint8x16x2_t y1p = vld2q_u8(yp1 + x * 2);
                uint8x16_t y1 = vhaddq_u8(y1p.val[0], y1p.val[1]);
                duc_neon_store_bgra8(vget_low_u8(y1),  r0o, g0o, b0o, alpha, dp1);
                duc_neon_store_bgra8(vget_high_u8(y1), r1o, g1o, b1o, alpha, dp1 + 32);

                dp0 += 64;
                dp1 += 64;
            }
            for (; x < outW; x += 2) {
                int sx = x * 2;
                int u = (int)uvp[sx] - 128;
                int v = (int)uvp[sx + 1] - 128;
                int ro = (359 * v) >> 8;
                int go = (-88 * u - 183 * v) >> 8;
                int bo = (454 * u) >> 8;
                int y0a = ((int)yp0[sx] + (int)yp0[sx + 1]) >> 1;
                int y1a = ((int)yp1[sx] + (int)yp1[sx + 1]) >> 1;
                dp0[0] = duc_clamp_u8(y0a + bo); dp0[1] = duc_clamp_u8(y0a + go); dp0[2] = duc_clamp_u8(y0a + ro); dp0[3] = 255;
                dp1[0] = duc_clamp_u8(y1a + bo); dp1[1] = duc_clamp_u8(y1a + go); dp1[2] = duc_clamp_u8(y1a + ro); dp1[3] = 255;
                if (x + 1 < outW) {
                    int y0b = ((int)yp0[sx + 2] + (int)yp0[sx + 3]) >> 1;
                    int y1b = ((int)yp1[sx + 2] + (int)yp1[sx + 3]) >> 1;
                    dp0[4] = duc_clamp_u8(y0b + bo); dp0[5] = duc_clamp_u8(y0b + go); dp0[6] = duc_clamp_u8(y0b + ro); dp0[7] = 255;
                    dp1[4] = duc_clamp_u8(y1b + bo); dp1[5] = duc_clamp_u8(y1b + go); dp1[6] = duc_clamp_u8(y1b + ro); dp1[7] = 255;
                }
                dp0 += 8; dp1 += 8;
            }
        }
    }
}

static void duc_tiler_nv12_to_i420(const uint8_t *srcY, const uint8_t *srcUV,
                                   int ox, int oy, int outW, int outH, int half,
                                   uint8_t *dstY, int strideY,
                                   uint8_t *dstU, int strideU,
                                   uint8_t *dstV, int strideV)
{
    if (!half) {
        for (int r = 0; r < outH; r++)
            memcpy(dstY + r * strideY, srcY + (oy + r) * 4096 + ox, (size_t)outW);
        int cw = outW / 2;
        for (int r = 0; r < outH / 2; r++) {
            const uint8_t *s = srcUV + ((oy / 2) + r) * 4096 + ox;
            uint8_t *du = dstU + r * strideU;
            uint8_t *dv = dstV + r * strideV;
            int x = 0;
            for (; x + 16 <= cw; x += 16) {
                uint8x16x2_t uv = vld2q_u8(s + x * 2);
                vst1q_u8(du + x, uv.val[0]);
                vst1q_u8(dv + x, uv.val[1]);
            }
            for (; x < cw; x++) {
                du[x] = s[x * 2];
                dv[x] = s[x * 2 + 1];
            }
        }
    } else {
        for (int r = 0; r < outH; r++) {
            const uint8_t *s = srcY + (oy + r * 2) * 4096 + ox;
            uint8_t *d = dstY + r * strideY;
            int x = 0;
            for (; x + 16 <= outW; x += 16) {
                uint8x16x2_t y = vld2q_u8(s + x * 2);
                vst1q_u8(d + x, vhaddq_u8(y.val[0], y.val[1]));
            }
            for (; x < outW; x++)
                d[x] = (uint8_t)(((unsigned)s[x * 2] + (unsigned)s[x * 2 + 1]) >> 1);
        }
        int cw = outW / 2;
        for (int r = 0; r < outH / 2; r++) {
            const uint8_t *s = srcUV + ((oy / 2) + r * 2) * 4096 + ox;
            uint8_t *du = dstU + r * strideU;
            uint8_t *dv = dstV + r * strideV;
            int x = 0;
            for (; x + 16 <= cw; x += 16) {
                uint8x16x4_t uv = vld4q_u8(s + x * 4);
                vst1q_u8(du + x, vhaddq_u8(uv.val[0], uv.val[2]));
                vst1q_u8(dv + x, vhaddq_u8(uv.val[1], uv.val[3]));
            }
            for (; x < cw; x++) {
                du[x] = (uint8_t)(((unsigned)s[x * 4]     + (unsigned)s[x * 4 + 2]) >> 1);
                dv[x] = (uint8_t)(((unsigned)s[x * 4 + 1] + (unsigned)s[x * 4 + 3]) >> 1);
            }
        }
    }
}

/* ---- GstQnxDucatiH264Dec (GstVideoDecoder) ---- */

#define GST_TYPE_QNX_DUCATI_H264_DEC (gst_qnx_ducati_h264_dec_get_type())

typedef struct {
    GstVideoDecoder parent;
    GstVideoCodecState *input_state;
    GstVideoCodecState *output_state;

    void *codec;
    int codec_w, codec_h;
    int out_w, out_h;
    int half_scale;
    int pad_w, pad_h;
    GstVideoFormat out_fmt;

    DucIh264Params    *dce_params;
    DucIh264DynParams *dce_dyn;
    uint8_t           *dce_status;
    DucXdm2BufDesc    *dce_inBufs;
    DucXdm2BufDesc    *dce_outBufs;
    DucIviddec3InArgs *dce_inArgs;
    DucIviddec3OutArgs *dce_outArgs;

    uint8_t  *tiler_in_virt;
    uint32_t  tiler_in_phys;
    uint32_t  tiler_in_size;

    uint8_t  *tiler_y_virt[DUC_MAX_SLOTS];
    uint8_t  *tiler_uv_virt[DUC_MAX_SLOTS];
    uint32_t  tiler_y_phys[DUC_MAX_SLOTS];
    uint32_t  tiler_uv_phys[DUC_MAX_SLOTS];
    int       num_slots;
    int       slot_in_use[DUC_MAX_SLOTS];
    guint32   slot_frame_num[DUC_MAX_SLOTS];

    int       frames_decoded;
    int       frames_dropped;
    int       consec_drops;
    int       consec_errs;
    GstClockTime qos_clock_rt;

    int       is_avc;
    int       nal_len_size;
    uint8_t   sps_pps_annexb[2048];
    uint32_t  sps_pps_len;
    int       sent_sps_pps;

    /* Persistent 2nd-core worker thread for dual-core NEON NV12->BGRx */
    pthread_t       neon_thread;
    pthread_mutex_t neon_lock;
    pthread_cond_t  neon_cond;
    int             neon_started;
    int             neon_stop;
    int             neon_ready;
    int             neon_done;
    const uint8_t  *neon_srcY;
    const uint8_t  *neon_srcUV;
    uint8_t        *neon_dst;
    int             neon_ox, neon_oy, neon_outW, neon_outH, neon_half, neon_stride;
    int             neon_r0, neon_r1;
} GstQnxDucatiH264Dec;

static void *duc_neon_worker_main(void *arg)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)arg;
    pthread_mutex_lock(&self->neon_lock);
    while (!self->neon_stop) {
        while (!self->neon_ready && !self->neon_stop)
            pthread_cond_wait(&self->neon_cond, &self->neon_lock);
        if (self->neon_stop)
            break;
        const uint8_t *sy  = self->neon_srcY;
        const uint8_t *suv = self->neon_srcUV;
        uint8_t *dst       = self->neon_dst;
        int ox = self->neon_ox, oy = self->neon_oy;
        int ow = self->neon_outW, oh = self->neon_outH;
        int half = self->neon_half, st = self->neon_stride;
        int r0 = self->neon_r0, r1 = self->neon_r1;
        self->neon_ready = 0;
        pthread_mutex_unlock(&self->neon_lock);

        duc_tiler_nv12_to_bgra_slice(sy, suv, ox, oy, ow, oh, half, dst, st, r0, r1);

        pthread_mutex_lock(&self->neon_lock);
        self->neon_done = 1;
        pthread_cond_signal(&self->neon_cond);
    }
    pthread_mutex_unlock(&self->neon_lock);
    return NULL;
}

static void duc_neon_ensure_worker(GstQnxDucatiH264Dec *self)
{
    if (self->neon_started)
        return;
    pthread_mutex_init(&self->neon_lock, NULL);
    pthread_cond_init(&self->neon_cond, NULL);
    self->neon_stop = 0;
    self->neon_ready = 0;
    self->neon_done = 0;
    if (pthread_create(&self->neon_thread, NULL, duc_neon_worker_main, self) == 0) {
        self->neon_started = 1;
    } else {
        pthread_cond_destroy(&self->neon_cond);
        pthread_mutex_destroy(&self->neon_lock);
    }
}

static void duc_neon_stop_worker(GstQnxDucatiH264Dec *self)
{
    if (!self->neon_started)
        return;
    pthread_mutex_lock(&self->neon_lock);
    self->neon_stop = 1;
    pthread_cond_broadcast(&self->neon_cond);
    pthread_mutex_unlock(&self->neon_lock);
    pthread_join(self->neon_thread, NULL);
    pthread_cond_destroy(&self->neon_cond);
    pthread_mutex_destroy(&self->neon_lock);
    self->neon_started = 0;
    self->neon_stop = 0;
}

static void duc_tiler_nv12_to_bgra_parallel(GstQnxDucatiH264Dec *self,
                                            const uint8_t *srcY, const uint8_t *srcUV,
                                            int ox, int oy, int outW, int outH, int half,
                                            uint8_t *dst, int dstRowBytes)
{
    int mid = (outH / 2) & ~1;
    if (mid >= 16 && (outH - mid) >= 16)
        duc_neon_ensure_worker(self);
    if (self->neon_started && mid >= 16 && (outH - mid) >= 16) {
        pthread_mutex_lock(&self->neon_lock);
        self->neon_srcY   = srcY;
        self->neon_srcUV  = srcUV;
        self->neon_dst    = dst;
        self->neon_ox     = ox;
        self->neon_oy     = oy;
        self->neon_outW   = outW;
        self->neon_outH   = outH;
        self->neon_half   = half;
        self->neon_stride = dstRowBytes;
        self->neon_r0     = mid;
        self->neon_r1     = outH;
        self->neon_done   = 0;
        self->neon_ready  = 1;
        pthread_cond_signal(&self->neon_cond);
        pthread_mutex_unlock(&self->neon_lock);

        duc_tiler_nv12_to_bgra_slice(srcY, srcUV, ox, oy, outW, outH, half, dst, dstRowBytes, 0, mid);

        pthread_mutex_lock(&self->neon_lock);
        while (!self->neon_done && !self->neon_stop)
            pthread_cond_wait(&self->neon_cond, &self->neon_lock);
        pthread_mutex_unlock(&self->neon_lock);
    } else {
        duc_tiler_nv12_to_bgra_slice(srcY, srcUV, ox, oy, outW, outH, half, dst, dstRowBytes, 0, outH);
    }
}

typedef struct {
    GstVideoDecoderClass parent_class;
} GstQnxDucatiH264DecClass;

GType gst_qnx_ducati_h264_dec_get_type(void);
G_DEFINE_TYPE(GstQnxDucatiH264Dec, gst_qnx_ducati_h264_dec, GST_TYPE_VIDEO_DECODER)

static GstStaticPadTemplate duc_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "video/x-h264, "
        "stream-format = (string) { byte-stream, avc, avc3 }, "
        "alignment = (string) au, "
        "width = (int) [ 64, 1920 ], "
        "height = (int) [ 64, 1088 ]"));

static GstStaticPadTemplate duc_src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "video/x-raw, "
        "format = (string) { BGRx, BGRA, I420 }, "
        "width = (int) [ 64, 1920 ], "
        "height = (int) [ 64, 1088 ]"));

static void duc_teardown(GstQnxDucatiH264Dec *self)
{
    if (self->codec) {
        p_VIDDEC3_delete(self->codec);
        self->codec = NULL;
    }
    for (int i = 0; i < DUC_MAX_SLOTS; i++) {
        if (self->tiler_y_virt[i]) {
            p_MemMgr_Free(self->tiler_y_virt[i]);
            self->tiler_y_virt[i] = NULL;
            self->tiler_uv_virt[i] = NULL;
            self->tiler_y_phys[i] = 0;
            self->tiler_uv_phys[i] = 0;
        }
        self->slot_in_use[i] = 0;
        self->slot_frame_num[i] = 0;
    }
    self->num_slots = 0;
    if (self->tiler_in_virt) {
        p_MemMgr_Free(self->tiler_in_virt);
        self->tiler_in_virt = NULL;
        self->tiler_in_phys = 0;
        self->tiler_in_size = 0;
    }
    if (self->dce_params)  { p_dce_free(self->dce_params);  self->dce_params = NULL; }
    if (self->dce_dyn)     { p_dce_free(self->dce_dyn);     self->dce_dyn = NULL; }
    if (self->dce_status)  { p_dce_free(self->dce_status);  self->dce_status = NULL; }
    if (self->dce_inBufs)  { p_dce_free(self->dce_inBufs);  self->dce_inBufs = NULL; }
    if (self->dce_outBufs) { p_dce_free(self->dce_outBufs); self->dce_outBufs = NULL; }
    if (self->dce_inArgs)  { p_dce_free(self->dce_inArgs);  self->dce_inArgs = NULL; }
    if (self->dce_outArgs) { p_dce_free(self->dce_outArgs); self->dce_outArgs = NULL; }
    self->codec_w = 0;
    self->codec_h = 0;
    self->frames_decoded = 0;
    self->frames_dropped = 0;
    self->consec_drops = 0;
    self->consec_errs = 0;
    self->sent_sps_pps = 0;
}

static void duc_parse_avcc_codec_data(GstQnxDucatiH264Dec *self, GstBuffer *codec_data)
{
    self->nal_len_size = 4;
    self->sps_pps_len = 0;
    self->sent_sps_pps = 0;
    if (!codec_data)
        return;

    GstMapInfo map;
    if (!gst_buffer_map(codec_data, &map, GST_MAP_READ))
        return;
    const uint8_t *d = map.data;
    size_t sz = map.size;
    if (sz >= 7 && d[0] == 1) {
        self->nal_len_size = (d[4] & 3) + 1;
        size_t pos = 5;
        int num_sps = d[pos++] & 0x1f;
        uint32_t out = 0;
        for (int i = 0; i < num_sps && pos + 2 <= sz; i++) {
            uint16_t nlen = (uint16_t)((d[pos] << 8) | d[pos + 1]);
            pos += 2;
            if (pos + nlen > sz) break;
            if (out + 4 + nlen <= sizeof(self->sps_pps_annexb)) {
                self->sps_pps_annexb[out++] = 0;
                self->sps_pps_annexb[out++] = 0;
                self->sps_pps_annexb[out++] = 0;
                self->sps_pps_annexb[out++] = 1;
                memcpy(self->sps_pps_annexb + out, d + pos, nlen);
                out += nlen;
            }
            pos += nlen;
        }
        if (pos < sz) {
            int num_pps = d[pos++];
            for (int i = 0; i < num_pps && pos + 2 <= sz; i++) {
                uint16_t nlen = (uint16_t)((d[pos] << 8) | d[pos + 1]);
                pos += 2;
                if (pos + nlen > sz) break;
                if (out + 4 + nlen <= sizeof(self->sps_pps_annexb)) {
                    self->sps_pps_annexb[out++] = 0;
                    self->sps_pps_annexb[out++] = 0;
                    self->sps_pps_annexb[out++] = 0;
                    self->sps_pps_annexb[out++] = 1;
                    memcpy(self->sps_pps_annexb + out, d + pos, nlen);
                    out += nlen;
                }
                pos += nlen;
            }
        }
        self->sps_pps_len = out;
    }
    gst_buffer_unmap(codec_data, &map);
}

static uint32_t duc_convert_avc_to_annexb(GstQnxDucatiH264Dec *self,
                                          const uint8_t *src, size_t src_len,
                                          uint8_t *dst, uint32_t dst_cap)
{
    int nls = self->nal_len_size;
    if (nls < 1 || nls > 4) nls = 4;

    /* Scan once to check if this AU contains an IDR slice (NAL type 5) or SPS (7) */
    int has_idr = 0, has_sps = 0;
    size_t p = 0;
    while (p + (size_t)nls <= src_len) {
        uint32_t nlen = 0;
        for (int k = 0; k < nls; k++)
            nlen = (nlen << 8) | src[p + (size_t)k];
        p += (size_t)nls;
        if (nlen == 0 || p + nlen > src_len)
            break;
        int ntype = src[p] & 0x1f;
        if (ntype == 5) has_idr = 1;
        if (ntype == 7) has_sps = 1;
        p += nlen;
    }

    uint32_t out = 0;
    if (self->sps_pps_len > 0 && !has_sps && (!self->sent_sps_pps || has_idr)) {
        if (self->sps_pps_len <= dst_cap) {
            memcpy(dst, self->sps_pps_annexb, self->sps_pps_len);
            out += self->sps_pps_len;
            self->sent_sps_pps = 1;
        }
    }

    p = 0;
    while (p + (size_t)nls <= src_len) {
        uint32_t nlen = 0;
        for (int k = 0; k < nls; k++)
            nlen = (nlen << 8) | src[p + (size_t)k];
        p += (size_t)nls;
        if (nlen == 0 || p + nlen > src_len)
            break;
        if (out + 4 + nlen > dst_cap)
            break;
        dst[out++] = 0;
        dst[out++] = 0;
        dst[out++] = 0;
        dst[out++] = 1;
        memcpy(dst + out, src + p, nlen);
        out += nlen;
        p += nlen;
    }
    return out;
}

static int duc_setup_codec(GstQnxDucatiH264Dec *self, int w, int h, const DucSpsInfo *sps)
{
    if (duc_ensure_engine() != 0)
        return -1;
    if (w < 64) w = 640;
    if (h < 64) h = 360;
    if (w > 1920 || h > 1088)
        return -2;

    int mb_w = (w + 15) / 16;
    int mb_h = (h + 15) / 16;
    int max_dpb_l41 = (mb_w * mb_h > 0) ? (32768 / (mb_w * mb_h)) : 8;
    if (max_dpb_l41 > 16) max_dpb_l41 = 16;
    if (sps && sps->valid && sps->max_num_ref_frames > max_dpb_l41)
        return -2;

    duc_teardown(self);

    int is_baseline = (sps && sps->valid && sps->profile_idc == 66) ? 1 : 0;
    int disp_delay = is_baseline ? 0 : 2;

    self->dce_params  = p_dce_alloc(sizeof(DucIh264Params));
    self->dce_dyn     = p_dce_alloc(sizeof(DucIh264DynParams));
    self->dce_status  = p_dce_alloc(596);
    self->dce_inBufs  = p_dce_alloc(sizeof(DucXdm2BufDesc));
    self->dce_outBufs = p_dce_alloc(sizeof(DucXdm2BufDesc));
    self->dce_inArgs  = p_dce_alloc(sizeof(DucIviddec3InArgs));
    self->dce_outArgs = p_dce_alloc(sizeof(DucIviddec3OutArgs));
    if (!self->dce_params || !self->dce_dyn || !self->dce_status ||
        !self->dce_inBufs || !self->dce_outBufs || !self->dce_inArgs || !self->dce_outArgs) {
        duc_teardown(self);
        return -1;
    }

    memset(self->dce_params, 0, sizeof(DucIh264Params));
    self->dce_params->size = sizeof(DucIh264Params);
    self->dce_params->maxWidth  = (w + 127) & ~127;
    self->dce_params->maxHeight = (h + 127) & ~127;
    self->dce_params->maxFrameRate = 60000;
    self->dce_params->maxBitRate = 20000000;
    self->dce_params->dataEndianness = 1;
    self->dce_params->forceChromaFormat = 9; /* XDM_YUV_420SP */
    self->dce_params->displayDelay = disp_delay;
    self->dce_params->inputDataMode = 3;
    self->dce_params->outputDataMode = 3;
    self->dce_params->displayBufsMode = 1;
    self->dce_params->metadataType[0] = -1;
    self->dce_params->metadataType[1] = -1;
    self->dce_params->metadataType[2] = -1;
    self->dce_params->dpbSizeInFrames = -1;
    self->dce_params->errConcealmentMode = 1;
    self->dce_params->temporalDirModePred = 1;
    self->dce_params->presetLevelIdc = 13;

    self->codec = p_VIDDEC3_create(g_duc_engine, (char *)"ivahd_h264dec", self->dce_params);
    if (!self->codec) {
        self->dce_params->presetLevelIdc = 12;
        self->codec = p_VIDDEC3_create(g_duc_engine, (char *)"ivahd_h264dec", self->dce_params);
    }
    if (!self->codec && duc_reopen_engine() == 0) {
        self->dce_params->presetLevelIdc = 13;
        self->codec = p_VIDDEC3_create(g_duc_engine, (char *)"ivahd_h264dec", self->dce_params);
        if (!self->codec) {
            self->dce_params->presetLevelIdc = 12;
            self->codec = p_VIDDEC3_create(g_duc_engine, (char *)"ivahd_h264dec", self->dce_params);
        }
    }
    if (!self->codec) {
        duc_teardown(self);
        return -1;
    }

    memset(self->dce_dyn, 0, sizeof(DucIh264DynParams));
    self->dce_dyn->size = sizeof(DucIh264DynParams);
    self->dce_dyn->newFrameFlag = 1;

    memset(self->dce_status, 0, 596);
    *(int32_t *)self->dce_status = 596;
    if (p_VIDDEC3_control(self->codec, 1 /* XDM_SETPARAMS */, self->dce_dyn, self->dce_status) != 0) {
        duc_teardown(self);
        return -1;
    }

    memset(self->dce_status, 0, 596);
    *(int32_t *)self->dce_status = 596;
    int32_t err = p_VIDDEC3_control(self->codec, 5 /* XDM_GETBUFINFO */, self->dce_dyn, self->dce_status);
    int32_t *st32 = (int32_t *)self->dce_status;
    uint32_t in_sz = (err == 0 && st32[22] > 0) ? (uint32_t)st32[22] : 2500000u;
    int pad_w = (err == 0 && st32[54] > 0) ? st32[54] : ((w + 191) & ~127);
    int pad_h = (err == 0 && st32[55] > 0) ? st32[55] : (((h + 31) & ~31) + 96);

    DucMemAllocBlock inBlk;
    memset(&inBlk, 0, sizeof(inBlk));
    inBlk.pixelFormat = 4; /* PIXEL_FMT_PAGE */
    inBlk.dim.len = in_sz;
    for (int tries = 0; tries < 4 && !self->tiler_in_virt; tries++) {
        if (tries > 0) usleep(25000);
        self->tiler_in_virt = p_MemMgr_Alloc(&inBlk, 1);
    }
    if (!self->tiler_in_virt) {
        duc_teardown(self);
        return -1;
    }
    self->tiler_in_phys = p_TilerMem_VirtToPhys(self->tiler_in_virt);
    self->tiler_in_size = in_sz;

    int refs = (sps && sps->valid && sps->max_num_ref_frames > 0) ? sps->max_num_ref_frames : max_dpb_l41;
    int want_slots = refs + disp_delay + 2;
    if (want_slots < 6) want_slots = 6;
    if (want_slots > 10) want_slots = 10;
    if (w > 1280 && want_slots > 8) want_slots = 8;

    self->num_slots = 0;
    for (int i = 0; i < want_slots; i++) {
        DucMemAllocBlock blks[2];
        void *yv = NULL;
        for (int tries = 0; tries < 3 && !yv; tries++) {
            if (tries > 0) usleep(25000);
            memset(blks, 0, sizeof(blks));
            blks[0].pixelFormat = 1;
            blks[0].dim.area.width = (uint16_t)pad_w;
            blks[0].dim.area.height = (uint16_t)pad_h;
            blks[1].pixelFormat = 2;
            blks[1].dim.area.width = (uint16_t)(pad_w / 2);
            blks[1].dim.area.height = (uint16_t)(pad_h / 2);
            yv = p_MemMgr_Alloc(blks, 2);
        }
        if (!yv) break;
        self->tiler_y_virt[i]  = yv;
        self->tiler_uv_virt[i] = blks[1].ptr;
        self->tiler_y_phys[i]  = p_TilerMem_VirtToPhys(yv);
        self->tiler_uv_phys[i] = p_TilerMem_VirtToPhys(blks[1].ptr);
        self->slot_in_use[i] = 0;
        self->num_slots++;
    }
    if (self->num_slots < 4) {
        duc_teardown(self);
        return -1;
    }

    self->codec_w = w;
    self->codec_h = h;
    self->pad_w = pad_w;
    self->pad_h = pad_h;
    fprintf(stderr, "[ducati] IVA-HD ready: in=%dx%d -> out=%dx%d fmt=%s half=%d pad=%dx%d slots=%d\n",
            w, h, self->out_w, self->out_h, gst_video_format_to_string(self->out_fmt),
            self->half_scale, pad_w, pad_h, self->num_slots);
    GST_WARNING_OBJECT(self, "Ducati IVA-HD ready: %dx%d -> out=%dx%d fmt=%s pad=%dx%d slots=%d",
                       w, h, self->out_w, self->out_h, gst_video_format_to_string(self->out_fmt),
                       pad_w, pad_h, self->num_slots);
    return 0;
}

static GstFlowReturn duc_emit_outputs(GstVideoDecoder *decoder, GstQnxDucatiH264Dec *self,
                                      DucIviddec3OutArgs *oa)
{
    int32_t *oa32 = (int32_t *)oa;
    int ox = oa32[150], oy = oa32[151], rx = oa32[152], ry = oa32[153];
    if (rx <= ox || ry <= oy || (rx - ox) > 1920 || (ry - oy) > 1088) {
        ox = oa32[65]; oy = oa32[66];
        rx = oa32[67]; ry = oa32[68];
    }
    if (ox < 0 || ox > 256) ox = 32;
    if (oy < 0 || oy > 256) oy = 24;

    GstFlowReturn ret = GST_FLOW_OK;
    for (int k = 0; k < 20; k++) {
        int outId = oa->outputID[k];
        if (outId <= 0) break;
        int s = outId - 1;
        if (s < 0 || s >= self->num_slots) continue;

        GstVideoCodecFrame *out_frame = gst_video_decoder_get_frame(decoder, self->slot_frame_num[s]);
        if (!out_frame)
            out_frame = gst_video_decoder_get_oldest_frame(decoder);
        if (!out_frame)
            continue;

        /* Graceful QoS catch-up against true sink running time (40ms grace):
         * skip output allocation & NEON conversion for genuinely late frames
         * while keeping Ducati's DPB intact. Cap consecutive drops at 4 so a
         * fresh frame always reaches webkitVideoSink (do_qos=FALSE prevents
         * GstVideoDecoder's 2*diff blackout) and refreshes qos_clock_rt. */
        if (self->frames_decoded > 0 && self->consec_drops < 4 &&
            GST_CLOCK_TIME_IS_VALID(out_frame->pts)) {
            GstClockTime clock_rt;
            GST_OBJECT_LOCK(decoder);
            clock_rt = self->qos_clock_rt;
            GST_OBJECT_UNLOCK(decoder);
            if (GST_CLOCK_TIME_IS_VALID(clock_rt)) {
                GstClockTime frame_rt = gst_segment_to_running_time(
                    &decoder->output_segment, GST_FORMAT_TIME, out_frame->pts);
                if (GST_CLOCK_TIME_IS_VALID(frame_rt) &&
                    frame_rt + (60 * GST_MSECOND) < clock_rt) {
                    self->frames_dropped++;
                    self->consec_drops++;
                    ret = gst_video_decoder_drop_frame(decoder, out_frame);
                    if (ret != GST_FLOW_OK)
                        break;
                    continue;
                }
            }
        }
        self->consec_drops = 0;

        ret = gst_video_decoder_allocate_output_frame(decoder, out_frame);
        if (ret != GST_FLOW_OK) {
            gst_video_codec_frame_unref(out_frame);
            break;
        }

        GstVideoFrame vf;
        struct timespec nc0, nc1;
        clock_gettime(CLOCK_MONOTONIC, &nc0);
        if (gst_video_frame_map(&vf, &self->output_state->info, out_frame->output_buffer, GST_MAP_WRITE)) {
            if (self->out_fmt == GST_VIDEO_FORMAT_BGRx || self->out_fmt == GST_VIDEO_FORMAT_BGRA) {
                duc_tiler_nv12_to_bgra_parallel(
                    self,
                    self->tiler_y_virt[s], self->tiler_uv_virt[s],
                    ox, oy, self->out_w, self->out_h, self->half_scale,
                    GST_VIDEO_FRAME_PLANE_DATA(&vf, 0),
                    GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0));
            } else {
                duc_tiler_nv12_to_i420(
                    self->tiler_y_virt[s], self->tiler_uv_virt[s],
                    ox, oy, self->out_w, self->out_h, self->half_scale,
                    GST_VIDEO_FRAME_PLANE_DATA(&vf, 0), GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0),
                    GST_VIDEO_FRAME_PLANE_DATA(&vf, 1), GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 1),
                    GST_VIDEO_FRAME_PLANE_DATA(&vf, 2), GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 2));
            }
            gst_video_frame_unmap(&vf);
        }
        clock_gettime(CLOCK_MONOTONIC, &nc1);
        self->frames_decoded++;
        if (self->frames_decoded == 1 || (self->frames_decoded % 15) == 0) {
            double nms = (nc1.tv_sec - nc0.tv_sec) * 1000.0 + (nc1.tv_nsec - nc0.tv_nsec) / 1e6;
            GST_INFO_OBJECT(self, "frame #%d neon_conv=%.1fms", self->frames_decoded, nms);
        }
        ret = gst_video_decoder_finish_frame(decoder, out_frame);
        if (ret != GST_FLOW_OK)
            break;
    }

    for (int k = 0; k < 20; k++) {
        int fid = oa32[86 + k];
        if (fid <= 0) break;
        int s = fid - 1;
        if (s >= 0 && s < self->num_slots)
            self->slot_in_use[s] = 0;
    }
    return ret;
}

static gboolean duc_set_format(GstVideoDecoder *decoder, GstVideoCodecState *state)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)decoder;
    int w = GST_VIDEO_INFO_WIDTH(&state->info);
    int h = GST_VIDEO_INFO_HEIGHT(&state->info);
    if (w > 1920 || h > 1088)
        return FALSE;
    if (w < 64) w = 640;
    if (h < 64) h = 360;

    if (duc_ensure_engine() != 0)
        return FALSE;

    if (self->input_state)
        gst_video_codec_state_unref(self->input_state);
    self->input_state = gst_video_codec_state_ref(state);

    /* Choose BGRx when downstream accepts it (zero-conversion direct Cairo path) */
    GstVideoFormat fmt = GST_VIDEO_FORMAT_BGRx;
    GstCaps *allowed = gst_pad_get_allowed_caps(GST_VIDEO_DECODER_SRC_PAD(decoder));
    if (allowed && !gst_caps_is_empty(allowed) && !gst_caps_is_any(allowed)) {
        GstCaps *fix = gst_caps_fixate(gst_caps_copy(allowed));
        const GstStructure *st = gst_caps_get_structure(fix, 0);
        const char *fstr = gst_structure_get_string(st, "format");
        if (fstr) {
            GstVideoFormat parsed = gst_video_format_from_string(fstr);
            if (parsed == GST_VIDEO_FORMAT_BGRx || parsed == GST_VIDEO_FORMAT_BGRA ||
                parsed == GST_VIDEO_FORMAT_I420)
                fmt = parsed;
        }
        gst_caps_unref(fix);
    }
    if (allowed)
        gst_caps_unref(allowed);

    self->half_scale = (w > 960 || h > 540) ? 1 : 0;
    self->out_w = self->half_scale ? ((w / 2) & ~1) : (w & ~1);
    self->out_h = self->half_scale ? ((h / 2) & ~1) : (h & ~1);
    self->out_fmt = fmt;

    if (self->output_state)
        gst_video_codec_state_unref(self->output_state);
    self->output_state = gst_video_decoder_set_output_state(
        decoder, fmt, (guint)self->out_w, (guint)self->out_h, state);
    if (!self->output_state)
        return FALSE;
    if (fmt == GST_VIDEO_FORMAT_BGRx || fmt == GST_VIDEO_FORMAT_BGRA) {
        self->output_state->info.colorimetry.range = GST_VIDEO_COLOR_RANGE_0_255;
        self->output_state->info.colorimetry.matrix = GST_VIDEO_COLOR_MATRIX_RGB;
        self->output_state->info.colorimetry.transfer = GST_VIDEO_TRANSFER_SRGB;
        self->output_state->info.colorimetry.primaries = GST_VIDEO_COLOR_PRIMARIES_BT709;
    }

    self->is_avc = 0;
    self->nal_len_size = 4;
    self->sps_pps_len = 0;
    self->sent_sps_pps = 0;
    if (state->caps) {
        const GstStructure *in_st = gst_caps_get_structure(state->caps, 0);
        const char *sf = in_st ? gst_structure_get_string(in_st, "stream-format") : NULL;
        if (sf && (strcmp(sf, "avc") == 0 || strcmp(sf, "avc3") == 0)) {
            self->is_avc = 1;
            duc_parse_avcc_codec_data(self, state->codec_data);
        }
    }

    GST_WARNING_OBJECT(self, "set_format: in=%dx%d -> out=%dx%d fmt=%s half=%d avc=%d sps_pps=%u",
                       w, h, self->out_w, self->out_h, gst_video_format_to_string(fmt),
                       self->half_scale, self->is_avc, self->sps_pps_len);
    self->qos_clock_rt = GST_CLOCK_TIME_NONE;
    duc_teardown(self);
    return gst_video_decoder_negotiate(decoder);
}

static GstFlowReturn duc_handle_frame(GstVideoDecoder *decoder, GstVideoCodecFrame *frame)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)decoder;
    GstMapInfo map;
    if (!gst_buffer_map(frame->input_buffer, &map, GST_MAP_READ)) {
        gst_video_decoder_drop_frame(decoder, frame);
        return GST_FLOW_OK;
    }

    if (map.size == 0) {
        gst_buffer_unmap(frame->input_buffer, &map);
        gst_video_decoder_drop_frame(decoder, frame);
        return GST_FLOW_OK;
    }

    if (!self->codec) {
        DucSpsInfo sps;
        int has_sps = 0;
        if (self->is_avc && self->sps_pps_len > 0)
            has_sps = duc_parse_sps(self->sps_pps_annexb, self->sps_pps_len, &sps);
        else
            has_sps = duc_parse_sps(map.data, (uint32_t)(map.size < 2048 ? map.size : 2048), &sps);
        int w = has_sps ? sps.width : (self->input_state ? GST_VIDEO_INFO_WIDTH(&self->input_state->info) : 640);
        int h = has_sps ? sps.height : (self->input_state ? GST_VIDEO_INFO_HEIGHT(&self->input_state->info) : 360);
        int rc = duc_setup_codec(self, w, h, has_sps ? &sps : NULL);
        if (rc != 0) {
            fprintf(stderr, "[ducati] duc_setup_codec FAILED rc=%d (%dx%d has_sps=%d)\n", rc, w, h, has_sps);
            gst_buffer_unmap(frame->input_buffer, &map);
            gst_video_decoder_drop_frame(decoder, frame);
            return GST_FLOW_ERROR;
        }
    }

    int slot = -1;
    for (int i = 0; i < self->num_slots; i++) {
        if (!self->slot_in_use[i]) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        /* Recycle slot 0 if DPB somehow saturated */
        slot = 0;
    }

    uint32_t copy_len = 0;
    if (self->is_avc) {
        copy_len = duc_convert_avc_to_annexb(self, map.data, map.size,
                                             self->tiler_in_virt, self->tiler_in_size);
    } else {
        copy_len = (uint32_t)(map.size < self->tiler_in_size ? map.size : self->tiler_in_size);
        memcpy(self->tiler_in_virt, map.data, copy_len);
    }
    gst_buffer_unmap(frame->input_buffer, &map);
    if (copy_len == 0) {
        gst_video_decoder_drop_frame(decoder, frame);
        return GST_FLOW_OK;
    }
    duc_clamp_sps_level(self->tiler_in_virt, copy_len, 41);

    self->slot_in_use[slot] = 1;
    self->slot_frame_num[slot] = frame->system_frame_number;

    memset(self->dce_inBufs, 0, sizeof(DucXdm2BufDesc));
    self->dce_inBufs->numBufs = 1;
    self->dce_inBufs->descs[0].buf = (void *)(uintptr_t)self->tiler_in_phys;
    self->dce_inBufs->descs[0].memType = 0;
    self->dce_inBufs->descs[0].bufSize.bytes = (int32_t)self->tiler_in_size;

    memset(self->dce_outBufs, 0, sizeof(DucXdm2BufDesc));
    self->dce_outBufs->numBufs = 2;
    self->dce_outBufs->descs[0].buf = (void *)(uintptr_t)self->tiler_y_phys[slot];
    self->dce_outBufs->descs[0].memType = duc_phys_to_memtype(self->tiler_y_phys[slot]);
    self->dce_outBufs->descs[0].bufSize.tileMem.width = self->pad_w;
    self->dce_outBufs->descs[0].bufSize.tileMem.height = self->pad_h;
    self->dce_outBufs->descs[1].buf = (void *)(uintptr_t)self->tiler_uv_phys[slot];
    self->dce_outBufs->descs[1].memType = duc_phys_to_memtype(self->tiler_uv_phys[slot]);
    self->dce_outBufs->descs[1].bufSize.tileMem.width = self->pad_w;
    self->dce_outBufs->descs[1].bufSize.tileMem.height = self->pad_h / 2;

    memset(self->dce_inArgs, 0, sizeof(DucIviddec3InArgs));
    self->dce_inArgs->size = sizeof(DucIviddec3InArgs);
    self->dce_inArgs->numBytes = (int32_t)copy_len;
    self->dce_inArgs->inputID = slot + 1;

    memset(self->dce_outArgs, 0, sizeof(DucIviddec3OutArgs));
    self->dce_outArgs->size = sizeof(DucIviddec3OutArgs);

    /* Release our local ref; GstVideoDecoder keeps frame until finish_frame() */
    gst_video_codec_frame_unref(frame);

    struct timespec ts0, ts1;
    clock_gettime(CLOCK_MONOTONIC, &ts0);
    int32_t err = p_VIDDEC3_process(self->codec, self->dce_inBufs, self->dce_outBufs,
                                    self->dce_inArgs, self->dce_outArgs);
    clock_gettime(CLOCK_MONOTONIC, &ts1);
    double dec_ms = (ts1.tv_sec - ts0.tv_sec) * 1000.0 + (ts1.tv_nsec - ts0.tv_nsec) / 1e6;
    int32_t *oa32 = (int32_t *)self->dce_outArgs;
    if (err != 0) {
        if (self->consec_errs < 5) {
            fprintf(stderr, "[ducati] VIDDEC3_process err=%d extErr=0x%x consumed=%d/%u frames=%d\n",
                    err, self->dce_outArgs->extendedError,
                    self->dce_outArgs->bytesConsumed, copy_len, self->frames_decoded);
            GST_WARNING_OBJECT(self, "VIDDEC3_process err=%d extErr=0x%x consumed=%d/%u",
                               err, self->dce_outArgs->extendedError,
                               self->dce_outArgs->bytesConsumed, copy_len);
        }
        if (oa32[106] == 0)
            self->slot_in_use[slot] = 0;
        self->consec_errs++;
        if (self->frames_decoded == 0 && (self->dce_outArgs->extendedError & 0x8000) && self->consec_errs >= 3)
            return GST_FLOW_ERROR;
    } else {
        self->consec_errs = 0;
        if (oa32[106] != 0)
            self->slot_in_use[slot] = 0;
    }

    int prev_dec = self->frames_decoded;
    GstFlowReturn ret = duc_emit_outputs(decoder, self, self->dce_outArgs);
    if (self->frames_decoded != prev_dec && self->frames_decoded == 1)
        fprintf(stderr, "[ducati] first frame decoded: ducati_dsp=%.1fms\n", dec_ms);
    if (self->frames_decoded != prev_dec && (self->frames_decoded == 1 || (self->frames_decoded % 30) == 0)) {
        GST_INFO_OBJECT(self, "frame #%d ducati_dsp=%.1fms", self->frames_decoded, dec_ms);
    }
    return ret;
}

static GstFlowReturn duc_finish(GstVideoDecoder *decoder)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)decoder;
    if (!self->codec)
        return GST_FLOW_OK;

    memset(self->dce_status, 0, 596);
    *(int32_t *)self->dce_status = 596;
    p_VIDDEC3_control(self->codec, 4 /* XDM_FLUSH */, self->dce_dyn, self->dce_status);

    for (int tries = 0; tries < DUC_MAX_SLOTS; tries++) {
        memset(self->dce_inBufs, 0, sizeof(DucXdm2BufDesc));
        memset(self->dce_outBufs, 0, sizeof(DucXdm2BufDesc));
        memset(self->dce_inArgs, 0, sizeof(DucIviddec3InArgs));
        self->dce_inArgs->size = sizeof(DucIviddec3InArgs);
        memset(self->dce_outArgs, 0, sizeof(DucIviddec3OutArgs));
        self->dce_outArgs->size = sizeof(DucIviddec3OutArgs);
        int32_t ferr = p_VIDDEC3_process(self->codec, self->dce_inBufs, self->dce_outBufs,
                                         self->dce_inArgs, self->dce_outArgs);
        duc_emit_outputs(decoder, self, self->dce_outArgs);
        if (ferr != 0 || self->dce_outArgs->outputID[0] <= 0)
            break;
    }
    return GST_FLOW_OK;
}

static gboolean duc_src_event(GstVideoDecoder *decoder, GstEvent *event)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)decoder;
    if (GST_EVENT_TYPE(event) == GST_EVENT_QOS) {
        GstQOSType type;
        gdouble proportion;
        GstClockTimeDiff diff;
        GstClockTime timestamp;
        gst_event_parse_qos(event, &type, &proportion, &diff, &timestamp);
        GST_OBJECT_LOCK(decoder);
        if (GST_CLOCK_TIME_IS_VALID(timestamp)) {
            if (diff > 0)
                self->qos_clock_rt = timestamp + (GstClockTime)diff;
            else if ((GstClockTime)(-diff) < timestamp)
                self->qos_clock_rt = timestamp - (GstClockTime)(-diff);
            else
                self->qos_clock_rt = 0;
        } else {
            self->qos_clock_rt = GST_CLOCK_TIME_NONE;
        }
        GST_OBJECT_UNLOCK(decoder);
        /* Forward QoS upstream without chaining to GstVideoDecoder::src_event,
         * which computes earliest_time = timestamp + 2*diff and blanks video
         * for 10+ seconds after a single brief page-load hiccup. */
        return gst_pad_push_event(GST_VIDEO_DECODER_SINK_PAD(decoder), event);
    }
    return GST_VIDEO_DECODER_CLASS(gst_qnx_ducati_h264_dec_parent_class)->src_event(decoder, event);
}

static gboolean duc_flush(GstVideoDecoder *decoder)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)decoder;
    self->qos_clock_rt = GST_CLOCK_TIME_NONE;
    duc_teardown(self);
    return TRUE;
}

static gboolean duc_stop(GstVideoDecoder *decoder)
{
    GstQnxDucatiH264Dec *self = (GstQnxDucatiH264Dec *)decoder;
    self->qos_clock_rt = GST_CLOCK_TIME_NONE;
    duc_neon_stop_worker(self);
    duc_teardown(self);
    if (self->input_state) {
        gst_video_codec_state_unref(self->input_state);
        self->input_state = NULL;
    }
    if (self->output_state) {
        gst_video_codec_state_unref(self->output_state);
        self->output_state = NULL;
    }
    return TRUE;
}

static GstStateChangeReturn duc_change_state(GstElement *element, GstStateChange transition)
{
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        /* Fail NULL->READY cleanly if Ducati syslink is unavailable/wedged so
         * decodebin3 immediately skips qnxducatih264dec and selects avdec_h264. */
        if (duc_ensure_engine() != 0)
            return GST_STATE_CHANGE_FAILURE;
    }
    return GST_ELEMENT_CLASS(gst_qnx_ducati_h264_dec_parent_class)->change_state(element, transition);
}

static void gst_qnx_ducati_h264_dec_init(GstQnxDucatiH264Dec *self)
{
    self->codec = NULL;
    self->out_fmt = GST_VIDEO_FORMAT_BGRx;
    self->qos_clock_rt = GST_CLOCK_TIME_NONE;
    gst_video_decoder_set_packetized(GST_VIDEO_DECODER(self), TRUE);
}

static void gst_qnx_ducati_h264_dec_class_init(GstQnxDucatiH264DecClass *klass)
{
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    GstVideoDecoderClass *vc = GST_VIDEO_DECODER_CLASS(klass);

    gst_element_class_set_static_metadata(
        ec,
        "PlayBook Ducati IVA-HD H.264 Decoder",
        "Codec/Decoder/Video/Hardware",
        "Hardware H.264 video decoder via OMAP4430 Ducati IVA-HD (libdce/libmemmgr) + ARM NEON",
        "BlackBerry Afterlife");
    gst_element_class_add_static_pad_template(ec, &duc_sink_tmpl);
    gst_element_class_add_static_pad_template(ec, &duc_src_tmpl);

    ec->change_state = duc_change_state;
    vc->set_format = duc_set_format;
    vc->handle_frame = duc_handle_frame;
    vc->finish = duc_finish;
    vc->drain = duc_finish;
    vc->flush = duc_flush;
    vc->stop = duc_stop;
    vc->src_event = duc_src_event;
}

gboolean gst_qnx_ducati_register(GstPlugin *plugin)
{
    if (access("/usr/lib/libdce.so.1", R_OK) != 0 ||
        access("/usr/lib/libmemmgr.so.1", R_OK) != 0)
        return TRUE;
    return gst_element_register(plugin, "qnxducatih264dec",
                                GST_RANK_PRIMARY + 10,
                                GST_TYPE_QNX_DUCATI_H264_DEC);
}
