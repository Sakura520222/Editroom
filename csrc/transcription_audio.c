#include "transcription_audio.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libswresample/swresample.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OUTPUT_RATE 16000
#define WAV_MAX_SAMPLES ((G_MAXUINT32 - 36u) / 2u)

typedef struct {
    GOutputStream *output;
    GCancellable *cancel;
    guint64 written;
    gint64 converter_at, next_input;
    gint64 skipped_lead;
    gboolean skip_lead;
    gboolean initialized;
    SwrContext *converter;
    int input_rate, input_format;
    AVChannelLayout input_layout;
    AVRational time_base;
    double time_origin;
} AudioWriter;

static gboolean audio_error(GError **error, const char *detail)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, detail);
    return FALSE;
}

static gboolean ffmpeg_error(GCancellable *cancel, GError **error, const char *stage, int code)
{
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return FALSE;
    char description[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(code, description, sizeof(description));
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s: %s", stage, description);
    return FALSE;
}

static int interrupt(void *user)
{
    return g_cancellable_is_cancelled(user);
}

static void write_u16(guint8 *p, guint16 value)
{
    p[0] = value & 255;
    p[1] = value >> 8;
}

static void write_u32(guint8 *p, guint32 value)
{
    write_u16(p, value & 65535);
    write_u16(p + 2, value >> 16);
}

static gboolean write_header(AudioWriter *writer, GError **error)
{
    guint8 header[44] = {0};
    guint32 bytes = (guint32)(writer->written * 2);
    memcpy(header, "RIFF", 4);
    write_u32(header + 4, 36 + bytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    write_u32(header + 16, 16);
    write_u16(header + 20, 1);
    write_u16(header + 22, 1);
    write_u32(header + 24, OUTPUT_RATE);
    write_u32(header + 28, OUTPUT_RATE * 2);
    write_u16(header + 32, 2);
    write_u16(header + 34, 16);
    memcpy(header + 36, "data", 4);
    write_u32(header + 40, bytes);
    return g_output_stream_write_all(writer->output, header, sizeof(header), NULL, writer->cancel, error);
}

static gboolean write_samples(AudioWriter *writer, guint8 *samples, int count, GError **error)
{
    if (!count)
        return TRUE;
    gint64 at = writer->converter_at;
    gint64 end = at + count;
    writer->converter_at = end;
    if (end <= (gint64)writer->written)
        return TRUE;
    if (end > WAV_MAX_SAMPLES)
        return audio_error(error, "The audio exceeds the WAV format's size limit.");

    static const guint8 silence[8192] = {0};
    while (at > (gint64)writer->written) {
        gsize chunk = (gsize)MIN((guint64)(at - writer->written), sizeof(silence) / 2);
        if (!g_output_stream_write_all(writer->output, silence, chunk * 2, NULL, writer->cancel, error))
            return FALSE;
        writer->written += chunk;
    }
    gsize skip = (gsize)(writer->written - at);
    gsize length = (gsize)count - skip;
    guint8 *data = samples + skip * 2;
#if G_BYTE_ORDER == G_BIG_ENDIAN
    for (gsize i = 0; i < length * 2; i += 2) {
        guint8 high = data[i];
        data[i] = data[i + 1];
        data[i + 1] = high;
    }
#endif
    if (!g_output_stream_write_all(writer->output, data, length * 2, NULL, writer->cancel, error))
        return FALSE;
    writer->written += length;
    return TRUE;
}

static int convert(AudioWriter *writer, const AVFrame *frame, GError **error)
{
    int input = frame ? frame->nb_samples : 0;
    int capacity = swr_get_out_samples(writer->converter, input);
    if (capacity < 0) {
        ffmpeg_error(writer->cancel, error, "Could not size resampled audio", capacity);
        return -1;
    }
    g_autofree guint8 *output = g_try_malloc_n(MAX(1, capacity), 2);
    if (!output) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Could not allocate resampled audio.");
        return -1;
    }
    const guint8 **source = frame ? (const guint8 **)frame->extended_data : NULL;
    int count = swr_convert(writer->converter, &output, capacity, source, input);
    if (count < 0) {
        ffmpeg_error(writer->cancel, error, "Could not resample audio", count);
        return -1;
    }
    return write_samples(writer, output, count, error) ? count : -1;
}

static gboolean finish_converter(AudioWriter *writer, GError **error)
{
    if (!writer->converter)
        return TRUE;
    int count;
    do {
        if (g_cancellable_set_error_if_cancelled(writer->cancel, error))
            return FALSE;
        count = convert(writer, NULL, error);
    } while (count > 0);
    return count == 0;
}

static gboolean write_frame(AudioWriter *writer, const AVFrame *frame, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(writer->cancel, error))
        return FALSE;
    if (frame->nb_samples <= 0 || frame->sample_rate <= 0 || !av_channel_layout_check(&frame->ch_layout))
        return audio_error(error, "An audio frame has no valid sampling layout.");

    gint64 expected = writer->initialized ? writer->next_input : 0;
    gint64 at = expected;
    if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        double time = frame->best_effort_timestamp * av_q2d(writer->time_base) - writer->time_origin;
        double sample = time * OUTPUT_RATE;
        if (!isfinite(sample) || fabs(sample) > WAV_MAX_SAMPLES)
            return audio_error(error, "Audio timestamps exceed the WAV format's range.");
        at = llround(sample);
        if (!writer->initialized && writer->skip_lead)
            writer->skipped_lead = MAX(0, at);
        at -= writer->skipped_lead;
    }
    gboolean discontinuity = writer->initialized && llabs(at - expected) > OUTPUT_RATE / 100;
    gboolean changed = !writer->converter || writer->input_rate != frame->sample_rate ||
        writer->input_format != frame->format ||
        av_channel_layout_compare(&writer->input_layout, &frame->ch_layout) != 0;
    if (discontinuity || changed) {
        if (!finish_converter(writer, error))
            return FALSE;
        swr_free(&writer->converter);
        av_channel_layout_uninit(&writer->input_layout);
        int result = av_channel_layout_copy(&writer->input_layout, &frame->ch_layout);
        if (result >= 0) {
            AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
            result = swr_alloc_set_opts2(&writer->converter, &mono, AV_SAMPLE_FMT_S16, OUTPUT_RATE,
                &writer->input_layout, (enum AVSampleFormat)frame->format,
                frame->sample_rate, 0, NULL);
        }
        if (result >= 0)
            result = swr_init(writer->converter);
        if (result < 0)
            return ffmpeg_error(writer->cancel, error, "Could not initialize the audio converter", result);
        writer->converter_at = at;
        writer->input_rate = frame->sample_rate;
        writer->input_format = frame->format;
    }
    writer->initialized = TRUE;
    writer->next_input = at + av_rescale(frame->nb_samples, OUTPUT_RATE, frame->sample_rate);
    return convert(writer, frame, error) >= 0;
}

