/* Native QNX 6.5 / BB10 GStreamer 1.0 media plugin (libgstqnxmedia.so):
 *   - qnxaudiosink      : Audio playback via QNX <sys/asoundlib.h> (S16LE PCM)
 *   - qnxaudiosrc       : Microphone capture via QNX <sys/asoundlib.h> (S16LE PCM)
 *   - qnxcamerasrc      : Camera capture via BlackBerry <camera/camera_api.h> (NV12/BGRA)
 *   - qnxdeviceprovider : GstDeviceProvider exposing QNX mic & front/rear cameras
 *                         to WebKit's GStreamerCaptureDeviceManager (getUserMedia).
 *
 * Works on both BlackBerry PlayBook (QNX 6.5) and BlackBerry 10 (QNX 8.0).
 */

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/asoundlib.h>
#include <unistd.h>

#include <camera/camera_api.h>

#include <gst/audio/gstaudiosink.h>
#include <gst/audio/gstaudiosrc.h>
#include <gst/base/gstpushsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

/* =========================================================================
 * 1. qnxaudiosink (QNX ALSA PCM playback via libasound)
 * ========================================================================= */

#define GST_TYPE_QNX_AUDIO_SINK (gst_qnx_audio_sink_get_type())

typedef struct {
    GstAudioSink parent;
    pthread_mutex_t pcm_lock;
    snd_pcm_t *pcm;
    gint resetting;
    guint last_delay;
    int frag_size;
    int rate;
    int channels;
} GstQnxAudioSink;

typedef struct {
    GstAudioSinkClass parent_class;
} GstQnxAudioSinkClass;

GType gst_qnx_audio_sink_get_type(void);
G_DEFINE_TYPE(GstQnxAudioSink, gst_qnx_audio_sink, GST_TYPE_AUDIO_SINK)

static GstStaticPadTemplate qnx_audio_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "audio/x-raw, "
        "format = (string) S16LE, "
        "layout = (string) interleaved, "
        "rate = (int) [ 8000, 48000 ], "
        "channels = (int) [ 1, 2 ]"));

