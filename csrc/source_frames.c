#include "source_frames.h"

#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <string.h>

typedef struct {
    const char *path;
    GCancellable *cancel;
    AVIOContext *io;
    AVFormatContext *input;
    AVCodecContext *decoder;
    AVStream *stream;
    AVPacket *packet;
    AVFrame *frame, *last;
    double origin, time;
    ErLogProfile log_profile;
    enum AVColorSpace log_matrix;
    enum AVColorRange log_range;
    gboolean draining, eof;
} FrameReader;

static ErLogProfile source_log_profile(FrameReader *reader);

static int interrupted(void *data)
{
    return g_cancellable_is_cancelled(data);
}

static int secondary_input(AVFormatContext *input, AVIOContext **io, const char *url,
                           int flags, AVDictionary **options)
{
    /* The requested file is already open. Do not follow playlists or references. */
    (void)input;
    (void)io;
    (void)url;
    (void)flags;
    (void)options;
    return AVERROR(EPERM);
}

static void reader_close(FrameReader *reader)
{
    av_packet_free(&reader->packet);
    av_frame_free(&reader->frame);
    av_frame_free(&reader->last);
    avcodec_free_context(&reader->decoder);
    avformat_close_input(&reader->input);
    avio_closep(&reader->io);
}

static AVStream *first_video(const AVFormatContext *input)
{
    for (unsigned i = 0; i < input->nb_streams; i++) {
        AVStream *stream = input->streams[i];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
            !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC))
            return stream;
    }
    return NULL;
}

static int reader_open(FrameReader *reader)
{
    reader->time = -1;
    reader->stream = NULL;
    reader->log_profile = ER_LOG_NONE;
    reader->log_matrix = AVCOL_SPC_UNSPECIFIED;
    reader->log_range = AVCOL_RANGE_UNSPECIFIED;
    reader->draining = reader->eof = FALSE;
    AVIOInterruptCB interrupt = {interrupted, reader->cancel};
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int result = avio_open2(&reader->io, reader->path, AVIO_FLAG_READ, &interrupt, &options);
    av_dict_free(&options);
    if (result < 0)
        return result;
    reader->input = avformat_alloc_context();
    if (!reader->input)
        return AVERROR(ENOMEM);
    reader->input->pb = reader->io;
    reader->input->interrupt_callback = interrupt;
    reader->input->io_open = secondary_input;
    reader->input->flags |= AVFMT_FLAG_CUSTOM_IO;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    av_dict_set(&options, "format_blacklist", "concat,hls,dash,rtsp,sdp,image2", 0);
    result = avformat_open_input(&reader->input, reader->path, NULL, &options);
    av_dict_free(&options);
    if (result < 0)
        return result;
    reader->stream = first_video(reader->input);
    if (reader->stream && reader->stream->codecpar->codec_id == AV_CODEC_ID_PRORES_RAW)
        return AVERROR(ENOSYS);
    result = avformat_find_stream_info(reader->input, NULL);
    if (result < 0)
        return result;
    reader->stream = first_video(reader->input);
    if (!reader->stream)
        return AVERROR_STREAM_NOT_FOUND;
    AVStream *stream = reader->stream;
    if (stream->time_base.num <= 0 || stream->time_base.den <= 0)
        return AVERROR_INVALIDDATA;
    if (stream->codecpar->codec_id == AV_CODEC_ID_PRORES_RAW)
        return AVERROR(ENOSYS);
    reader->log_profile = source_log_profile(reader);
    if (reader->log_profile == ER_LOG_UNSUPPORTED)
        return AVERROR(ENOSYS);
    reader->origin = reader->input->start_time != AV_NOPTS_VALUE
        ? reader->input->start_time / (double)AV_TIME_BASE
        : stream->start_time != AV_NOPTS_VALUE ? stream->start_time * av_q2d(stream->time_base) : 0;
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec)
        return AVERROR_DECODER_NOT_FOUND;
    reader->decoder = avcodec_alloc_context3(codec);
    reader->packet = av_packet_alloc();
    reader->frame = av_frame_alloc();
    reader->last = av_frame_alloc();
    if (!reader->decoder || !reader->packet || !reader->frame || !reader->last)
        return AVERROR(ENOMEM);
    result = avcodec_parameters_to_context(reader->decoder, stream->codecpar);
    if (result < 0)
        return result;
    reader->decoder->pkt_timebase = stream->time_base;
    reader->decoder->thread_count = 2;
    reader->decoder->max_pixels = INT64_C(120) * 1024 * 1024;
    return avcodec_open2(reader->decoder, codec, NULL);
}

