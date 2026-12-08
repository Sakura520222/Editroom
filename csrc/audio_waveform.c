#include "audio_waveform_cache.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <math.h>

#define CACHE_MAX_BYTES (64u * 1024u * 1024u)
#define CACHE_MAX_FILES 64u

typedef struct {
    char *path;
    GFileInfo *info;
    GArray *buckets;
    gsize cost;
} CachedWaveform;

static GQueue cache = G_QUEUE_INIT;
static gsize cache_cost;
G_LOCK_DEFINE_STATIC(waveforms);

typedef struct {
    GArray *buckets;
    ErWaveformBucket bucket;
    /* One sample fills this many units at the fixed bucket cadence. */
    guint64 fill;
    double squares;
    SwrContext *converter;
    float *samples;
    unsigned capacity;
    int sample_rate, channels, sample_format;
} WaveformReader;

static GArray *cache_find(const char *path, GFileInfo *info)
{
    for (GList *link = cache.head; link; link = link->next) {
        CachedWaveform *entry = link->data;
        if (g_str_equal(path, entry->path) && er_waveform_same_stamp(info, entry->info)) {
            g_queue_unlink(&cache, link);
            g_queue_push_head_link(&cache, link);
            return entry->buckets;
        }
    }
    return NULL;
}

static GArray *cache_get(const char *path, GFileInfo *info)
{
    G_LOCK(waveforms);
    GArray *buckets = cache_find(path, info);
    if (buckets)
        g_array_ref(buckets);
    G_UNLOCK(waveforms);
    return buckets;
}

static void cache_put(const char *path, GFileInfo *info, GArray *buckets)
{
    /* GArray may reserve nearly twice its active length. */
    const gsize cost_per_bucket = 2 * sizeof(ErWaveformBucket);
    if (buckets->len >= CACHE_MAX_BYTES / cost_per_bucket)
        return;
    const gsize cost = cost_per_bucket * buckets->len + strlen(path) + 512;
    if (cost > CACHE_MAX_BYTES)
        return;
    G_LOCK(waveforms);
    if (!cache_find(path, info)) {
        while (cache.length >= CACHE_MAX_FILES || cache_cost + cost > CACHE_MAX_BYTES) {
            CachedWaveform *old = g_queue_pop_tail(&cache);
            cache_cost -= old->cost;
            g_array_unref(old->buckets);
            g_object_unref(old->info);
            g_free(old->path);
            g_free(old);
        }
        CachedWaveform *entry = g_new(CachedWaveform, 1);
        *entry = (CachedWaveform){g_strdup(path), g_object_ref(info), g_array_ref(buckets), cost};
        g_queue_push_head(&cache, entry);
        cache_cost += cost;
    }
    G_UNLOCK(waveforms);
}

static int interrupted(void *data)
{
    return g_cancellable_is_cancelled(data);
}

static float magnitude(float sample)
{
    return isfinite(sample) ? fabsf(sample) : 0.0f;
}