static gboolean qnx_audio_sink_open(GstAudioSink *asink)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    pthread_mutex_lock(&self->pcm_lock);
    int card = 0, dev = 0;
    int rc = snd_pcm_open_preferred(&self->pcm, &card, &dev, SND_PCM_OPEN_PLAYBACK);
    if (rc < 0) {
        GST_ERROR_OBJECT(self, "snd_pcm_open_preferred(PLAYBACK) failed: %s", snd_strerror(rc));
        self->pcm = NULL;
        pthread_mutex_unlock(&self->pcm_lock);
        return FALSE;
    }
    g_atomic_int_set(&self->resetting, 0);
    g_atomic_int_set((gint *)&self->last_delay, 0);
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gboolean qnx_audio_sink_prepare(GstAudioSink *asink, GstAudioRingBufferSpec *spec)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    pthread_mutex_lock(&self->pcm_lock);
    if (!self->pcm) {
        pthread_mutex_unlock(&self->pcm_lock);
        return FALSE;
    }

    snd_pcm_channel_params_t pp;
    memset(&pp, 0, sizeof(pp));
    pp.channel = SND_PCM_CHANNEL_PLAYBACK;
    pp.mode = SND_PCM_MODE_BLOCK;
    pp.format.interleave = 1;
    pp.format.format = SND_PCM_SFMT_S16_LE;
    pp.format.rate = (int)GST_AUDIO_INFO_RATE(&spec->info);
    pp.format.voices = (int)GST_AUDIO_INFO_CHANNELS(&spec->info);
    pp.start_mode = SND_PCM_START_DATA;
    pp.stop_mode = SND_PCM_STOP_STOP;
    pp.buf.block.frag_size = 4096;
    pp.buf.block.frags_max = 6;
    pp.buf.block.frags_min = 1;

    int rc = snd_pcm_plugin_params(self->pcm, &pp);
    if (rc < 0) {
        /* Fallback to PlayBook's native 48000 Hz stereo if requested rate fails */
        pp.format.rate = 48000;
        pp.format.voices = 2;
        rc = snd_pcm_plugin_params(self->pcm, &pp);
        if (rc < 0) {
            GST_ERROR_OBJECT(self, "snd_pcm_plugin_params failed: %s", snd_strerror(rc));
            pthread_mutex_unlock(&self->pcm_lock);
            return FALSE;
        }
    }

    rc = snd_pcm_plugin_prepare(self->pcm, SND_PCM_CHANNEL_PLAYBACK);
    if (rc < 0) {
        GST_ERROR_OBJECT(self, "snd_pcm_plugin_prepare failed: %s", snd_strerror(rc));
        pthread_mutex_unlock(&self->pcm_lock);
        return FALSE;
    }

    snd_pcm_channel_setup_t setup;
    memset(&setup, 0, sizeof(setup));
    setup.channel = SND_PCM_CHANNEL_PLAYBACK;
    int bpf = pp.format.voices * 2;
    if (bpf <= 0)
        bpf = 4;
    if (snd_pcm_plugin_setup(self->pcm, &setup) == 0 && setup.buf.block.frag_size >= bpf)
        self->frag_size = (setup.buf.block.frag_size / bpf) * bpf;
    else
        self->frag_size = (4096 / bpf) * bpf;

    self->rate = pp.format.rate;
    self->channels = pp.format.voices;
    g_atomic_int_set(&self->resetting, 0);
    g_atomic_int_set((gint *)&self->last_delay, 0);
    spec->segsize = self->frag_size;
    spec->segtotal = 6;
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gboolean qnx_audio_sink_unprepare(GstAudioSink *asink)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    g_atomic_int_set(&self->resetting, 1);
    pthread_mutex_lock(&self->pcm_lock);
    if (self->pcm)
        snd_pcm_plugin_flush(self->pcm, SND_PCM_CHANNEL_PLAYBACK);
    g_atomic_int_set((gint *)&self->last_delay, 0);
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gboolean qnx_audio_sink_close(GstAudioSink *asink)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    g_atomic_int_set(&self->resetting, 1);
    pthread_mutex_lock(&self->pcm_lock);
    if (self->pcm) {
        snd_pcm_close(self->pcm);
        self->pcm = NULL;
    }
    g_atomic_int_set((gint *)&self->last_delay, 0);
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gint qnx_audio_sink_write(GstAudioSink *asink, gpointer data, guint length)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    if (g_atomic_int_get(&self->resetting))
        return 0;

    pthread_mutex_lock(&self->pcm_lock);
    if (!self->pcm) {
        pthread_mutex_unlock(&self->pcm_lock);
        return -1;
    }
    if (g_atomic_int_get(&self->resetting)) {
        pthread_mutex_unlock(&self->pcm_lock);
        return 0;
    }
    ssize_t w = snd_pcm_plugin_write(self->pcm, data, length);
    if (w < 0 && !g_atomic_int_get(&self->resetting)) {
        snd_pcm_channel_status_t st;
        memset(&st, 0, sizeof(st));
        st.channel = SND_PCM_CHANNEL_PLAYBACK;
        if (snd_pcm_plugin_status(self->pcm, &st) == 0 &&
            (st.status == SND_PCM_STATUS_UNDERRUN || st.status == SND_PCM_STATUS_READY)) {
            snd_pcm_plugin_prepare(self->pcm, SND_PCM_CHANNEL_PLAYBACK);
            w = snd_pcm_plugin_write(self->pcm, data, length);
        }
    }
    pthread_mutex_unlock(&self->pcm_lock);
    return (gint)w;
}

static guint qnx_audio_sink_delay(GstAudioSink *asink)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    if (g_atomic_int_get(&self->resetting))
        return 0;
    /* QNX libasound snd_pcm_plugin_* is not thread-safe: never call
     * snd_pcm_plugin_status concurrently with snd_pcm_plugin_write/flush.
     * Use trylock so audio clock queries never stall on a blocked write. */
    if (pthread_mutex_trylock(&self->pcm_lock) != 0)
        return (guint)g_atomic_int_get((gint *)&self->last_delay);

    guint d = 0;
    if (self->pcm && self->channels > 0) {
        snd_pcm_channel_status_t st;
        memset(&st, 0, sizeof(st));
        st.channel = SND_PCM_CHANNEL_PLAYBACK;
        if (snd_pcm_plugin_status(self->pcm, &st) == 0 && st.count > 0)
            d = (guint)(st.count / (self->channels * 2));
    }
    g_atomic_int_set((gint *)&self->last_delay, (gint)d);
    pthread_mutex_unlock(&self->pcm_lock);
    return d;
}

static void qnx_audio_sink_reset(GstAudioSink *asink)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)asink;
    g_atomic_int_set(&self->resetting, 1);
    pthread_mutex_lock(&self->pcm_lock);
    if (self->pcm) {
        snd_pcm_plugin_flush(self->pcm, SND_PCM_CHANNEL_PLAYBACK);
        snd_pcm_plugin_prepare(self->pcm, SND_PCM_CHANNEL_PLAYBACK);
    }
    g_atomic_int_set((gint *)&self->last_delay, 0);
    g_atomic_int_set(&self->resetting, 0);
    pthread_mutex_unlock(&self->pcm_lock);
}

