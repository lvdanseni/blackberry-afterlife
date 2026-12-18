/*
 * Clean-room Android 4.3 OMX IL 1.1.2 hardware video decoder plugin
 * (libstagefrighthw.so) backed by BlackBerry PlayBook's native OMAP4430
 * IVA-HD Ducati DSP via /usr/lib/libdce.so.1 (VIDDEC3) and
 * /usr/lib/libmemmgr.so.1 (2D TILER NV12).
 *
 * Exposes five hardware OMX components backed by PlayBook's Ducati firmware:
 *   - OMX.playbook.video.decoder.avc   (video_decoder.avc,   ivahd_h264dec)
 *   - OMX.playbook.video.decoder.mpeg4 (video_decoder.mpeg4, ivahd_mpeg4vdec)
 *   - OMX.playbook.video.decoder.h263  (video_decoder.h263,  ivahd_mpeg4vdec)
 *   - OMX.playbook.video.decoder.mpeg2 (video_decoder.mpeg2, ivahd_mpeg2vdec)
 *   - OMX.playbook.video.decoder.vc1   (video_decoder.vc1,   ivahd_vc1vdec)
 *
 * Outputs tightly packed OMX_COLOR_FormatYUV420Planar (I420) via dual-core ARM
 * NEON NV12->I420 deinterleaving (and 2x anti-aliased half-scaling for >720p)
 * so Android 4.3's SoftwareRenderer takes the zero-conversion
 * HAL_PIXEL_FORMAT_YV12 path on SGX540 and VLC 3.7.1's MediaCodec module works
 * cleanly without PlayBook wsegl-screen.so EGL crashes.
 */

#include <arm_neon.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* ---- Minimal OpenMAX IL 1.1.2 ABI definitions ---- */

typedef uint32_t OMX_U32;
typedef int32_t  OMX_S32;
typedef uint8_t  OMX_U8;
typedef uint32_t OMX_BOOL;
typedef uint32_t OMX_ERRORTYPE;
typedef void    *OMX_HANDLETYPE;
typedef void    *OMX_PTR;
typedef char    *OMX_STRING;

#define OMX_FALSE 0
#define OMX_TRUE  1

#define OMX_ErrorNone                    0x00000000u
#define OMX_ErrorInsufficientResources   0x80001000u
#define OMX_ErrorUndefined               0x80001001u
#define OMX_ErrorInvalidComponentName    0x80001002u
#define OMX_ErrorComponentNotFound       0x80001003u
#define OMX_ErrorBadParameter            0x80001005u
#define OMX_ErrorNotImplemented          0x80001006u
#define OMX_ErrorHardware                0x80001009u
#define OMX_ErrorNoMore                  0x8000100eu
#define OMX_ErrorBadPortIndex            0x8000101bu
#define OMX_ErrorUnsupportedIndex        0x8000101au
#define OMX_ErrorUnsupportedSetting      0x80001019u

#define OMX_StateInvalid                 0u
#define OMX_StateLoaded                  1u
#define OMX_StateIdle                    2u
#define OMX_StateExecuting               3u
#define OMX_StatePause                   4u

#define OMX_CommandStateSet              0u
#define OMX_CommandFlush                 1u
#define OMX_CommandPortDisable           2u
#define OMX_CommandPortEnable            3u

#define OMX_EventCmdComplete             0u
#define OMX_EventError                   1u
#define OMX_EventMark                    2u
#define OMX_EventPortSettingsChanged     3u
#define OMX_EventBufferFlag              4u

#define OMX_DirInput                     0u
#define OMX_DirOutput                    1u

#define OMX_PortDomainAudio              0u
#define OMX_PortDomainVideo              1u

#define OMX_VIDEO_CodingUnused           0u
#define OMX_VIDEO_CodingMPEG2            2u
#define OMX_VIDEO_CodingH263             3u
#define OMX_VIDEO_CodingMPEG4            4u
#define OMX_VIDEO_CodingWMV              5u
#define OMX_VIDEO_CodingAVC              7u

#define OMX_COLOR_FormatUnused           0u
#define OMX_COLOR_FormatYUV420Planar     19u
#define OMX_COLOR_FormatYUV420SemiPlanar 21u

#define OMX_BUFFERFLAG_EOS               0x00000001u
#define OMX_BUFFERFLAG_STARTTIME         0x00000002u
#define OMX_BUFFERFLAG_ENDOFFRAME        0x00000010u
#define OMX_BUFFERFLAG_SYNCFRAME         0x00000020u
#define OMX_BUFFERFLAG_CODECCONFIG       0x00000080u

#define OMX_ALL                          0xFFFFFFFFu

#define OMX_IndexParamAudioInit                     0x01000002u
#define OMX_IndexParamImageInit                     0x01000003u
#define OMX_IndexParamVideoInit                     0x01000004u
#define OMX_IndexParamOtherInit                     0x01000005u
#define OMX_IndexParamStandardComponentRole         0x01000017u
#define OMX_IndexParamPortDefinition                0x02000001u
#define OMX_IndexParamCompBufferSupplier            0x02000002u
#define OMX_IndexParamVideoPortFormat               0x06000001u
#define OMX_IndexParamVideoMpeg2                    0x06000002u
#define OMX_IndexParamVideoH263                     0x06000003u
#define OMX_IndexParamVideoMpeg4                    0x06000004u
#define OMX_IndexParamVideoWmv                      0x06000005u
#define OMX_IndexParamVideoAvc                      0x0600000du
#define OMX_IndexParamVideoProfileLevelCurrent      0x0600000eu
#define OMX_IndexParamVideoProfileLevelQuerySupported 0x0600000fu
#define OMX_IndexConfigCommonOutputCrop             0x0700000fu
#define PB_OMX_IndexEnableAndroidNativeBuffers      0x7F000010u
#define PB_OMX_IndexGetAndroidNativeBufferUsage     0x7F000011u
#define PB_OMX_IndexUseAndroidNativeBuffer          0x7F000012u
#define PB_HAL_PIXEL_FORMAT_RGBA_8888               1u
#define PB_GRALLOC_USAGE_SW_WRITE_OFTEN             0x00000030u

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

struct OMX_BUFFERHEADERTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_U32 nVersion;
    OMX_U32 nPortIndex;
    OMX_PTR pAppPrivate;
    struct OMX_BUFFERHEADERTYPE **bufferHeader;
    const PB_ANativeWindowBuffer *const *nativeBuffer;
} PB_UseAndroidNativeBufferParams;

typedef struct {
    int32_t left, top, right, bottom;
} PB_Rect;

static int pb_gb_lock(const void *handle, int w, int h, void **vaddr) {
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

static int pb_gb_unlock(const void *handle) {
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

#define OMX_VIDEO_AVCProfileBaseline     0x01u
#define OMX_VIDEO_AVCProfileMain         0x02u
#define OMX_VIDEO_AVCProfileHigh         0x08u
#define OMX_VIDEO_AVCLevel41             0x1000u

#define OMX_VIDEO_MPEG4ProfileSimple         0x01u
#define OMX_VIDEO_MPEG4ProfileAdvancedSimple 0x8000u
#define OMX_VIDEO_MPEG4Level5                0x80u

#define OMX_VIDEO_H263ProfileBaseline    0x01u
#define OMX_VIDEO_H263ProfileISWV2       0x10u
#define OMX_VIDEO_H263Level70            0x80u

#define OMX_VIDEO_MPEG2ProfileSimple     0x00u
#define OMX_VIDEO_MPEG2ProfileMain       0x01u
#define OMX_VIDEO_MPEG2ProfileHigh       0x05u
#define OMX_VIDEO_MPEG2LevelHL           0x03u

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
    OMX_U32 eProfile;
    OMX_U32 eLevel;
    OMX_U32 nProfileIndex;
} OMX_VIDEO_PARAM_PROFILELEVELTYPE;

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
    char    *cMIMEType;
    OMX_PTR  pNativeRender;
    OMX_U32  nFrameWidth;
    OMX_U32  nFrameHeight;
    OMX_S32  nStride;
    OMX_U32  nSliceHeight;
    OMX_U32  nBitrate;
    OMX_U32  xFramerate;
    OMX_BOOL bFlagErrorConcealment;
    OMX_U32  eCompressionFormat;
    OMX_U32  eColorFormat;
    OMX_PTR  pNativeWindow;
} OMX_VIDEO_PORTDEFINITIONTYPE;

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
    OMX_VIDEO_PORTDEFINITIONTYPE video;
    OMX_BOOL bBuffersContiguous;
    OMX_U32  nBufferAlignment;
} OMX_PARAM_PORTDEFINITIONTYPE;

typedef struct OMX_BUFFERHEADERTYPE {
    OMX_U32  nSize;
    OMX_U32  nVersion;
    OMX_U8  *pBuffer;
    OMX_U32  nAllocLen;
    OMX_U32  nFilledLen;
    OMX_U32  nOffset;
    OMX_PTR  pAppPrivate;
    OMX_PTR  pPlatformPrivate;
    OMX_PTR  pInputPortPrivate;
    OMX_PTR  pOutputPortPrivate;
    OMX_HANDLETYPE hMarkTargetComponent;
    OMX_PTR  pMarkData;
    OMX_U32  nTickCount;
    int64_t  nTimeStamp;
    OMX_U32  nFlags;
    OMX_U32  nOutputPortIndex;
    OMX_U32  nInputPortIndex;
} OMX_BUFFERHEADERTYPE;

typedef struct {
    OMX_ERRORTYPE (*EventHandler)(OMX_HANDLETYPE, OMX_PTR, OMX_U32, OMX_U32, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*EmptyBufferDone)(OMX_HANDLETYPE, OMX_PTR, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*FillBufferDone)(OMX_HANDLETYPE, OMX_PTR, OMX_BUFFERHEADERTYPE *);
} OMX_CALLBACKTYPE;

typedef struct OMX_COMPONENTTYPE {
    OMX_U32  nSize;
    OMX_U32  nVersion;
    OMX_PTR  pComponentPrivate;
    OMX_PTR  pApplicationPrivate;
    OMX_ERRORTYPE (*GetComponentVersion)(OMX_HANDLETYPE, OMX_STRING, uint32_t *, uint32_t *, uint8_t *);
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
} MemAllocBlock; /* 20 bytes */

typedef struct {
    void   *buf;
    int16_t memType;
    int16_t usageMode;
    union {
        struct { int32_t width, height; } tileMem;
        int32_t bytes;
    } bufSize;
    int32_t accessMask;
} XDM2_SingleBufDesc; /* 20 bytes */

typedef struct {
    int32_t numBufs;
    XDM2_SingleBufDesc descs[16];
} XDM2_BufDesc; /* 324 bytes */

typedef struct {
    int32_t size;
    int32_t numBytes;
    int32_t inputID;
} IVIDDEC3_InArgs; /* 12 bytes */

typedef struct {
    int32_t size;               /* +0x00 = 144 */
    int32_t maxHeight;          /* +0x04 */
    int32_t maxWidth;           /* +0x08 */
    int32_t maxFrameRate;       /* +0x0c = 30000 */
    int32_t maxBitRate;         /* +0x10 = 10000000 */
    int32_t dataEndianness;     /* +0x14 = 1 */
    int32_t forceChromaFormat;  /* +0x18 = 9 (YUV420SP) */
    int32_t operatingMode;      /* +0x1c = 0 */
    int32_t displayDelay;       /* +0x20 = -1 */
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
    int32_t presetLevelIdc;     /* +0x6c = 12 (Level 4.1) */
    int32_t presetProfileIdc;   /* +0x70 = 0 */
    int32_t detectCabacAlignErr;/* +0x74 = 0 */
    int32_t pad2[6];            /* +0x78..0x8f */
} IH264VDEC_Params;

typedef struct {
    int32_t size;          /* +0x00 = 80 */
    int32_t decodeHeader;  /* +0x04 = 0 */
    int32_t displayWidth;  /* +0x08 = 0 */
    int32_t frameSkipMode; /* +0x0c = 0 */
    int32_t newFrameFlag;  /* +0x10 = 1 */
    int32_t pad[15];       /* +0x14..0x4f */
} IH264VDEC_DynamicParams;

typedef struct {
    int32_t size;          /* +0x00 = 684 */
    int32_t extendedError; /* +0x04 */
    int32_t bytesConsumed; /* +0x08 */
    int32_t outputID[20];  /* +0x0c..0x5b */
    int32_t rest[148];     /* +0x5c..0x2ab */
} IVIDDEC3_OutArgs;

/* ---- Logging helper ---- */

