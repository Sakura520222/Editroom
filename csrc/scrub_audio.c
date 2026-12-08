#include "scrub_audio_internal.h"

#include <libavutil/error.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/mathematics.h>
#include <libswresample/swresample.h>
#include <math.h>

enum { SCRUB_FRAME_BYTES = ER_SCRUB_AUDIO_CHANNELS * ER_SCRUB_AUDIO_SAMPLE_BYTES };

typedef struct {
    SwrContext *resampler;
    guint32 *input;
    gsize input_values;
    guint8 *output;
    gint64 capacity, written;
} MixResampler;

static gboolean conversion_error(int result, GError **error)
{
    char detail[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(result, detail, sizeof(detail));
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法转换拖动预听音频：%s", detail);
    return FALSE;
}

static gboolean prepare_resampler(MixResampler *mix, gint64 total_samples, GError **error)
{
    mix->capacity = av_rescale_rnd(total_samples, ER_SCRUB_AUDIO_RATE, ER_AUDIO_MIX_RATE, AV_ROUND_UP);
    if (mix->capacity < 1 || (guint64)mix->capacity > G_MAXSIZE / SCRUB_FRAME_BYTES) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "拖动预听音频超出可分配范围。");
        return FALSE;
    }
    mix->output = g_try_malloc((gsize)mix->capacity * SCRUB_FRAME_BYTES);
    if (!mix->output) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "无法分配拖动预听音频。");
        return FALSE;
    }

    const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    int result = swr_alloc_set_opts2(&mix->resampler, &stereo, AV_SAMPLE_FMT_S16, ER_SCRUB_AUDIO_RATE,
                                     &stereo, AV_SAMPLE_FMT_S32, ER_AUDIO_MIX_RATE, 0, NULL);
    if (result >= 0)
        result = swr_init(mix->resampler);
    return result >= 0 || conversion_error(result, error);
}

static int convert_samples(MixResampler *mix, const guint32 *pcm, int samples)
{
    int pending = swr_get_out_samples(mix->resampler, samples);
    if (pending < 0)
        return pending;
    if ((guint64)mix->written + pending > G_MAXSIZE / SCRUB_FRAME_BYTES)
        return AVERROR(ENOMEM);
    if (mix->written + pending > mix->capacity) {
        gint64 capacity = mix->written + pending;
        guint8 *expanded = g_try_realloc_n(mix->output, (gsize)capacity, SCRUB_FRAME_BYTES);
        if (!expanded)
            return AVERROR(ENOMEM);
        mix->output = expanded;
        mix->capacity = capacity;
    }
    guint8 *output = mix->output + (gsize)mix->written * SCRUB_FRAME_BYTES;
    const guint8 *input = (const guint8 *)pcm;
    const int available = MIN((gint64)G_MAXINT, mix->capacity - mix->written);
    int produced = swr_convert(mix->resampler, &output, available, pcm ? &input : NULL, samples);
    if (produced > 0)
        mix->written += produced;
    return produced;
}

static gboolean mix_chunk(const guint8 *s32le, int samples, gint64 total_samples,
                          gpointer data, GError **error)
{
    MixResampler *mix = data;
    if (!mix->resampler && !prepare_resampler(mix, total_samples, error))
        return FALSE;

    const gsize values = (gsize)samples * ER_AUDIO_MIX_CHANNELS;
    if (values > mix->input_values) {
        guint32 *input = g_try_realloc_n(mix->input, values, sizeof(*input));
        if (!input) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "无法分配混音采样缓冲区。");
            return FALSE;
        }
        mix->input = input;
        mix->input_values = values;
    }
    /* Match the WAV export's conversion from S32 to packed PCM S24. */
    for (gsize i = 0; i < values; i++)
        mix->input[i] = AV_RL32(s32le + i * sizeof(guint32)) & 0xffffff00u;
    int result = convert_samples(mix, mix->input, samples);
    return result >= 0 || conversion_error(result, error);
}

GBytes *er_scrub_audio_render(const ErProject *project, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (!project) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "缺少预听工程。");
        return NULL;
    }
    double duration = er_project_duration(project);
    if (!isfinite(duration) || duration > ER_SCRUB_AUDIO_MAX_SECONDS) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "超过 45 分钟的序列不生成拖动预听音频。");
        return NULL;
    }
    MixResampler mix = {0};
    GBytes *result = NULL;
    if (!er_media_read_audio_mix(project, mix_chunk, &mix, cancellable, error))
        goto done;
    if (mix.resampler) {
        while (TRUE) {
            if (g_cancellable_set_error_if_cancelled(cancellable, error))
                goto done;
            int produced = convert_samples(&mix, NULL, 0);
            if (produced < 0) {
                conversion_error(produced, error);
                goto done;
            }
            if (!produced)
                break;
        }
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        goto done;
    const gsize size = (gsize)mix.written * SCRUB_FRAME_BYTES;
#if G_BYTE_ORDER != G_LITTLE_ENDIAN
    for (gsize i = 0; i < size; i += sizeof(guint16)) {
        const guint8 first = mix.output[i];
        mix.output[i] = mix.output[i + 1];
        mix.output[i + 1] = first;
    }
#endif
    result = mix.output ? g_bytes_new_take(g_steal_pointer(&mix.output), size) : g_bytes_new_static("", 0);

done:
    swr_free(&mix.resampler);
    g_free(mix.input);
    g_free(mix.output);
    return result;
}