static void gst_qnx_audio_sink_finalize(GObject *obj)
{
    GstQnxAudioSink *self = (GstQnxAudioSink *)obj;
    pthread_mutex_destroy(&self->pcm_lock);
    G_OBJECT_CLASS(gst_qnx_audio_sink_parent_class)->finalize(obj);
}

static void gst_qnx_audio_sink_init(GstQnxAudioSink *self)
{
    pthread_mutex_init(&self->pcm_lock, NULL);
    self->pcm = NULL;
    self->resetting = 0;
    self->last_delay = 0;
    self->frag_size = 4096;
}

static void gst_qnx_audio_sink_class_init(GstQnxAudioSinkClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    GstAudioSinkClass *ac = GST_AUDIO_SINK_CLASS(klass);

    oc->finalize = gst_qnx_audio_sink_finalize;

    gst_element_class_set_static_metadata(
        ec, "QNX Audio Sink", "Sink/Audio",
        "Play PCM audio via QNX libasound", "BlackBerry Afterlife");
    gst_element_class_add_static_pad_template(ec, &qnx_audio_sink_tmpl);

    ac->open = qnx_audio_sink_open;
    ac->prepare = qnx_audio_sink_prepare;
    ac->unprepare = qnx_audio_sink_unprepare;
    ac->close = qnx_audio_sink_close;
    ac->write = qnx_audio_sink_write;
    ac->delay = qnx_audio_sink_delay;
    ac->reset = qnx_audio_sink_reset;
}

/* =========================================================================
 * 2. qnxaudiosrc (QNX ALSA microphone capture via libasound)
 * ========================================================================= */

#define GST_TYPE_QNX_AUDIO_SRC (gst_qnx_audio_src_get_type())

typedef struct {
    GstAudioSrc parent;
    pthread_mutex_t pcm_lock;
    snd_pcm_t *pcm;
    gint resetting;
    int frag_size;
    int channels;
} GstQnxAudioSrc;

typedef struct {
    GstAudioSrcClass parent_class;
} GstQnxAudioSrcClass;

GType gst_qnx_audio_src_get_type(void);
G_DEFINE_TYPE(GstQnxAudioSrc, gst_qnx_audio_src, GST_TYPE_AUDIO_SRC)

static GstStaticPadTemplate qnx_audio_src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "audio/x-raw, "
        "format = (string) S16LE, "
        "layout = (string) interleaved, "
        "rate = (int) [ 8000, 48000 ], "
        "channels = (int) [ 1, 2 ]"));

static gboolean qnx_audio_src_open(GstAudioSrc *asrc)
{
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)asrc;
    pthread_mutex_lock(&self->pcm_lock);
    int card = 0, dev = 0;
    int rc = snd_pcm_open_preferred(&self->pcm, &card, &dev, SND_PCM_OPEN_CAPTURE);
    if (rc < 0) {
        GST_ERROR_OBJECT(self, "snd_pcm_open_preferred(CAPTURE) failed: %s", snd_strerror(rc));
        self->pcm = NULL;
        pthread_mutex_unlock(&self->pcm_lock);
        return FALSE;
    }
    g_atomic_int_set(&self->resetting, 0);
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gboolean qnx_audio_src_prepare(GstAudioSrc *asrc, GstAudioRingBufferSpec *spec)
{
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)asrc;
    pthread_mutex_lock(&self->pcm_lock);
    if (!self->pcm) {
        pthread_mutex_unlock(&self->pcm_lock);
        return FALSE;
    }

    snd_pcm_channel_params_t pp;
    memset(&pp, 0, sizeof(pp));
    pp.channel = SND_PCM_CHANNEL_CAPTURE;
    pp.mode = SND_PCM_MODE_BLOCK;
    pp.format.interleave = 1;
    pp.format.format = SND_PCM_SFMT_S16_LE;
    pp.format.rate = (int)GST_AUDIO_INFO_RATE(&spec->info);
    pp.format.voices = (int)GST_AUDIO_INFO_CHANNELS(&spec->info);
    pp.start_mode = SND_PCM_START_DATA;
    pp.stop_mode = SND_PCM_STOP_STOP;
    pp.buf.block.frag_size = 2048;
    pp.buf.block.frags_max = 6;
    pp.buf.block.frags_min = 1;

    if (snd_pcm_plugin_params(self->pcm, &pp) < 0) {
        pp.format.rate = 44100;
        pp.format.voices = 1;
        if (snd_pcm_plugin_params(self->pcm, &pp) < 0) {
            pthread_mutex_unlock(&self->pcm_lock);
            return FALSE;
        }
    }
    if (snd_pcm_plugin_prepare(self->pcm, SND_PCM_CHANNEL_CAPTURE) < 0) {
        pthread_mutex_unlock(&self->pcm_lock);
        return FALSE;
    }

    snd_pcm_channel_setup_t setup;
    memset(&setup, 0, sizeof(setup));
    setup.channel = SND_PCM_CHANNEL_CAPTURE;
    int bpf = pp.format.voices * 2;
    if (bpf <= 0)
        bpf = 2;
    if (snd_pcm_plugin_setup(self->pcm, &setup) == 0 && setup.buf.block.frag_size >= bpf)
        self->frag_size = (setup.buf.block.frag_size / bpf) * bpf;
    else
        self->frag_size = (2048 / bpf) * bpf;

    self->channels = pp.format.voices;
    g_atomic_int_set(&self->resetting, 0);
    spec->segsize = self->frag_size;
    spec->segtotal = 6;
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gboolean qnx_audio_src_unprepare(GstAudioSrc *asrc)
{
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)asrc;
    g_atomic_int_set(&self->resetting, 1);
    pthread_mutex_lock(&self->pcm_lock);
    if (self->pcm)
        snd_pcm_plugin_flush(self->pcm, SND_PCM_CHANNEL_CAPTURE);
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static gboolean qnx_audio_src_close(GstAudioSrc *asrc)
{
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)asrc;
    g_atomic_int_set(&self->resetting, 1);
    pthread_mutex_lock(&self->pcm_lock);
    if (self->pcm) {
        snd_pcm_close(self->pcm);
        self->pcm = NULL;
    }
    pthread_mutex_unlock(&self->pcm_lock);
    return TRUE;
}

