#include "scrub_proxy.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include <glib/gstdio.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libswscale/swscale.h>

enum { PROXY_WIDTH = 854, PROXY_HEIGHT = 480 };
static const char proxy_comment[] = "Editroom scrub proxy " G_STRINGIFY(ER_SCRUB_PROXY_CACHE_VERSION);

typedef struct {
    int video_index;
    int source_width, source_height, width, height;
    int64_t frames, end_pts;
    AVRational rate, time_base;
    enum AVColorSpace matrix;
    enum AVColorPrimaries primaries;
    enum AVColorTransferCharacteristic transfer;
} ProxySpec;

static int interrupted(void *data)
{
    return g_cancellable_is_cancelled(data);
}

static int open_input(AVFormatContext **container, const char *path, GCancellable *cancellable)
{
    *container = avformat_alloc_context();
    if (!*container)
        return AVERROR(ENOMEM);
    (*container)->interrupt_callback = (AVIOInterruptCB){interrupted, cancellable};
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int result = avformat_open_input(container, path, NULL, &options);
    av_dict_free(&options);
    return result < 0 ? result : avformat_find_stream_info(*container, NULL);
}

static GFileInfo *snapshot(GFile *file, GCancellable *cancellable, GError **error)
{
    return g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_STANDARD_SIZE ","
        G_FILE_ATTRIBUTE_ID_FILE "," G_FILE_ATTRIBUTE_ID_FILESYSTEM ","
        G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC,
        G_FILE_QUERY_INFO_NONE, cancellable, error);
}

static char *source_key(const char *path, GFileInfo *info)
{
    const char *id = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE);
    const char *filesystem = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILESYSTEM);
    g_autofree char *identity = g_strdup_printf("%s\n%s\n%" G_GOFFSET_FORMAT "\n%" G_GUINT64_FORMAT "\n%u\n%s",
        filesystem ? filesystem : "", id ? id : "", g_file_info_get_size(info),
        g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED),
        g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC), path);
    return g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
}

static void hash_timestamp(GChecksum *clock, int64_t pts)
{
    guint64 little = GUINT64_TO_LE((guint64)pts);
    g_checksum_update(clock, (const guchar *)&little, sizeof(little));
}

static gboolean square_pixels(AVRational ratio)
{
    return !ratio.num || ratio.num == ratio.den;
}

static gboolean sdr_color(enum AVColorSpace matrix, enum AVColorPrimaries primaries,
                          enum AVColorTransferCharacteristic transfer)
{
    return (matrix == AVCOL_SPC_UNSPECIFIED || matrix == AVCOL_SPC_BT709 ||
            matrix == AVCOL_SPC_BT470BG || matrix == AVCOL_SPC_SMPTE170M) &&
           (primaries == AVCOL_PRI_UNSPECIFIED || primaries == AVCOL_PRI_BT709 ||
            primaries == AVCOL_PRI_BT470BG || primaries == AVCOL_PRI_SMPTE170M) &&
           (transfer == AVCOL_TRC_UNSPECIFIED || transfer == AVCOL_TRC_BT709 ||
            transfer == AVCOL_TRC_SMPTE170M || transfer == AVCOL_TRC_GAMMA22 ||
            transfer == AVCOL_TRC_GAMMA28 || transfer == AVCOL_TRC_IEC61966_2_1);
}