/* FFmpeg does not expose the QuickTime logs sample-entry extension.
 * Walk atom headers and sample descriptions without reading video payloads. */
typedef struct { uint32_t kind; int64_t body, end; } MovieAtom;

static gboolean movie_atom(AVIOContext *io, int64_t at, int64_t limit, MovieAtom *atom)
{
    uint8_t header[16];
    if (at > limit - 8 || avio_seek(io, at, SEEK_SET) < 0 || avio_read(io, header, 8) != 8)
        return FALSE;
    uint64_t size = AV_RB32(header);
    int header_size = 8;
    if (size == 1) {
        if (at > limit - 16 || avio_read(io, header + 8, 8) != 8)
            return FALSE;
        size = AV_RB64(header + 8);
        header_size = 16;
    } else if (!size) {
        size = limit - at;
    }
    if (size < (unsigned)header_size || size > (uint64_t)(limit - at))
        return FALSE;
    *atom = (MovieAtom){AV_RB32(header + 4), at + header_size, at + (int64_t)size};
    return TRUE;
}

static gboolean movie_child(AVIOContext *io, int64_t at, int64_t end, uint32_t kind, MovieAtom *atom)
{
    while (movie_atom(io, at, end, atom)) {
        if (atom->kind == kind)
            return TRUE;
        at = atom->end;
    }
    return FALSE;
}

static ErLogProfile log_identifier(const void *data, size_t size)
{
    const char apple_log[] = "com.apple.rec2020.apple-log";
    const char apple_log_2[] = "com.apple.apple-wide-gamut.apple-log";
    if (size == sizeof apple_log - 1 && !memcmp(data, apple_log, size))
        return ER_LOG_APPLE;
    if (size == sizeof apple_log_2 - 1 && !memcmp(data, apple_log_2, size))
        return ER_LOG_APPLE_2;
    return ER_LOG_UNSUPPORTED;
}

static gboolean movie_log_color(AVIOContext *io, MovieAtom entry, FrameReader *reader)
{
    MovieAtom tag, duplicate;
    if (!movie_child(io, entry.body + 78, entry.end, MKBETAG('c','o','l','r'), &tag))
        return TRUE;
    guint8 data[11];
    int64_t size = tag.end - tag.body;
    if ((size != 10 && size != 11) || avio_seek(io, tag.body, SEEK_SET) < 0 ||
        avio_read(io, data, (int)size) != size ||
        movie_child(io, tag.end, entry.end, MKBETAG('c','o','l','r'), &duplicate))
        return FALSE;
    if (memcmp(data, "nclc", 4) && memcmp(data, "nclx", 4))
        return FALSE;
    if (AV_RB16(data + 6) != AVCOL_TRC_UNSPECIFIED ||
        (AV_RB16(data + 4) != AVCOL_PRI_UNSPECIFIED && AV_RB16(data + 4) != AVCOL_PRI_BT2020) ||
        (AV_RB16(data + 8) != AVCOL_SPC_UNSPECIFIED && AV_RB16(data + 8) != AVCOL_SPC_BT2020_NCL))
        return FALSE;
    reader->log_matrix = AV_RB16(data + 8);
    if (memcmp(data, "nclx", 4) == 0) {
        if (size != 11)
            return FALSE;
        reader->log_range = data[10] & 0x80 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    } else if (size != 10) {
        return FALSE;
    }
    return TRUE;
}

static ErLogProfile movie_track_log(AVIOContext *io, MovieAtom track, FrameReader *reader)
{
    MovieAtom header, descriptions;
    if (!movie_child(io, track.body, track.end, MKBETAG('t','k','h','d'), &header))
        return ER_LOG_NONE;
    if (avio_seek(io, header.body, SEEK_SET) < 0 || header.end - header.body < 20)
        return ER_LOG_NONE;
    int64_t id_at = header.body + (avio_r8(io) == 1 ? 20 : 12);
    if (id_at > header.end - 4 || avio_seek(io, id_at, SEEK_SET) < 0 ||
        avio_rb32(io) != (uint32_t)reader->stream->id)
        return ER_LOG_NONE;
    MovieAtom box = track;
    const uint32_t path[] = {MKBETAG('m','d','i','a'), MKBETAG('m','i','n','f'),
                             MKBETAG('s','t','b','l'), MKBETAG('s','t','s','d')};
    for (unsigned i = 0; i < G_N_ELEMENTS(path); i++) {
        if (!movie_child(io, box.body, box.end, path[i], &box))
            return ER_LOG_NONE;
    }
    descriptions = box;
    if (descriptions.end - descriptions.body < 8 ||
        avio_seek(io, descriptions.body + 4, SEEK_SET) < 0)
        return ER_LOG_NONE;
    uint32_t count = avio_rb32(io);
    int64_t at = descriptions.body + 8; /* FullBox version/flags and entry count. */
    MovieAtom entry;
    ErLogProfile profile = ER_LOG_NONE;
    while (movie_atom(io, at, descriptions.end, &entry)) {
        MovieAtom tag;
        if (entry.end - entry.body >= 78 &&
            movie_child(io, entry.body + 78, entry.end, MKBETAG('l','o','g','s'), &tag)) {
            guint8 data[64];
            int64_t size = tag.end - tag.body;
            MovieAtom duplicate;
            /* No per-sample description switch can be represented by this reader. */
            if (count != 1 || at != descriptions.body + 8 || entry.end != descriptions.end ||
                size < 1 || size > (int64_t)sizeof data ||
                avio_seek(io, tag.body, SEEK_SET) < 0 || avio_read(io, data, (int)size) != size ||
                movie_child(io, tag.end, entry.end, MKBETAG('l','o','g','s'), &duplicate) ||
                !movie_log_color(io, entry, reader))
                return ER_LOG_UNSUPPORTED;
            profile = log_identifier(data, (size_t)size);
        }
        at = entry.end;
    }
    return profile;
}