static guint qnx_audio_src_read(GstAudioSrc *asrc, gpointer data, guint length, GstClockTime *timestamp)
{
    (void)timestamp;
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)asrc;
    if (g_atomic_int_get(&self->resetting))
        return 0;

    pthread_mutex_lock(&self->pcm_lock);
    if (!self->pcm) {
        pthread_mutex_unlock(&self->pcm_lock);
        return (guint)-1;
    }
    if (g_atomic_int_get(&self->resetting)) {
        pthread_mutex_unlock(&self->pcm_lock);
        return 0;
    }
    ssize_t r = snd_pcm_plugin_read(self->pcm, data, length);
    if (r < 0 && !g_atomic_int_get(&self->resetting)) {
        snd_pcm_plugin_prepare(self->pcm, SND_PCM_CHANNEL_CAPTURE);
        r = snd_pcm_plugin_read(self->pcm, data, length);
    }
    pthread_mutex_unlock(&self->pcm_lock);
    return r < 0 ? 0 : (guint)r;
}

static guint qnx_audio_src_delay(GstAudioSrc *asrc)
{
    (void)asrc;
    return 0;
}

static void qnx_audio_src_reset(GstAudioSrc *asrc)
{
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)asrc;
    g_atomic_int_set(&self->resetting, 1);
    pthread_mutex_lock(&self->pcm_lock);
    if (self->pcm) {
        snd_pcm_plugin_flush(self->pcm, SND_PCM_CHANNEL_CAPTURE);
        snd_pcm_plugin_prepare(self->pcm, SND_PCM_CHANNEL_CAPTURE);
    }
    g_atomic_int_set(&self->resetting, 0);
    pthread_mutex_unlock(&self->pcm_lock);
}

static void gst_qnx_audio_src_finalize(GObject *obj)
{
    GstQnxAudioSrc *self = (GstQnxAudioSrc *)obj;
    pthread_mutex_destroy(&self->pcm_lock);
    G_OBJECT_CLASS(gst_qnx_audio_src_parent_class)->finalize(obj);
}

static void gst_qnx_audio_src_init(GstQnxAudioSrc *self)
{
    pthread_mutex_init(&self->pcm_lock, NULL);
    self->pcm = NULL;
    self->resetting = 0;
    self->frag_size = 2048;
}

static void gst_qnx_audio_src_class_init(GstQnxAudioSrcClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    GstAudioSrcClass *ac = GST_AUDIO_SRC_CLASS(klass);

    oc->finalize = gst_qnx_audio_src_finalize;

    gst_element_class_set_static_metadata(
        ec, "QNX Audio Source", "Source/Audio",
        "Capture microphone PCM via QNX libasound", "BlackBerry Afterlife");
    gst_element_class_add_static_pad_template(ec, &qnx_audio_src_tmpl);

    ac->open = qnx_audio_src_open;
    ac->prepare = qnx_audio_src_prepare;
    ac->unprepare = qnx_audio_src_unprepare;
    ac->close = qnx_audio_src_close;
    ac->read = qnx_audio_src_read;
    ac->delay = qnx_audio_src_delay;
    ac->reset = qnx_audio_src_reset;
}

/* =========================================================================
 * 3. qnxcamerasrc (BlackBerry Camera API -> GstPushSrc NV12/BGRA frames)
 * ========================================================================= */

#define GST_TYPE_QNX_CAMERA_SRC (gst_qnx_camera_src_get_type())

