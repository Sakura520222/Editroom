#include "timeline_preview.h"

#include "captions_internal.h"
#include "clip_effects.h"
#include "clip_grade.h"
#include "clip_transform.h"
#include "media.h"
#include "project_internal.h"
#include "scrub_proxy.h"
#include "track_edit.h"

#include <glib/gstdio.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/mathematics.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <string.h>

enum { PREVIEW_WIDTH = 960, PREVIEW_HEIGHT = 540, MPEG4_QUANTIZER = 3 };

typedef struct {
    AVRational rate;
    int width, height;
    guint64 frames;
} PreviewSpec;

static gboolean preview_error(GError **error, GIOErrorEnum code, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, code, message);
    return FALSE;
}

static gboolean codec_error(int result, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    char description[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(result, description, sizeof(description));
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法生成时间线预览：%s", description);
    return FALSE;
}

static gboolean describe_sequence(const ErProject *project, PreviewSpec *spec, GError **error)
{
    if (!project || !project->clips || project->width < 2 || project->width > 8192 ||
        project->height < 2 || project->height > 8192 || !isfinite(project->fps) ||
        project->fps < 1 || project->fps > 1000)
        return preview_error(error, G_IO_ERROR_INVALID_ARGUMENT, "时间线序列参数无效。");
    if (project->hdr)
        return preview_error(error, G_IO_ERROR_NOT_SUPPORTED, "HDR 序列使用原始预览。");

    /* Match ErMedia's rational clock rather than rounding NTSC rates to whole fps. */
    AVRational rate = av_d2q(project->fps, 1001000);
    if (rate.num <= 0 || rate.num > 65535 || rate.den <= 0)
        return preview_error(error, G_IO_ERROR_NOT_SUPPORTED, "当前序列帧率无法准确写入预览文件。");
    const double fps = av_q2d(rate);
    const gint64 divisor = av_gcd(project->width, project->height);
    const int aspect_width = project->width / divisor, aspect_height = project->height / divisor;
    const int factor = MIN(MIN(PREVIEW_WIDTH, project->width) / aspect_width,
                           MIN(PREVIEW_HEIGHT, project->height) / aspect_height) & ~1;
    if (!factor)
        return preview_error(error, G_IO_ERROR_NOT_SUPPORTED, "无法在预览尺寸内保持原始画幅比例。");

    guint64 frames = 0;
    gboolean video = FALSE;
    for (guint i = 0; i < project->clips->len; ++i) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        const double start = clip->start * fps;
        const double end = (clip->start + clip->duration) * fps;
        if (!track || !isfinite(start) || start < 0 || !isfinite(end) || end <= start || end > G_MAXINT32 - 2)
            return preview_error(error, G_IO_ERROR_INVALID_ARGUMENT, "时间线片段超出预览帧范围。");
        frames = MAX(frames, (guint64)MAX(llround(start) + 1, llround(end)));
        video |= track->kind == ER_VIDEO && !track->hidden;
    }
    if (!video)
        return preview_error(error, G_IO_ERROR_NOT_SUPPORTED, "时间线上没有可预览的画面。");
    *spec = (PreviewSpec){rate, aspect_width * factor, aspect_height * factor, frames};
    return TRUE;
}

guint64 er_timeline_preview_frame_count(const ErProject *project)
{
    PreviewSpec spec;
    return describe_sequence(project, &spec, NULL) ? spec.frames : 0;
}

static gboolean native_path(const char *path)
{
    if (!path || !*path || !g_utf8_validate(path, -1, NULL))
        return FALSE;
#ifdef G_OS_WIN32
    return (g_ascii_isalpha(path[0]) && path[1] == ':' && (path[2] == '/' || path[2] == '\\')) ||
           ((path[0] == '/' || path[0] == '\\') && (path[1] == '/' || path[1] == '\\'));
#else
    return g_path_is_absolute(path);
#endif
}