static gboolean unit_orientation(const AVCodecParameters *codec)
{
    const AVPacketSideData *data = av_packet_side_data_get(codec->coded_side_data,
        codec->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    int32_t identity[9];
    av_display_rotation_set(identity, 0);
    return !data || (data->size == sizeof(identity) && !memcmp(data->data, identity, sizeof(identity)));
}

static enum AVColorSpace effective_matrix(enum AVColorSpace matrix, int width, int height)
{
    /* Match the untagged YUV fallback used by MLT's avformat producer. */
    return matrix != AVCOL_SPC_UNSPECIFIED ? matrix :
        (int64_t)width * height > 750000 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
}

static AVRational source_clock(AVFormatContext *container, AVStream *video)
{
    /* The avformat MLT producer uses this nominal rate when it quantizes PTS
     * onto the requested project frame. The proxy must resolve to that rate. */
    AVRational rate = av_guess_frame_rate(container, video, NULL);
    if (rate.num <= 0 || rate.den <= 0)
        rate = video->avg_frame_rate;
    if (av_q2d(video->r_frame_rate) >= 1000 && av_q2d(video->avg_frame_rate) > 0)
        rate = av_d2q(av_q2d(video->avg_frame_rate), 1024);
    const AVDictionaryEntry *tag = av_dict_get(container->metadata, "com.android.capture.fps", NULL,
                                               AV_DICT_MATCH_CASE);
    if (tag) {
        double fps = g_ascii_strtod(tag->value, NULL);
        if (fps > 0 && isfinite(fps))
            rate = av_d2q(fps, 1024);
    }
    return rate;
}

static gboolean source_spec(AVFormatContext *container, ProxySpec *spec)
{
    AVStream *video = NULL;
    for (unsigned i = 0; i < container->nb_streams; i++) {
        AVStream *stream = container->streams[i];
        if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
            continue;
        if (video || stream->disposition & AV_DISPOSITION_ATTACHED_PIC)
            return FALSE;
        video = stream;
    }
    if (!video || video->start_time != 0 || video->duration <= 0 ||
        video->nb_frames < 2 || video->nb_frames > G_MAXINT || video->time_base.num <= 0 ||
        video->time_base.den <= 0 || video->duration > INT64_MAX / video->time_base.num ||
        av_dict_get(container->metadata, "com.android.capture.fps", NULL, 0) ||
        av_dict_get(video->metadata, "com.android.capture.fps", NULL, 0) ||
        strstr(container->iformat->name, "matroska"))
        return FALSE;

    AVRational rate = source_clock(container, video);
    if (rate.num <= 0 || rate.num > 65535 || rate.den <= 0 || rate.num < rate.den ||
        av_compare_ts(video->duration, video->time_base, G_MAXINT32, av_inv_q(rate)) > 0)
        return FALSE;
    const AVCodecParameters *codec = video->codecpar;
    if (codec->width < 2 || codec->height < 2 || codec->format != AV_PIX_FMT_YUV420P ||
        (codec->field_order != AV_FIELD_UNKNOWN && codec->field_order != AV_FIELD_PROGRESSIVE) ||
        codec->color_range == AVCOL_RANGE_JPEG ||
        !sdr_color(codec->color_space, codec->color_primaries, codec->color_trc) ||
        !square_pixels(video->sample_aspect_ratio) || !square_pixels(codec->sample_aspect_ratio) ||
        !unit_orientation(codec) || av_dict_get(video->metadata, "rotate", NULL, 0))
        return FALSE;

    /* Choose an even pair on the source's exact display aspect ratio. */
    AVRational aspect;
    av_reduce(&aspect.num, &aspect.den, codec->width, codec->height, G_MAXINT);
    int factor = MIN(MIN(PROXY_WIDTH, codec->width) / aspect.num,
                     MIN(PROXY_HEIGHT, codec->height) / aspect.den);
    if ((aspect.num & 1) || (aspect.den & 1))
        factor &= ~1;
    if (!factor)
        return FALSE;
    *spec = (ProxySpec){
        .video_index = video->index, .source_width = codec->width, .source_height = codec->height,
        .width = aspect.num * factor, .height = aspect.den * factor,
        .frames = video->nb_frames, .end_pts = video->duration,
        .rate = rate, .time_base = video->time_base,
        .matrix = effective_matrix(codec->color_space, codec->width, codec->height),
        .primaries = codec->color_primaries, .transfer = codec->color_trc,
    };
    return TRUE;
}

static gboolean valid_proxy(const ProxySpec *spec, const char *key, const char *path,
                            GCancellable *cancellable)
{
    AVFormatContext *container = NULL;
    g_autoptr(GChecksum) clock = g_checksum_new(G_CHECKSUM_SHA256);
    gboolean valid = FALSE;
    if (open_input(&container, path, cancellable) < 0 || container->nb_streams != 1)
        goto done;
    const AVDictionaryEntry *tag = av_dict_get(container->metadata, "comment", NULL, 0);
    const AVDictionaryEntry *identity = av_dict_get(container->metadata, "editroom_source", NULL, 0);
    const AVDictionaryEntry *timing = av_dict_get(container->metadata, "editroom_timeline", NULL, 0);
    AVStream *stream = container->streams[0];
    const AVCodecParameters *codec = stream->codecpar;
    const AVRational proxy_base = {1, spec->time_base.den};
    const int64_t end = spec->end_pts * spec->time_base.num;
    if (!tag || !g_str_equal(tag->value, proxy_comment) || !identity ||
        !g_str_equal(identity->value, key) || !timing ||
        codec->codec_id != AV_CODEC_ID_MPEG4 || codec->format != AV_PIX_FMT_YUV420P ||
        codec->width != spec->width || codec->height != spec->height ||
        !square_pixels(stream->sample_aspect_ratio) || !unit_orientation(codec) ||
        codec->color_space != spec->matrix || codec->color_range == AVCOL_RANGE_JPEG ||
        codec->color_primaries != spec->primaries || codec->color_trc != spec->transfer ||
        av_cmp_q(source_clock(container, stream), spec->rate) != 0 || stream->start_time != 0 ||
        av_cmp_q(stream->time_base, proxy_base) != 0 || stream->duration != end ||
        stream->nb_frames != spec->frames ||
        avformat_index_get_entries_count(stream) != spec->frames)
        goto done;
    int64_t size = avio_size(container->pb);
    int64_t previous = -1;
    for (int i = 0; i < spec->frames; i++) {
        const AVIndexEntry *entry = avformat_index_get_entry(stream, i);
        if (g_cancellable_is_cancelled(cancellable) || !entry || !(entry->flags & AVINDEX_KEYFRAME) ||
            entry->pos < 0 || entry->size <= 0 || entry->pos > size - entry->size ||
            entry->timestamp <= previous || entry->timestamp >= end || (!i && entry->timestamp))
            goto done;
        hash_timestamp(clock, entry->timestamp);
        previous = entry->timestamp;
    }
    valid = g_str_equal(timing->value, g_checksum_get_string(clock));

done:
    avformat_close_input(&container);
    return valid;
}

static gboolean fail(int result, const char *context, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (result == AVERROR(ENOSYS)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "%s", context);
    } else {
        char detail[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(result, detail, sizeof(detail));
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s：%s", context, detail);
    }
    return FALSE;
}

gboolean er_scrub_proxy_is_compatible(const char *source, const char *proxy,
                                      GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    g_autofree char *original = g_canonicalize_filename(source, NULL);
    g_autofree char *filename = g_canonicalize_filename(proxy, NULL);
    g_autoptr(GFile) source_file = g_file_new_for_path(original);
    g_autoptr(GFileInfo) info = snapshot(source_file, cancellable, error);
    if (!info)
        return FALSE;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR || !g_file_test(filename, G_FILE_TEST_IS_REGULAR))
        return fail(AVERROR(ENOENT), "找不到拖动预览代理或素材", cancellable, error);
    g_autofree char *key = source_key(original, info);

    AVFormatContext *input = NULL;
    ProxySpec spec;
    int result = open_input(&input, original, cancellable);
    if (result >= 0 && !source_spec(input, &spec))
        result = AVERROR(ENOSYS);
    avformat_close_input(&input);
    if (result < 0)
        return fail(result, "素材不适合生成拖动预览代理", cancellable, error);
    if (!valid_proxy(&spec, key, filename, cancellable))
        return fail(AVERROR(ENOSYS), "拖动预览代理与素材的画幅或帧时钟不兼容", cancellable, error);
    g_autoptr(GFileInfo) after = snapshot(source_file, cancellable, error);
    if (!after)
        return FALSE;
    g_autofree char *current = source_key(original, after);
    if (!g_str_equal(current, key))
        return fail(AVERROR(ENOSYS), "校验拖动预览代理时素材发生变化", cancellable, error);
    return !g_cancellable_set_error_if_cancelled(cancellable, error);
}