enum {
    PROP_CAM_0 = 0,
    PROP_CAM_UNIT,
};

typedef struct {
    GstPushSrc parent;
    int unit; /* CAMERA_UNIT_FRONT or CAMERA_UNIT_REAR */
    camera_handle_t handle;
    bool running;
    int width;
    int height;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    uint8_t *latest_frame;
    size_t latest_size;
    bool has_frame;
    bool unlocking;
    guint64 frame_idx;
} GstQnxCameraSrc;

typedef struct {
    GstPushSrcClass parent_class;
} GstQnxCameraSrcClass;

GType gst_qnx_camera_src_get_type(void);
G_DEFINE_TYPE(GstQnxCameraSrc, gst_qnx_camera_src, GST_TYPE_PUSH_SRC)

static GstStaticPadTemplate qnx_camera_src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "video/x-raw, "
        "format = (string) NV12, "
        "width = (int) 640, "
        "height = (int) 480, "
        "framerate = (fraction) 15/1"));

static void qnx_camera_vf_cb(camera_handle_t handle, camera_buffer_t *buf, void *arg)
{
    (void)handle;
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)arg;
    if (!buf || !buf->framebuf)
        return;

    size_t dst_w = (size_t)self->width;
    size_t dst_h = (size_t)self->height;
    size_t expected = dst_w * dst_h * 3 / 2;

    pthread_mutex_lock(&self->lock);
    /* Skip copying if previous frame is still unread by GStreamer */
    if (self->unlocking || !self->latest_frame || self->has_frame) {
        pthread_mutex_unlock(&self->lock);
        return;
    }

    if (buf->frametype == CAMERA_FRAMETYPE_NV12) {
        uint32_t w = buf->framedesc.nv12.width;
        uint32_t h = buf->framedesc.nv12.height;
        uint32_t y_stride = buf->framedesc.nv12.stride;
        uint32_t uv_stride = buf->framedesc.nv12.uv_stride;
        int64_t uv_off = buf->framedesc.nv12.uv_offset;
        if (uv_stride == 0)
            uv_stride = y_stride;
        if (w > 0 && h > 0 && y_stride >= w && uv_stride >= w && uv_off > 0) {
            uint8_t *dst_y = self->latest_frame;
            uint8_t *dst_uv = dst_y + dst_w * dst_h;
            const uint8_t *src_uv = buf->framebuf + uv_off;

            if (w == dst_w && h == dst_h) {
                for (uint32_t r = 0; r < h; r++)
                    memcpy(dst_y + r * dst_w, buf->framebuf + r * y_stride, dst_w);
                for (uint32_t r = 0; r < h / 2; r++)
                    memcpy(dst_uv + r * dst_w, src_uv + r * uv_stride, dst_w);
            } else if (w <= 2048 && dst_w <= 1024) {
                /* Precompute x lookup tables (zero divisions in pixel loop) and
                 * burst-memcpy each source row out of uncached camera TILER memory. */
                uint16_t xmap_y[1024];
                uint16_t xmap_uv[512];
                uint8_t row_buf[2048];
                for (size_t dx = 0; dx < dst_w; dx++)
                    xmap_y[dx] = (uint16_t)((dx * w) / dst_w);
                for (size_t dx = 0; dx < dst_w / 2; dx++)
                    xmap_uv[dx] = (uint16_t)(((dx * (w / 2)) / (dst_w / 2)) * 2);

                for (size_t dy = 0; dy < dst_h; dy++) {
                    size_t sy = (dy * h) / dst_h;
                    memcpy(row_buf, buf->framebuf + sy * y_stride, w);
                    uint8_t *drow = dst_y + dy * dst_w;
                    for (size_t dx = 0; dx < dst_w; dx++)
                        drow[dx] = row_buf[xmap_y[dx]];
                }
                for (size_t dy = 0; dy < dst_h / 2; dy++) {
                    size_t sy = (dy * (h / 2)) / (dst_h / 2);
                    memcpy(row_buf, src_uv + sy * uv_stride, w);
                    uint8_t *drow = dst_uv + dy * dst_w;
                    for (size_t dx = 0; dx < dst_w / 2; dx++) {
                        uint16_t sx = xmap_uv[dx];
                        drow[dx * 2]     = row_buf[sx];
                        drow[dx * 2 + 1] = row_buf[sx + 1];
                    }
                }
            }
            self->latest_size = expected;
            self->has_frame = true;
        }
    } else if (buf->framesize > 0) {
        size_t copy_sz = buf->framesize < expected ? (size_t)buf->framesize : expected;
        memcpy(self->latest_frame, buf->framebuf, copy_sz);
        self->latest_size = copy_sz;
        self->has_frame = true;
    }
    if (self->has_frame)
        pthread_cond_signal(&self->cond);
    pthread_mutex_unlock(&self->lock);
}

