#include "analysis_audio.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <math.h>
#include <stdlib.h>

enum { RATE = 22050, MAX_SECONDS = 7200 };

typedef struct {
    ErAnalysisAudioVisit visit;
    gpointer user;
    GCancellable *cancel;
    SwrContext *converter;
    AVChannelLayout layout;
    int input_rate, input_format;
    gint64 written, converter_at, next_input;
    double origin;
    AVRational time_base;
    gboolean initialized;
} Reader;

static int interrupted(void *data) { return g_cancellable_is_cancelled(data); }

static gboolean failed(Reader *reader, GError **error, const char *stage, int code)
{
    if (g_cancellable_set_error_if_cancelled(reader->cancel, error))
        return FALSE;
    char detail[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(code, detail, sizeof detail);
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s (%s).", stage, detail);
    return FALSE;
}

static gboolean deliver(Reader *reader, const float *samples, int count, GError **error)
{
    const gint64 at = reader->converter_at, end = at + count;
    reader->converter_at = end;
    if (end > (gint64)RATE * MAX_SECONDS || at > (gint64)RATE * MAX_SECONDS) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Beat analysis supports audio up to two hours long.");
        return FALSE;
    }
    static const float silence[4096] = {0};
    while (reader->written < at) {
        if (g_cancellable_set_error_if_cancelled(reader->cancel, error))
            return FALSE;
        const int n = (int)MIN(at - reader->written, (gint64)G_N_ELEMENTS(silence));
        if (!reader->visit(silence, n, reader->user, error))
            return FALSE;
        reader->written += n;
    }
    if (end <= reader->written)
        return TRUE;
    const int skip = (int)(reader->written - at);
    if (!reader->visit(samples + skip, count - skip, reader->user, error))
        return FALSE;
    reader->written = end;
    return TRUE;
}

static int convert(Reader *reader, const AVFrame *frame, GError **error)
{
    int capacity = swr_get_out_samples(reader->converter, frame ? frame->nb_samples : 0);
    if (capacity < 0) {
        failed(reader, error, "Could not size the analysis audio", capacity);
        return -1;
    }
    g_autofree float *samples = g_try_new(float, MAX(1, capacity));
    if (!samples) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Could not allocate analysis audio.");
        return -1;
    }
    guint8 *output = (guint8 *)samples;
    int count = swr_convert(reader->converter, &output, capacity,
        frame ? (const guint8 **)frame->extended_data : NULL, frame ? frame->nb_samples : 0);
    if (count < 0) {
        failed(reader, error, "Could not resample analysis audio", count);
        return -1;
    }
    if (g_cancellable_set_error_if_cancelled(reader->cancel, error))
        return -1;
    return deliver(reader, samples, count, error) ? count : -1;
}

static gboolean flush(Reader *reader, GError **error)
{
    if (!reader->converter)
        return TRUE;
    int count;
    do { count = convert(reader, NULL, error); } while (count > 0);
    return count == 0;
}

static gboolean collect(Reader *reader, const AVFrame *frame, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(reader->cancel, error))
        return FALSE;
    if (frame->nb_samples <= 0 || frame->sample_rate <= 0 || !av_channel_layout_check(&frame->ch_layout))
        return failed(reader, error, "The analysis audio layout is invalid", AVERROR_INVALIDDATA);
    gint64 at = reader->initialized ? reader->next_input : 0;
    if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        double time = frame->best_effort_timestamp * av_q2d(reader->time_base) - reader->origin;
        if (!isfinite(time) || fabs(time) > MAX_SECONDS)
            return failed(reader, error, "The analysis audio timestamp is out of range", AVERROR_INVALIDDATA);
        at = llround(time * RATE);
    }
    const gboolean changed = !reader->converter || reader->input_rate != frame->sample_rate ||
        reader->input_format != frame->format || av_channel_layout_compare(&reader->layout, &frame->ch_layout);
    if (changed || llabs(at - reader->next_input) > 2) {
        if (!flush(reader, error))
            return FALSE;
        swr_free(&reader->converter);
        av_channel_layout_uninit(&reader->layout);
        int status = av_channel_layout_copy(&reader->layout, &frame->ch_layout);
        AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
        if (status >= 0)
            status = swr_alloc_set_opts2(&reader->converter, &mono, AV_SAMPLE_FMT_FLT, RATE,
                &reader->layout, frame->format, frame->sample_rate, 0, NULL);
        if (status >= 0)
            status = swr_init(reader->converter);
        if (status < 0)
            return failed(reader, error, "Could not initialize analysis audio", status);
        reader->converter_at = at;
        reader->input_rate = frame->sample_rate;
        reader->input_format = frame->format;
    }
    reader->initialized = TRUE;
    reader->next_input = at + av_rescale(frame->nb_samples, RATE, frame->sample_rate);
    return convert(reader, frame, error) >= 0;
}