static int write_packet(AVFormatContext *output, AVPacket *packet, int64_t next_pts)
{
    int64_t duration = next_pts - packet->pts;
    if (duration <= 0 || duration > G_MAXINT32)
        return AVERROR(ENOSYS);
    packet->duration = duration;
    packet->stream_index = output->streams[0]->index;
    return av_interleaved_write_frame(output, packet);
}

static gboolean compatible_frame(const ProxySpec *spec, const AVFrame *frame,
                                  int64_t number, int64_t previous)
{
    int64_t pts = frame->best_effort_timestamp;
    if (pts <= previous || pts >= spec->end_pts || frame->pts != pts || (!number && pts != 0))
        return FALSE;
    /* An all-intra seek must never choose a different image inside a bucket
     * that MLT's source clock rounds to one source position. */
    double time_base = av_q2d(spec->time_base), rate = av_q2d(spec->rate);
    double proxy_base = 1.0 / spec->time_base.den;
    int64_t position = (int64_t)(time_base * pts * rate + 0.5);
    int64_t proxy_position = (int64_t)(proxy_base * (pts * spec->time_base.num) * rate + 0.5);
    if (position != proxy_position || (number && position <= (int64_t)(time_base * previous * rate + 0.5)))
        return FALSE;
    return number < spec->frames &&
           frame->format == AV_PIX_FMT_YUV420P && frame->width == spec->source_width &&
           frame->height == spec->source_height && !(frame->flags & AV_FRAME_FLAG_INTERLACED) &&
           square_pixels(frame->sample_aspect_ratio) && frame->color_range != AVCOL_RANGE_JPEG &&
           sdr_color(frame->colorspace, frame->color_primaries, frame->color_trc) &&
           (frame->colorspace == AVCOL_SPC_UNSPECIFIED || frame->colorspace == spec->matrix) &&
           (frame->color_primaries == AVCOL_PRI_UNSPECIFIED || frame->color_primaries == spec->primaries) &&
           (frame->color_trc == AVCOL_TRC_UNSPECIFIED || frame->color_trc == spec->transfer) &&
           !av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX);
}