static gboolean qnx_camera_src_start(GstBaseSrc *bsrc)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)bsrc;
    self->width = 640;
    self->height = 480;
    self->frame_idx = 0;
    self->has_frame = false;
    self->unlocking = false;

    size_t sz = (size_t)self->width * (size_t)self->height * 3 / 2;
    self->latest_frame = (uint8_t *)malloc(sz);
    if (!self->latest_frame)
        return FALSE;

    camera_error_t err = camera_open((camera_unit_t)self->unit,
                                     CAMERA_MODE_RW,
                                     &self->handle);
    if (err != CAMERA_EOK) {
        GST_ERROR_OBJECT(self, "camera_open(unit=%d) failed: %d", self->unit, (int)err);
        free(self->latest_frame);
        self->latest_frame = NULL;
        return FALSE;
    }

    /* Request NV12 viewfinder without a native Screen window. Query supported
     * resolutions first (BB10 front cameras often expose portrait sizes like
     * 480x640 or 720x720 and reject hardcoded 640x480); qnx_camera_vf_cb scales
     * any arrived NV12 frame cleanly to 640x480. */
    camera_set_photovf_property(self->handle, CAMERA_IMGPROP_CREATEWINDOW, 0);
    {
        unsigned int nres = 0;
        camera_res_t res[32];
        unsigned int pick_w = 0, pick_h = 0;
        if (camera_get_photo_vf_resolutions(self->handle, 32, &nres, res) == CAMERA_EOK && nres > 0) {
            if (nres > 32)
                nres = 32;
            for (unsigned int i = 0; i < nres; i++) {
                unsigned int w = res[i].width, h = res[i].height;
                if (w == 0 || h == 0 || w > 2048)
                    continue;
                if (w == (unsigned int)self->width && h == (unsigned int)self->height) {
                    pick_w = w; pick_h = h;
                    break;
                }
                if (w >= 480 && h >= 480) {
                    if (!pick_w || (w * h < pick_w * pick_h)) {
                        pick_w = w; pick_h = h;
                    }
                }
            }
            if (!pick_w) {
                for (unsigned int i = 0; i < nres; i++) {
                    if (res[i].width > 0 && res[i].width <= 2048 && res[i].height > 0) {
                        pick_w = res[i].width; pick_h = res[i].height;
                        break;
                    }
                }
            }
        }
        if (pick_w && pick_h)
            camera_set_photovf_property(self->handle,
                                        CAMERA_IMGPROP_WIDTH, pick_w,
                                        CAMERA_IMGPROP_HEIGHT, pick_h);
        else
            camera_set_photovf_property(self->handle,
                                        CAMERA_IMGPROP_WIDTH, self->width,
                                        CAMERA_IMGPROP_HEIGHT, self->height);
    }

    err = camera_start_photo_viewfinder(self->handle, qnx_camera_vf_cb, NULL, self);
    if (err != CAMERA_EOK) {
        GST_ERROR_OBJECT(self, "camera_start_photo_viewfinder failed: %d", (int)err);
        camera_close(self->handle);
        self->handle = CAMERA_HANDLE_INVALID;
        free(self->latest_frame);
        self->latest_frame = NULL;
        return FALSE;
    }
    self->running = true;
    return TRUE;
}

static gboolean qnx_camera_src_stop(GstBaseSrc *bsrc)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)bsrc;
    pthread_mutex_lock(&self->lock);
    self->unlocking = true;
    pthread_cond_broadcast(&self->cond);
    pthread_mutex_unlock(&self->lock);

    if (self->running && self->handle != CAMERA_HANDLE_INVALID) {
        camera_stop_photo_viewfinder(self->handle);
        camera_close(self->handle);
        self->handle = CAMERA_HANDLE_INVALID;
        self->running = false;
    }
    pthread_mutex_lock(&self->lock);
    free(self->latest_frame);
    self->latest_frame = NULL;
    self->has_frame = false;
    pthread_mutex_unlock(&self->lock);
    return TRUE;
}

static gboolean qnx_camera_src_unlock(GstBaseSrc *bsrc)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)bsrc;
    pthread_mutex_lock(&self->lock);
    self->unlocking = true;
    pthread_cond_broadcast(&self->cond);
    pthread_mutex_unlock(&self->lock);
    return TRUE;
}

static gboolean qnx_camera_src_unlock_stop(GstBaseSrc *bsrc)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)bsrc;
    pthread_mutex_lock(&self->lock);
    self->unlocking = false;
    pthread_mutex_unlock(&self->lock);
    return TRUE;
}