static ErLogProfile movie_log_profile(FrameReader *reader)
{
    if (!g_str_has_prefix(reader->input->iformat->name, "mov,"))
        return ER_LOG_NONE;
    AVIOContext *io = NULL;
    AVIOInterruptCB interrupt = {interrupted, reader->cancel};
    if (avio_open2(&io, reader->path, AVIO_FLAG_READ, &interrupt, NULL) < 0)
        return ER_LOG_NONE;
    ErLogProfile log = ER_LOG_NONE;
    MovieAtom movie, track;
    if (movie_child(io, 0, avio_size(io), MKBETAG('m','o','o','v'), &movie)) {
        int64_t at = movie.body;
        while (!interrupted(reader->cancel) &&
               movie_child(io, at, movie.end, MKBETAG('t','r','a','k'), &track)) {
            log = movie_track_log(io, track, reader);
            if (log != ER_LOG_NONE)
                break;
            at = track.end;
        }
    }
    avio_closep(&io);
    return log;
}

static gboolean metadata_disagrees_with_log(const AVDictionary *metadata, ErLogProfile profile)
{
    const AVDictionaryEntry *entry = NULL;
    while ((entry = av_dict_iterate(metadata, entry))) {
        g_autofree char *key = g_ascii_strdown(entry->key, -1);
        if (!strstr(key, "transfer") && !g_str_has_suffix(key, "customcolor"))
            continue;
        g_autofree char *value = g_ascii_strdown(entry->value, -1);
        if (strstr(value, "apple-log") || strstr(value, "apple log")) {
            ErLogProfile reported = log_identifier(entry->value, strlen(entry->value));
            if (reported == ER_LOG_UNSUPPORTED || reported != profile)
                return TRUE;
        }
    }
    return FALSE;
}

static ErLogProfile source_log_profile(FrameReader *reader)
{
    ErLogProfile profile = movie_log_profile(reader);
    if (metadata_disagrees_with_log(reader->input->metadata, profile) ||
        metadata_disagrees_with_log(reader->stream->metadata, profile))
        return ER_LOG_UNSUPPORTED;
    return profile;
}

ErLogProfile er_source_log_profile(const char *path, AVFormatContext *format, AVStream *stream,
                                   int *matrix, int *range, GCancellable *cancellable)
{
    FrameReader reader = {.path = path, .cancel = cancellable, .input = format, .stream = stream,
                          .log_matrix = AVCOL_SPC_UNSPECIFIED, .log_range = AVCOL_RANGE_UNSPECIFIED};
    ErLogProfile profile = source_log_profile(&reader);
    *matrix = reader.log_matrix;
    *range = reader.log_range;
    return profile;
}

/* Returns one decoded frame in presentation order. */
static int decode_next(FrameReader *reader)
{
    for (;;) {
        if (interrupted(reader->cancel))
            return AVERROR_EXIT;
        int result = avcodec_receive_frame(reader->decoder, reader->frame);
        if (result != AVERROR(EAGAIN))
            return result;
        if (reader->draining)
            return AVERROR_INVALIDDATA;
        while ((result = av_read_frame(reader->input, reader->packet)) >= 0 &&
               reader->packet->stream_index != reader->stream->index) {
            av_packet_unref(reader->packet);
            if (interrupted(reader->cancel))
                return AVERROR_EXIT;
        }
        if (result == AVERROR_EOF) {
            reader->draining = TRUE;
            result = avcodec_send_packet(reader->decoder, NULL);
        } else if (result >= 0) {
            result = avcodec_send_packet(reader->decoder, reader->packet);
            av_packet_unref(reader->packet);
        }
        if (result < 0)
            return result;
    }
}