static int transcode(AVFormatContext *input, const ProxySpec *spec, const char *key,
                     const char *temp, GCancellable *cancellable)
{
    const AVCodecParameters *source = input->streams[spec->video_index]->codecpar;
    const AVCodec *decode = avcodec_find_decoder(source->codec_id);
    const AVCodec *encode = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    AVCodecContext *decoder = decode ? avcodec_alloc_context3(decode) : NULL;
    AVCodecContext *encoder = encode ? avcodec_alloc_context3(encode) : NULL;
    AVFormatContext *output = NULL;
    AVFrame *frame = av_frame_alloc(), *scaled = av_frame_alloc();
    AVPacket *read = av_packet_alloc(), *write = av_packet_alloc();
    struct SwsContext *scale = NULL;
    AVDictionary *muxer = NULL;
    g_autoptr(GChecksum) clock = g_checksum_new(G_CHECKSUM_SHA256);
    int result = !decode || !encode ? AVERROR(ENOSYS) : AVERROR(ENOMEM);
    if (!decoder || !encoder || !frame || !scaled || !read || !write)
        goto done;
    result = avcodec_parameters_to_context(decoder, source);
    if (result < 0)
        goto done;
    /* Limit background decode pressure while the full-resolution graph is active. */
    decoder->thread_count = 2;
    decoder->pkt_timebase = spec->time_base;
    result = avcodec_open2(decoder, decode, NULL);
    if (result < 0)
        goto done;
    result = avformat_alloc_output_context2(&output, NULL, "mp4", temp);
    if (result < 0)
        goto done;
    output->interrupt_callback = (AVIOInterruptCB){interrupted, cancellable};
    av_dict_set(&output->metadata, "comment", proxy_comment, 0);
    av_dict_set(&output->metadata, "editroom_source", key, 0);
    double fps = av_q2d(spec->rate);
    if (av_cmp_q(av_d2q(fps, 1024), spec->rate) == 0) {
        /* MLT honors this capture-rate hint without changing the stream time
         * base. FFmpeg can otherwise guess a different rate after re-encoding. */
        char value[G_ASCII_DTOSTR_BUF_SIZE];
        av_dict_set(&output->metadata, "com.android.capture.fps", g_ascii_dtostr(value, sizeof(value), fps), 0);
    }
    encoder->width = scaled->width = spec->width;
    encoder->height = scaled->height = spec->height;
    encoder->pix_fmt = scaled->format = AV_PIX_FMT_YUV420P;
    encoder->color_range = scaled->color_range = AVCOL_RANGE_MPEG;
    encoder->colorspace = scaled->colorspace = spec->matrix;
    encoder->color_primaries = scaled->color_primaries = spec->primaries;
    encoder->color_trc = scaled->color_trc = spec->transfer;
    encoder->sample_aspect_ratio = scaled->sample_aspect_ratio = (AVRational){1, 1};
    encoder->time_base = av_inv_q(spec->rate);
    encoder->framerate = spec->rate;
    encoder->gop_size = 1;
    encoder->max_b_frames = 0;
    encoder->thread_count = 1;
    encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER | AV_CODEC_FLAG_QSCALE;
    encoder->global_quality = scaled->quality = 3 * FF_QP2LAMBDA;
    result = avcodec_open2(encoder, encode, NULL);
    if (result < 0)
        goto done;
    AVStream *stream = avformat_new_stream(output, NULL);
    result = AVERROR(ENOMEM);
    if (!stream)
        goto done;
    const AVRational proxy_base = {1, spec->time_base.den};
    stream->time_base = proxy_base;
    stream->avg_frame_rate = spec->rate;
    result = avcodec_parameters_from_context(stream->codecpar, encoder);
    if (result < 0)
        goto done;
    result = av_frame_get_buffer(scaled, 0);
    if (result < 0)
        goto done;
    scale = sws_getContext(spec->source_width, spec->source_height, AV_PIX_FMT_YUV420P,
                           spec->width, spec->height, AV_PIX_FMT_YUV420P, SWS_AREA,
                           NULL, NULL, NULL);
    if (!scale) {
        result = AVERROR(ENOMEM);
        goto done;
    }
    result = avio_open2(&output->pb, temp, AVIO_FLAG_WRITE, &output->interrupt_callback, NULL);
    if (result < 0)
        goto done;
    av_dict_set(&muxer, "movflags", "+write_colr+use_metadata_tags", 0);
    av_dict_set_int(&muxer, "video_track_timescale", spec->time_base.den, 0);
    result = avformat_write_header(output, &muxer);
    if (result < 0)
        goto done;
    if (av_cmp_q(stream->time_base, proxy_base) != 0) {
        result = AVERROR(ENOSYS);
        goto done;
    }

    int64_t number = 0, previous = -1;
    gboolean eof = FALSE, first_packet = TRUE;
    while (!eof && !g_cancellable_is_cancelled(cancellable)) {
        result = av_read_frame(input, read);
        eof = result == AVERROR_EOF;
        if (result < 0 && !eof)
            goto done;
        if (!eof && read->stream_index != spec->video_index) {
            av_packet_unref(read);
            continue;
        }
        if (!eof && (read->pts == AV_NOPTS_VALUE ||
                     (first_packet && (read->pts != 0 || !(read->flags & AV_PKT_FLAG_KEY))))) {
            result = AVERROR(ENOSYS);
            goto done;
        }
        first_packet = FALSE;
        result = avcodec_send_packet(decoder, eof ? NULL : read);
        av_packet_unref(read);
        if (result < 0)
            goto done;
        while (!g_cancellable_is_cancelled(cancellable) &&
               (result = avcodec_receive_frame(decoder, frame)) >= 0) {
            if (!compatible_frame(spec, frame, number, previous)) {
                result = AVERROR(ENOSYS);
                goto done;
            }
            int64_t pts = frame->best_effort_timestamp;
            int64_t proxy_pts = pts * spec->time_base.num;
            if (number && (result = write_packet(output, write, proxy_pts)) < 0)
                goto done;
            result = av_frame_make_writable(scaled);
            if (result < 0)
                goto done;
            if (sws_scale(scale, (const uint8_t *const *)frame->data, frame->linesize,
                          0, frame->height, scaled->data, scaled->linesize) != spec->height) {
                result = AVERROR_INVALIDDATA;
                goto done;
            }
            av_frame_unref(frame);
            /* The video encoder's private clock is ordinal. The MP4 sample
             * receives the exact display timestamp and span from the source. */
            scaled->pts = number;
            result = avcodec_send_frame(encoder, scaled);
            if (result < 0 || (result = avcodec_receive_packet(encoder, write)) < 0)
                goto done;
            if (write->pts != number || write->dts != number || !(write->flags & AV_PKT_FLAG_KEY)) {
                result = AVERROR_INVALIDDATA;
                goto done;
            }
            previous = pts;
            write->pts = write->dts = proxy_pts;
            write->time_base = proxy_base;
            hash_timestamp(clock, proxy_pts);
            number++;
        }
        if (result < 0 && result != AVERROR(EAGAIN) && result != AVERROR_EOF)
            goto done;
    }
    if (g_cancellable_is_cancelled(cancellable)) {
        result = AVERROR_EXIT;
        goto done;
    }
    if (number != spec->frames) {
        result = AVERROR(ENOSYS);
        goto done;
    }
    result = avcodec_send_frame(encoder, NULL);
    if (result < 0)
        goto done;
    if (avcodec_receive_packet(encoder, read) != AVERROR_EOF) {
        result = AVERROR_INVALIDDATA;
        goto done;
    }
    result = write_packet(output, write, spec->end_pts * spec->time_base.num);
    if (result < 0)
        goto done;
    av_dict_set(&output->metadata, "editroom_timeline", g_checksum_get_string(clock), 0);
    result = av_write_trailer(output);

done:
    if (output && output->pb) {
        int closed = avio_closep(&output->pb);
        if (result >= 0)
            result = closed;
    }
    av_dict_free(&muxer);
    sws_freeContext(scale);
    av_frame_free(&frame);
    av_frame_free(&scaled);
    av_packet_free(&read);
    av_packet_free(&write);
    avcodec_free_context(&decoder);
    avcodec_free_context(&encoder);
    avformat_free_context(output);
    return result;
}