static void omx_log(const char *fmt, ...) {
    FILE *f = fopen("/var/bb10rt/logs/slog2.log", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(f, "[%d:pb_omx_dce] ", (int)getpid());
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    va_end(ap);
    fclose(f);
}

/* ---- Global DCE / MemMgr loader (single persistent Engine_open) ---- */

static pthread_mutex_t g_dce_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_dce_loaded = 0;
static void *g_dce_engine = NULL;

static void   *(*p_Engine_open)(char *, void *, int *) = NULL;
static void    (*p_Engine_close)(void *) = NULL;
static void   *(*p_dce_alloc)(int) = NULL;
static void    (*p_dce_free)(void *) = NULL;
static void   *(*p_VIDDEC3_create)(void *, char *, void *) = NULL;
static int32_t (*p_VIDDEC3_control)(void *, int, void *, void *) = NULL;
static int32_t (*p_VIDDEC3_process)(void *, void *, void *, void *, void *) = NULL;
static void    (*p_VIDDEC3_delete)(void *) = NULL;

static void    *(*p_MemMgr_Alloc)(MemAllocBlock *, int) = NULL;
static int      (*p_MemMgr_Free)(void *) = NULL;
static uint32_t (*p_TilerMem_VirtToPhys)(void *) = NULL;

static int ensure_dce_engine(void) {
    pthread_mutex_lock(&g_dce_lock);
    if (!g_dce_loaded) {
        void *hdce = dlopen("/usr/lib/libdce.so.1", RTLD_NOW | RTLD_LOCAL);
        void *hmem = dlopen("/usr/lib/libmemmgr.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!hdce || !hmem) {
            omx_log("dlopen libdce/libmemmgr failed: %s", dlerror() ? dlerror() : "null");
            pthread_mutex_unlock(&g_dce_lock);
            return -1;
        }
        p_Engine_open     = dlsym(hdce, "Engine_open");
        p_Engine_close    = dlsym(hdce, "Engine_close");
        p_dce_alloc       = dlsym(hdce, "dce_alloc");
        p_dce_free        = dlsym(hdce, "dce_free");
        p_VIDDEC3_create  = dlsym(hdce, "VIDDEC3_create");
        p_VIDDEC3_control = dlsym(hdce, "VIDDEC3_control");
        p_VIDDEC3_process = dlsym(hdce, "VIDDEC3_process");
        p_VIDDEC3_delete  = dlsym(hdce, "VIDDEC3_delete");

        p_MemMgr_Alloc        = dlsym(hmem, "MemMgr_Alloc");
        p_MemMgr_Free         = dlsym(hmem, "MemMgr_Free");
        p_TilerMem_VirtToPhys = dlsym(hmem, "TilerMem_VirtToPhys");
        g_dce_loaded = (p_Engine_open && p_dce_alloc && p_dce_free &&
                        p_VIDDEC3_create && p_VIDDEC3_control &&
                        p_VIDDEC3_process && p_VIDDEC3_delete &&
                        p_MemMgr_Alloc && p_MemMgr_Free && p_TilerMem_VirtToPhys) ? 1 : -1;
    }
    if (g_dce_loaded == 1 && !g_dce_engine) {
        int ec = 0;
        g_dce_engine = p_Engine_open("ivahd_vidsvr", NULL, &ec);
        omx_log("Engine_open(ivahd_vidsvr) -> %p ec=%d", g_dce_engine, ec);
    }
    int ok = (g_dce_loaded == 1 && g_dce_engine != NULL) ? 0 : -1;
    pthread_mutex_unlock(&g_dce_lock);
    return ok;
}

static int reopen_dce_engine(void) {
    pthread_mutex_lock(&g_dce_lock);
    if (g_dce_loaded != 1) {
        pthread_mutex_unlock(&g_dce_lock);
        return -1;
    }
    if (g_dce_engine && p_Engine_close) {
        p_Engine_close(g_dce_engine);
    }
    g_dce_engine = NULL;
    int ec = 0;
    g_dce_engine = p_Engine_open("ivahd_vidsvr", NULL, &ec);
    omx_log("Engine_open(ivahd_vidsvr, reopen) -> %p ec=%d", g_dce_engine, ec);
    int ok = (g_dce_engine != NULL) ? 0 : -1;
    pthread_mutex_unlock(&g_dce_lock);
    return ok;
}

static int16_t phys_to_memtype(uint32_t p) {
    if (p >= 0x60000000u && p < 0x68000000u) return 1; /* TILED8 */
    if (p >= 0x68000000u && p < 0x70000000u) return 2; /* TILED16 */
    if (p >= 0x70000000u && p < 0x78000000u) return 3; /* TILED32 */
    return 0;
}

/* ---- Fast Dual-Core ARM NEON NV12 (4096-stride TILER) -> Packed I420 ---- */

static void copy_tiler_nv12_to_i420_slice(
    const uint8_t *srcY, const uint8_t *srcUV,
    int ox, int oy, int w, int h,
    uint8_t *dstI420, int dstStride, int dstSliceH,
    int r0, int r1)
{
    (void)h;
    uint8_t *dstY = dstI420;
    uint8_t *dstU = dstI420 + dstStride * dstSliceH;
    uint8_t *dstV = dstU + (dstStride / 2) * (dstSliceH / 2);

    /* Copy Y plane rows [r0 .. r1) */
    for (int r = r0; r < r1; r++) {
        memcpy(dstY + r * dstStride, srcY + (oy + r) * 4096 + ox, (size_t)w);
    }

    /* Deinterleave UV -> U and V planes using ARM NEON vld2q_u8 */
    int cw = w / 2;
    int uvDstStride = dstStride / 2;
    for (int r = r0 / 2; r < r1 / 2; r++) {
        const uint8_t *s = srcUV + ((oy / 2) + r) * 4096 + ox;
        uint8_t *du = dstU + r * uvDstStride;
        uint8_t *dv = dstV + r * uvDstStride;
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
}

/*
 * Fast 2x anti-aliased NEON decimation (e.g. 1920x1080 -> 960x540 for PlayBook's
 * 1024x600 display): reads half the uncached 2D TILER rows, horizontally averages
 * adjacent luma/chroma samples via vhaddq_u8, and cuts output RAM/SoftwareRenderer
 * bandwidth by 4x while preserving exact 16:9 aspect ratio.
 */
static void copy_tiler_nv12_to_i420_half_slice(
    const uint8_t *srcY, const uint8_t *srcUV,
    int ox, int oy, int outW, int outH,
    uint8_t *dstI420, int dstStride, int dstSliceH,
    int r0, int r1)
{
    (void)outH;
    uint8_t *dstY = dstI420;
    uint8_t *dstU = dstI420 + dstStride * dstSliceH;
    uint8_t *dstV = dstU + (dstStride / 2) * (dstSliceH / 2);

    for (int r = r0; r < r1; r++) {
        const uint8_t *s = srcY + (oy + r * 2) * 4096 + ox;
        uint8_t *d = dstY + r * dstStride;
        int x = 0;
        for (; x + 16 <= outW; x += 16) {
            uint8x16x2_t y = vld2q_u8(s + x * 2);
            vst1q_u8(d + x, vhaddq_u8(y.val[0], y.val[1]));
        }
        for (; x < outW; x++) {
            d[x] = (uint8_t)(((unsigned)s[x * 2] + (unsigned)s[x * 2 + 1]) >> 1);
        }
    }

    int cw = outW / 2;
    int uvDstStride = dstStride / 2;
    for (int r = r0 / 2; r < r1 / 2; r++) {
        const uint8_t *s = srcUV + ((oy / 2) + r * 2) * 4096 + ox;
        uint8_t *du = dstU + r * uvDstStride;
        uint8_t *dv = dstV + r * uvDstStride;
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

static inline uint8_t pb_clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline void neon_uv8_offsets(
    uint8x8_t u, uint8x8_t v,
    int16x8_t *r_off, int16x8_t *g_off, int16x8_t *b_off)
{
    int16x8_t u16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(u)), vdupq_n_s16(128));
    int16x8_t v16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v)), vdupq_n_s16(128));
    *r_off = vshrq_n_s16(vmulq_n_s16(v16, 90), 6);
    *g_off = vshrq_n_s16(vaddq_s16(vmulq_n_s16(u16, -22), vmulq_n_s16(v16, -46)), 6);
    *b_off = vshrq_n_s16(vmulq_n_s16(u16, 113), 6);
}

static inline void neon_y8_add_store_bgra8(
    uint8x8_t y, int16x8_t r_off, int16x8_t g_off, int16x8_t b_off,
    uint8x8_t alpha, uint8_t *dst)
{
    int16x8_t y16 = vreinterpretq_s16_u16(vmovl_u8(y));
    uint8x8x4_t rgba;
    rgba.val[0] = vqmovun_s16(vaddq_s16(y16, r_off));
    rgba.val[1] = vqmovun_s16(vaddq_s16(y16, g_off));
    rgba.val[2] = vqmovun_s16(vaddq_s16(y16, b_off));
    rgba.val[3] = alpha;
    vst4_u8(dst, rgba);
}

static inline void neon_yuv8_to_bgra8(uint8x8_t y, uint8x8_t u, uint8x8_t v, uint8_t *dst) {
    int16x8_t r_off, g_off, b_off;
    neon_uv8_offsets(u, v, &r_off, &g_off, &b_off);
    neon_y8_add_store_bgra8(y, r_off, g_off, b_off, vdup_n_u8(255), dst);
}

static void copy_tiler_nv12_to_bgra_slice(
    const uint8_t *srcY, const uint8_t *srcUV,
    int ox, int oy, int outW, int outH, int half,
    uint8_t *dstBgra, int dstPixelStride,
    int r0, int r1)
{
    (void)outH;
    int dstRowBytes = dstPixelStride * 4;
    const uint8x8_t alpha = vdup_n_u8(255);
    int r = r0;

    /* Fast paired-row loop: reads each uncached 2D TILER UV row once for two output rows */
    if ((r & 1) == 0) {
        for (; r + 1 < r1; r += 2) {
            int sy0 = half ? (oy + r * 2) : (oy + r);
            int sy1 = half ? (oy + (r + 1) * 2) : (oy + r + 1);
            int suv = half ? ((oy / 2) + r) : ((oy / 2) + (r / 2));
            const uint8_t *yp0 = srcY + sy0 * 4096 + ox;
            const uint8_t *yp1 = srcY + sy1 * 4096 + ox;
            const uint8_t *uvp = srcUV + suv * 4096 + ox;
            uint8_t *dp0 = dstBgra + r * dstRowBytes;
            uint8_t *dp1 = dp0 + dstRowBytes;
            int x = 0;
            if (!half) {
                for (; x + 16 <= outW; x += 16) {
                    uint8x8x2_t uv8 = vld2_u8(uvp + x);
                    uint8x8x2_t u_dup = vzip_u8(uv8.val[0], uv8.val[0]);
                    uint8x8x2_t v_dup = vzip_u8(uv8.val[1], uv8.val[1]);
                    int16x8_t r0o, g0o, b0o, r1o, g1o, b1o;
                    neon_uv8_offsets(u_dup.val[0], v_dup.val[0], &r0o, &g0o, &b0o);
                    neon_uv8_offsets(u_dup.val[1], v_dup.val[1], &r1o, &g1o, &b1o);

                    uint8x16_t y0 = vld1q_u8(yp0 + x);
                    neon_y8_add_store_bgra8(vget_low_u8(y0),  r0o, g0o, b0o, alpha, dp0);
                    neon_y8_add_store_bgra8(vget_high_u8(y0), r1o, g1o, b1o, alpha, dp0 + 32);

                    uint8x16_t y1 = vld1q_u8(yp1 + x);
                    neon_y8_add_store_bgra8(vget_low_u8(y1),  r0o, g0o, b0o, alpha, dp1);
                    neon_y8_add_store_bgra8(vget_high_u8(y1), r1o, g1o, b1o, alpha, dp1 + 32);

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
                    dp0[0] = pb_clamp_u8(y0a + ro); dp0[1] = pb_clamp_u8(y0a + go); dp0[2] = pb_clamp_u8(y0a + bo); dp0[3] = 255;
                    dp1[0] = pb_clamp_u8(y1a + ro); dp1[1] = pb_clamp_u8(y1a + go); dp1[2] = pb_clamp_u8(y1a + bo); dp1[3] = 255;
                    if (x + 1 < outW) {
                        int y0b = (int)yp0[x + 1], y1b = (int)yp1[x + 1];
                        dp0[4] = pb_clamp_u8(y0b + ro); dp0[5] = pb_clamp_u8(y0b + go); dp0[6] = pb_clamp_u8(y0b + bo); dp0[7] = 255;
                        dp1[4] = pb_clamp_u8(y1b + ro); dp1[5] = pb_clamp_u8(y1b + go); dp1[6] = pb_clamp_u8(y1b + bo); dp1[7] = 255;
                    }
                    dp0 += 8; dp1 += 8;
                }
            } else {
                for (; x + 16 <= outW; x += 16) {
                    uint8x8x4_t uv_quad = vld4_u8(uvp + x * 2);
                    uint8x8_t u8 = vhadd_u8(uv_quad.val[0], uv_quad.val[2]);
                    uint8x8_t v8 = vhadd_u8(uv_quad.val[1], uv_quad.val[3]);
                    uint8x8x2_t u_dup = vzip_u8(u8, u8);
                    uint8x8x2_t v_dup = vzip_u8(v8, v8);
                    int16x8_t r0o, g0o, b0o, r1o, g1o, b1o;
                    neon_uv8_offsets(u_dup.val[0], v_dup.val[0], &r0o, &g0o, &b0o);
                    neon_uv8_offsets(u_dup.val[1], v_dup.val[1], &r1o, &g1o, &b1o);

                    uint8x16x2_t y0p = vld2q_u8(yp0 + x * 2);
                    uint8x16_t y0 = vhaddq_u8(y0p.val[0], y0p.val[1]);
                    neon_y8_add_store_bgra8(vget_low_u8(y0),  r0o, g0o, b0o, alpha, dp0);
                    neon_y8_add_store_bgra8(vget_high_u8(y0), r1o, g1o, b1o, alpha, dp0 + 32);

                    uint8x16x2_t y1p = vld2q_u8(yp1 + x * 2);
                    uint8x16_t y1 = vhaddq_u8(y1p.val[0], y1p.val[1]);
                    neon_y8_add_store_bgra8(vget_low_u8(y1),  r0o, g0o, b0o, alpha, dp1);
                    neon_y8_add_store_bgra8(vget_high_u8(y1), r1o, g1o, b1o, alpha, dp1 + 32);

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
                    dp0[0] = pb_clamp_u8(y0a + ro); dp0[1] = pb_clamp_u8(y0a + go); dp0[2] = pb_clamp_u8(y0a + bo); dp0[3] = 255;
                    dp1[0] = pb_clamp_u8(y1a + ro); dp1[1] = pb_clamp_u8(y1a + go); dp1[2] = pb_clamp_u8(y1a + bo); dp1[3] = 255;
                    if (x + 1 < outW) {
                        int y0b = ((int)yp0[sx + 2] + (int)yp0[sx + 3]) >> 1;
                        int y1b = ((int)yp1[sx + 2] + (int)yp1[sx + 3]) >> 1;
                        dp0[4] = pb_clamp_u8(y0b + ro); dp0[5] = pb_clamp_u8(y0b + go); dp0[6] = pb_clamp_u8(y0b + bo); dp0[7] = 255;
                        dp1[4] = pb_clamp_u8(y1b + ro); dp1[5] = pb_clamp_u8(y1b + go); dp1[6] = pb_clamp_u8(y1b + bo); dp1[7] = 255;
                    }
                    dp0 += 8; dp1 += 8;
                }
            }
        }
    }

    for (; r < r1; r++) {
        int sy_row = half ? (oy + r * 2) : (oy + r);
        int suv_row = half ? ((oy / 2) + (r & ~1)) : ((oy / 2) + (r / 2));
        const uint8_t *yp = srcY + sy_row * 4096 + ox;
        const uint8_t *uvp = srcUV + suv_row * 4096 + ox;
        uint8_t *dp = dstBgra + r * dstRowBytes;
        int x = 0;
        if (!half) {
            for (; x + 16 <= outW; x += 16) {
                uint8x16_t y16 = vld1q_u8(yp + x);
                uint8x8x2_t uv8 = vld2_u8(uvp + x);
                uint8x8x2_t u_dup = vzip_u8(uv8.val[0], uv8.val[0]);
                uint8x8x2_t v_dup = vzip_u8(uv8.val[1], uv8.val[1]);
                neon_yuv8_to_bgra8(vget_low_u8(y16), u_dup.val[0], v_dup.val[0], dp);
                neon_yuv8_to_bgra8(vget_high_u8(y16), u_dup.val[1], v_dup.val[1], dp + 32);
                dp += 64;
            }
            for (; x < outW; x += 2) {
                int u = (int)uvp[x] - 128;
                int v = (int)uvp[x + 1] - 128;
                int r_off = (359 * v) >> 8;
                int g_off = (-88 * u - 183 * v) >> 8;
                int b_off = (454 * u) >> 8;

                int y0 = (int)yp[x];
                dp[0] = pb_clamp_u8(y0 + r_off);
                dp[1] = pb_clamp_u8(y0 + g_off);
                dp[2] = pb_clamp_u8(y0 + b_off);
                dp[3] = 255;

                if (x + 1 < outW) {
                    int y1 = (int)yp[x + 1];
                    dp[4] = pb_clamp_u8(y1 + r_off);
                    dp[5] = pb_clamp_u8(y1 + g_off);
                    dp[6] = pb_clamp_u8(y1 + b_off);
                    dp[7] = 255;
                }
                dp += 8;
            }
        } else {
            for (; x + 16 <= outW; x += 16) {
                uint8x16x2_t y_pair = vld2q_u8(yp + x * 2);
                uint8x16_t y16 = vhaddq_u8(y_pair.val[0], y_pair.val[1]);
                uint8x8x4_t uv_quad = vld4_u8(uvp + x * 2);
                uint8x8_t u8 = vhadd_u8(uv_quad.val[0], uv_quad.val[2]);
                uint8x8_t v8 = vhadd_u8(uv_quad.val[1], uv_quad.val[3]);
                uint8x8x2_t u_dup = vzip_u8(u8, u8);
                uint8x8x2_t v_dup = vzip_u8(v8, v8);
                neon_yuv8_to_bgra8(vget_low_u8(y16), u_dup.val[0], v_dup.val[0], dp);
                neon_yuv8_to_bgra8(vget_high_u8(y16), u_dup.val[1], v_dup.val[1], dp + 32);
                dp += 64;
            }
            for (; x < outW; x += 2) {
                int sx = x * 2;
                int u = (int)uvp[sx] - 128;
                int v = (int)uvp[sx + 1] - 128;
                int r_off = (359 * v) >> 8;
                int g_off = (-88 * u - 183 * v) >> 8;
                int b_off = (454 * u) >> 8;

                int y0 = ((int)yp[sx] + (int)yp[sx + 1]) >> 1;
                dp[0] = pb_clamp_u8(y0 + r_off);
                dp[1] = pb_clamp_u8(y0 + g_off);
                dp[2] = pb_clamp_u8(y0 + b_off);
                dp[3] = 255;

                if (x + 1 < outW) {
                    int y1 = ((int)yp[sx + 2] + (int)yp[sx + 3]) >> 1;
                    dp[4] = pb_clamp_u8(y1 + r_off);
                    dp[5] = pb_clamp_u8(y1 + g_off);
                    dp[6] = pb_clamp_u8(y1 + b_off);
                    dp[7] = 255;
                }
                dp += 8;
            }
        }
    }
}

/* ---- Component state & queues ---- */

#define MAX_OMX_BUFS   16
#define MAX_Q          32
#define MAX_TILER_SLOTS 20
#define MAX_CSD_SIZE   8192

typedef struct {
    OMX_BUFFERHEADERTYPE *items[MAX_Q];
    int head, tail, count;
} BufQueue;

static void q_push(BufQueue *q, OMX_BUFFERHEADERTYPE *b) {
    if (q->count >= MAX_Q) return;
    q->items[q->tail] = b;
    q->tail = (q->tail + 1) % MAX_Q;
    q->count++;
}

