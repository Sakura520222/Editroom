#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#endif

#include "export_audio.h"
#include "loudness.h"
#include "scrub_audio_internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <glib/gstdio.h>
#include <framework/mlt_audio.h>
#include <framework/mlt_deque.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_pool.h>
#include <libavutil/intreadwrite.h>

typedef struct {
    FILE *stream;
    char *path;
} AudioSpool;

struct ErExportAudio {
    AudioSpool spool;
    GArray *offsets;
    GMutex lock;
    gint *failed;
};

enum { frame_bytes = ER_AUDIO_MIX_CHANNELS * sizeof(float) };
_Static_assert((int)ER_AUDIO_MIX_RATE == (int)ER_LOUDNESS_RATE &&
               (int)ER_AUDIO_MIX_CHANNELS == (int)ER_LOUDNESS_CHANNELS,
               "The export mix and loudness processor must use the same format.");

static void close_spool(AudioSpool *spool)
{
    if (spool->stream)
        fclose(spool->stream);
    if (spool->path)
        g_unlink(spool->path);
    g_clear_pointer(&spool->path, g_free);
}

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(AudioSpool, close_spool)

static gboolean spool_error(GError **error, const char *message)
{
    const int saved = errno;
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(saved), "%s：%s", message, g_strerror(saved));
    return FALSE;
}

static gboolean open_spool(AudioSpool *spool, GError **error)
{
    int fd = g_file_open_tmp("editroom-loudness-XXXXXX", &spool->path, error);
    if (fd < 0)
        return FALSE;
#ifdef G_OS_WIN32
    spool->stream = _fdopen(fd, "w+b");
#else
    spool->stream = fdopen(fd, "w+b");
#endif
    if (spool->stream)
        return TRUE;
    spool_error(error, "无法打开响度处理临时文件");
    g_close(fd, NULL);
    return FALSE;
}

typedef struct {
    FILE *stream;
    GArray *offsets;
    guint64 written;
} MixSpool;

static gboolean spool_mix(const guint8 *pcm, int samples, gint64 total_samples, gpointer data, GError **error)
{
    (void)total_samples;
    MixSpool *spool = data;
#if G_BYTE_ORDER == G_LITTLE_ENDIAN
    if (fwrite(pcm, frame_bytes, (gsize)samples, spool->stream) != (gsize)samples)
        return spool_error(error, "无法写入响度处理临时文件");
#else
    for (gsize i = 0; i < (gsize)samples * ER_AUDIO_MIX_CHANNELS; i++) {
        const guint32 word = AV_RL32(pcm + i * sizeof(float));
        if (fwrite(&word, sizeof(word), 1, spool->stream) != 1)
            return spool_error(error, "无法写入响度处理临时文件");
    }
#endif
    spool->written += samples;
    g_array_append_val(spool->offsets, spool->written);
    return TRUE;
}

ErExportAudio *er_export_audio_prepare(const ErProject *project, double target_lufs, double ceiling_dbtp,
                                       GCancellable *cancellable, GError **error)
{
    g_auto(AudioSpool) source = {0};
    g_autoptr(ErExportAudio) audio = g_new0(ErExportAudio, 1);
    g_mutex_init(&audio->lock);
    audio->offsets = g_array_new(FALSE, FALSE, sizeof(guint64));
    MixSpool mix = {NULL, audio->offsets, 0};
    g_array_append_val(audio->offsets, mix.written);
    if (g_cancellable_set_error_if_cancelled(cancellable, error) || !open_spool(&source, error))
        return NULL;
    mix.stream = source.stream;
    if (!er_media_read_audio_mix_float(project, spool_mix, &mix, cancellable, error))
        return NULL;
    if (fflush(source.stream)) {
        spool_error(error, "无法完成响度处理输入");
        return NULL;
    }
    if (!open_spool(&audio->spool, error) ||
        !er_loudness_normalize(source.stream, audio->spool.stream, mix.written,
                               target_lufs, ceiling_dbtp, cancellable, NULL, error))
        return NULL;
    return g_steal_pointer(&audio);
}

void er_export_audio_free(ErExportAudio *audio)
{
    if (!audio)
        return;
    close_spool(&audio->spool);
    g_array_unref(audio->offsets);
    g_mutex_clear(&audio->lock);
    g_free(audio);
}