static gboolean same_file(GFileInfo *a, GFileInfo *b)
{
    const char *id = g_file_info_get_attribute_string(a, G_FILE_ATTRIBUTE_ID_FILE);
    return id && b &&
           !g_strcmp0(id, g_file_info_get_attribute_string(b, G_FILE_ATTRIBUTE_ID_FILE)) &&
           !g_strcmp0(g_file_info_get_attribute_string(a, G_FILE_ATTRIBUTE_ID_FILESYSTEM),
                      g_file_info_get_attribute_string(b, G_FILE_ATTRIBUTE_ID_FILESYSTEM));
}

gboolean er_scrub_proxy_generate(const char *source, const char *destination,
                                 GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    g_autofree char *original = g_canonicalize_filename(source, NULL);
    g_autofree char *target = g_canonicalize_filename(destination, NULL);
    g_autoptr(GFile) source_file = g_file_new_for_path(original);
    g_autoptr(GFile) target_file = g_file_new_for_path(target);
    g_autoptr(GFileInfo) before = snapshot(source_file, cancellable, error);
    if (!before)
        return FALSE;
    if (g_file_info_get_file_type(before) != G_FILE_TYPE_REGULAR)
        return fail(AVERROR(ENOSYS), "拖动预览代理需要本地视频文件", cancellable, error);
    g_autofree char *key = source_key(original, before);
    g_autoptr(GFileInfo) prior_output = snapshot(target_file, cancellable, NULL);
    if (g_file_equal(source_file, target_file) || same_file(before, prior_output)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "代理路径与素材路径相同。");
        return FALSE;
    }

    AVFormatContext *input = NULL;
    ProxySpec spec;
    int result = open_input(&input, original, cancellable);
    if (result >= 0 && !source_spec(input, &spec))
        result = AVERROR(ENOSYS);
    if (result < 0) {
        avformat_close_input(&input);
        return fail(result, "素材不适合生成拖动预览代理", cancellable, error);
    }

    g_autofree char *directory = g_path_get_dirname(target);
    g_autofree char *temp = g_build_filename(directory, ".editroom-scrub-XXXXXX", NULL);
    int descriptor = g_mkstemp(temp);
    if (descriptor < 0) {
        int saved = errno;
        avformat_close_input(&input);
        return fail(AVERROR(saved), "无法创建拖动预览代理", cancellable, error);
    }
    g_close(descriptor, NULL);
    result = transcode(input, &spec, key, temp, cancellable);
    avformat_close_input(&input);
    gboolean success = FALSE;
    if (result < 0) {
        fail(result, "无法为素材生成逐帧对齐的拖动预览代理", cancellable, error);
    } else if (!valid_proxy(&spec, key, temp, cancellable)) {
        fail(AVERROR_INVALIDDATA, "拖动预览代理校验失败", cancellable, error);
    } else {
        g_autoptr(GFileInfo) after = snapshot(source_file, cancellable, error);
        g_autofree char *current = after ? source_key(original, after) : NULL;
        if (current && !g_str_equal(current, key)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "生成代理时素材发生变化。");
        } else if (after && !g_cancellable_set_error_if_cancelled(cancellable, error)) {
            if (g_rename(temp, target)) {
                int saved = errno;
                fail(AVERROR(saved), "无法保存拖动预览代理", cancellable, error);
            } else {
                success = TRUE;
            }
        }
    }
    if (!success)
        g_unlink(temp);
    return success;
}