static OMX_BUFFERHEADERTYPE *q_pop(BufQueue *q) {
    if (q->count <= 0) return NULL;
    OMX_BUFFERHEADERTYPE *b = q->items[q->head];
    q->head = (q->head + 1) % MAX_Q;
    q->count--;
    return b;
}

static void q_remove(BufQueue *q, OMX_BUFFERHEADERTYPE *target) {
    int n = q->count;
    for (int i = 0; i < n; i++) {
        OMX_BUFFERHEADERTYPE *b = q_pop(q);
        if (b != target) q_push(q, b);
    }
}

typedef struct {
    int slot;        /* 0..MAX_TILER_SLOTS-1 */
    int64_t pts;
    int ox, oy, cw, ch;
    int half_scale;  /* 1 = 2x decimate (e.g. 1920x1080 -> 960x540) */
    int eos;
} ReadyFrame;

typedef struct {
    ReadyFrame items[MAX_Q];
    int head, tail, count;
} ReadyQueue;

static void rq_push(ReadyQueue *q, ReadyFrame rf) {
    if (q->count >= MAX_Q) return;
    q->items[q->tail] = rf;
    q->tail = (q->tail + 1) % MAX_Q;
    q->count++;
}

static int rq_pop(ReadyQueue *q, ReadyFrame *out) {
    if (q->count <= 0) return 0;
    *out = q->items[q->head];
    q->head = (q->head + 1) % MAX_Q;
    q->count--;
    return 1;
}

typedef enum {
    PB_CODEC_AVC = 0,
    PB_CODEC_MPEG4 = 1,
    PB_CODEC_H263 = 2,
    PB_CODEC_MPEG2 = 3,
    PB_CODEC_VC1 = 4,
    PB_CODEC_COUNT = 5
} PbCodecKind;

typedef struct {
    PbCodecKind kind;
    const char *omx_name;
    const char *omx_role;
    const char *dce_name;
    OMX_U32     omx_coding;
    int         params_size;
    int         dyn_size;
    int         status_size;
    int         default_delay;
} PbCodecInfo;

static const PbCodecInfo g_codecs[PB_CODEC_COUNT] = {
    { PB_CODEC_AVC,   "OMX.playbook.video.decoder.avc",   "video_decoder.avc",   "ivahd_h264dec",   OMX_VIDEO_CodingAVC,   (int)sizeof(IH264VDEC_Params), (int)sizeof(IH264VDEC_DynamicParams), 596, 2 },
    { PB_CODEC_MPEG4, "OMX.playbook.video.decoder.mpeg4", "video_decoder.mpeg4", "ivahd_mpeg4vdec", OMX_VIDEO_CodingMPEG4, 72,                            48,                                   548, 1 },
    { PB_CODEC_H263,  "OMX.playbook.video.decoder.h263",  "video_decoder.h263",  "ivahd_mpeg4vdec", OMX_VIDEO_CodingH263,  72,                            48,                                   548, 0 },
    { PB_CODEC_MPEG2, "OMX.playbook.video.decoder.mpeg2", "video_decoder.mpeg2", "ivahd_mpeg2vdec", OMX_VIDEO_CodingMPEG2, 72,                            48,                                   548, 1 },
    { PB_CODEC_VC1,   "OMX.playbook.video.decoder.vc1",   "video_decoder.vc1",   "ivahd_vc1vdec",   OMX_VIDEO_CodingWMV,   72,                            48,                                   548, 1 },
};

static const PbCodecInfo *find_codec_by_name(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < PB_CODEC_COUNT; i++) {
        if (strcmp(name, g_codecs[i].omx_name) == 0) return &g_codecs[i];
    }
    return NULL;
}

typedef struct {
    OMX_COMPONENTTYPE comp; /* MUST be first */
    const PbCodecInfo *ci;

    OMX_CALLBACKTYPE cbs;
    OMX_PTR appData;

    pthread_mutex_t lock;
    pthread_cond_t  cond;
    pthread_t       worker;
    pthread_t       out_worker;
    pthread_t       copy_helper;
    int             worker_started;
    int             out_worker_started;
    int             copy_helper_started;
    int             stopping;
    int             copy_busy;
    int             in_cb_busy;

    /* Persistent 2nd-core TILER->I420 NEON slice job */
    pthread_mutex_t cjob_lock;
    pthread_cond_t  cjob_cond;
    int             cjob_ready;
    int             cjob_done;
    int             cjob_stop;
    const uint8_t  *cjob_srcY;
    const uint8_t  *cjob_srcUV;
    uint8_t        *cjob_dst;
    int             cjob_ox, cjob_oy, cjob_w, cjob_h, cjob_stride, cjob_sliceH, cjob_r0, cjob_r1, cjob_half, cjob_bgra;
    int             native_buffers;

    OMX_U32 state;
    OMX_U32 target_state;
    int     state_pending;
    int     flush_port_mask; /* bit 0 = port 0, bit 1 = port 1 */
    int     disable_port_mask;
    int     enable_port_mask;

    OMX_PARAM_PORTDEFINITIONTYPE port[2];
    OMX_BUFFERHEADERTYPE *port_bufs[2][MAX_OMX_BUFS];
    int     port_buf_owned[2][MAX_OMX_BUFS];
    int     port_buf_count[2];

    BufQueue   in_q;
    BufQueue   out_q;
    ReadyQueue ready_q;

    /* CSD (SPS/PPS / VOL / SEQ / VC-1 RCV or Annex-E) accumulation */
    uint8_t csd[MAX_CSD_SIZE];
    int     csd_len;
    int     need_csd;
    int     vc1_is_ap; /* 1 = VC-1 Advanced Profile (00 00 01 0f), 0 = WMV3/SMP (RCV v2) */

    /* Active Ducati IVA-HD VIDDEC3 session */
    void *codec;
    int   codec_w, codec_h;
    int   pad_w, pad_h;
    IH264VDEC_Params        *dce_params;
    IH264VDEC_DynamicParams *dce_dyn;
    uint8_t                 *dce_status;
    XDM2_BufDesc            *dce_inBufs;
    XDM2_BufDesc            *dce_outBufs;
    IVIDDEC3_InArgs         *dce_inArgs;
    IVIDDEC3_OutArgs        *dce_outArgs;

    uint8_t  *tiler_in_virt;
    uint32_t  tiler_in_phys;
    uint32_t  tiler_in_size;

    uint8_t  *tiler_y_virt[MAX_TILER_SLOTS];
    uint8_t  *tiler_uv_virt[MAX_TILER_SLOTS];
    uint32_t  tiler_y_phys[MAX_TILER_SLOTS];
    uint32_t  tiler_uv_phys[MAX_TILER_SLOTS];
    int       num_slots;
    int       slot_in_use[MAX_TILER_SLOTS];     /* bit 0 = held by codec, bit 1 = in ready_q */
    int64_t   slot_pts[MAX_TILER_SLOTS];

    int       port1_reconfig_sent;
    int       frames_fed;
    int       frames_decoded;
    int       err_log_cnt;
    int       first_out_logged;
    int       consec_fatal_errs;
    double    first_frame_ms;
    double    last_frame_ms;
    double    total_dec_ms;
    double    total_copy_ms;
} PbAvcDec;

static void dce_teardown_codec(PbAvcDec *d) {
    if (d->codec) {
        p_VIDDEC3_delete(d->codec);
        d->codec = NULL;
    }
    for (int i = 0; i < MAX_TILER_SLOTS; i++) {
        if (d->tiler_y_virt[i]) {
            p_MemMgr_Free(d->tiler_y_virt[i]);
            d->tiler_y_virt[i] = NULL;
            d->tiler_uv_virt[i] = NULL;
            d->tiler_y_phys[i] = 0;
            d->tiler_uv_phys[i] = 0;
        }
        d->slot_in_use[i] = 0;
        d->slot_pts[i] = 0;
    }
    if (d->tiler_in_virt) {
        p_MemMgr_Free(d->tiler_in_virt);
        d->tiler_in_virt = NULL;
        d->tiler_in_phys = 0;
        d->tiler_in_size = 0;
    }
    if (d->dce_params)  { p_dce_free(d->dce_params);  d->dce_params = NULL; }
    if (d->dce_dyn)     { p_dce_free(d->dce_dyn);     d->dce_dyn = NULL; }
    if (d->dce_status)  { p_dce_free(d->dce_status);  d->dce_status = NULL; }
    if (d->dce_inBufs)  { p_dce_free(d->dce_inBufs);  d->dce_inBufs = NULL; }
    if (d->dce_outBufs) { p_dce_free(d->dce_outBufs); d->dce_outBufs = NULL; }
    if (d->dce_inArgs)  { p_dce_free(d->dce_inArgs);  d->dce_inArgs = NULL; }
    if (d->dce_outArgs) { p_dce_free(d->dce_outArgs); d->dce_outArgs = NULL; }
    d->codec_w = 0;
    d->codec_h = 0;
    d->pad_w = 0;
    d->pad_h = 0;
}

/* ---- Minimal H.264 SPS RBSP / Exp-Golomb parser ---- */

typedef struct {
    int valid;
    int profile_idc;
    int level_idc;
    int max_num_ref_frames;
    int width;
    int height;
} H264SpsInfo;

typedef struct {
    const uint8_t *data;
    int bit_len;
    int pos;
} BitReader;

static uint32_t br_u(BitReader *br, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (br->pos >= br->bit_len) return v;
        v = (v << 1) | ((br->data[br->pos >> 3] >> (7 - (br->pos & 7))) & 1u);
        br->pos++;
    }
    return v;
}

static uint32_t br_ue(BitReader *br) {
    int zeros = 0;
    while (br->pos < br->bit_len && br_u(br, 1) == 0) {
        zeros++;
        if (zeros > 30) return 0;
    }
    if (zeros == 0) return 0;
    return ((1u << zeros) - 1u) + br_u(br, zeros);
}

static int32_t br_se(BitReader *br) {
    uint32_t v = br_ue(br);
    return (v & 1u) ? (int32_t)((v + 1u) >> 1) : -(int32_t)(v >> 1);
}

static void br_skip_scaling_list(BitReader *br, int size) {
    int last_scale = 8, next_scale = 8;
    for (int j = 0; j < size; j++) {
        if (next_scale != 0) {
            int delta = br_se(br);
            next_scale = (last_scale + delta + 256) % 256;
        }
        last_scale = (next_scale == 0) ? last_scale : next_scale;
    }
}

static int parse_h264_sps(const uint8_t *buf, uint32_t len, H264SpsInfo *out) {
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i + 7 < len; i++) {
        if (buf[i] != 0 || buf[i + 1] != 0) continue;
        uint32_t nal = 0;
        if (buf[i + 2] == 1) nal = i + 3;
        else if (buf[i + 2] == 0 && buf[i + 3] == 1) nal = i + 4;
        if (nal == 0 || nal + 4 >= len) continue;
        if ((buf[nal] & 0x1fu) != 7u) continue;

        /* Find end of this NAL unit */
        uint32_t end = len;
        for (uint32_t j = nal + 1; j + 2 < len; j++) {
            if (buf[j] == 0 && buf[j + 1] == 0 && (buf[j + 2] == 1 || (j + 3 < len && buf[j + 2] == 0 && buf[j + 3] == 1))) {
                end = j;
                break;
            }
        }

        /* Strip emulation prevention 00 00 03 -> 00 00 into RBSP */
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

        BitReader br;
        br.data = rbsp;
        br.bit_len = rlen * 8;
        br.pos = 24; /* after profile_idc, constraint_flags, level_idc */

        (void)br_ue(&br); /* seq_parameter_set_id */
        int chroma_format_idc = 1;
        int p = out->profile_idc;
        if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 ||
            p == 83 || p == 86 || p == 118 || p == 128 || p == 138 || p == 139 || p == 134) {
            chroma_format_idc = (int)br_ue(&br);
            if (chroma_format_idc == 3) (void)br_u(&br, 1);
            (void)br_ue(&br); /* bit_depth_luma_minus8 */
            (void)br_ue(&br); /* bit_depth_chroma_minus8 */
            (void)br_u(&br, 1); /* qpprime_y_zero_transform_bypass_flag */
            if (br_u(&br, 1)) { /* seq_scaling_matrix_present_flag */
                int cnt = (chroma_format_idc != 3) ? 8 : 12;
                for (int k = 0; k < cnt; k++) {
                    if (br_u(&br, 1)) br_skip_scaling_list(&br, k < 6 ? 16 : 64);
                }
            }
        }
        (void)br_ue(&br); /* log2_max_frame_num_minus4 */
        uint32_t poc_type = br_ue(&br);
        if (poc_type == 0) {
            (void)br_ue(&br);
        } else if (poc_type == 1) {
            (void)br_u(&br, 1);
            (void)br_se(&br);
            (void)br_se(&br);
            uint32_t n = br_ue(&br);
            for (uint32_t k = 0; k < n && k < 256; k++) (void)br_se(&br);
        }
        out->max_num_ref_frames = (int)br_ue(&br);
        (void)br_u(&br, 1); /* gaps_in_frame_num_value_allowed_flag */
        uint32_t pic_w_mbs = br_ue(&br) + 1u;
        uint32_t pic_h_map = br_ue(&br) + 1u;
        uint32_t frame_mbs_only = br_u(&br, 1);
        if (!frame_mbs_only) (void)br_u(&br, 1);
        (void)br_u(&br, 1); /* direct_8x8_inference_flag */
        uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
        if (br_u(&br, 1)) { /* frame_cropping_flag */
            cl = br_ue(&br);
            cr = br_ue(&br);
            ct = br_ue(&br);
            cb = br_ue(&br);
        }
        uint32_t sub_x = (chroma_format_idc == 1 || chroma_format_idc == 2) ? 2u : 1u;
        uint32_t sub_y = (chroma_format_idc == 1) ? 2u : 1u;
        uint32_t crop_x = sub_x;
        uint32_t crop_y = sub_y * (2u - frame_mbs_only);
        int w = (int)(pic_w_mbs * 16u - crop_x * (cl + cr));
        int h = (int)((2u - frame_mbs_only) * pic_h_map * 16u - crop_y * (ct + cb));
        if (w >= 16 && w <= 4096 && h >= 16 && h <= 2304) {
            out->width = w;
            out->height = h;
            out->valid = 1;
            return 1;
        }
    }
    return 0;
}

static int parse_mpeg4_vol(const uint8_t *buf, uint32_t len, int *out_w, int *out_h) {
    for (uint32_t i = 0; i + 12 < len; i++) {
        if (buf[i] != 0 || buf[i + 1] != 0 || buf[i + 2] != 1) continue;
        if ((buf[i + 3] & 0xf0u) != 0x20u) continue;
        BitReader br;
        br.data = buf + i + 4;
        br.bit_len = (int)((len - (i + 4)) * 8u);
        br.pos = 0;
        (void)br_u(&br, 1); /* random_accessible_vol */
        (void)br_u(&br, 8); /* video_object_type_indication */
        if (br_u(&br, 1)) (void)br_u(&br, 7); /* verid + priority */
        if (br_u(&br, 4) == 0xfu) (void)br_u(&br, 16); /* extended PAR */
        if (br_u(&br, 1)) { /* vol_control_parameters */
            (void)br_u(&br, 3); /* chroma_format + low_delay */
            if (br_u(&br, 1)) { /* vbv_parameters (79 bits) */
                (void)br_u(&br, 31);
                (void)br_u(&br, 31);
                (void)br_u(&br, 17);
            }
        }
        if (br_u(&br, 2) != 0u) continue; /* rectangular shape only */
        (void)br_u(&br, 1); /* marker */
        uint32_t res = br_u(&br, 16);
        (void)br_u(&br, 1); /* marker */
        if (br_u(&br, 1)) { /* fixed_vop_rate */
            int bits = 0;
            uint32_t v = (res > 0) ? (res - 1u) : 0u;
            while (v > 0) { bits++; v >>= 1; }
            if (bits < 1) bits = 1;
            (void)br_u(&br, bits);
        }
        (void)br_u(&br, 1); /* marker */
        int w = (int)br_u(&br, 13);
        (void)br_u(&br, 1); /* marker */
        int h = (int)br_u(&br, 13);
        if (w >= 16 && w <= 4096 && h >= 16 && h <= 2304) {
            *out_w = w;
            *out_h = h;
            return 1;
        }
    }
    return 0;
}