static gboolean read_normalized(ErExportAudio *audio, guint64 start, int frames, float *pcm)
{
    if (start > G_MAXINT64 / frame_bytes)
        return FALSE;
    const gint64 offset = start * frame_bytes;
    g_mutex_lock(&audio->lock);
#ifdef G_OS_WIN32
    const gboolean sought = _fseeki64(audio->spool.stream, offset, SEEK_SET) == 0;
#else
    const gboolean sought = fseeko(audio->spool.stream, (off_t)offset, SEEK_SET) == 0;
#endif
    const gboolean read = sought && fread(pcm, frame_bytes, (gsize)frames, audio->spool.stream) == (gsize)frames;
    g_mutex_unlock(&audio->lock);
    return read;
}

static int normalized_frame_audio(mlt_frame frame, void **buffer, mlt_audio_format *format,
                                  int *frequency, int *channels, int *samples)
{
    mlt_filter filter = mlt_frame_pop_audio(frame);
    ErExportAudio *audio = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-export-audio", NULL);
    const mlt_position position = mlt_frame_get_position(frame);
    /* MLT can pull audio during read-ahead and again during encoding. A
     * subsequent pull must use this frame's cached PCM, not the original mix. */
    while (mlt_deque_count(MLT_FRAME_AUDIO_STACK(frame)))
        mlt_frame_pop_audio(frame);
    *buffer = NULL;
    if (position >= 0 && (guint64)position + 1 < audio->offsets->len) {
        const guint64 first = g_array_index(audio->offsets, guint64, position);
        const guint64 last = g_array_index(audio->offsets, guint64, position + 1);
        const int count = (int)(last - first);
        const int bytes = count * frame_bytes;
        float *pcm = mlt_pool_alloc(bytes);
        if (pcm && read_normalized(audio, first, count, pcm)) {
            const gboolean integer = *format == mlt_audio_s32le;
            if (integer) {
                for (int i = 0; i < count * ER_AUDIO_MIX_CHANNELS; i++) {
                    const double value = pcm[i] * 2147483648.0;
                    const gint32 fixed = (gint32)llrint(CLAMP(value, (double)G_MININT32, (double)G_MAXINT32));
                    AV_WL32((guint8 *)pcm + i * sizeof(float), (guint32)fixed);
                }
            }
#if G_BYTE_ORDER != G_LITTLE_ENDIAN
            else {
                for (int i = 0; i < count * ER_AUDIO_MIX_CHANNELS; i++) {
                    guint32 word;
                    memcpy(&word, &pcm[i], sizeof(word));
                    AV_WL32((guint8 *)pcm + i * sizeof(float), word);
                }
            }
#endif
            *buffer = pcm;
            *format = integer ? mlt_audio_s32le : mlt_audio_f32le;
            *frequency = ER_AUDIO_MIX_RATE;
            *channels = ER_AUDIO_MIX_CHANNELS;
            *samples = count;
            const int result = mlt_frame_set_audio(frame, pcm, *format, bytes, mlt_pool_release);
            if (result)
                g_atomic_int_set(audio->failed, TRUE);
            return result;
        }
        if (pcm)
            mlt_pool_release(pcm);
    }
    *samples = 0;
    g_atomic_int_set(audio->failed, TRUE);
    return 1;
}

static mlt_frame normalized_frame(mlt_filter filter, mlt_frame frame)
{
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "test_audio", 0);
    mlt_frame_push_audio(frame, filter);
    /* The MLT audio frame API stores its callback as data on this stack. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    mlt_frame_push_audio(frame, (void *)normalized_frame_audio);
#pragma GCC diagnostic pop
    return frame;
}

gboolean er_export_audio_attach(ErExportAudio *audio, mlt_service service, gint *failed, GError **error)
{
    mlt_filter filter = mlt_filter_new();
    if (filter) {
        audio->failed = failed;
        filter->process = normalized_frame;
        mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-export-audio", audio, 0, NULL, NULL);
        const int result = mlt_service_attach(service, filter);
        mlt_filter_close(filter);
        if (!result)
            return TRUE;
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立响度处理音轨。");
    return FALSE;
}