static gboolean describe_chunk(const PreviewSpec *spec, const ErTimelinePreviewChunk *chunk, GError **error)
{
    if (!chunk || !native_path(chunk->path) || !chunk->fingerprint || !*chunk->fingerprint ||
        !g_utf8_validate(chunk->fingerprint, -1, NULL) || !chunk->frame_count ||
        chunk->first_frame >= spec->frames || chunk->frame_count > spec->frames - chunk->first_frame)
        return preview_error(error, G_IO_ERROR_INVALID_ARGUMENT, "预览文件路径、标识或帧范围无效。");
    return TRUE;
}

static char *preview_comment(const ErTimelinePreviewChunk *chunk)
{
    return g_strdup_printf("editroom-timeline-preview:%d:%" G_GUINT64_FORMAT ":%" G_GUINT64_FORMAT ":%s",
                           ER_TIMELINE_PREVIEW_CACHE_VERSION, chunk->first_frame, chunk->frame_count,
                           chunk->fingerprint);
}

static int interrupted(void *data)
{
    return g_cancellable_is_cancelled(data);
}

static gboolean valid_file(const PreviewSpec *spec, const ErTimelinePreviewChunk *chunk,
                           GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    AVFormatContext *input = avformat_alloc_context();
    if (!input)
        return codec_error(AVERROR(ENOMEM), cancellable, error);
    input->interrupt_callback = (AVIOInterruptCB){interrupted, cancellable};
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int result = avformat_open_input(&input, chunk->path, NULL, &options);
    av_dict_free(&options);
    if (result >= 0)
        result = avformat_find_stream_info(input, NULL);

    gboolean valid = FALSE;
    if (result >= 0 && input->nb_streams == 1) {
        AVStream *stream = input->streams[0];
        const AVCodecParameters *codec = stream->codecpar;
        const AVDictionaryEntry *comment = av_dict_get(input->metadata, "comment", NULL, 0);
        g_autofree char *expected = preview_comment(chunk);
        const int frames = (int)chunk->frame_count;
        const AVRational tick = av_inv_q(spec->rate);
        const int64_t size = avio_size(input->pb);
        valid = comment && g_str_equal(comment->value, expected) &&
            codec->codec_type == AVMEDIA_TYPE_VIDEO && codec->codec_id == AV_CODEC_ID_MPEG4 &&
            codec->format == AV_PIX_FMT_YUV420P && codec->color_range == AVCOL_RANGE_MPEG &&
            codec->color_space == AVCOL_SPC_BT709 && codec->color_primaries == AVCOL_PRI_BT709 &&
            codec->color_trc == AVCOL_TRC_BT709 &&
            codec->width == spec->width && codec->height == spec->height &&
            (!stream->sample_aspect_ratio.num || av_cmp_q(stream->sample_aspect_ratio, (AVRational){1, 1}) == 0) &&
            stream->start_time == 0 && stream->nb_frames == frames &&
            av_cmp_q(stream->avg_frame_rate, spec->rate) == 0 &&
            av_compare_ts(stream->duration, stream->time_base, frames, tick) == 0 &&
            avformat_index_get_entries_count(stream) == frames && size > 0;
        for (int i = 0; valid && i < frames; ++i) {
            const AVIndexEntry *entry = avformat_index_get_entry(stream, i);
            valid = !g_cancellable_is_cancelled(cancellable) && entry && (entry->flags & AVINDEX_KEYFRAME) &&
                entry->pos >= 0 && entry->size > 0 && entry->pos <= size - entry->size &&
                av_compare_ts(entry->timestamp, stream->time_base, i, tick) == 0;
        }
    }
    avformat_close_input(&input);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    return valid || preview_error(error, G_IO_ERROR_INVALID_DATA, "预览文件和当前时间线片段不匹配。");
}

gboolean er_timeline_preview_is_valid(const ErProject *project, const ErTimelinePreviewChunk *chunk,
                                     GCancellable *cancellable, GError **error)
{
    PreviewSpec spec;
    return describe_sequence(project, &spec, error) && describe_chunk(&spec, chunk, error) &&
           valid_file(&spec, chunk, cancellable, error);
}