static int parse_mpeg2_seq(const uint8_t *buf, uint32_t len, int *out_w, int *out_h) {
    for (uint32_t i = 0; i + 7 < len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1 && buf[i + 3] == 0xb3u) {
            int w = ((int)buf[i + 4] << 4) | ((int)buf[i + 5] >> 4);
            int h = (((int)buf[i + 5] & 0x0f) << 8) | (int)buf[i + 6];
            if (w >= 16 && w <= 4096 && h >= 16 && h <= 2304) {
                *out_w = w;
                *out_h = h;
                return 1;
            }
        }
    }
    return 0;
}

static int parse_vc1_csd(const uint8_t *buf, uint32_t len, int *out_w, int *out_h, int *out_is_ap) {
    if (!buf || len < 4) return 0;
    /* Case 1: RCV v2 sequence header (36 bytes, magic byte 3 = 0xc5) */
    if (len >= 20 && buf[3] == 0xc5u) {
        uint32_t h = (uint32_t)buf[12] | ((uint32_t)buf[13] << 8) |
                     ((uint32_t)buf[14] << 16) | ((uint32_t)buf[15] << 24);
        uint32_t w = (uint32_t)buf[16] | ((uint32_t)buf[17] << 8) |
                     ((uint32_t)buf[18] << 16) | ((uint32_t)buf[19] << 24);
        if (out_is_ap) *out_is_ap = 0;
        if (w >= 16 && w <= 4096 && h >= 16 && h <= 2304) {
            *out_w = (int)w;
            *out_h = (int)h;
            return 1;
        }
        return 0;
    }
    /* Case 2: VC-1 Advanced Profile sequence header (00 00 01 0f) */
    for (uint32_t i = 0; i + 8 < len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1 && buf[i + 3] == 0x0fu) {
            uint8_t rbsp[16];
            int rlen = 0;
            for (uint32_t j = i + 4; j < len && rlen < (int)sizeof(rbsp); j++) {
                if (j + 2 < len && buf[j] == 0 && buf[j + 1] == 0 && buf[j + 2] == 3) {
                    rbsp[rlen++] = 0;
                    if (rlen < (int)sizeof(rbsp)) rbsp[rlen++] = 0;
                    j += 2;
                } else {
                    rbsp[rlen++] = buf[j];
                }
            }
            if (out_is_ap) *out_is_ap = 1;
            if (rlen >= 5 && ((rbsp[0] >> 6) & 3u) == 3u) {
                /* 16 header bits, then MAX_CODED_WIDTH (12b) and MAX_CODED_HEIGHT (12b) */
                int mw = (((int)rbsp[2] << 4) | ((int)rbsp[3] >> 4));
                int mh = ((((int)rbsp[3] & 0x0f) << 8) | (int)rbsp[4]);
                int w = (mw + 1) * 2;
                int h = (mh + 1) * 2;
                if (w >= 16 && w <= 4096 && h >= 16 && h <= 2304) {
                    *out_w = w;
                    *out_h = h;
                    return 1;
                }
            }
            return 0;
        }
    }
    return 0;
}

static void normalize_vc1_csd(PbAvcDec *d, int w, int h) {
    if (d->csd_len < 4) return;
    /* RCV v2 header (e.g. VLC ParseVideoExtraWmv3): set NUMFRAMES=0xffffff so Ducati never caps frame count */
    if (d->csd_len >= 20 && d->csd[3] == 0xc5u) {
        d->csd[0] = 0xff;
        d->csd[1] = 0xff;
        d->csd[2] = 0xff;
        d->vc1_is_ap = 0;
        return;
    }
    /* VC-1 Advanced Profile: strip any leading ASF binding byte before 00 00 01 0f */
    for (int i = 0; i + 4 <= d->csd_len; i++) {
        if (d->csd[i] == 0 && d->csd[i + 1] == 0 && d->csd[i + 2] == 1 && d->csd[i + 3] == 0x0fu) {
            if (i > 0) {
                memmove(d->csd, d->csd + i, (size_t)(d->csd_len - i));
                d->csd_len -= i;
            }
            d->vc1_is_ap = 1;
            return;
        }
    }
    /* Raw 4-byte WMV3 STRUCT_C: wrap into standard 36-byte RCV v2 sequence header */
    if (d->csd_len >= 4 && d->csd_len < 20 && w > 0 && h > 0) {
        uint8_t sc[4];
        memcpy(sc, d->csd, 4);
        memset(d->csd, 0, 36);
        d->csd[0] = 0xff; d->csd[1] = 0xff; d->csd[2] = 0xff; d->csd[3] = 0xc5;
        d->csd[4] = 0x04;
        memcpy(d->csd + 8, sc, 4);
        uint32_t uh = (uint32_t)h, uw = (uint32_t)w;
        d->csd[12] = (uint8_t)(uh & 0xffu);
        d->csd[13] = (uint8_t)((uh >> 8) & 0xffu);
        d->csd[14] = (uint8_t)((uh >> 16) & 0xffu);
        d->csd[15] = (uint8_t)((uh >> 24) & 0xffu);
        d->csd[16] = (uint8_t)(uw & 0xffu);
        d->csd[17] = (uint8_t)((uw >> 8) & 0xffu);
        d->csd[18] = (uint8_t)((uw >> 16) & 0xffu);
        d->csd[19] = (uint8_t)((uw >> 24) & 0xffu);
        d->csd[20] = 0x0c;
        d->csd_len = 36;
        d->vc1_is_ap = 0;
    }
}

static int vc1_buf_has_startcode(const uint8_t *buf, uint32_t len) {
    if (len >= 4 && buf[0] == 0 && buf[1] == 0 && buf[2] == 1 &&
        (buf[3] == 0x0du || buf[3] == 0x0eu || buf[3] == 0x0fu)) {
        return 1;
    }
    uint32_t scan = len < 64u ? len : 64u;
    for (uint32_t i = 0; i + 3 < scan; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1 && buf[i + 3] == 0x0du) {
            return 1;
        }
    }
    return 0;
}

static int dce_setup_codec(PbAvcDec *d, int w, int h, const H264SpsInfo *sps) {
    const PbCodecInfo *ci = d->ci;
    if (ensure_dce_engine() != 0) return -1;
    if (d->codec && d->codec_w >= w && d->codec_h >= h &&
        (w >= d->codec_w / 2 && h >= d->codec_h / 2)) {
        return 0;
    }
    dce_teardown_codec(d);

    if (w < 64) w = 640;
    if (h < 64) h = 360;
    if (w > 1920 || h > 1088) {
        omx_log("%s: resolution %dx%d exceeds IVA-HD 1080p limit", ci->dce_name, w, h);
        return -2; /* unsupported -> SW fallback */
    }

    int mb_w = (w + 15) / 16;
    int mb_h = (h + 15) / 16;
    int max_dpb_l41 = (mb_w * mb_h > 0) ? (32768 / (mb_w * mb_h)) : 8;
    if (max_dpb_l41 > 16) max_dpb_l41 = 16;
    if (ci->kind == PB_CODEC_AVC && sps && sps->valid && sps->max_num_ref_frames > max_dpb_l41) {
        omx_log("SPS %dx%d ref=%d exceeds IVA-HD Level 4.1 DPB max (%d), requesting SW fallback",
                w, h, sps->max_num_ref_frames, max_dpb_l41);
        return -2;
    }

    int disp_delay = ci->default_delay;
    if (ci->kind == PB_CODEC_AVC) {
        int is_baseline = (sps && sps->valid && sps->profile_idc == 66) ? 1 : 0;
        disp_delay = is_baseline ? 0 : 2;
    }

    d->dce_params  = p_dce_alloc(ci->params_size);
    d->dce_dyn     = p_dce_alloc(ci->dyn_size);
    d->dce_status  = p_dce_alloc(ci->status_size);
    d->dce_inBufs  = p_dce_alloc(sizeof(XDM2_BufDesc));
    d->dce_outBufs = p_dce_alloc(sizeof(XDM2_BufDesc));
    d->dce_inArgs  = p_dce_alloc(sizeof(IVIDDEC3_InArgs));
    d->dce_outArgs = p_dce_alloc(sizeof(IVIDDEC3_OutArgs));
    if (!d->dce_params || !d->dce_dyn || !d->dce_status ||
        !d->dce_inBufs || !d->dce_outBufs || !d->dce_inArgs || !d->dce_outArgs) {
        omx_log("dce_alloc failed");
        dce_teardown_codec(d);
        return -1;
    }

    memset(d->dce_params, 0, (size_t)ci->params_size);
    d->dce_params->size = ci->params_size;
    if (ci->kind == PB_CODEC_AVC) {
        d->dce_params->maxWidth  = (w + 127) & ~127;
        d->dce_params->maxHeight = (h + 127) & ~127;
    } else {
        d->dce_params->maxWidth  = (w + 15) & ~15;
        d->dce_params->maxHeight = (h + 15) & ~15;
    }
    d->dce_params->maxFrameRate = 60000;
    d->dce_params->maxBitRate = (ci->kind == PB_CODEC_VC1) ? 45000000 : 20000000;
    d->dce_params->dataEndianness = 1;
    d->dce_params->forceChromaFormat = 9; /* XDM_YUV_420SP */
    d->dce_params->operatingMode = 0;
    d->dce_params->displayDelay = disp_delay;
    d->dce_params->inputDataMode = 3;
    d->dce_params->outputDataMode = 3;
    d->dce_params->displayBufsMode = 1;
    d->dce_params->metadataType[0] = -1;
    d->dce_params->metadataType[1] = -1;
    d->dce_params->metadataType[2] = -1;

    if (ci->kind == PB_CODEC_AVC) {
        d->dce_params->dpbSizeInFrames = -1;
        d->dce_params->errConcealmentMode = 1;
        d->dce_params->temporalDirModePred = 1;
        d->dce_params->presetLevelIdc = 13; /* Level 4.2 (1080p60) */
        d->codec = p_VIDDEC3_create(g_dce_engine, (char *)ci->dce_name, d->dce_params);
        if (!d->codec) {
            d->dce_params->presetLevelIdc = 12; /* Fallback to Level 4.1 */
            d->codec = p_VIDDEC3_create(g_dce_engine, (char *)ci->dce_name, d->dce_params);
        }
    } else {
        d->codec = p_VIDDEC3_create(g_dce_engine, (char *)ci->dce_name, d->dce_params);
    }
    if (!d->codec && reopen_dce_engine() == 0) {
        if (ci->kind == PB_CODEC_AVC) {
            d->dce_params->presetLevelIdc = 13;
            d->codec = p_VIDDEC3_create(g_dce_engine, (char *)ci->dce_name, d->dce_params);
            if (!d->codec) {
                d->dce_params->presetLevelIdc = 12;
                d->codec = p_VIDDEC3_create(g_dce_engine, (char *)ci->dce_name, d->dce_params);
            }
        } else {
            d->codec = p_VIDDEC3_create(g_dce_engine, (char *)ci->dce_name, d->dce_params);
        }
    }
    if (!d->codec) {
        omx_log("VIDDEC3_create(%s, %dx%d) failed", ci->dce_name, w, h);
        dce_teardown_codec(d);
        return -1;
    }

    memset(d->dce_dyn, 0, (size_t)ci->dyn_size);
    d->dce_dyn->size = ci->dyn_size;
    d->dce_dyn->newFrameFlag = 1;
    if (ci->kind == PB_CODEC_VC1) {
        /* ivahd_vc1vdec requires lateAcquireArg = -1 (offset +0x2c) for XDM_SETPARAMS */
        ((int32_t *)d->dce_dyn)[11] = -1;
    }

    memset(d->dce_status, 0, (size_t)ci->status_size);
    *(int32_t *)d->dce_status = ci->status_size;
    int32_t err = p_VIDDEC3_control(d->codec, 1 /* XDM_SETPARAMS */, d->dce_dyn, d->dce_status);
    if (err != 0) {
        omx_log("%s VIDDEC3_control(XDM_SETPARAMS) -> %d", ci->dce_name, err);
        dce_teardown_codec(d);
        return -1;
    }

    memset(d->dce_status, 0, (size_t)ci->status_size);
    *(int32_t *)d->dce_status = ci->status_size;
    err = p_VIDDEC3_control(d->codec, 5 /* XDM_GETBUFINFO */, d->dce_dyn, d->dce_status);
    int32_t *st32 = (int32_t *)d->dce_status;
    uint32_t in_sz = (err == 0 && st32[22] > 0) ? (uint32_t)st32[22] : 2500000u;
    if (ci->kind == PB_CODEC_VC1 && in_sz > 2500000u) {
        /* ivahd_vc1vdec reports 5.6 MB worst-case uncompressed size; 2.5 MB suffices for 1080p frames */
        in_sz = 2500000u;
    }
    int raw_pad_w = (err == 0 && st32[54] > 0) ? st32[54] : ((w + 191) & ~127);
    int raw_pad_h = (err == 0 && st32[55] > 0) ? st32[55] : (((h + 31) & ~31) + 96);
    int pad_w = raw_pad_w;
    int pad_h = raw_pad_h;
    if (ci->kind == PB_CODEC_MPEG2) {
        pad_w = (raw_pad_w + 63) & ~63;
        pad_h = (raw_pad_h + 31) & ~31;
    } else if (ci->kind != PB_CODEC_AVC) {
        pad_w = (raw_pad_w + 15) & ~15;
        pad_h = (raw_pad_h + 15) & ~15;
    }

    MemAllocBlock inBlk;
    memset(&inBlk, 0, sizeof(inBlk));
    inBlk.pixelFormat = 4; /* PIXEL_FMT_PAGE */
    inBlk.dim.len = in_sz;
    for (int tries = 0; tries < 4 && !d->tiler_in_virt; tries++) {
        if (tries > 0) usleep(30000);
        d->tiler_in_virt = p_MemMgr_Alloc(&inBlk, 1);
    }
    if (!d->tiler_in_virt) {
        omx_log("MemMgr_Alloc input (%u B) failed", in_sz);
        dce_teardown_codec(d);
        return -1;
    }
    d->tiler_in_phys = p_TilerMem_VirtToPhys(d->tiler_in_virt);
    d->tiler_in_size = in_sz;

    int refs = 2;
    int want_slots = 6;
    int min_slots = 4;
    if (ci->kind == PB_CODEC_AVC) {
        refs = (sps && sps->valid && sps->max_num_ref_frames > 0) ? sps->max_num_ref_frames : max_dpb_l41;
        want_slots = refs + disp_delay + 2;
        min_slots = refs + disp_delay;
        if (min_slots < 4) min_slots = 4;
        if (min_slots > 6) min_slots = 6;
        if (want_slots < 6) want_slots = 6;
        if (want_slots > 10) want_slots = 10;
        if (w > 1280 && want_slots > 8) want_slots = 8;
    }

    d->num_slots = 0;
    for (int i = 0; i < want_slots; i++) {
        void *yv = NULL;
        MemAllocBlock blks[2];
        int max_tries = (d->num_slots < min_slots) ? 5 : 2;
        for (int tries = 0; tries < max_tries && !yv; tries++) {
            if (tries > 0) usleep(35000);
            memset(blks, 0, sizeof(blks));
            blks[0].pixelFormat = 1; /* PIXEL_FMT_8BIT */
            blks[0].dim.area.width = (uint16_t)pad_w;
            blks[0].dim.area.height = (uint16_t)pad_h;
            blks[1].pixelFormat = 2; /* PIXEL_FMT_16BIT */
            blks[1].dim.area.width = (uint16_t)(pad_w / 2);
            blks[1].dim.area.height = (uint16_t)(pad_h / 2);
            yv = p_MemMgr_Alloc(blks, 2);
        }
        if (!yv) {
            omx_log("MemMgr_Alloc 2D stopped at slot %d/%d (%dx%d)", i, want_slots, pad_w, pad_h);
            break;
        }
        d->tiler_y_virt[i]  = yv;
        d->tiler_uv_virt[i] = blks[1].ptr;
        d->tiler_y_phys[i]  = p_TilerMem_VirtToPhys(d->tiler_y_virt[i]);
        d->tiler_uv_phys[i] = p_TilerMem_VirtToPhys(d->tiler_uv_virt[i]);
        d->slot_in_use[i] = 0;
        d->slot_pts[i] = 0;
        d->num_slots++;
    }
    if (d->num_slots < 4) {
        omx_log("MemMgr_Alloc 2D got only %d slots (%dx%d), failing", d->num_slots, pad_w, pad_h);
        dce_teardown_codec(d);
        return -1;
    }

    d->codec_w = w;
    d->codec_h = h;
    d->pad_w = pad_w;
    d->pad_h = pad_h;
    omx_log("Ducati %s ready: %dx%d (pad=%dx%d, ref=%d, delay=%d, inBuf=%u B, %d TILER slots)",
            ci->dce_name, w, h, pad_w, pad_h, refs, disp_delay, in_sz, d->num_slots);
    return 0;
}