static GstFlowReturn qnx_camera_src_create(GstPushSrc *psrc, GstBuffer **outbuf)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)psrc;
    pthread_mutex_lock(&self->lock);
    while (!self->has_frame && !self->unlocking)
        pthread_cond_wait(&self->cond, &self->lock);
    if (self->unlocking || !self->latest_frame) {
        pthread_mutex_unlock(&self->lock);
        return GST_FLOW_FLUSHING;
    }
    size_t sz = self->latest_size;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, sz, NULL);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        memcpy(map.data, self->latest_frame, sz);
        gst_buffer_unmap(buf, &map);
    }
    self->has_frame = false;
    pthread_mutex_unlock(&self->lock);

    GST_BUFFER_DURATION(buf) = gst_util_uint64_scale_int(GST_SECOND, 1, 15);
    GST_BUFFER_PTS(buf) = self->frame_idx * GST_BUFFER_DURATION(buf);
    self->frame_idx++;
    *outbuf = buf;
    return GST_FLOW_OK;
}

static void qnx_camera_src_set_property(GObject *obj, guint id, const GValue *val, GParamSpec *pspec)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)obj;
    if (id == PROP_CAM_UNIT)
        self->unit = g_value_get_int(val);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
}

static void qnx_camera_src_get_property(GObject *obj, guint id, GValue *val, GParamSpec *pspec)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)obj;
    if (id == PROP_CAM_UNIT)
        g_value_set_int(val, self->unit);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
}

static void qnx_camera_src_finalize(GObject *obj)
{
    GstQnxCameraSrc *self = (GstQnxCameraSrc *)obj;
    pthread_cond_destroy(&self->cond);
    pthread_mutex_destroy(&self->lock);
    G_OBJECT_CLASS(gst_qnx_camera_src_parent_class)->finalize(obj);
}

static void gst_qnx_camera_src_init(GstQnxCameraSrc *self)
{
    self->unit = CAMERA_UNIT_FRONT;
    self->handle = CAMERA_HANDLE_INVALID;
    self->running = false;
    self->latest_frame = NULL;
    pthread_mutex_init(&self->lock, NULL);
    pthread_cond_init(&self->cond, NULL);
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
}