static GHashTable *validated_proxies(const ErProject *project, GHashTable *candidates, GCancellable *cancellable)
{
    GHashTable *valid = g_hash_table_new(g_str_hash, g_str_equal);
    if (!candidates)
        return valid;
    GHashTableIter entries;
    gpointer id, path;
    g_hash_table_iter_init(&entries, candidates);
    while (!g_cancellable_is_cancelled(cancellable) && g_hash_table_iter_next(&entries, &id, &path)) {
        const ErAsset *asset = er_project_asset(project, id);
        if (asset && asset->kind == ER_MEDIA_VIDEO && native_path(path) &&
            er_scrub_proxy_is_compatible(asset->path, path, cancellable, NULL))
            g_hash_table_insert(valid, asset->id, path);
    }
    return valid;
}

static gboolean can_compose_at_preview_size(const ErProject *project, const PreviewSpec *spec,
                                            GHashTable *proxies)
{
    const double scale = MIN(1.0, MIN((double)PREVIEW_WIDTH / project->width,
                                     (double)PREVIEW_HEIGHT / project->height));
    /* Match the even raster previously requested through er_media_seek. */
    if (scale >= 1.0 || (int)floor(project->width * scale / 2) * 2 != spec->width ||
        (int)floor(project->height * scale / 2) * 2 != spec->height)
        return FALSE;
    ErCaptionStyle captions;
    if (er_project_get_caption_style(project, &captions) && !captions.hidden)
        return FALSE;

    /* Decide for the whole project so overlapping preview chunks use the same
     * raster. Keep profile-dependent effects and unsupported sources on the
     * sequence raster used by normal seeking. */
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (track->kind != ER_VIDEO || track->hidden)
            continue;
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        if (clip->kind != ER_CLIP_MEDIA || !asset || asset->kind != ER_MEDIA_VIDEO ||
            !g_hash_table_contains(proxies, asset->id) || asset->width <= 0 || asset->height <= 0 ||
            (gint64)asset->width * project->height != (gint64)asset->height * project->width ||
            !(clip->speed > 0) || clip->freeze || clip->reversed || clip->has_ramp ||
            clip->fade_in > 0 || clip->fade_out > 0 || clip->transition_in != ER_TRANSITION_NONE ||
            er_transform_animated(&clip->transform) || (clip->grade && !clip->grade->off) ||
            (clip->hue_saturation.present && clip->hue_saturation.on) || (clip->levels.present && clip->levels.on) ||
            (clip->mask.present && clip->mask.on) || (clip->chroma_key.present && clip->chroma_key.on) ||
            er_clip_effective_shadow(clip).present)
            return FALSE;
    }
    return TRUE;
}

static gboolean destination_available(const ErProject *project, GHashTable *proxies, const char *path,
                                       GCancellable *cancellable, GError **error)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) failure = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_TYPE,
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable, &failure);
    if (info)
        return preview_error(error, G_IO_ERROR_EXISTS, "预览目标已经存在。");
    if (!g_error_matches(failure, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
        g_propagate_error(error, g_steal_pointer(&failure));
        return FALSE;
    }
    for (guint i = 0; i < project->assets->len; ++i) {
        const ErAsset *asset = project->assets->pdata[i];
        const char *proxy = proxies && asset->id ? g_hash_table_lookup(proxies, asset->id) : NULL;
        const char *candidates[] = {asset->path, proxy};
        for (guint p = 0; p < G_N_ELEMENTS(candidates); ++p) {
            if (!native_path(candidates[p]))
                continue;
            g_autofree char *original = g_canonicalize_filename(candidates[p], NULL);
#ifdef G_OS_WIN32
            const char *tail = er_media_path_suffix(path, original);
            gboolean same = tail && !*tail;
#else
            gboolean same = g_str_equal(path, original);
#endif
            if (same)
                return preview_error(error, G_IO_ERROR_INVALID_ARGUMENT, "预览目标与原始素材路径相同。");
        }
    }
    return TRUE;
}