static int next_picture(FrameReader *reader)
{
    int result;
    while ((result = decode_next(reader)) >= 0) {
        double time = reader->frame->best_effort_timestamp * av_q2d(reader->stream->time_base) - reader->origin;
        if (reader->frame->best_effort_timestamp == AV_NOPTS_VALUE) {
            if (reader->time >= 0)
                return AVERROR_INVALIDDATA;
            time = 0;
        }
        if (time < -1e-7) {
            av_frame_unref(reader->frame);
            continue;
        }
        if (time + 1e-7 < reader->time)
            return AVERROR_INVALIDDATA;
        reader->time = MAX(0, time);
        av_frame_unref(reader->last);
        av_frame_move_ref(reader->last, reader->frame);
        return 0;
    }
    reader->eof = result == AVERROR_EOF;
    return result;
}

static int seek_before(FrameReader *reader, double time)
{
    AVStream *stream = reader->stream;
    double units = av_q2d(stream->time_base);
    double at = (time - 1 + reader->origin) / units;
    if (stream->duration > 0) {
        double end = (stream->start_time == AV_NOPTS_VALUE ? reader->origin / units : stream->start_time) +
                     (double)stream->duration - 1 / units;
        at = MIN(at, end);
    }
    if (!isfinite(at) || at <= (double)INT64_MIN || at >= (double)INT64_MAX)
        return 0;
    if (av_seek_frame(reader->input, stream->index, (int64_t)floor(at), AVSEEK_FLAG_BACKWARD) >= 0) {
        avcodec_flush_buffers(reader->decoder);
        reader->draining = FALSE;
        reader->time = -1;
        int result = next_picture(reader);
        if (result >= 0 && reader->time < time)
            return 0;
        if (result == AVERROR_EXIT)
            return result;
    }
    /* A seek that landed after the threshold cannot prove which frame was first. */
    reader_close(reader);
    return reader_open(reader);
}

typedef struct { gboolean swapped, flip_x, flip_y; } Orientation;

static gboolean display_orientation(const FrameReader *reader, Orientation *value)
{
    const AVFrameSideData *frame = av_frame_get_side_data(reader->last, AV_FRAME_DATA_DISPLAYMATRIX);
    const AVCodecParameters *codec = reader->stream->codecpar;
    const AVPacketSideData *stream = av_packet_side_data_get(codec->coded_side_data, codec->nb_coded_side_data,
                                                           AV_PKT_DATA_DISPLAYMATRIX);
    const guint8 *data = frame ? frame->data : stream ? stream->data : NULL;
    int32_t m[9];
    const AVDictionaryEntry *rotation = av_dict_get(reader->stream->metadata, "rotate", NULL, 0);
    if (data) {
        if ((frame ? frame->size : stream->size) < sizeof m)
            return FALSE;
        memcpy(m, data, sizeof m);
    } else if (rotation) {
        char *end = NULL;
        double degrees = g_ascii_strtod(rotation->value, &end);
        if (end == rotation->value || *end || !isfinite(degrees))
            return FALSE;
        av_display_rotation_set(m, -fmod(degrees, 360));
    } else {
        const AVDictionaryEntry *exif = av_dict_get(reader->last->metadata, "Orientation", NULL, 0);
        unsigned n = exif ? (unsigned)g_ascii_strtoull(exif->value, NULL, 10) : 1;
        static const Orientation orientations[] = {
            {0, 0, 0}, {0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1},
            {1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1},
        };
        if (n >= G_N_ELEMENTS(orientations))
            return FALSE;
        *value = orientations[n];
        return TRUE;
    }
    if (m[2] || m[5] || m[8] <= 0)
        return FALSE;
    /* Orthogonal QuickTime/EXIF transformations preserve pixel axes.
     * Discard translation so the transformed image is fitted at the origin. */
    gboolean diagonal = fabs((double)m[1]) <= 16 && fabs((double)m[3]) <= 16;
    gboolean transposed = fabs((double)m[0]) <= 16 && fabs((double)m[4]) <= 16;
    if (diagonal && fabs((double)m[0]) > 16 && fabs((double)m[4]) > 16)
        *value = (Orientation){FALSE, m[0] < 0, m[4] < 0};
    else if (transposed && fabs((double)m[1]) > 16 && fabs((double)m[3]) > 16)
        *value = (Orientation){TRUE, m[3] < 0, m[1] < 0};
    else
        return FALSE;
    return TRUE;
}