static gboolean decode_packet(AVCodecContext *decoder, const AVPacket *packet, AVFrame *frame,
                               AudioWriter *writer, GError **error)
{
    int result = avcodec_send_packet(decoder, packet);
    if (result < 0)
        return ffmpeg_error(writer->cancel, error, "Could not submit audio to the decoder", result);
    while ((result = avcodec_receive_frame(decoder, frame)) >= 0) {
        gboolean written = write_frame(writer, frame, error);
        av_frame_unref(frame);
        if (!written)
            return FALSE;
    }
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
        return TRUE;
    return ffmpeg_error(writer->cancel, error, "Could not decode the sound stream", result);
}

static gboolean extract(AVFormatContext *format, AudioWriter *writer, GError **error)
{
    int status = avformat_find_stream_info(format, NULL);
    if (status < 0)
        return ffmpeg_error(writer->cancel, error, "Could not read the source stream information", status);
    const AVCodec *codec = NULL;
    int audio = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (audio < 0 || !codec)
        return audio_error(error, "The source has no supported audio stream.");
    AVStream *stream = format->streams[audio];
    writer->time_base = stream->time_base;
    writer->time_origin = format->start_time != AV_NOPTS_VALUE
        ? (double)format->start_time / AV_TIME_BASE
        : stream->start_time != AV_NOPTS_VALUE ? stream->start_time * av_q2d(stream->time_base) : 0;

    AVCodecContext *decoder = avcodec_alloc_context3(codec);
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    gboolean ok = FALSE;
    if (!decoder || !packet || !frame) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Could not initialize the sound decoder.");
        goto done;
    }
    status = avcodec_parameters_to_context(decoder, stream->codecpar);
    if (status >= 0) {
        decoder->pkt_timebase = stream->time_base;
        status = avcodec_open2(decoder, codec, NULL);
    }
    if (status < 0) {
        ffmpeg_error(writer->cancel, error, "Could not open the sound decoder", status);
        goto done;
    }

    while ((status = av_read_frame(format, packet)) >= 0) {
        gboolean written = packet->stream_index != audio || decode_packet(decoder, packet, frame, writer, error);
        av_packet_unref(packet);
        if (!written || g_cancellable_set_error_if_cancelled(writer->cancel, error))
            goto done;
    }
    if (status == AVERROR_EOF) {
        ok = decode_packet(decoder, NULL, frame, writer, error) && finish_converter(writer, error);
        if (ok && !writer->written)
            ok = audio_error(error, "The audio stream contained no samples.");
    } else {
        ffmpeg_error(writer->cancel, error, "Could not read the sound stream", status);
    }

done:
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    return ok;
}

gboolean er_transcription_extract_audio(const char *source, const char *wav, double *source_offset,
                                         GCancellable *cancel, GError **error)
{
    if (source_offset)
        *source_offset = 0;
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return FALSE;
    g_autofree char *path = g_canonicalize_filename(source, NULL);
    AVFormatContext *format = avformat_alloc_context();
    if (!format) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Could not initialize audio extraction.");
        return FALSE;
    }
    format->interrupt_callback = (AVIOInterruptCB){interrupt, cancel};
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int status = avformat_open_input(&format, path, NULL, &options);
    av_dict_free(&options);
    if (status < 0)
        return ffmpeg_error(cancel, error, "Could not open the source media", status);

    g_autoptr(GFile) output = g_file_new_for_path(wav);
    g_autoptr(GFileOutputStream) stream = g_file_create(output, G_FILE_CREATE_PRIVATE, cancel, error);
    if (!stream) {
        avformat_close_input(&format);
        return FALSE;
    }
    AudioWriter writer = {.output = G_OUTPUT_STREAM(stream), .cancel = cancel,
                          .skip_lead = source_offset != NULL};
    gboolean ok = write_header(&writer, error) && extract(format, &writer, error) &&
        g_seekable_seek(G_SEEKABLE(stream), 0, G_SEEK_SET, cancel, error) && write_header(&writer, error);
    swr_free(&writer.converter);
    av_channel_layout_uninit(&writer.input_layout);
    avformat_close_input(&format);
    if (ok)
        ok = g_output_stream_close(writer.output, cancel, error);
    if (!ok) {
        g_output_stream_close(writer.output, NULL, NULL);
        g_file_delete(output, NULL, NULL);
    } else if (source_offset) {
        *source_offset = writer.skipped_lead / (double)OUTPUT_RATE;
    }
    return ok;
}