static void update_port_geometry(PbAvcDec *d, OMX_U32 w, OMX_U32 h) {
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    w = (w + 1u) & ~1u;
    h = (h + 1u) & ~1u;
    d->port[0].video.nFrameWidth  = w;
    d->port[0].video.nFrameHeight = h;
    d->port[1].video.nFrameWidth  = w;
    d->port[1].video.nFrameHeight = h;
    d->port[1].video.nStride      = (OMX_S32)w;
    d->port[1].video.nSliceHeight = h;
    d->port[1].nBufferSize        = d->native_buffers ? (w * h * 4u) : ((w * h * 3u) / 2u);
}

static void *copy_helper_main(void *arg) {
    PbAvcDec *d = (PbAvcDec *)arg;
    pthread_mutex_lock(&d->cjob_lock);
    while (!d->cjob_stop) {
        while (!d->cjob_ready && !d->cjob_stop) {
            pthread_cond_wait(&d->cjob_cond, &d->cjob_lock);
        }
        if (d->cjob_stop) break;
        const uint8_t *sy = d->cjob_srcY;
        const uint8_t *suv = d->cjob_srcUV;
        uint8_t *dst = d->cjob_dst;
        int ox = d->cjob_ox, oy = d->cjob_oy, w = d->cjob_w, h = d->cjob_h;
        int st = d->cjob_stride, sh = d->cjob_sliceH, r0 = d->cjob_r0, r1 = d->cjob_r1, half = d->cjob_half;
        int bgra = d->cjob_bgra;
        d->cjob_ready = 0;
        pthread_mutex_unlock(&d->cjob_lock);

        if (bgra) {
            copy_tiler_nv12_to_bgra_slice(sy, suv, ox, oy, w, h, half, dst, st, r0, r1);
        } else if (half) {
            copy_tiler_nv12_to_i420_half_slice(sy, suv, ox, oy, w, h, dst, st, sh, r0, r1);
        } else {
            copy_tiler_nv12_to_i420_slice(sy, suv, ox, oy, w, h, dst, st, sh, r0, r1);
        }

        pthread_mutex_lock(&d->cjob_lock);
        d->cjob_done = 1;
        pthread_cond_signal(&d->cjob_cond);
    }
    pthread_mutex_unlock(&d->cjob_lock);
    return NULL;
}

static void copy_tiler_nv12_to_bgra_parallel(
    PbAvcDec *d,
    const uint8_t *srcY, const uint8_t *srcUV,
    int ox, int oy, int w, int h, int half,
    uint8_t *dstBgra, int dstPixelStride)
{
    int mid = (h / 2) & ~1;
    int use_2core = d->copy_helper_started && mid >= 16 && (h - mid) >= 16;
    if (use_2core) {
        pthread_mutex_lock(&d->cjob_lock);
        d->cjob_srcY = srcY;
        d->cjob_srcUV = srcUV;
        d->cjob_dst = dstBgra;
        d->cjob_ox = ox; d->cjob_oy = oy; d->cjob_w = w; d->cjob_h = h;
        d->cjob_stride = dstPixelStride; d->cjob_sliceH = h;
        d->cjob_r0 = mid; d->cjob_r1 = h; d->cjob_half = half; d->cjob_bgra = 1;
        d->cjob_done = 0;
        d->cjob_ready = 1;
        pthread_cond_signal(&d->cjob_cond);
        pthread_mutex_unlock(&d->cjob_lock);

        copy_tiler_nv12_to_bgra_slice(srcY, srcUV, ox, oy, w, h, half, dstBgra, dstPixelStride, 0, mid);

        pthread_mutex_lock(&d->cjob_lock);
        while (!d->cjob_done && !d->cjob_stop) {
            pthread_cond_wait(&d->cjob_cond, &d->cjob_lock);
        }
        pthread_mutex_unlock(&d->cjob_lock);
    } else {
        copy_tiler_nv12_to_bgra_slice(srcY, srcUV, ox, oy, w, h, half, dstBgra, dstPixelStride, 0, h);
    }
}

static void copy_tiler_nv12_to_i420_parallel(
    PbAvcDec *d,
    const uint8_t *srcY, const uint8_t *srcUV,
    int ox, int oy, int w, int h, int half,
    uint8_t *dstI420, int dstStride, int dstSliceH)
{
    int mid = (h / 2) & ~1;
    int use_2core = d->copy_helper_started && (half || (w * h > 640 * 480)) && mid >= 16 && (h - mid) >= 16;
    if (use_2core) {
        pthread_mutex_lock(&d->cjob_lock);
        d->cjob_srcY = srcY;
        d->cjob_srcUV = srcUV;
        d->cjob_dst = dstI420;
        d->cjob_ox = ox; d->cjob_oy = oy; d->cjob_w = w; d->cjob_h = h;
        d->cjob_stride = dstStride; d->cjob_sliceH = dstSliceH;
        d->cjob_r0 = mid; d->cjob_r1 = h; d->cjob_half = half; d->cjob_bgra = 0;
        d->cjob_done = 0;
        d->cjob_ready = 1;
        pthread_cond_signal(&d->cjob_cond);
        pthread_mutex_unlock(&d->cjob_lock);

        if (half) {
            copy_tiler_nv12_to_i420_half_slice(srcY, srcUV, ox, oy, w, h, dstI420, dstStride, dstSliceH, 0, mid);
        } else {
            copy_tiler_nv12_to_i420_slice(srcY, srcUV, ox, oy, w, h, dstI420, dstStride, dstSliceH, 0, mid);
        }

        pthread_mutex_lock(&d->cjob_lock);
        while (!d->cjob_done && !d->cjob_stop) {
            pthread_cond_wait(&d->cjob_cond, &d->cjob_lock);
        }
        pthread_mutex_unlock(&d->cjob_lock);
    } else if (half) {
        copy_tiler_nv12_to_i420_half_slice(srcY, srcUV, ox, oy, w, h, dstI420, dstStride, dstSliceH, 0, h);
    } else {
        copy_tiler_nv12_to_i420_slice(srcY, srcUV, ox, oy, w, h, dstI420, dstStride, dstSliceH, 0, h);
    }
}

/* Pipelined output worker: copies decoded TILER frames concurrently while Ducati decodes next frame */
static void *out_worker_main(void *arg) {
    PbAvcDec *d = (PbAvcDec *)arg;
    pthread_mutex_lock(&d->lock);

    while (!d->stopping) {
        int can_run = (d->state == OMX_StateExecuting &&
                       d->port[1].bEnabled &&
                       !d->port1_reconfig_sent &&
                       !d->flush_port_mask &&
                       !d->disable_port_mask &&
                       !d->state_pending &&
                       d->ready_q.count > 0);
        if (!can_run) {
            pthread_cond_wait(&d->cond, &d->lock);
            continue;
        }

        ReadyFrame rf = d->ready_q.items[d->ready_q.head];

        /* Check if actual decoded frame dimensions differ from configured port 1 */
        if (!rf.eos && rf.cw > 0 && rf.ch > 0 &&
            ((OMX_U32)rf.cw != d->port[1].video.nFrameWidth ||
             (OMX_U32)rf.ch != d->port[1].video.nFrameHeight)) {
            omx_log("Port 1 resolution update: %ux%u -> %dx%d",
                    d->port[1].video.nFrameWidth, d->port[1].video.nFrameHeight, rf.cw, rf.ch);
            update_port_geometry(d, (OMX_U32)rf.cw, (OMX_U32)rf.ch);
            d->port1_reconfig_sent = 1;
            pthread_cond_broadcast(&d->cond);
            pthread_mutex_unlock(&d->lock);
            if (d->cbs.EventHandler) {
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventPortSettingsChanged, 1, 0, NULL);
            }
            pthread_mutex_lock(&d->lock);
            continue;
        }

        if (d->out_q.count <= 0) {
            pthread_cond_wait(&d->cond, &d->lock);
            continue;
        }

        rq_pop(&d->ready_q, &rf);
        OMX_BUFFERHEADERTYPE *out = q_pop(&d->out_q);
        if (!out) continue;

        if (rf.eos) {
            out->nFilledLen = 0;
            out->nOffset = 0;
            out->nTimeStamp = 0;
            out->nFlags = OMX_BUFFERFLAG_EOS;
            pthread_mutex_unlock(&d->lock);
            if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, out);
            pthread_mutex_lock(&d->lock);
            continue;
        }

        int slot = rf.slot;
        int w = (int)d->port[1].video.nFrameWidth;
        int h = (int)d->port[1].video.nFrameHeight;
        int stride = (int)d->port[1].video.nStride;
        int sliceH = (int)d->port[1].video.nSliceHeight;
        uint32_t need = (uint32_t)(stride * sliceH * 3 / 2);

        const uint8_t *srcY  = d->tiler_y_virt[slot];
        const uint8_t *srcUV = d->tiler_uv_virt[slot];
        int cw = (rf.cw > 0 && rf.cw <= w) ? rf.cw : w;
        int ch = (rf.ch > 0 && rf.ch <= h) ? rf.ch : h;

        int use_native = d->native_buffers;
        d->copy_busy = 1;
        pthread_mutex_unlock(&d->lock);

        double tc0 = now_ms();
        if (use_native && srcY && srcUV && out->pPlatformPrivate) {
            const PB_ANativeWindowBuffer *nb = (const PB_ANativeWindowBuffer *)out->pPlatformPrivate;
            void *vaddr = NULL;
            int lrc = (nb->handle && nb->width > 0 && nb->height > 0)
                      ? pb_gb_lock(nb->handle, nb->width, nb->height, &vaddr) : -1;
            if (lrc == 0 && vaddr) {
                int copy_w = (cw < nb->width) ? cw : nb->width;
                int copy_h = (ch < nb->height) ? ch : nb->height;
                int dst_px_stride = (nb->stride >= copy_w) ? nb->stride : nb->width;
                copy_tiler_nv12_to_bgra_parallel(d, srcY, srcUV, rf.ox, rf.oy, copy_w, copy_h,
                                                 rf.half_scale, (uint8_t *)vaddr, dst_px_stride);
                pb_gb_unlock(nb->handle);
                OMX_U32 flen = (OMX_U32)(copy_w * copy_h * 4);
                if (flen > out->nAllocLen) flen = out->nAllocLen;
                out->nFilledLen = flen;
            } else {
                if (d->err_log_cnt < 5) {
                    d->err_log_cnt++;
                    omx_log("pb_gb_lock failed: rc=%d handle=%p %dx%d vaddr=%p",
                            lrc, nb->handle, nb->width, nb->height, vaddr);
                }
                out->nFilledLen = 0;
            }
        } else if (srcY && srcUV && out->pBuffer && out->nAllocLen >= need) {
            copy_tiler_nv12_to_i420_parallel(d, srcY, srcUV, rf.ox, rf.oy, cw, ch, rf.half_scale, out->pBuffer, stride, sliceH);
            out->nFilledLen = need;
        } else {
            out->nFilledLen = 0;
        }
        double tc1 = now_ms();
        out->nOffset = 0;
        out->nTimeStamp = rf.pts;
        out->nFlags = OMX_BUFFERFLAG_ENDOFFRAME;

        pthread_mutex_lock(&d->lock);
        d->slot_in_use[slot] &= ~2; /* no longer held by ready_q */
        if (d->frames_decoded == 0) d->first_frame_ms = tc1;
        d->last_frame_ms = tc1;
        d->total_copy_ms += (tc1 - tc0);
        d->frames_decoded++;
        int stopping = d->stopping;
        pthread_mutex_unlock(&d->lock);

        if (!stopping && d->cbs.FillBufferDone) {
            d->cbs.FillBufferDone(&d->comp, d->appData, out);
        }
        pthread_mutex_lock(&d->lock);
        d->copy_busy = 0;
        pthread_cond_broadcast(&d->cond);
    }

    pthread_mutex_unlock(&d->lock);
    return NULL;
}

static void clamp_sps_level_idc(uint8_t *buf, uint32_t len, uint8_t max_level) {
    /*
     * TI ivahd_h264dec rejects streams whose SPS declares level_idc > presetLevelIdc
     * (e.g. Level 5.0-tagged 720p MP4s) with extErr=0x408001. level_idc is a single
     * raw byte at SPS+3 (before Exp-Golomb fields), and clamping it to 41 (0x29)
     * never creates/breaks start-code emulation prevention.
     */
    for (uint32_t i = 0; i + 7 < len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0) {
            uint32_t nal = 0;
            if (buf[i + 2] == 1) nal = i + 3;
            else if (buf[i + 2] == 0 && buf[i + 3] == 1) nal = i + 4;
            if (nal > 0 && nal + 3 < len && (buf[nal] & 0x1fu) == 7u) {
                if (buf[nal + 3] > max_level) {
                    buf[nal + 3] = max_level;
                }
                i = nal + 3;
            }
        }
    }
}

static void record_outargs_locked(PbAvcDec *d, IVIDDEC3_OutArgs *oa) {
    int32_t *oa32 = (int32_t *)oa;
    /* Verified on PlayBook ivahd_h264dec:
     *   displayBufs.bufDesc[0].activeFrameRegion = words 150..153
     *   decodedBuf.activeFrameRegion             = words 65..68 */
    int ox = oa32[150], oy = oa32[151];
    int rx = oa32[152], ry = oa32[153];
    if (rx <= ox || ry <= oy || (rx - ox) > 1920 || (ry - oy) > 1088) {
        ox = oa32[65]; oy = oa32[66];
        rx = oa32[67]; ry = oa32[68];
    }
    int def_ox = (d->ci->kind == PB_CODEC_AVC || d->ci->kind == PB_CODEC_VC1) ? 32
                 : ((d->ci->kind == PB_CODEC_MPEG2) ? 0 : 16);
    int def_oy = (d->ci->kind == PB_CODEC_VC1) ? 40
                 : ((d->ci->kind == PB_CODEC_AVC) ? 24 : ((d->ci->kind == PB_CODEC_MPEG2) ? 0 : 16));
    if (ox < 0 || ox > 256) ox = def_ox;
    if (oy < 0 || oy > 256) oy = def_oy;
    int cw = (rx > ox && (rx - ox) <= 1920) ? (rx - ox) : d->codec_w;
    int ch = (ry > oy && (ry - oy) <= 1088) ? (ry - oy) : d->codec_h;
    /* Ducati activeFrameRegion can be macroblock-aligned (e.g. 1088 for 1080p); apply SPS crop */
    if (d->codec_w > 0 && cw > d->codec_w && cw <= ((d->codec_w + 15) & ~15)) cw = d->codec_w;
    if (d->codec_h > 0 && ch > d->codec_h && ch <= ((d->codec_h + 15) & ~15)) ch = d->codec_h;

    /* For >720p (e.g. 1920x1080), decimate 2x to 960x540 for PlayBook's 1024x600 screen */
    int half_scale = (cw > 1280 || ch > 720) ? 1 : 0;
    int out_w = half_scale ? ((cw / 2) & ~1) : cw;
    int out_h = half_scale ? ((ch / 2) & ~1) : ch;

    for (int k = 0; k < 20; k++) {
        int outId = oa->outputID[k];
        if (outId <= 0) break;
        int s = outId - 1;
        if (s >= 0 && s < MAX_TILER_SLOTS) {
            d->slot_in_use[s] |= 2; /* held by ready_q until copied */
            ReadyFrame rf;
            rf.slot = s;
            rf.pts = d->slot_pts[s];
            rf.ox = ox; rf.oy = oy; rf.cw = out_w; rf.ch = out_h;
            rf.half_scale = half_scale;
            rf.eos = 0;
            rq_push(&d->ready_q, rf);
        }
    }

    for (int k = 0; k < 20; k++) {
        int fid = oa32[86 + k];
        if (fid <= 0) break;
        int s = fid - 1;
        if (s >= 0 && s < MAX_TILER_SLOTS) {
            d->slot_in_use[s] &= ~1; /* codec released reference */
        }
    }
}