static int sdr_coefficients(enum AVColorSpace space)
{
    switch (space) {
    case AVCOL_SPC_BT709: return SWS_CS_ITU709;
    case AVCOL_SPC_FCC: return SWS_CS_FCC;
    case AVCOL_SPC_SMPTE240M: return SWS_CS_SMPTE240M;
    case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: return SWS_CS_BT2020;
    default: return SWS_CS_ITU601;
    }
}

static int scale_rgb(const AVFrame *input, AVFrame *output, int width, int height,
                     enum AVPixelFormat pixel_format)
{
    output->format = pixel_format;
    output->width = width;
    output->height = height;
    int result = av_frame_get_buffer(output, 32);
    if (result < 0)
        return result;
    struct SwsContext *scale = sws_getContext(input->width, input->height, input->format,
        width, height, pixel_format, SWS_BICUBIC | SWS_ACCURATE_RND, NULL, NULL, NULL);
    if (!scale)
        return AVERROR(ENOMEM);
    const int *coefficients = sws_getCoefficients(sdr_coefficients(input->colorspace));
    result = sws_setColorspaceDetails(scale, coefficients, input->color_range == AVCOL_RANGE_JPEG,
                                     coefficients, 1, 0, 1 << 16, 1 << 16);
    if (result >= 0)
        result = sws_scale(scale, (const uint8_t *const *)input->data, input->linesize, 0,
                           input->height, output->data, output->linesize) == height ? 0 : AVERROR_INVALIDDATA;
    sws_freeContext(scale);
    return result;
}

static gboolean log_picture_supported(const FrameReader *reader, const AVPixFmtDescriptor *format)
{
    const AVFrame *frame = reader->last;
    const AVCodecParameters *codec = reader->stream->codecpar;
    /* The Log identifier defines gamut. BT.2020 is also a container fallback
     * for Apple Wide Gamut, which has no CICP primaries code. */
    if ((frame->color_primaries != AVCOL_PRI_UNSPECIFIED && frame->color_primaries != AVCOL_PRI_BT2020) ||
        (codec->color_primaries != AVCOL_PRI_UNSPECIFIED && codec->color_primaries != AVCOL_PRI_BT2020) ||
        frame->color_trc != AVCOL_TRC_UNSPECIFIED || codec->color_trc != AVCOL_TRC_UNSPECIFIED ||
        (frame->colorspace != AVCOL_SPC_UNSPECIFIED && frame->colorspace != AVCOL_SPC_BT2020_NCL) ||
        (codec->color_space != AVCOL_SPC_UNSPECIFIED && codec->color_space != AVCOL_SPC_BT2020_NCL) ||
        (frame->colorspace == AVCOL_SPC_UNSPECIFIED && codec->color_space == AVCOL_SPC_UNSPECIFIED &&
         reader->log_matrix == AVCOL_SPC_UNSPECIFIED) ||
        (frame->color_range != AVCOL_RANGE_UNSPECIFIED && codec->color_range != AVCOL_RANGE_UNSPECIFIED &&
         frame->color_range != codec->color_range))
        return FALSE;
    enum AVColorRange range = frame->color_range != AVCOL_RANGE_UNSPECIFIED ? frame->color_range : codec->color_range;
    return (range == AVCOL_RANGE_MPEG || range == AVCOL_RANGE_JPEG ||
            (range == AVCOL_RANGE_UNSPECIFIED && reader->log_range != AVCOL_RANGE_UNSPECIFIED)) &&
           (reader->log_range == AVCOL_RANGE_UNSPECIFIED || range == AVCOL_RANGE_UNSPECIFIED ||
            reader->log_range == range) &&
           !(format->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_HWACCEL)) &&
           format->nb_components >= 3 && format->comp[0].depth >= 10;
}

static double apple_log_inverse(double encoded)
{
    const double black = -0.05641088, linear_cut = 0.01, scale = 47.28711236;
    const double encoded_cut = scale * (linear_cut - black) * (linear_cut - black);
    if (encoded >= encoded_cut)
        return exp2((encoded - 0.69336945) / 0.08550479) - 0.00964052;
    return sqrt(encoded / scale) + black;
}

static guint8 rec709_byte(double linear)
{
    linear = CLAMP(linear, 0, 1);
    double encoded = linear < 0.018 ? 4.5 * linear : 1.099 * pow(linear, 0.45) - 0.099;
    return (guint8)lround(encoded * 255);
}