static int convert(WaveformReader *reader, const AVFrame *frame)
{
    const int channels = frame->ch_layout.nb_channels;
    const int rate = frame->sample_rate;
    if (channels < 1 || rate < ER_AUDIO_WAVEFORM_RATE || (frame->flags & AV_FRAME_FLAG_CORRUPT))
        return AVERROR_INVALIDDATA;
    if (!reader->converter || channels != reader->channels || rate != reader->sample_rate ||
        frame->format != reader->sample_format) {
        swr_free(&reader->converter);
        /* Identical layouts preserve the decoder's channel order and count. */
        AVChannelLayout layout;
        av_channel_layout_default(&layout, channels);
        int result = swr_alloc_set_opts2(&reader->converter, &layout, AV_SAMPLE_FMT_FLT, rate,
                                         &layout, frame->format, rate, 0, NULL);
        av_channel_layout_uninit(&layout);
        if (result >= 0)
            result = swr_init(reader->converter);
        if (result < 0)
            return result;
        reader->channels = channels;
        reader->sample_rate = rate;
        reader->sample_format = frame->format;
    }
    const int bytes = av_samples_get_buffer_size(NULL, channels, frame->nb_samples, AV_SAMPLE_FMT_FLT, 1);
    if (bytes < 0)
        return bytes;
    av_fast_malloc(&reader->samples, &reader->capacity, (size_t)bytes);
    if (!reader->samples)
        return AVERROR(ENOMEM);
    uint8_t *output = (uint8_t *)reader->samples;
    int converted = swr_convert(reader->converter, &output, frame->nb_samples,
                                (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (converted < 0)
        return converted;
    return converted == frame->nb_samples ? converted : AVERROR_INVALIDDATA;
}

static int collect(WaveformReader *reader, const AVFrame *frame, GCancellable *cancellable)
{
    if (frame->nb_samples <= 0)
        return 0;
    const int count = convert(reader, frame);
    if (count < 0)
        return count;
    const int right = MIN(1, reader->channels - 1);
    const float *samples = reader->samples;
    for (int index = 0; index < count; index++, samples += reader->channels) {
        float peak = magnitude(samples[0]);
        reader->bucket.left = MAX(reader->bucket.left, peak);
        reader->bucket.right = MAX(reader->bucket.right, magnitude(samples[right]));
        for (int channel = 1; channel < reader->channels; channel++)
            peak = MAX(peak, magnitude(samples[channel]));
        reader->bucket.peak = MAX(reader->bucket.peak, peak);
        reader->squares += (double)peak * peak;
        reader->fill += ER_AUDIO_WAVEFORM_RATE;
        if (reader->fill >= (guint64)reader->sample_rate) {
            const double frames = (double)reader->fill / ER_AUDIO_WAVEFORM_RATE;
            reader->bucket.rms = (float)sqrt(reader->squares / frames);
            g_array_append_val(reader->buckets, reader->bucket);
            reader->bucket = (ErWaveformBucket){0};
            reader->squares = 0.0;
            reader->fill -= reader->sample_rate;
            if (g_cancellable_is_cancelled(cancellable))
                return AVERROR_EXIT;
        }
    }
    return 0;
}

static int decode(WaveformReader *reader, AVCodecContext *decoder, const AVPacket *packet,
                  AVFrame *frame, GCancellable *cancellable)
{
    int result = avcodec_send_packet(decoder, packet);
    if (result < 0)
        return result;
    while ((result = avcodec_receive_frame(decoder, frame)) >= 0) {
        result = collect(reader, frame, cancellable);
        av_frame_unref(frame);
        if (result < 0)
            return result;
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF ? 0 : result;
}

static GArray *decode_waveform(const char *filename, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    g_autoptr(GArray) buckets = g_array_new(FALSE, FALSE, sizeof(ErWaveformBucket));
    WaveformReader reader = {.buckets = buckets};
    AVFormatContext *input = avformat_alloc_context();
    AVCodecContext *decoder = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    int result = AVERROR(ENOMEM);
    if (!input || !packet || !frame)
        goto done;

    input->interrupt_callback = (AVIOInterruptCB){interrupted, cancellable};
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    result = avformat_open_input(&input, filename, NULL, &options);
    av_dict_free(&options);
    if (result >= 0)
        result = avformat_find_stream_info(input, NULL);
    if (result < 0)
        goto done;
    const AVCodec *codec = NULL;
    const int audio = av_find_best_stream(input, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (audio < 0) {
        result = audio;
        goto done;
    }
    decoder = avcodec_alloc_context3(codec);
    if (!decoder) {
        result = AVERROR(ENOMEM);
        goto done;
    }
    result = avcodec_parameters_to_context(decoder, input->streams[audio]->codecpar);
    if (result >= 0)
        result = avcodec_open2(decoder, codec, NULL);
    if (result < 0)
        goto done;

    while ((result = av_read_frame(input, packet)) >= 0) {
        if (packet->stream_index == audio)
            result = decode(&reader, decoder, packet, frame, cancellable);
        av_packet_unref(packet);
        if (result < 0 || g_cancellable_is_cancelled(cancellable))
            goto done;
    }
    if (result == AVERROR_EOF)
        result = decode(&reader, decoder, NULL, frame, cancellable);

done:
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&input);
    swr_free(&reader.converter);
    av_free(reader.samples);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (result < 0) {
        char description[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(result, description, sizeof(description));
        g_set_error(error, G_IO_ERROR,
                    result == AVERROR_STREAM_NOT_FOUND ? G_IO_ERROR_NOT_SUPPORTED : G_IO_ERROR_FAILED,
                    "无法读取音频波形：%s：%s", filename, description);
        return NULL;
    }
    return g_steal_pointer(&buckets);
}

GArray *er_audio_waveform_read(const char *path, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (!path || !*path) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "未指定音频素材路径。");
        return NULL;
    }
    g_autofree char *filename = g_canonicalize_filename(path, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(filename);
    g_autoptr(GFileInfo) before = er_waveform_file_stamp(file, cancellable, error);
    if (!before)
        return NULL;
    if (g_file_info_get_file_type(before) != G_FILE_TYPE_REGULAR) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE, "这不是音频素材文件：%s", filename);
        return NULL;
    }

    const gboolean cacheable = g_file_info_has_attribute(before, G_FILE_ATTRIBUTE_ID_FILE) &&
                               g_file_info_has_attribute(before, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    g_autoptr(GArray) buckets = cacheable ? cache_get(filename, before) : NULL;
    if (buckets)
        return g_cancellable_set_error_if_cancelled(cancellable, error) ? NULL : g_steal_pointer(&buckets);

    g_autofree char *record = cacheable ? er_waveform_cache_path(filename, before) : NULL;
    if (record)
        buckets = er_waveform_cache_load(record, cancellable);
    const gboolean disk_hit = buckets != NULL;
    if (!buckets)
        buckets = decode_waveform(filename, cancellable, error);
    if (!buckets)
        return NULL;
    if (record && !disk_hit)
        er_waveform_cache_store(record, buckets, file, before, cancellable);
    g_autoptr(GFileInfo) after = er_waveform_file_stamp(file, cancellable, error);
    if (!after)
        return NULL;
    if (!er_waveform_same_stamp(before, after)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_BUSY, "读取时音频素材发生变化：%s", filename);
        return NULL;
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (cacheable)
        cache_put(filename, before, buckets);
    return g_steal_pointer(&buckets);
}