static void *worker_main(void *arg) {
    PbAvcDec *d = (PbAvcDec *)arg;
    pthread_mutex_lock(&d->lock);

    while (!d->stopping) {
        /* 1. Handle port disable / enable commands */
        for (int p = 0; p < 2; p++) {
            if (d->disable_port_mask & (1 << p)) {
                while (d->copy_busy && !d->stopping) pthread_cond_wait(&d->cond, &d->lock);
                d->disable_port_mask &= ~(1 << p);
                d->port[p].bEnabled = OMX_FALSE;
                BufQueue *q = (p == 0) ? &d->in_q : &d->out_q;
                while (q->count > 0) {
                    OMX_BUFFERHEADERTYPE *b = q_pop(q);
                    if (p == 1) b->nFilledLen = 0;
                    pthread_mutex_unlock(&d->lock);
                    if (p == 0 && d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                    if (p == 1 && d->cbs.FillBufferDone)  d->cbs.FillBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
                /* Wait until all buffers on this port are freed by client */
                while (d->port_buf_count[p] > 0 && !d->stopping) {
                    pthread_cond_wait(&d->cond, &d->lock);
                }
                d->port[p].bPopulated = OMX_FALSE;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler) {
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandPortDisable, (OMX_U32)p, NULL);
                }
                pthread_mutex_lock(&d->lock);
            }
            if (d->enable_port_mask & (1 << p)) {
                d->enable_port_mask &= ~(1 << p);
                d->port[p].bEnabled = OMX_TRUE;
                while ((OMX_U32)d->port_buf_count[p] < d->port[p].nBufferCountActual && !d->stopping) {
                    pthread_cond_wait(&d->cond, &d->lock);
                }
                d->port[p].bPopulated = OMX_TRUE;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler) {
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandPortEnable, (OMX_U32)p, NULL);
                }
                pthread_mutex_lock(&d->lock);
                if (p == 1) d->port1_reconfig_sent = 0;
                pthread_cond_broadcast(&d->cond);
            }
        }

        /* 2. Handle state transition */
        if (d->state_pending) {
            OMX_U32 tgt = d->target_state;
            int ready = 1;
            if (d->state == OMX_StateLoaded && tgt == OMX_StateIdle) {
                if ((d->port[0].bEnabled && (OMX_U32)d->port_buf_count[0] < d->port[0].nBufferCountActual) ||
                    (d->port[1].bEnabled && (OMX_U32)d->port_buf_count[1] < d->port[1].nBufferCountActual)) {
                    ready = 0;
                }
            } else if ((d->state == OMX_StateIdle || d->state == OMX_StateExecuting) && tgt == OMX_StateLoaded) {
                if (d->port_buf_count[0] > 0 || d->port_buf_count[1] > 0) {
                    ready = 0;
                }
            }
            if (ready) {
                while (d->copy_busy && !d->stopping) pthread_cond_wait(&d->cond, &d->lock);
                if (d->state == OMX_StateExecuting && tgt == OMX_StateIdle) {
                    while (d->in_q.count > 0) {
                        OMX_BUFFERHEADERTYPE *b = q_pop(&d->in_q);
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                        pthread_mutex_lock(&d->lock);
                    }
                    while (d->out_q.count > 0) {
                        OMX_BUFFERHEADERTYPE *b = q_pop(&d->out_q);
                        b->nFilledLen = 0;
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, b);
                        pthread_mutex_lock(&d->lock);
                    }
                    d->ready_q.head = d->ready_q.tail = d->ready_q.count = 0;
                }
                if (tgt == OMX_StateLoaded) {
                    dce_teardown_codec(d);
                }
                d->state = tgt;
                d->state_pending = 0;
                pthread_cond_broadcast(&d->cond);
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EventHandler) {
                    d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandStateSet, tgt, NULL);
                }
                pthread_mutex_lock(&d->lock);
                continue;
            }
        }

        /* 3. Handle flush */
        if (d->flush_port_mask) {
            while (d->copy_busy && !d->stopping) pthread_cond_wait(&d->cond, &d->lock);
            int mask = d->flush_port_mask;
            d->flush_port_mask = 0;
            if (mask & 1) {
                while (d->in_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *b = q_pop(&d->in_q);
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
            }
            if (mask & 2) {
                while (d->out_q.count > 0) {
                    OMX_BUFFERHEADERTYPE *b = q_pop(&d->out_q);
                    b->nFilledLen = 0;
                    pthread_mutex_unlock(&d->lock);
                    if (d->cbs.FillBufferDone) d->cbs.FillBufferDone(&d->comp, d->appData, b);
                    pthread_mutex_lock(&d->lock);
                }
                d->ready_q.head = d->ready_q.tail = d->ready_q.count = 0;
            }
            /* Recreate Ducati codec cleanly on next keyframe after seek */
            if (d->codec && d->frames_fed > 0) {
                dce_teardown_codec(d);
            }
            d->need_csd = 1;
            pthread_mutex_unlock(&d->lock);
            if ((mask & 1) && d->cbs.EventHandler)
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandFlush, 0, NULL);
            if ((mask & 2) && d->cbs.EventHandler)
                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventCmdComplete, OMX_CommandFlush, 1, NULL);
            pthread_mutex_lock(&d->lock);
            continue;
        }

        /* 4. Process next input buffer if Executing and we have a free TILER slot */
        if (d->state == OMX_StateExecuting && d->in_q.count > 0 && !d->port1_reconfig_sent) {
            OMX_BUFFERHEADERTYPE *in = d->in_q.items[d->in_q.head];

            /* Handle Codec Config (SPS/PPS) */
            if (in->nFlags & OMX_BUFFERFLAG_CODECCONFIG) {
                q_pop(&d->in_q);
                if (in->nFilledLen > 0 && in->pBuffer) {
                    const uint8_t *p = in->pBuffer + in->nOffset;
                    omx_log("CODECCONFIG len=%u flags=0x%x bytes=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
                            in->nFilledLen, in->nFlags,
                            in->nFilledLen > 0 ? p[0] : 0, in->nFilledLen > 1 ? p[1] : 0,
                            in->nFilledLen > 2 ? p[2] : 0, in->nFilledLen > 3 ? p[3] : 0,
                            in->nFilledLen > 4 ? p[4] : 0, in->nFilledLen > 5 ? p[5] : 0,
                            in->nFilledLen > 6 ? p[6] : 0, in->nFilledLen > 7 ? p[7] : 0,
                            in->nFilledLen > 8 ? p[8] : 0, in->nFilledLen > 9 ? p[9] : 0,
                            in->nFilledLen > 10 ? p[10] : 0, in->nFilledLen > 11 ? p[11] : 0);
                    if (d->need_csd == 0 && d->csd_len > 0) {
                        /* Fresh stream CSD replaces old CSD */
                        d->csd_len = 0;
                    }
                    int copy = (int)in->nFilledLen;
                    if (d->csd_len + copy <= MAX_CSD_SIZE) {
                        memcpy(d->csd + d->csd_len, in->pBuffer + in->nOffset, (size_t)copy);
                        d->csd_len += copy;
                        d->need_csd = 1;
                    }
                }
                in->nFilledLen = 0;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                pthread_mutex_lock(&d->lock);
                continue;
            }

            /* Find a free TILER output slot */
            int limit = d->num_slots > 0 ? d->num_slots : MAX_TILER_SLOTS;
            int slot = -1;
            for (int i = 0; i < limit; i++) {
                if (d->slot_in_use[i] == 0) { slot = i; break; }
            }
            if (slot < 0) {
                /* Wait for output buffers to drain ready_q */
                pthread_cond_wait(&d->cond, &d->lock);
                continue;
            }

            q_pop(&d->in_q);
            int is_eos = (in->nFlags & OMX_BUFFERFLAG_EOS) ? 1 : 0;
            uint32_t data_len = in->nFilledLen;
            int64_t pts = in->nTimeStamp;

            if (data_len > 0 && in->pBuffer) {
                H264SpsInfo sps;
                int has_sps = 0;
                int parsed_w = 0, parsed_h = 0, has_dim = 0;
                uint32_t probe_len = data_len < 1024u ? data_len : 1024u;
                if (d->ci->kind == PB_CODEC_AVC) {
                    if (!d->codec || (in->nFlags & OMX_BUFFERFLAG_SYNCFRAME)) {
                        has_sps = parse_h264_sps(in->pBuffer + in->nOffset, probe_len, &sps);
                    }
                    if (!has_sps && d->csd_len > 0) {
                        has_sps = parse_h264_sps(d->csd, (uint32_t)d->csd_len, &sps);
                    }
                    if (has_sps) { parsed_w = sps.width; parsed_h = sps.height; has_dim = 1; }
                } else if (d->ci->kind == PB_CODEC_MPEG4) {
                    if (!d->codec || (in->nFlags & OMX_BUFFERFLAG_SYNCFRAME)) {
                        has_dim = parse_mpeg4_vol(in->pBuffer + in->nOffset, probe_len, &parsed_w, &parsed_h);
                    }
                    if (!has_dim && d->csd_len > 0) {
                        has_dim = parse_mpeg4_vol(d->csd, (uint32_t)d->csd_len, &parsed_w, &parsed_h);
                    }
                } else if (d->ci->kind == PB_CODEC_MPEG2) {
                    if (!d->codec || (in->nFlags & OMX_BUFFERFLAG_SYNCFRAME)) {
                        has_dim = parse_mpeg2_seq(in->pBuffer + in->nOffset, probe_len, &parsed_w, &parsed_h);
                    }
                    if (!has_dim && d->csd_len > 0) {
                        has_dim = parse_mpeg2_seq(d->csd, (uint32_t)d->csd_len, &parsed_w, &parsed_h);
                    }
                } else if (d->ci->kind == PB_CODEC_VC1) {
                    int is_ap = d->vc1_is_ap;
                    if (!d->codec || (in->nFlags & OMX_BUFFERFLAG_SYNCFRAME)) {
                        has_dim = parse_vc1_csd(in->pBuffer + in->nOffset, probe_len, &parsed_w, &parsed_h, &is_ap);
                    }
                    if (!has_dim && d->csd_len > 0) {
                        has_dim = parse_vc1_csd(d->csd, (uint32_t)d->csd_len, &parsed_w, &parsed_h, &is_ap);
                    }
                    d->vc1_is_ap = is_ap;
                }
                int w = has_dim ? parsed_w : (int)d->port[0].video.nFrameWidth;
                int h = has_dim ? parsed_h : (int)d->port[0].video.nFrameHeight;
                if (d->ci->kind == PB_CODEC_VC1 && d->need_csd && d->csd_len > 0) {
                    normalize_vc1_csd(d, w, h);
                }
                if (!d->codec || (has_dim && (w > d->codec_w || h > d->codec_h))) {
                    int rc = dce_setup_codec(d, w, h, has_sps ? &sps : NULL);
                    if (rc != 0) {
                        in->nFilledLen = 0;
                        OMX_U32 oerr = (rc == -2) ? OMX_ErrorUnsupportedSetting : OMX_ErrorHardware;
                        pthread_mutex_unlock(&d->lock);
                        if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                        if (d->cbs.EventHandler) d->cbs.EventHandler(&d->comp, d->appData, OMX_EventError, oerr, 0, NULL);
                        pthread_mutex_lock(&d->lock);
                        continue;
                    }
                    /* If we just recreated codec for larger inline SPS, prepend CSD if needed */
                    if (d->ci->kind == PB_CODEC_AVC && d->csd_len > 0 &&
                        !parse_h264_sps(in->pBuffer + in->nOffset, data_len, &sps)) {
                        d->need_csd = 1;
                    }
                }

                uint32_t total = 0;
                if (d->need_csd && d->csd_len > 0 && (uint32_t)d->csd_len + data_len + 4u <= d->tiler_in_size) {
                    memcpy(d->tiler_in_virt, d->csd, (size_t)d->csd_len);
                    total += (uint32_t)d->csd_len;
                    d->need_csd = 0;
                }
                if (d->ci->kind == PB_CODEC_VC1 && d->vc1_is_ap &&
                    !vc1_buf_has_startcode(in->pBuffer + in->nOffset, data_len) &&
                    total + 4u + data_len <= d->tiler_in_size) {
                    d->tiler_in_virt[total++] = 0x00;
                    d->tiler_in_virt[total++] = 0x00;
                    d->tiler_in_virt[total++] = 0x01;
                    d->tiler_in_virt[total++] = 0x0d;
                }
                if (total + data_len > d->tiler_in_size) {
                    data_len = d->tiler_in_size - total;
                }
                memcpy(d->tiler_in_virt + total, in->pBuffer + in->nOffset, data_len);
                total += data_len;
                if (d->ci->kind == PB_CODEC_AVC) {
                    clamp_sps_level_idc(d->tiler_in_virt, total, 41);
                }

                /* Done reading OMX input buffer; return it to client immediately */
                in->nFilledLen = 0;
                d->slot_in_use[slot] |= 1;
                d->slot_pts[slot] = pts;

                memset(d->dce_inBufs, 0, sizeof(XDM2_BufDesc));
                d->dce_inBufs->numBufs = 1;
                d->dce_inBufs->descs[0].buf = (void *)(uintptr_t)d->tiler_in_phys;
                d->dce_inBufs->descs[0].memType = 0;
                d->dce_inBufs->descs[0].bufSize.bytes = (int32_t)d->tiler_in_size;

                memset(d->dce_outBufs, 0, sizeof(XDM2_BufDesc));
                d->dce_outBufs->numBufs = 2;
                d->dce_outBufs->descs[0].buf = (void *)(uintptr_t)d->tiler_y_phys[slot];
                d->dce_outBufs->descs[0].memType = phys_to_memtype(d->tiler_y_phys[slot]);
                d->dce_outBufs->descs[0].bufSize.tileMem.width = d->pad_w;
                d->dce_outBufs->descs[0].bufSize.tileMem.height = d->pad_h;
                d->dce_outBufs->descs[1].buf = (void *)(uintptr_t)d->tiler_uv_phys[slot];
                d->dce_outBufs->descs[1].memType = phys_to_memtype(d->tiler_uv_phys[slot]);
                d->dce_outBufs->descs[1].bufSize.tileMem.width = d->pad_w;
                d->dce_outBufs->descs[1].bufSize.tileMem.height = d->pad_h / 2;

                memset(d->dce_inArgs, 0, sizeof(IVIDDEC3_InArgs));
                d->dce_inArgs->size = sizeof(IVIDDEC3_InArgs);
                d->dce_inArgs->numBytes = (int32_t)total;
                d->dce_inArgs->inputID = slot + 1;

                memset(d->dce_outArgs, 0, sizeof(IVIDDEC3_OutArgs));
                d->dce_outArgs->size = sizeof(IVIDDEC3_OutArgs);

                d->in_cb_busy = 1;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                pthread_mutex_lock(&d->lock);
                d->in_cb_busy = 0;
                pthread_cond_broadcast(&d->cond);
                pthread_mutex_unlock(&d->lock);

                double td0 = now_ms();
                int32_t err = p_VIDDEC3_process(d->codec, d->dce_inBufs, d->dce_outBufs,
                                                d->dce_inArgs, d->dce_outArgs);
                double td1 = now_ms();
                pthread_mutex_lock(&d->lock);

                d->frames_fed++;
                d->total_dec_ms += (td1 - td0);
                int32_t *oa32 = (int32_t *)d->dce_outArgs;
                if (err != 0) {
                    if (d->err_log_cnt < 5) {
                        d->err_log_cnt++;
                        omx_log("VIDDEC3_process err=%d extErr=0x%x consumed=%d/%u slot=%d",
                                err, d->dce_outArgs->extendedError,
                                d->dce_outArgs->bytesConsumed, total, slot);
                    }
                    /* Release slot if codec didn't consume it */
                    if (oa32[106] == 0) d->slot_in_use[slot] &= ~1;
                    if (d->frames_decoded == 0 && (d->dce_outArgs->extendedError & 0x8000)) {
                        d->consec_fatal_errs++;
                        if (d->consec_fatal_errs >= 3) {
                            omx_log("Fatal unsupported stream (extErr=0x%x), signaling OMX_EventError for SW fallback",
                                    d->dce_outArgs->extendedError);
                            pthread_mutex_unlock(&d->lock);
                            if (d->cbs.EventHandler)
                                d->cbs.EventHandler(&d->comp, d->appData, OMX_EventError, OMX_ErrorUnsupportedSetting, 0, NULL);
                            pthread_mutex_lock(&d->lock);
                            continue;
                        }
                    }
                } else {
                    d->consec_fatal_errs = 0;
                    if (oa32[106] != 0) {
                        /* outBufsInUseFlag=1: codec did not finish filling this slot (e.g. non-VCL/AUD) */
                        d->slot_in_use[slot] &= ~1;
                    }
                    if (!d->first_out_logged && d->dce_outArgs->outputID[0] > 0) {
                        d->first_out_logged = 1;
                        omx_log("First Ducati frame out: rect=(%d,%d)-(%d,%d) after %d feeds (%.2f ms)",
                                oa32[150], oa32[151], oa32[152], oa32[153], d->frames_fed, td1 - td0);
                    }
                }
                record_outargs_locked(d, d->dce_outArgs);
            } else {
                in->nFilledLen = 0;
                pthread_mutex_unlock(&d->lock);
                if (d->cbs.EmptyBufferDone) d->cbs.EmptyBufferDone(&d->comp, d->appData, in);
                pthread_mutex_lock(&d->lock);
            }

            if (is_eos) {
                if (d->codec) {
                    memset(d->dce_status, 0, (size_t)d->ci->status_size);
                    *(int32_t *)d->dce_status = d->ci->status_size;
                    p_VIDDEC3_control(d->codec, 4 /* XDM_FLUSH */, d->dce_dyn, d->dce_status);
                    for (int tries = 0; tries < MAX_TILER_SLOTS; tries++) {
                        memset(d->dce_inBufs, 0, sizeof(XDM2_BufDesc));
                        memset(d->dce_outBufs, 0, sizeof(XDM2_BufDesc));
                        memset(d->dce_inArgs, 0, sizeof(IVIDDEC3_InArgs));
                        d->dce_inArgs->size = sizeof(IVIDDEC3_InArgs);
                        memset(d->dce_outArgs, 0, sizeof(IVIDDEC3_OutArgs));
                        d->dce_outArgs->size = sizeof(IVIDDEC3_OutArgs);
                        int32_t ferr = p_VIDDEC3_process(d->codec, d->dce_inBufs, d->dce_outBufs,
                                                         d->dce_inArgs, d->dce_outArgs);
                        record_outargs_locked(d, d->dce_outArgs);
                        if (ferr != 0 || d->dce_outArgs->outputID[0] <= 0) break;
                    }
                }
                ReadyFrame eos_rf;
                memset(&eos_rf, 0, sizeof(eos_rf));
                eos_rf.eos = 1;
                rq_push(&d->ready_q, eos_rf);
            }

            pthread_cond_broadcast(&d->cond);
            continue;
        }

        pthread_cond_wait(&d->cond, &d->lock);
    }

    pthread_mutex_unlock(&d->lock);
    return NULL;
}