void er_apple_log_rgb709(ErLogProfile profile, const double encoded[3], double linear[3])
{
    /* D65 matrices derived from the primaries used by SourceColor.swift. */
    static const double log_to_709[][3][3] = {
        {{ 1.66049100, -0.58764114, -0.07284986},
         {-0.12455047,  1.13289990, -0.00834942},
         {-0.01815076, -0.10057890,  1.11872966}},
        {{ 1.70728038, -0.51901992, -0.18826046},
         {-0.12501075,  1.31466237, -0.18965162},
         {-0.04362433, -0.19121437,  1.23483871}},
    };
    const double (*matrix)[3] = log_to_709[profile == ER_LOG_APPLE_2];
    double scene[3];
    for (unsigned c = 0; c < 3; c++)
        scene[c] = apple_log_inverse(CLAMP(encoded[c], 0, 1));
    for (unsigned c = 0; c < 3; c++)
        linear[c] = MAX(0, matrix[c][0] * scene[0] + matrix[c][1] * scene[1] + matrix[c][2] * scene[2]);
    double peak = MAX(linear[0], MAX(linear[1], linear[2]));
    double rolloff = peak > 0.9 ? (0.9 + 0.1 * (1 - exp(-(peak - 0.9) / 0.1))) / peak : 1;
    for (unsigned c = 0; c < 3; c++)
        linear[c] *= rolloff;
}

static int scale_log(const AVFrame *input, AVFrame *output, int width, int height,
                     ErLogProfile profile, GCancellable *cancel)
{
    AVFrame *encoded = av_frame_alloc();
    if (!encoded)
        return AVERROR(ENOMEM);
    int status = scale_rgb(input, encoded, width, height, AV_PIX_FMT_RGBA64LE);
    if (status >= 0) {
        output->format = AV_PIX_FMT_RGBA;
        output->width = width;
        output->height = height;
        status = av_frame_get_buffer(output, 32);
    }
    for (int y = 0; status >= 0 && y < height; y++) {
        if (interrupted(cancel)) {
            status = AVERROR_EXIT;
            break;
        }
        const guint8 *from = encoded->data[0] + (gssize)y * encoded->linesize[0];
        guint8 *to = output->data[0] + (gssize)y * output->linesize[0];
        for (int x = 0; x < width; x++, from += 8, to += 4) {
            double source[3], rgb[3];
            for (unsigned c = 0; c < 3; c++)
                source[c] = AV_RL16(from + c * 2) / 65535.0;
            er_apple_log_rgb709(profile, source, rgb);
            for (unsigned c = 0; c < 3; c++)
                to[c] = rec709_byte(rgb[c]);
            to[3] = (AV_RL16(from + 6) + 128) / 257;
        }
    }
    av_frame_free(&encoded);
    return status;
}

static int scale_color(AVFrame *input, AVFrame *output, int width, int height, gboolean hdr)
{
    const AVFilter *buffer = avfilter_get_by_name("buffer");
    const AVFilter *buffersink = avfilter_get_by_name("buffersink");
    if (!buffer || !buffersink || !avfilter_get_by_name("zscale") ||
        (hdr && !avfilter_get_by_name("tonemap")))
        return AVERROR_FILTER_NOT_FOUND;
    AVFilterGraph *graph = avfilter_graph_alloc();
    if (!graph)
        return AVERROR(ENOMEM);
    graph->nb_threads = 2;
    AVFilterContext *source = NULL, *sink = NULL;
    AVFilterInOut *in = avfilter_inout_alloc(), *out = avfilter_inout_alloc();
    g_autofree char *arguments = g_strdup_printf(
        "video_size=%dx%d:pix_fmt=%d:time_base=1/1000:pixel_aspect=1/1:colorspace=%d:range=%d",
        input->width, input->height, input->format, input->colorspace, input->color_range);
    const AVPixFmtDescriptor *format = av_pix_fmt_desc_get(input->format);
    gboolean alpha = format && (format->flags & AV_PIX_FMT_FLAG_ALPHA);
    /* Fixed peak assumptions keep neighboring frames comparable. */
    const char *tone = !hdr ? "" : input->color_trc == AVCOL_TRC_SMPTE2084
        ? ",tonemap=tonemap=hable:desat=2:peak=49.261"
        : ",tonemap=tonemap=hable:desat=2:peak=20";
    g_autofree char *filters = g_strdup_printf(
        "zscale=w=%d:h=%d:t=linear:p=709:r=full:npl=203,format=%s%s,"
        "zscale=t=709:p=709:m=gbr:r=full,format=%s,scale=in_range=full:out_range=full,format=rgba",
        width, height, alpha ? "gbrapf32le" : "gbrpf32le", tone, alpha ? "gbrap" : "gbrp");
    int result = (!in || !out) ? AVERROR(ENOMEM) :
        avfilter_graph_create_filter(&source, buffer, "source", arguments, NULL, graph);
    if (result >= 0)
        result = avfilter_graph_create_filter(&sink, buffersink, "output", NULL, NULL, graph);
    if (result >= 0) {
        out->name = av_strdup("in");
        out->filter_ctx = source;
        in->name = av_strdup("out");
        in->filter_ctx = sink;
        result = (!out->name || !in->name) ? AVERROR(ENOMEM) :
            avfilter_graph_parse_ptr(graph, filters, &in, &out, NULL);
    }
    if (result >= 0)
        result = avfilter_graph_config(graph, NULL);
    if (result >= 0)
        result = av_buffersrc_add_frame_flags(source, input, AV_BUFFERSRC_FLAG_KEEP_REF);
    if (result >= 0)
        result = av_buffersink_get_frame(sink, output);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    avfilter_graph_free(&graph);
    return result;
}