static gboolean decode(Reader *reader, AVCodecContext *decoder, const AVPacket *packet,
                        AVFrame *frame, GError **error)
{
    int status = avcodec_send_packet(decoder, packet);
    if (status < 0)
        return failed(reader, error, "Could not submit analysis audio", status);
    while ((status = avcodec_receive_frame(decoder, frame)) >= 0) {
        gboolean ok = collect(reader, frame, error);
        av_frame_unref(frame);
        if (!ok)
            return FALSE;
    }
    return status == AVERROR(EAGAIN) || status == AVERROR_EOF ||
        failed(reader, error, "Could not decode analysis audio", status);
}

gboolean er_analysis_audio_read(const char *path, ErAnalysisAudioVisit visit, gpointer user,
                                GCancellable *cancel, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return FALSE;
    if (!path || !g_path_is_absolute(path) || !g_file_test(path, G_FILE_TEST_IS_REGULAR) || !visit) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Analysis requires a local audio file.");
        return FALSE;
    }
    Reader reader = {.visit = visit, .user = user, .cancel = cancel};
    AVFormatContext *input = avformat_alloc_context();
    AVCodecContext *decoder = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    gboolean ok = FALSE;
    int status = AVERROR(ENOMEM), audio = -1;
    const AVCodec *codec = NULL;
    AVDictionary *options = NULL;
    if (!input || !packet || !frame)
        goto done;
    input->interrupt_callback = (AVIOInterruptCB){interrupted, cancel};
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    av_dict_set(&options, "format_blacklist", "concat,hls,dash,rtsp,sdp,image2", 0);
    status = avformat_open_input(&input, path, NULL, &options);
    av_dict_free(&options);
    if (status >= 0)
        status = avformat_find_stream_info(input, NULL);
    if (status < 0)
        goto done;
    audio = av_find_best_stream(input, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (audio < 0 || !codec) {
        status = audio < 0 ? audio : AVERROR_DECODER_NOT_FOUND;
        goto done;
    }
    AVStream *stream = input->streams[audio];
    reader.time_base = stream->time_base;
    reader.origin = input->start_time != AV_NOPTS_VALUE ? (double)input->start_time / AV_TIME_BASE :
        stream->start_time != AV_NOPTS_VALUE ? stream->start_time * av_q2d(stream->time_base) : 0;
    decoder = avcodec_alloc_context3(codec);
    if (!decoder) {
        status = AVERROR(ENOMEM);
        goto done;
    }
    status = avcodec_parameters_to_context(decoder, stream->codecpar);
    decoder->thread_count = 2;
    decoder->pkt_timebase = stream->time_base;
    if (status >= 0)
        status = avcodec_open2(decoder, codec, NULL);
    if (status < 0)
        goto done;
    while ((status = av_read_frame(input, packet)) >= 0) {
        const gboolean decoded = packet->stream_index != audio || decode(&reader, decoder, packet, frame, error);
        av_packet_unref(packet);
        if (!decoded)
            goto done;
        if (g_cancellable_set_error_if_cancelled(cancel, error))
            goto done;
    }
    if (status == AVERROR_EOF) {
        status = 0;
        ok = decode(&reader, decoder, NULL, frame, error) && flush(&reader, error) && reader.written > 0;
    }
done:
    if (!ok && (!error || !*error))
        failed(&reader, error, "Could not read the source sound for analysis", status < 0 ? status : AVERROR_INVALIDDATA);
    av_dict_free(&options);
    swr_free(&reader.converter);
    av_channel_layout_uninit(&reader.layout);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&input);
    return ok;
}