static int drain_encoder(AVCodecContext *encoder, AVFormatContext *output, AVStream *stream,
                         AVPacket *packet, guint64 *written, GCancellable *cancellable)
{
    int result;
    while ((result = avcodec_receive_packet(encoder, packet)) >= 0) {
        if (g_cancellable_is_cancelled(cancellable))
            return AVERROR_EXIT;
        if (packet->pts != (int64_t)*written || packet->dts != packet->pts || !(packet->flags & AV_PKT_FLAG_KEY))
            return AVERROR_INVALIDDATA;
        packet->duration = 1;
        packet->stream_index = stream->index;
        av_packet_rescale_ts(packet, encoder->time_base, stream->time_base);
        result = av_interleaved_write_frame(output, packet);
        if (result < 0)
            return result;
        ++*written;
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF ? 0 : result;
}

static int frame_to_yuv(struct SwsContext **scaler, AVFrame *packed, AVFrame *frame,
                        GBytes *rgba, int width, int height)
{
    gsize size;
    const guint8 *pixels = g_bytes_get_data(rgba, &size);
    if (!pixels || width <= 0 || height <= 0 || size != (gsize)width * height * 4)
        return AVERROR_INVALIDDATA;
    const int ready = av_frame_make_writable(frame);
    if (ready < 0)
        return ready;
    if (!*scaler || width != packed->width || height != packed->height) {
        av_frame_unref(packed);
        packed->format = AV_PIX_FMT_RGBA;
        packed->width = width;
        packed->height = height;
        const int allocated = av_frame_get_buffer(packed, 32);
        if (allocated < 0)
            return allocated;
        *scaler = sws_getCachedContext(*scaler, width, height, AV_PIX_FMT_RGBA,
            frame->width, frame->height, AV_PIX_FMT_YUV420P, SWS_BILINEAR, NULL, NULL, NULL);
        if (!*scaler)
            return AVERROR(ENOMEM);
        const int *matrix = sws_getCoefficients(SWS_CS_ITU709);
        if (sws_setColorspaceDetails(*scaler, matrix, 1, matrix, 0, 0, 1 << 16, 1 << 16) < 0)
            return AVERROR_INVALIDDATA;
    }
    /* libswscale may read aligned padding beyond the tightly packed MLT pixels. */
    for (int y = 0; y < height; ++y)
        memcpy(packed->data[0] + (gsize)y * packed->linesize[0], pixels + (gsize)y * width * 4, (gsize)width * 4);
    const guint8 *planes[] = {packed->data[0], NULL, NULL, NULL};
    return sws_scale(*scaler, planes, packed->linesize, 0, height, frame->data, frame->linesize) == frame->height
        ? 0 : AVERROR_INVALIDDATA;
}

static gboolean encode_chunk(ErMedia *graph, const PreviewSpec *spec, const ErTimelinePreviewChunk *chunk,
                             const char *temporary, GCancellable *cancellable, GError **error)
{
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    if (!codec)
        return preview_error(error, G_IO_ERROR_NOT_SUPPORTED, "当前构建缺少 MPEG-4 预览编码器。");
    AVCodecContext *encoder = avcodec_alloc_context3(codec);
    AVFormatContext *output = NULL;
    AVFrame *frame = av_frame_alloc();
    AVFrame *packed = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    struct SwsContext *scaler = NULL;
    AVDictionary *options = NULL;
    g_autofree char *comment = preview_comment(chunk);
    guint64 written = 0;
    int result = AVERROR(ENOMEM);
    if (!encoder || !frame || !packed || !packet)
        goto done;
    result = avformat_alloc_output_context2(&output, NULL, "mp4", temporary);
    if (result < 0)
        goto done;
    AVStream *stream = avformat_new_stream(output, NULL);
    if (!stream) {
        result = AVERROR(ENOMEM);
        goto done;
    }
    encoder->width = spec->width;
    encoder->height = spec->height;
    encoder->pix_fmt = AV_PIX_FMT_YUV420P;
    encoder->time_base = av_inv_q(spec->rate);
    encoder->framerate = spec->rate;
    encoder->sample_aspect_ratio = (AVRational){1, 1};
    encoder->colorspace = AVCOL_SPC_BT709;
    encoder->color_primaries = AVCOL_PRI_BT709;
    encoder->color_trc = AVCOL_TRC_BT709;
    encoder->color_range = AVCOL_RANGE_MPEG;
    encoder->thread_count = 1;
    encoder->gop_size = 1;
    encoder->max_b_frames = 0;
    encoder->flags |= AV_CODEC_FLAG_QSCALE;
    if (output->oformat->flags & AVFMT_GLOBALHEADER)
        encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    encoder->global_quality = FF_QP2LAMBDA * MPEG4_QUANTIZER;
    result = avcodec_open2(encoder, codec, NULL);
    if (result < 0)
        goto done;
    result = avcodec_parameters_from_context(stream->codecpar, encoder);
    if (result < 0)
        goto done;
    stream->time_base = (AVRational){1, spec->rate.num};
    stream->avg_frame_rate = spec->rate;
    stream->sample_aspect_ratio = encoder->sample_aspect_ratio;
    frame->format = encoder->pix_fmt;
    frame->width = spec->width;
    frame->height = spec->height;
    frame->colorspace = encoder->colorspace;
    frame->color_range = encoder->color_range;
    frame->color_primaries = encoder->color_primaries;
    frame->color_trc = encoder->color_trc;
    frame->sample_aspect_ratio = encoder->sample_aspect_ratio;
    frame->quality = encoder->global_quality;
    result = av_frame_get_buffer(frame, 32);
    if (result < 0)
        goto done;

    output->interrupt_callback = (AVIOInterruptCB){interrupted, cancellable};
    av_dict_set(&output->metadata, "comment", comment, 0);
    result = avio_open2(&output->pb, temporary, AVIO_FLAG_WRITE, &output->interrupt_callback, NULL);
    if (result < 0)
        goto done;
    av_dict_set_int(&options, "movie_timescale", spec->rate.num, 0);
    av_dict_set_int(&options, "video_track_timescale", spec->rate.num, 0);
    av_dict_set(&options, "movflags", "+write_colr", 0);
    result = avformat_write_header(output, &options);
    if (result < 0)
        goto done;

    const double tick = av_q2d(encoder->time_base);
    for (guint64 i = 0; i < chunk->frame_count; ++i) {
        if (g_cancellable_is_cancelled(cancellable)) {
            result = AVERROR_EXIT;
            goto done;
        }
        int width = 0, height = 0;
        /* Sample inside the requested MLT frame rather than on a floating-point boundary. */
        const double time = (chunk->first_frame + i + 0.25) * tick;
        g_autoptr(GBytes) rgba = er_media_seek(graph, time, PREVIEW_WIDTH, PREVIEW_HEIGHT, &width, &height, error);
        if (!rgba) {
            result = AVERROR_EXTERNAL;
            goto done;
        }
        result = frame_to_yuv(&scaler, packed, frame, rgba, width, height);
        if (result < 0)
            goto done;
        frame->pts = (int64_t)i;
        frame->duration = 1;
        frame->pict_type = AV_PICTURE_TYPE_I;
        result = avcodec_send_frame(encoder, frame);
        if (result >= 0)
            result = drain_encoder(encoder, output, stream, packet, &written, cancellable);
        if (result < 0)
            goto done;
    }
    result = avcodec_send_frame(encoder, NULL);
    if (result >= 0)
        result = drain_encoder(encoder, output, stream, packet, &written, cancellable);
    if (result >= 0)
        result = written == chunk->frame_count ? av_write_trailer(output) : AVERROR_INVALIDDATA;

done:
    av_dict_free(&options);
    sws_freeContext(scaler);
    av_packet_free(&packet);
    av_frame_free(&packed);
    av_frame_free(&frame);
    avcodec_free_context(&encoder);
    if (output && output->pb) {
        const int closed = avio_closep(&output->pb);
        if (result >= 0 && closed < 0)
            result = closed;
    }
    avformat_free_context(output);
    if (result >= 0)
        return TRUE;
    return error && *error ? FALSE : codec_error(result, cancellable, error);
}

gboolean er_timeline_preview_render(const ErProject *project, GHashTable *proxy_paths,
                                   const ErTimelinePreviewChunk *chunk,
                                   GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    PreviewSpec spec;
    if (!describe_sequence(project, &spec, error) || !describe_chunk(&spec, chunk, error))
        return FALSE;

    g_autofree char *destination = g_canonicalize_filename(chunk->path, NULL);
    if (!destination_available(project, proxy_paths, destination, cancellable, error))
        return FALSE;
    g_autoptr(GHashTable) valid = validated_proxies(project, proxy_paths, cancellable);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    g_autoptr(ErProject) video_project = er_project_copy(project);
    for (guint i = 0; i < video_project->audio_tracks->len; ++i) {
        ErTrack *track = video_project->audio_tracks->pdata[i];
        track->muted = TRUE;
    }
    if (can_compose_at_preview_size(project, &spec, valid)) {
        video_project->width = spec.width;
        video_project->height = spec.height;
    }
    g_autoptr(ErMedia) graph = er_media_new_preview(video_project, valid, error);
    if (!graph || g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;

    g_autofree char *directory = g_path_get_dirname(destination);
    g_autofree char *temporary = g_build_filename(directory, ".editroom-composed-XXXXXX", NULL);
    int descriptor = g_mkstemp(temporary);
    if (descriptor < 0)
        return preview_error(error, G_IO_ERROR_FAILED, "无法创建时间线预览临时文件。");
    g_close(descriptor, NULL);

    const ErTimelinePreviewChunk staged = {temporary, chunk->first_frame, chunk->frame_count, chunk->fingerprint};
    gboolean success = encode_chunk(graph, &spec, chunk, temporary, cancellable, error) &&
        valid_file(&spec, &staged, cancellable, error);
    if (success) {
        g_autoptr(GFile) source = g_file_new_for_path(temporary);
        g_autoptr(GFile) target = g_file_new_for_path(destination);
        success = g_file_move(source, target, G_FILE_COPY_NO_FALLBACK_FOR_MOVE, cancellable, NULL, NULL, error);
    }
    if (!success)
        g_unlink(temporary);
    return success;
}

ErProject *er_timeline_preview_playback_project(const ErProject *project, const ErTimelinePreviewChunk *chunks,
                                                gsize count, GCancellable *cancellable, GError **error)
{
    PreviewSpec spec;
    if (!describe_sequence(project, &spec, error))
        return NULL;
    if (!chunks || !count || count > spec.frames) {
        preview_error(error, G_IO_ERROR_INVALID_ARGUMENT, "没有可播放的时间线预览片段。");
        return NULL;
    }
    guint64 next = chunks[0].first_frame;
    for (gsize i = 0; i < count; ++i) {
        if (chunks[i].first_frame != next) {
            preview_error(error, G_IO_ERROR_INVALID_ARGUMENT, "时间线预览片段必须连续排列。");
            return NULL;
        }
        if (!describe_chunk(&spec, &chunks[i], error) || !valid_file(&spec, &chunks[i], cancellable, error))
            return NULL;
        next += chunks[i].frame_count;
    }

    g_autoptr(ErProject) playback = er_project_copy(project);
    /* Composition is already flattened at this raster. Keep MLT from scaling
     * the cached picture to the source project size before the display resize. */
    playback->width = spec.width;
    playback->height = spec.height;
    for (guint i = 0; i < playback->video_tracks->len; ++i) {
        ErTrack *track = playback->video_tracks->pdata[i];
        track->hidden = TRUE;
    }
    /* Captions were composited into the chunks on the original clock. */
    g_clear_pointer(&playback->captions, er_caption_data_free);
    const ErTrack *cached = er_project_add_track(playback, ER_VIDEO, error);
    if (!cached)
        return NULL;
    const double fps = av_q2d(spec.rate);
    for (gsize i = 0; i < count; ++i) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error))
            return NULL;
        const ErTimelinePreviewChunk *chunk = &chunks[i];
        ErAsset source = {.path = (char *)chunk->path, .kind = ER_MEDIA_VIDEO, .width = spec.width,
            .height = spec.height, .duration = chunk->frame_count / project->fps, .fps = fps};
        const ErAsset *asset = er_project_add_asset(playback, &source, error);
        if (!asset || !er_project_place(playback, asset->id, cached->id, NULL, chunk->first_frame / fps, error))
            return NULL;
    }
    return g_steal_pointer(&playback);
}