static int convert_frame(const FrameReader *reader, int max_side, ErSourceFrame *result)
{
    AVFrame *input = reader->last;
    AVCodecParameters *codec = reader->stream->codecpar;
    const AVPixFmtDescriptor *format = av_pix_fmt_desc_get(input->format);
    if (!format || input->width <= 0 || input->height <= 0)
        return AVERROR_INVALIDDATA;
    Orientation orientation;
    if (!display_orientation(reader, &orientation))
        return AVERROR(ENOSYS);
    AVRational sar = av_guess_sample_aspect_ratio(reader->input, reader->stream, input);
    double pixel_aspect = sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1;
    double display_w = input->width * MIN(1, pixel_aspect);
    double display_h = input->height * MIN(1, 1 / pixel_aspect);
    double fit = MIN(1, max_side / MAX(display_w, display_h));
    int width = MAX(1, (int)lround(display_w * fit));
    int height = MAX(1, (int)lround(display_h * fit));
    ErLogProfile profile = reader->log_profile;
    if (metadata_disagrees_with_log(input->metadata, profile) ||
        (profile != ER_LOG_NONE && !log_picture_supported(reader, format)))
        return AVERROR(ENOSYS);
    if (input->color_trc == AVCOL_TRC_UNSPECIFIED)
        input->color_trc = codec->color_trc;
    if (input->color_trc == AVCOL_TRC_LOG || input->color_trc == AVCOL_TRC_LOG_SQRT)
        return AVERROR(ENOSYS);
    gboolean hdr = input->color_trc == AVCOL_TRC_ARIB_STD_B67 || input->color_trc == AVCOL_TRC_SMPTE2084;
    gboolean rgb = (format->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)) != 0;
    if (input->colorspace == AVCOL_SPC_UNSPECIFIED)
        input->colorspace = codec->color_space;
    if (input->colorspace == AVCOL_SPC_UNSPECIFIED && profile != ER_LOG_NONE)
        input->colorspace = reader->log_matrix;
    if (input->colorspace == AVCOL_SPC_UNSPECIFIED)
        input->colorspace = rgb ? AVCOL_SPC_RGB : hdr ? AVCOL_SPC_BT2020_NCL :
                            input->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    if (input->color_range == AVCOL_RANGE_UNSPECIFIED)
        input->color_range = codec->color_range;
    if (input->color_range == AVCOL_RANGE_UNSPECIFIED && profile != ER_LOG_NONE)
        input->color_range = reader->log_range;
    if (input->color_range == AVCOL_RANGE_UNSPECIFIED)
        input->color_range = rgb || g_str_has_prefix(format->name, "yuvj") ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    if (input->color_primaries == AVCOL_PRI_UNSPECIFIED)
        input->color_primaries = codec->color_primaries;
    if (input->color_primaries == AVCOL_PRI_UNSPECIFIED)
        input->color_primaries = hdr || input->colorspace == AVCOL_SPC_BT2020_NCL ||
                                input->colorspace == AVCOL_SPC_BT2020_CL ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
    gboolean wide = input->color_primaries == AVCOL_PRI_BT2020 ||
                    input->color_primaries == AVCOL_PRI_SMPTE432;
    if (profile == ER_LOG_NONE && wide && input->color_trc == AVCOL_TRC_UNSPECIFIED)
        return AVERROR(ENOSYS);
    AVFrame *scaled = av_frame_alloc();
    if (!scaled)
        return AVERROR(ENOMEM);
    int status;
    if (profile != ER_LOG_NONE)
        status = scale_log(input, scaled, width, height, profile, reader->cancel);
    else if (hdr || wide)
        status = scale_color(input, scaled, width, height, hdr);
    else
        status = scale_rgb(input, scaled, width, height, AV_PIX_FMT_RGBA);
    if (status >= 0 && (scaled->format != AV_PIX_FMT_RGBA ||
                        scaled->width != width || scaled->height != height))
        status = AVERROR_INVALIDDATA;
    if (status >= 0) {
        result->width = orientation.swapped ? height : width;
        result->height = orientation.swapped ? width : height;
        guint8 *pixels = g_try_malloc_n((gsize)result->width * 4, result->height);
        if (!pixels)
            status = AVERROR(ENOMEM);
        else {
            for (int y = 0; y < height; y++) {
                const guint8 *line = scaled->data[0] + (gssize)y * scaled->linesize[0];
                for (int x = 0; x < width; x++) {
                    int dx = orientation.swapped ? y : x, dy = orientation.swapped ? x : y;
                    if (orientation.flip_x)
                        dx = result->width - 1 - dx;
                    if (orientation.flip_y)
                        dy = result->height - 1 - dy;
                    memcpy(pixels + ((gsize)dy * result->width + dx) * 4, line + x * 4, 4);
                }
            }
            result->rgba = g_bytes_new_take(pixels, (gsize)result->width * result->height * 4);
            result->time = reader->time;
        }
    }
    av_frame_free(&scaled);
    return status;
}