/* ---- OMX_COMPONENTTYPE methods ---- */

static OMX_ERRORTYPE pb_get_component_version(
    OMX_HANDLETYPE h, OMX_STRING name, uint32_t *compVer, uint32_t *specVer, uint8_t *uuid)
{
    PbAvcDec *d = (PbAvcDec *)h;
    if (name) strcpy(name, d->ci->omx_name);
    if (compVer) *compVer = 0x00000101u;
    if (specVer) *specVer = 0x00000101u;
    if (uuid) memset(uuid, 0, 128);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_send_command(OMX_HANDLETYPE h, OMX_U32 cmd, OMX_U32 param, OMX_PTR data) {
    (void)data;
    PbAvcDec *d = (PbAvcDec *)h;
    pthread_mutex_lock(&d->lock);
    if (cmd == OMX_CommandStateSet) {
        d->target_state = param;
        d->state_pending = 1;
    } else if (cmd == OMX_CommandFlush) {
        if (param == OMX_ALL) d->flush_port_mask |= 3;
        else if (param < 2)   d->flush_port_mask |= (1 << param);
        else { pthread_mutex_unlock(&d->lock); return OMX_ErrorBadPortIndex; }
    } else if (cmd == OMX_CommandPortDisable) {
        if (param == OMX_ALL) d->disable_port_mask |= 3;
        else if (param < 2)   d->disable_port_mask |= (1 << param);
        else { pthread_mutex_unlock(&d->lock); return OMX_ErrorBadPortIndex; }
    } else if (cmd == OMX_CommandPortEnable) {
        if (param == OMX_ALL) d->enable_port_mask |= 3;
        else if (param < 2)   d->enable_port_mask |= (1 << param);
        else { pthread_mutex_unlock(&d->lock); return OMX_ErrorBadPortIndex; }
    } else {
        pthread_mutex_unlock(&d->lock);
        return OMX_ErrorUnsupportedSetting;
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_get_parameter(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR params) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!params) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = OMX_ErrorNone;

    switch (index) {
    case OMX_IndexParamVideoInit: {
        OMX_PORT_PARAM_TYPE *p = (OMX_PORT_PARAM_TYPE *)params;
        p->nPorts = 2;
        p->nStartPortNumber = 0;
        break;
    }
    case OMX_IndexParamAudioInit:
    case OMX_IndexParamImageInit:
    case OMX_IndexParamOtherInit: {
        OMX_PORT_PARAM_TYPE *p = (OMX_PORT_PARAM_TYPE *)params;
        p->nPorts = 0;
        p->nStartPortNumber = 0;
        break;
    }
    case OMX_IndexParamStandardComponentRole: {
        OMX_PARAM_COMPONENTROLETYPE *r = (OMX_PARAM_COMPONENTROLETYPE *)params;
        strcpy((char *)r->cRole, d->ci->omx_role);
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
            if (f->nIndex == 0) {
                f->eCompressionFormat = d->ci->omx_coding;
            } else if (f->nIndex == 1 && (d->ci->kind == PB_CODEC_MPEG2 || d->ci->kind == PB_CODEC_VC1)) {
                /* Accept MPEG4 coding format for Android 4.3 ACodec video/mpeg2 & video/wvc1/wmv bridge */
                f->eCompressionFormat = OMX_VIDEO_CodingMPEG4;
            } else {
                err = OMX_ErrorNoMore;
                break;
            }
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
    case OMX_IndexParamVideoProfileLevelQuerySupported: {
        OMX_VIDEO_PARAM_PROFILELEVELTYPE *pl = (OMX_VIDEO_PARAM_PROFILELEVELTYPE *)params;
        if (pl->nPortIndex != 0) { err = OMX_ErrorBadPortIndex; break; }
        if (d->ci->kind == PB_CODEC_AVC) {
            if (pl->nProfileIndex == 0) { pl->eProfile = OMX_VIDEO_AVCProfileBaseline; pl->eLevel = OMX_VIDEO_AVCLevel41; }
            else if (pl->nProfileIndex == 1) { pl->eProfile = OMX_VIDEO_AVCProfileMain; pl->eLevel = OMX_VIDEO_AVCLevel41; }
            else if (pl->nProfileIndex == 2) { pl->eProfile = OMX_VIDEO_AVCProfileHigh; pl->eLevel = OMX_VIDEO_AVCLevel41; }
            else err = OMX_ErrorNoMore;
        } else if (d->ci->kind == PB_CODEC_MPEG4) {
            if (pl->nProfileIndex == 0) { pl->eProfile = OMX_VIDEO_MPEG4ProfileSimple; pl->eLevel = OMX_VIDEO_MPEG4Level5; }
            else if (pl->nProfileIndex == 1) { pl->eProfile = OMX_VIDEO_MPEG4ProfileAdvancedSimple; pl->eLevel = OMX_VIDEO_MPEG4Level5; }
            else err = OMX_ErrorNoMore;
        } else if (d->ci->kind == PB_CODEC_H263) {
            if (pl->nProfileIndex == 0) { pl->eProfile = OMX_VIDEO_H263ProfileBaseline; pl->eLevel = OMX_VIDEO_H263Level70; }
            else if (pl->nProfileIndex == 1) { pl->eProfile = OMX_VIDEO_H263ProfileISWV2; pl->eLevel = OMX_VIDEO_H263Level70; }
            else err = OMX_ErrorNoMore;
        } else if (d->ci->kind == PB_CODEC_MPEG2) {
            if (pl->nProfileIndex == 0) { pl->eProfile = OMX_VIDEO_MPEG2ProfileSimple; pl->eLevel = OMX_VIDEO_MPEG2LevelHL; }
            else if (pl->nProfileIndex == 1) { pl->eProfile = OMX_VIDEO_MPEG2ProfileMain; pl->eLevel = OMX_VIDEO_MPEG2LevelHL; }
            else if (pl->nProfileIndex == 2) { pl->eProfile = OMX_VIDEO_MPEG2ProfileHigh; pl->eLevel = OMX_VIDEO_MPEG2LevelHL; }
            else err = OMX_ErrorNoMore;
        } else {
            err = OMX_ErrorNoMore;
        }
        break;
    }
    case OMX_IndexParamVideoProfileLevelCurrent: {
        OMX_VIDEO_PARAM_PROFILELEVELTYPE *pl = (OMX_VIDEO_PARAM_PROFILELEVELTYPE *)params;
        if (d->ci->kind == PB_CODEC_AVC)        { pl->eProfile = OMX_VIDEO_AVCProfileHigh;             pl->eLevel = OMX_VIDEO_AVCLevel41; }
        else if (d->ci->kind == PB_CODEC_MPEG4) { pl->eProfile = OMX_VIDEO_MPEG4ProfileAdvancedSimple; pl->eLevel = OMX_VIDEO_MPEG4Level5; }
        else if (d->ci->kind == PB_CODEC_H263)  { pl->eProfile = OMX_VIDEO_H263ProfileBaseline;        pl->eLevel = OMX_VIDEO_H263Level70; }
        else                                    { pl->eProfile = OMX_VIDEO_MPEG2ProfileMain;           pl->eLevel = OMX_VIDEO_MPEG2LevelHL; }
        break;
    }
    case OMX_IndexParamCompBufferSupplier:
    case OMX_IndexParamVideoAvc:
    case OMX_IndexParamVideoMpeg4:
    case OMX_IndexParamVideoH263:
    case OMX_IndexParamVideoMpeg2:
    case OMX_IndexParamVideoWmv:
        break;
    default:
        err = OMX_ErrorUnsupportedIndex;
        break;
    }

    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE pb_alloc_or_use_buf_locked(
    PbAvcDec *d, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes, OMX_U8 *extBuf, OMX_PTR platformPriv);

static OMX_ERRORTYPE pb_set_parameter(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR params) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!params) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = OMX_ErrorNone;

    switch (index) {
    case PB_OMX_IndexEnableAndroidNativeBuffers: {
        PB_EnableAndroidNativeBuffersParams *p = (PB_EnableAndroidNativeBuffersParams *)params;
        if (p->nPortIndex != 1) { err = OMX_ErrorBadPortIndex; break; }
        d->native_buffers = (p->enable != 0);
        d->port[1].video.eColorFormat = d->native_buffers ? PB_HAL_PIXEL_FORMAT_RGBA_8888 : OMX_COLOR_FormatYUV420Planar;
        update_port_geometry(d, d->port[1].video.nFrameWidth, d->port[1].video.nFrameHeight);
        omx_log("enableAndroidNativeBuffers(port=%u, enable=%u) -> colorFmt=0x%x",
                p->nPortIndex, p->enable, d->port[1].video.eColorFormat);
        break;
    }
    case PB_OMX_IndexUseAndroidNativeBuffer: {
        PB_UseAndroidNativeBufferParams *p = (PB_UseAndroidNativeBufferParams *)params;
        if (p->nPortIndex != 1 || !p->bufferHeader || !p->nativeBuffer || !(*p->nativeBuffer)) {
            err = OMX_ErrorBadParameter;
            break;
        }
        const PB_ANativeWindowBuffer *nb = *p->nativeBuffer;
        /* If passed directly instead of sp<ANativeWindowBuffer>&, detect via _bfr magic (0x5f626672) */
        if (nb->magic != 0x5f626672 && ((const PB_ANativeWindowBuffer *)p->nativeBuffer)->magic == 0x5f626672) {
            nb = (const PB_ANativeWindowBuffer *)p->nativeBuffer;
        }
        OMX_U32 alloc_len = d->port[1].nBufferSize;
        if (alloc_len == 0) alloc_len = (OMX_U32)(nb->width * nb->height * 4);
        err = pb_alloc_or_use_buf_locked(d, p->bufferHeader, 1, p->pAppPrivate, alloc_len,
                                         (OMX_U8 *)(uintptr_t)nb->handle, (OMX_PTR)nb);
        if (err == OMX_ErrorNone && d->port_buf_count[1] == 1) {
            omx_log("useAndroidNativeBuffer: magic=0x%x %dx%d stride=%d fmt=0x%x handle=%p",
                    nb->magic, nb->width, nb->height, nb->stride, nb->format, nb->handle);
        }
        break;
    }
    case OMX_IndexParamStandardComponentRole: {
        OMX_PARAM_COMPONENTROLETYPE *r = (OMX_PARAM_COMPONENTROLETYPE *)params;
        if (strcmp((const char *)r->cRole, d->ci->omx_role) != 0 &&
            !(d->ci->kind == PB_CODEC_VC1 && strcmp((const char *)r->cRole, "video_decoder.wmv") == 0))
            err = OMX_ErrorBadParameter;
        break;
    }
    case OMX_IndexParamPortDefinition: {
        OMX_PARAM_PORTDEFINITIONTYPE *p = (OMX_PARAM_PORTDEFINITIONTYPE *)params;
        if (p->nPortIndex >= 2) { err = OMX_ErrorBadPortIndex; break; }
        if (p->nBufferCountActual >= d->port[p->nPortIndex].nBufferCountMin &&
            p->nBufferCountActual <= MAX_OMX_BUFS) {
            d->port[p->nPortIndex].nBufferCountActual = p->nBufferCountActual;
        }
        if (p->nPortIndex == 0) {
            if (p->nBufferSize > d->port[0].nBufferSize && p->nBufferSize <= 4u * 1024u * 1024u)
                d->port[0].nBufferSize = p->nBufferSize;
            if (p->video.nFrameWidth > 0 && p->video.nFrameHeight > 0)
                update_port_geometry(d, p->video.nFrameWidth, p->video.nFrameHeight);
        } else {
            if (p->video.nFrameWidth > 0 && p->video.nFrameHeight > 0)
                update_port_geometry(d, p->video.nFrameWidth, p->video.nFrameHeight);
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
    case OMX_IndexParamCompBufferSupplier:
    case OMX_IndexParamVideoAvc:
    case OMX_IndexParamVideoMpeg4:
    case OMX_IndexParamVideoH263:
    case OMX_IndexParamVideoMpeg2:
    case OMX_IndexParamVideoWmv:
    case OMX_IndexParamVideoProfileLevelCurrent:
        break;
    default:
        err = OMX_ErrorUnsupportedIndex;
        break;
    }

    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE pb_get_config(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR cfg) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!cfg) return OMX_ErrorBadParameter;
    if (index == OMX_IndexConfigCommonOutputCrop) {
        OMX_CONFIG_RECTTYPE *r = (OMX_CONFIG_RECTTYPE *)cfg;
        pthread_mutex_lock(&d->lock);
        r->nLeft = 0;
        r->nTop = 0;
        r->nWidth = d->port[1].video.nFrameWidth;
        r->nHeight = d->port[1].video.nFrameHeight;
        pthread_mutex_unlock(&d->lock);
        return OMX_ErrorNone;
    }
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE pb_set_config(OMX_HANDLETYPE h, OMX_U32 index, OMX_PTR cfg) {
    (void)h; (void)index; (void)cfg;
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE pb_get_extension_index(OMX_HANDLETYPE h, OMX_STRING name, OMX_U32 *index) {
    (void)h;
    if (!name || !index) return OMX_ErrorBadParameter;
    if (strcmp(name, "OMX.google.android.index.enableAndroidNativeBuffers") == 0) {
        *index = PB_OMX_IndexEnableAndroidNativeBuffers;
        return OMX_ErrorNone;
    }
    if (strcmp(name, "OMX.google.android.index.getAndroidNativeBufferUsage") == 0) {
        *index = PB_OMX_IndexGetAndroidNativeBufferUsage;
        return OMX_ErrorNone;
    }
    if (strcmp(name, "OMX.google.android.index.useAndroidNativeBuffer") == 0) {
        *index = PB_OMX_IndexUseAndroidNativeBuffer;
        return OMX_ErrorNone;
    }
    return OMX_ErrorUnsupportedIndex;
}

static OMX_ERRORTYPE pb_get_state(OMX_HANDLETYPE h, OMX_U32 *state) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!state) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    *state = d->state;
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_tunnel_request(OMX_HANDLETYPE h, OMX_U32 p, OMX_HANDLETYPE h2, OMX_U32 p2, OMX_PTR setup) {
    (void)h; (void)p; (void)h2; (void)p2; (void)setup;
    return OMX_ErrorNotImplemented;
}

static OMX_ERRORTYPE pb_alloc_or_use_buf_locked(
    PbAvcDec *d, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes, OMX_U8 *extBuf, OMX_PTR platformPriv)
{
    if (port >= 2 || !ppBuf) return OMX_ErrorBadParameter;
    if (d->port_buf_count[port] >= MAX_OMX_BUFS) {
        return OMX_ErrorInsufficientResources;
    }
    OMX_BUFFERHEADERTYPE *hdr = (OMX_BUFFERHEADERTYPE *)calloc(1, sizeof(OMX_BUFFERHEADERTYPE));
    if (!hdr) {
        return OMX_ErrorInsufficientResources;
    }
    OMX_U8 *mem = extBuf;
    int owned = 0;
    if (!mem) {
        mem = (OMX_U8 *)malloc(sizeBytes > 0 ? sizeBytes : 16);
        if (!mem) {
            free(hdr);
            return OMX_ErrorInsufficientResources;
        }
        owned = 1;
    }
    hdr->nSize = sizeof(OMX_BUFFERHEADERTYPE);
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

static OMX_ERRORTYPE pb_alloc_or_use_buf(
    OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes, OMX_U8 *extBuf)
{
    PbAvcDec *d = (PbAvcDec *)h;
    if (port >= 2 || !ppBuf) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    OMX_ERRORTYPE err = pb_alloc_or_use_buf_locked(d, ppBuf, port, appPriv, sizeBytes, extBuf, NULL);
    pthread_mutex_unlock(&d->lock);
    return err;
}

static OMX_ERRORTYPE pb_use_buffer(
    OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes, OMX_U8 *buf)
{
    return pb_alloc_or_use_buf(h, ppBuf, port, appPriv, sizeBytes, buf);
}

static OMX_ERRORTYPE pb_allocate_buffer(
    OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **ppBuf, OMX_U32 port,
    OMX_PTR appPriv, OMX_U32 sizeBytes)
{
    return pb_alloc_or_use_buf(h, ppBuf, port, appPriv, sizeBytes, NULL);
}

static OMX_ERRORTYPE pb_free_buffer(OMX_HANDLETYPE h, OMX_U32 port, OMX_BUFFERHEADERTYPE *hdr) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (port >= 2 || !hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    /* Wait for any in-flight NEON copy before freeing Port 1 buffers (prevents binderDied UAF) */
    if (port == 1) {
        while (d->copy_busy) {
            pthread_cond_wait(&d->cond, &d->lock);
        }
        q_remove(&d->out_q, hdr);
    } else {
        while (d->in_cb_busy) {
            pthread_cond_wait(&d->cond, &d->lock);
        }
        q_remove(&d->in_q, hdr);
    }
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

static OMX_ERRORTYPE pb_empty_this_buffer(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE *hdr) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    q_push(&d->in_q, hdr);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_fill_this_buffer(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE *hdr) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!hdr) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    q_push(&d->out_q, hdr);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_set_callbacks(OMX_HANDLETYPE h, OMX_CALLBACKTYPE *cbs, OMX_PTR appData) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (!cbs) return OMX_ErrorBadParameter;
    pthread_mutex_lock(&d->lock);
    d->cbs = *cbs;
    d->appData = appData;
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_component_deinit(OMX_HANDLETYPE h) {
    PbAvcDec *d = (PbAvcDec *)h;
    pthread_mutex_lock(&d->lock);
    d->stopping = 1;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    if (d->worker_started) {
        pthread_join(d->worker, NULL);
        d->worker_started = 0;
    }
    if (d->out_worker_started) {
        pthread_join(d->out_worker, NULL);
        d->out_worker_started = 0;
    }
    if (d->copy_helper_started) {
        pthread_mutex_lock(&d->cjob_lock);
        d->cjob_stop = 1;
        pthread_cond_broadcast(&d->cjob_cond);
        pthread_mutex_unlock(&d->cjob_lock);
        pthread_join(d->copy_helper, NULL);
        d->copy_helper_started = 0;
    }
    dce_teardown_codec(d);
    for (int p = 0; p < 2; p++) {
        for (int i = 0; i < d->port_buf_count[p]; i++) {
            if (d->port_buf_owned[p][i] && d->port_bufs[p][i]->pBuffer)
                free(d->port_bufs[p][i]->pBuffer);
            free(d->port_bufs[p][i]);
        }
        d->port_buf_count[p] = 0;
    }
    pthread_cond_destroy(&d->cjob_cond);
    pthread_mutex_destroy(&d->cjob_lock);
    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->lock);
    double span_s = (d->frames_decoded > 1 && d->last_frame_ms > d->first_frame_ms)
                    ? (d->last_frame_ms - d->first_frame_ms) / 1000.0 : 0.0;
    double fps = (span_s > 0.01) ? ((double)(d->frames_decoded - 1) / span_s) : 0.0;
    double avg_dec = (d->frames_fed > 0) ? (d->total_dec_ms / d->frames_fed) : 0.0;
    double avg_cpy = (d->frames_decoded > 0) ? (d->total_copy_ms / d->frames_decoded) : 0.0;
    omx_log("Destroyed %s (decoded=%d/%d frames in %.2fs = %.1f fps, avg dec=%.2fms neon=%.2fms)",
            d->ci->omx_name, d->frames_decoded, d->frames_fed, span_s, fps, avg_dec, avg_cpy);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_use_egl_image(OMX_HANDLETYPE h, OMX_BUFFERHEADERTYPE **b, OMX_U32 p, OMX_PTR a, void *img) {
    (void)h; (void)b; (void)p; (void)a; (void)img;
    return OMX_ErrorNotImplemented;
}

static OMX_ERRORTYPE pb_role_enum(OMX_HANDLETYPE h, OMX_U8 *role, OMX_U32 idx) {
    PbAvcDec *d = (PbAvcDec *)h;
    if (idx != 0) return OMX_ErrorNoMore;
    if (role) strcpy((char *)role, d->ci->omx_role);
    return OMX_ErrorNone;
}

/* ---- Android 4.3 OMXPluginBase C++ vtable implementation (pure C ABI) ---- */

typedef struct {
    void **vptr;
} PbOMXPlugin;

extern OMX_ERRORTYPE pb_sw_vp9_create(OMX_COMPONENTTYPE **out_comp, OMX_PTR appData, OMX_CALLBACKTYPE *cbs);
extern OMX_ERRORTYPE pb_sw_opus_create(OMX_COMPONENTTYPE **out_comp, OMX_PTR appData, OMX_CALLBACKTYPE *cbs);

static void pb_plugin_d1(void *self) { (void)self; }
static void pb_plugin_d0(void *self) { free(self); }

static OMX_ERRORTYPE pb_make_component(
    void *self, const char *name, const OMX_CALLBACKTYPE *callbacks,
    OMX_PTR appData, OMX_COMPONENTTYPE **component)
{
    (void)self;
    if (!name || !callbacks || !component) return OMX_ErrorBadParameter;
    if (strcmp(name, "OMX.playbook.video.decoder.vp9") == 0) {
        return pb_sw_vp9_create(component, appData, (OMX_CALLBACKTYPE *)callbacks);
    }
    if (strcmp(name, "OMX.playbook.audio.decoder.opus") == 0) {
        return pb_sw_opus_create(component, appData, (OMX_CALLBACKTYPE *)callbacks);
    }
    const PbCodecInfo *ci = find_codec_by_name(name);
    if (!ci)
        return OMX_ErrorComponentNotFound;
    if (ensure_dce_engine() != 0)
        return OMX_ErrorInsufficientResources;

    PbAvcDec *d = (PbAvcDec *)calloc(1, sizeof(PbAvcDec));
    if (!d) return OMX_ErrorInsufficientResources;

    d->ci = ci;
    d->comp.nSize = sizeof(OMX_COMPONENTTYPE);
    d->comp.nVersion = 0x00000101u;
    d->comp.pComponentPrivate = d;
    d->comp.pApplicationPrivate = appData;
    d->comp.GetComponentVersion = pb_get_component_version;
    d->comp.SendCommand = pb_send_command;
    d->comp.GetParameter = pb_get_parameter;
    d->comp.SetParameter = pb_set_parameter;
    d->comp.GetConfig = pb_get_config;
    d->comp.SetConfig = pb_set_config;
    d->comp.GetExtensionIndex = pb_get_extension_index;
    d->comp.GetState = pb_get_state;
    d->comp.ComponentTunnelRequest = pb_tunnel_request;
    d->comp.UseBuffer = pb_use_buffer;
    d->comp.AllocateBuffer = pb_allocate_buffer;
    d->comp.FreeBuffer = pb_free_buffer;
    d->comp.EmptyThisBuffer = pb_empty_this_buffer;
    d->comp.FillThisBuffer = pb_fill_this_buffer;
    d->comp.SetCallbacks = pb_set_callbacks;
    d->comp.ComponentDeInit = pb_component_deinit;
    d->comp.UseEGLImage = pb_use_egl_image;
    d->comp.ComponentRoleEnum = pb_role_enum;

    d->cbs = *callbacks;
    d->appData = appData;
    d->state = OMX_StateLoaded;
    d->need_csd = 1;

    /* Initialize Port 0 (compressed video input) */
    d->port[0].nSize = sizeof(OMX_PARAM_PORTDEFINITIONTYPE);
    d->port[0].nVersion = 0x00000101u;
    d->port[0].nPortIndex = 0;
    d->port[0].eDir = OMX_DirInput;
    d->port[0].nBufferCountMin = 2;
    d->port[0].nBufferCountActual = 4;
    d->port[0].nBufferSize = 1024u * 1024u;
    d->port[0].bEnabled = OMX_TRUE;
    d->port[0].eDomain = OMX_PortDomainVideo;
    d->port[0].video.eCompressionFormat = ci->omx_coding;
    d->port[0].video.eColorFormat = OMX_COLOR_FormatUnused;
    d->port[0].nBufferAlignment = 16;

    /* Initialize Port 1 (I420 output) */
    d->port[1].nSize = sizeof(OMX_PARAM_PORTDEFINITIONTYPE);
    d->port[1].nVersion = 0x00000101u;
    d->port[1].nPortIndex = 1;
    d->port[1].eDir = OMX_DirOutput;
    d->port[1].nBufferCountMin = 2;
    d->port[1].nBufferCountActual = 4;
    d->port[1].bEnabled = OMX_TRUE;
    d->port[1].eDomain = OMX_PortDomainVideo;
    d->port[1].video.eCompressionFormat = OMX_VIDEO_CodingUnused;
    d->port[1].video.eColorFormat = OMX_COLOR_FormatYUV420Planar;
    d->port[1].nBufferAlignment = 16;

    update_port_geometry(d, 1280, 720);

    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->cond, NULL);
    pthread_mutex_init(&d->cjob_lock, NULL);
    pthread_cond_init(&d->cjob_cond, NULL);
    if (pthread_create(&d->copy_helper, NULL, copy_helper_main, d) == 0) {
        d->copy_helper_started = 1;
    }
    if (pthread_create(&d->out_worker, NULL, out_worker_main, d) == 0) {
        d->out_worker_started = 1;
    }
    if (!d->out_worker_started || pthread_create(&d->worker, NULL, worker_main, d) != 0) {
        d->stopping = 1;
        pthread_cond_broadcast(&d->cond);
        if (d->out_worker_started) pthread_join(d->out_worker, NULL);
        if (d->copy_helper_started) {
            pthread_mutex_lock(&d->cjob_lock);
            d->cjob_stop = 1;
            pthread_cond_broadcast(&d->cjob_cond);
            pthread_mutex_unlock(&d->cjob_lock);
            pthread_join(d->copy_helper, NULL);
        }
        pthread_cond_destroy(&d->cjob_cond);
        pthread_mutex_destroy(&d->cjob_lock);
        pthread_cond_destroy(&d->cond);
        pthread_mutex_destroy(&d->lock);
        free(d);
        return OMX_ErrorInsufficientResources;
    }
    d->worker_started = 1;
    *component = &d->comp;
    omx_log("Created %s (%p)", ci->omx_name, d);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_destroy_component(void *self, OMX_COMPONENTTYPE *component) {
    (void)self;
    if (!component) return OMX_ErrorBadParameter;
    if (component->ComponentDeInit) {
        component->ComponentDeInit(component);
    }
    free(component);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_enumerate_components(void *self, OMX_STRING name, size_t size, OMX_U32 index) {
    (void)self;
    const char *cname = NULL;
    if (index < PB_CODEC_COUNT) cname = g_codecs[index].omx_name;
    else if (index == PB_CODEC_COUNT) cname = "OMX.playbook.video.decoder.vp9";
    else if (index == PB_CODEC_COUNT + 1) cname = "OMX.playbook.audio.decoder.opus";
    else return OMX_ErrorNoMore;
    if (name && size > 0) {
        snprintf(name, size, "%s", cname);
    }
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE pb_get_roles(void *self, const char *name, void *roles_vec) {
    (void)self;
    const char *role = NULL;
    const PbCodecInfo *ci = find_codec_by_name(name);
    if (ci) role = ci->omx_role;
    else if (name && strcmp(name, "OMX.playbook.video.decoder.vp9") == 0) role = "video_decoder.vp9";
    else if (name && strcmp(name, "OMX.playbook.audio.decoder.opus") == 0) role = "audio_decoder.opus";
    else return OMX_ErrorComponentNotFound;
    if (roles_vec) {
        typedef void (*fn_s8_ctor)(void *, const char *);
        typedef void (*fn_s8_dtor)(void *);
        typedef int  (*fn_vec_clear)(void *);
        typedef int  (*fn_vec_add)(void *, const void *);
        static fn_s8_ctor s8_ctor = NULL;
        static fn_s8_dtor s8_dtor = NULL;
        static fn_vec_clear vec_clear = NULL;
        static fn_vec_add vec_add = NULL;
        if (!s8_ctor) {
            void *hu = dlopen("/var/bb10rt/native/system/lib/libutils.so", RTLD_LAZY | RTLD_LOCAL);
            if (hu) {
                s8_ctor   = (fn_s8_ctor)dlsym(hu, "_ZN7android7String8C1EPKc");
                s8_dtor   = (fn_s8_dtor)dlsym(hu, "_ZN7android7String8D1Ev");
                vec_clear = (fn_vec_clear)dlsym(hu, "_ZN7android10VectorImpl5clearEv");
                vec_add   = (fn_vec_add)dlsym(hu, "_ZN7android10VectorImpl3addEPKv");
            }
        }
        if (s8_ctor && s8_dtor && vec_clear && vec_add) {
            void *s8_obj[2] = {0, 0}; /* android::String8 is 1 pointer (4 bytes) */
            vec_clear(roles_vec);
            s8_ctor(s8_obj, role);
            vec_add(roles_vec, s8_obj);
            s8_dtor(s8_obj);
        }
    }
    return OMX_ErrorNone;
}

static void *g_plugin_vtable[6] = {
    (void *)&pb_plugin_d1,
    (void *)&pb_plugin_d0,
    (void *)&pb_make_component,
    (void *)&pb_destroy_component,
    (void *)&pb_enumerate_components,
    (void *)&pb_get_roles,
};

void *createOMXPlugin(void) {
    PbOMXPlugin *p = (PbOMXPlugin *)calloc(1, sizeof(PbOMXPlugin));
    if (!p) return NULL;
    p->vptr = g_plugin_vtable;
    static int logged = 0;
    if (!logged) {
        logged = 1;
        omx_log("createOMXPlugin() -> %p (PlayBook OMAP4430 IVA-HD Ducati DCE)", p);
    }
    return p;
}

void *__pb_createOMXPlugin_cpp(void) __asm__("_ZN7android15createOMXPluginEv");
void *__pb_createOMXPlugin_cpp(void) {
    return createOMXPlugin();
}