static void gst_qnx_camera_src_class_init(GstQnxCameraSrcClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    GstBaseSrcClass *bc = GST_BASE_SRC_CLASS(klass);
    GstPushSrcClass *pc = GST_PUSH_SRC_CLASS(klass);

    oc->set_property = qnx_camera_src_set_property;
    oc->get_property = qnx_camera_src_get_property;
    oc->finalize = qnx_camera_src_finalize;
    g_object_class_install_property(
        oc, PROP_CAM_UNIT,
        g_param_spec_int("unit", "Camera Unit", "BlackBerry camera_unit_t (1=front, 2=rear)",
                         CAMERA_UNIT_FRONT, CAMERA_UNIT_REAR, CAMERA_UNIT_FRONT,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(
        ec, "QNX Camera Source", "Source/Video",
        "Capture video frames via BlackBerry libcamapi", "BlackBerry Afterlife");
    gst_element_class_add_static_pad_template(ec, &qnx_camera_src_tmpl);

    bc->start = qnx_camera_src_start;
    bc->stop = qnx_camera_src_stop;
    bc->unlock = qnx_camera_src_unlock;
    bc->unlock_stop = qnx_camera_src_unlock_stop;
    pc->create = qnx_camera_src_create;
}

/* =========================================================================
 * 4. qnxdeviceprovider (GstDeviceProvider for WebKit getUserMedia)
 * ========================================================================= */

#define GST_TYPE_QNX_DEVICE (gst_qnx_device_get_type())

typedef struct {
    GstDevice parent;
    char element_name[32];
    int cam_unit;
} GstQnxDevice;

typedef struct {
    GstDeviceClass parent_class;
} GstQnxDeviceClass;

GType gst_qnx_device_get_type(void);
G_DEFINE_TYPE(GstQnxDevice, gst_qnx_device, GST_TYPE_DEVICE)

static GstElement *qnx_device_create_element(GstDevice *dev, const gchar *name)
{
    GstQnxDevice *self = (GstQnxDevice *)dev;
    GstElement *el = gst_element_factory_make(self->element_name, name);
    if (el && strcmp(self->element_name, "qnxcamerasrc") == 0)
        g_object_set(el, "unit", self->cam_unit, NULL);
    return el;
}

static void gst_qnx_device_init(GstQnxDevice *self)
{
    self->element_name[0] = '\0';
    self->cam_unit = CAMERA_UNIT_FRONT;
}

static void gst_qnx_device_class_init(GstQnxDeviceClass *klass)
{
    GST_DEVICE_CLASS(klass)->create_element = qnx_device_create_element;
}

static GstDevice *make_qnx_device(const char *display, const char *cls,
                                  const char *caps_str, const char *elem, int cam_unit,
                                  const char *dev_id, gboolean is_default)
{
    GstCaps *caps = gst_caps_from_string(caps_str);
    GstStructure *props = gst_structure_new(
        "qnx-device-props",
        "device.id", G_TYPE_STRING, dev_id,
        "is-default", G_TYPE_BOOLEAN, is_default,
        NULL);
    GstQnxDevice *d = g_object_new(
        GST_TYPE_QNX_DEVICE,
        "display-name", display,
        "device-class", cls,
        "caps", caps,
        "properties", props,
        NULL);
    gst_structure_free(props);
    gst_caps_unref(caps);
    g_strlcpy(d->element_name, elem, sizeof(d->element_name));
    d->cam_unit = cam_unit;
    return GST_DEVICE(d);
}

#define GST_TYPE_QNX_DEVICE_PROVIDER (gst_qnx_device_provider_get_type())

typedef struct {
    GstDeviceProvider parent;
} GstQnxDeviceProvider;

typedef struct {
    GstDeviceProviderClass parent_class;
} GstQnxDeviceProviderClass;

GType gst_qnx_device_provider_get_type(void);
G_DEFINE_TYPE(GstQnxDeviceProvider, gst_qnx_device_provider, GST_TYPE_DEVICE_PROVIDER)

static GList *qnx_device_provider_probe(GstDeviceProvider *provider)
{
    (void)provider;
    GList *list = NULL;
    list = g_list_append(list, make_qnx_device(
        "QNX Microphone", "Audio/Source",
        "audio/x-raw, format=S16LE, layout=interleaved, rate=[8000,48000], channels=[1,2]",
        "qnxaudiosrc", 0, "qnx-mic-0", TRUE));

    unsigned int n = 0;
    camera_unit_t units[4];
    if (camera_get_supported_cameras(4, &n, units) == CAMERA_EOK && n > 0) {
        for (unsigned int i = 0; i < n && i < 4; i++) {
            if (units[i] == CAMERA_UNIT_FRONT) {
                list = g_list_append(list, make_qnx_device(
                    "BlackBerry Front Camera", "Video/Source",
                    "video/x-raw, format=NV12, width=640, height=480, framerate=15/1",
                    "qnxcamerasrc", CAMERA_UNIT_FRONT, "qnx-cam-front", TRUE));
            } else if (units[i] == CAMERA_UNIT_REAR) {
                list = g_list_append(list, make_qnx_device(
                    "BlackBerry Rear Camera", "Video/Source",
                    "video/x-raw, format=NV12, width=640, height=480, framerate=15/1",
                    "qnxcamerasrc", CAMERA_UNIT_REAR, "qnx-cam-rear", FALSE));
            }
        }
    }
    return list;
}

static void gst_qnx_device_provider_init(GstQnxDeviceProvider *self)
{
    (void)self;
}

static void gst_qnx_device_provider_class_init(GstQnxDeviceProviderClass *klass)
{
    GstDeviceProviderClass *pc = GST_DEVICE_PROVIDER_CLASS(klass);
    gst_device_provider_class_set_static_metadata(
        pc, "QNX Media Device Provider", "Source/Audio/Video",
        "Enumerates QNX microphone and BlackBerry cameras", "BlackBerry Afterlife");
    pc->probe = qnx_device_provider_probe;
}

/* =========================================================================
 * Plugin entry point
 * ========================================================================= */

extern gboolean gst_qnx_ducati_register(GstPlugin *plugin);

static gboolean plugin_init(GstPlugin *plugin)
{
    gboolean ok = TRUE;
    ok &= gst_element_register(plugin, "qnxaudiosink", GST_RANK_PRIMARY, GST_TYPE_QNX_AUDIO_SINK);
    ok &= gst_element_register(plugin, "qnxaudiosrc",  GST_RANK_PRIMARY, GST_TYPE_QNX_AUDIO_SRC);
    ok &= gst_element_register(plugin, "qnxcamerasrc", GST_RANK_PRIMARY, GST_TYPE_QNX_CAMERA_SRC);
    ok &= gst_device_provider_register(plugin, "qnxdeviceprovider", GST_RANK_PRIMARY,
                                       GST_TYPE_QNX_DEVICE_PROVIDER);
    ok &= gst_qnx_ducati_register(plugin);
    return ok;
}

#ifndef PACKAGE
#define PACKAGE "qnxmedia"
#endif

GST_PLUGIN_DEFINE(
    GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    qnxmedia,
    "QNX libasound audio sink/src and BlackBerry libcamapi camera src",
    plugin_init,
    "1.0",
    "MIT/X11",
    "BlackBerry Afterlife",
    "https://github.com/veerman/blackberry-afterlife")