static void source_frame_free(gpointer data)
{
    ErSourceFrame *frame = data;
    g_bytes_unref(frame->rgba);
    g_free(frame);
}

GPtrArray *er_source_frames_read(const char *local_path, const double *times, guint count,
                                int max_side, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (!local_path || !g_path_is_absolute(local_path) || !times || !count || count > ER_SOURCE_FRAMES_MAX ||
        max_side < 1 || max_side > ER_SOURCE_PHOTO_MAX_SIDE) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid source frame request.");
        return NULL;
    }
    for (guint i = 0; i < count; i++) {
        if (!isfinite(times[i]) || times[i] < 0 || (i && times[i] < times[i - 1])) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Source frame times must be sorted and finite.");
            return NULL;
        }
    }
    g_autoptr(GFile) file = g_file_new_for_path(local_path);
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                                G_FILE_QUERY_INFO_NONE, cancellable, error);
    if (!info)
        return NULL;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Source frames require a regular file.");
        return NULL;
    }
    g_autoptr(GPtrArray) frames = g_ptr_array_new_with_free_func(source_frame_free);
    FrameReader reader = {.path = local_path, .cancel = cancellable};
    const char *detail = "Could not open the source for frame sampling";
    int status = reader_open(&reader);
    if (reader.log_profile == ER_LOG_UNSUPPORTED)
        detail = "The Apple Log source has an unknown or conflicting profile";
    else if (reader.stream && reader.stream->codecpar->codec_id == AV_CODEC_ID_PRORES_RAW)
        detail = "ProRes RAW source images are unavailable";
    for (guint i = 0; status >= 0 && i < count; i++) {
        double threshold = times[i] - 0.02 - 1e-9;
        detail = "Could not select a source frame";
        if (interrupted(cancellable)) {
            status = AVERROR_EXIT;
            break;
        }
        if (!reader.eof && threshold - MAX(reader.time, 0) > 3)
            status = seek_before(&reader, threshold);
        while (status >= 0 && !reader.eof && (reader.time < 0 || reader.time < threshold)) {
            status = next_picture(&reader);
            if (reader.eof && reader.time >= 0)
                status = 0;
        }
        if (status < 0)
            break;
        ErSourceFrame *frame = g_new0(ErSourceFrame, 1);
        const ErSourceFrame *previous = i ? frames->pdata[i - 1] : NULL;
        if (previous && previous->time == reader.time) {
            *frame = *previous;
            frame->rgba = g_bytes_ref(frame->rgba);
        } else {
            detail = reader.log_profile != ER_LOG_NONE ? "Could not convert the Apple Log source with these color tags"
                                                    : "Could not convert the source picture to SDR RGB";
            status = convert_frame(&reader, max_side, frame);
        }
        if (status >= 0)
            g_ptr_array_add(frames, frame);
        else
            g_free(frame);
    }
    reader_close(&reader);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (status < 0) {
        char description[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(status, description, sizeof description);
        g_set_error(error, G_IO_ERROR,
                    status == AVERROR(ENOSYS) || status == AVERROR_FILTER_NOT_FOUND ? G_IO_ERROR_NOT_SUPPORTED : G_IO_ERROR_INVALID_DATA,
                    "%s (%s).", detail, description);
        return NULL;
    }
    return g_steal_pointer(&frames);
}
