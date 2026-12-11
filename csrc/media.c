#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "media.h"
#include "audio_duck.h"
#include "audio_retime.h"
#include "caption_render.h"
#include "captions.h"
#include "hdr_preview.h"
#include "render_grade.h"
#include "scrub_audio_internal.h"
#include "clip_time.h"
#include "clip_transform.h"
#include "clip_effects.h"
#include "export_audio.h"
#include "fcpxml.h"
#include "generated_text.h"
#include "loudness.h"
#include "transition.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <framework/mlt_audio.h>
#include <framework/mlt_chain.h>
#include <framework/mlt_consumer.h>
#include <framework/mlt_factory.h>
#include <framework/mlt_field.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_multitrack.h>
#include <framework/mlt_playlist.h>
#include <framework/mlt_tractor.h>
#include <framework/mlt_transition.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#ifdef G_OS_WIN32
#include <glib/gwin32.h>
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>

typedef struct {
    GBytes *pixels;
    mlt_position position;
    int width, height;
} PlaybackFrame;

struct ErMedia {
    mlt_profile profile;
    mlt_profile play_profile;
    mlt_tractor tractor;
    GHashTable *building_proxy_paths;
    GHashTable *building_duck_knots;
    GHashTable *building_colors;
    GHashTable *color_profiles;
    gint color_failed;
    mlt_position length, play_end;
    mlt_consumer player;
    gboolean hdr, hdr_layers, uses_proxies;
    GMutex frame_lock;
    PlaybackFrame play_frames[4];
    guint play_frame_start, play_frame_count;
    mlt_position latest_position, shown_position;
    int latest_width, latest_height;
    int play_width, play_height;
    gboolean finished;
    gint64 eof_at;
    ErMediaPlaybackNotify playback_notify;
    gpointer playback_notify_data;
};

/* The MLT factories share service IDs and lazy module configuration. */
static GMutex factory_lock;

typedef struct {
    ErClip clip;
    ErTransitionPlan transition;
    ErTextShadow shadow;
    GArray *duck_knots;
    int canvas_width, canvas_height;
    gboolean hlg;
    gint *color_failed;
    double start, fps, gain, canvas_aspect;
} ClipEnvelope;

static void free_envelope(gpointer data)
{
    ClipEnvelope *plan = data;
    g_clear_pointer(&plan->duck_knots, g_array_unref);
    g_free(plan);
}

static double own_fade(const ClipEnvelope *plan, double time)
{
    const ErClip *clip = &plan->clip;
    return er_clip_fade_gain(clip, CLAMP(time, clip->start, clip->start + clip->duration));
}

static int fade_get_audio(mlt_frame frame, void **buffer, mlt_audio_format *format,
                          int *frequency, int *channels, int *samples)
{
    mlt_filter filter = mlt_frame_pop_audio(frame);
    const ClipEnvelope *plan = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-plan", NULL);
    double time = plan->start + mlt_filter_get_position(filter, frame) / plan->fps;
    *format = mlt_audio_f32le;
    int error = mlt_frame_get_audio(frame, buffer, format, frequency, channels, samples);
    if (error || !*buffer || *format != mlt_audio_f32le || *samples <= 0)
        return error;
    if (plan->duck_knots) {
        er_audio_duck_apply(plan->duck_knots, time, 1 / plan->fps, *buffer, *samples, MAX(1, *channels));
        return error;
    }
    double next_time = time + 1 / plan->fps;
    double gain = plan->gain * own_fade(plan, time) * er_transition_audio_gain(&plan->transition, time);
    double next = plan->gain * own_fade(plan, next_time) * er_transition_audio_gain(&plan->transition, next_time);
    if (fabs(gain - 1) < 1e-6 && fabs(next - 1) < 1e-6)
        return error;
    float *p = *buffer;
    int stride = MAX(1, *channels), total = *samples * stride;
    double step = (next - gain) / *samples;
    for (int i = 0; i < total; i++)
        p[i] *= (float)(gain + (i / stride) * step);
    return error;
}

static int fade_get_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                          int *width, int *height, int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    const ClipEnvelope *plan = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-plan", NULL);
    const ErTransitionPlan *transition = &plan->transition;
    double time = plan->start + mlt_filter_get_position(filter, frame) / plan->fps;
    double opacity = own_fade(plan, time), wipe = 1;
    if (transition->reveal.kind) {
        double progress = er_transition_progress(&transition->reveal, time);
        if (transition->reveal.kind != ER_TRANSITION_WIPE)
            opacity *= progress;
        else
            wipe = progress * progress * (3 - 2 * progress);
    }
    if (transition->conceal.kind)
        opacity *= 1 - er_transition_progress(&transition->conceal, time);
    if (opacity >= 1 && wipe >= 1 && !plan->shadow.present)
        return mlt_frame_get_image(frame, pixels, format, width, height, writable);

    if (plan->hlg) {
        *format = mlt_image_rgba64;
        if (mlt_frame_get_image(frame, pixels, format, width, height, 1) || !*pixels ||
            *format != mlt_image_rgba64 || *width < 1 || *height < 1) {
            g_atomic_int_set(plan->color_failed, TRUE);
            return 1;
        }
        int reveal = (int)round(*width * wipe);
        guint16 *alpha = (guint16 *)*pixels + 3;
        for (int y = 0; y < *height; ++y)
            for (int x = 0; x < *width; ++x, alpha += 4)
                *alpha = x < reveal ? (guint16)lround(*alpha * opacity) : 0;
        return 0;
    }

    mlt_properties meta = MLT_FRAME_PROPERTIES(frame);
    int native_width = mlt_properties_get_int(meta, "meta.media.width");
    int native_height = mlt_properties_get_int(meta, "meta.media.height");
    double sar = mlt_frame_get_aspect_ratio(frame);
    int canvas_width = *width > 0 ? *width : plan->canvas_width;
    int canvas_height = *height > 0 ? *height : plan->canvas_height;
    if (plan->shadow.present) {
        native_width = mlt_properties_get_int(meta, "editroom-native-width");
        native_height = mlt_properties_get_int(meta, "editroom-native-height");
        sar = mlt_properties_get_double(meta, "editroom-native-sar");
        mlt_properties_set_int(meta, "meta.media.width", native_width);
        mlt_properties_set_int(meta, "meta.media.height", native_height);
        mlt_frame_set_aspect_ratio(frame, sar > 0 ? sar : 1);
    }
    double aspect = native_width > 0 && native_height > 0 && sar > 0
        ? native_width * sar / native_height : plan->canvas_aspect;
    if (wipe < 1) {
        double fitted = MIN(1, aspect / plan->canvas_aspect);
        wipe = CLAMP((wipe - (1 - fitted) / 2) / fitted, 0, 1);
    }
    if (plan->shadow.present) {
        ErFittedPicture fit = er_clip_fitted_picture(aspect, canvas_width, canvas_height);
        *width = MAX(1, (int)round(fit.width));
        *height = MAX(1, (int)round(fit.height));
    }
    *format = mlt_image_rgba;
    int error = mlt_frame_get_image(frame, pixels, format, width, height, 1);
    if (error || !*pixels || *format != mlt_image_rgba || *width < 1 || *height < 1)
        return error ? error : 1;
    int reveal = (int)round(*width * wipe);
    double before_shadow = plan->shadow.present ? 1 : opacity;
    if (reveal < *width || before_shadow < 1) {
        for (int y = 0; y < *height; y++) {
            uint8_t *alpha = *pixels + (gsize)y * *width * 4 + 3;
            for (int x = 0; x < *width; x++, alpha += 4)
                *alpha = x < reveal ? (uint8_t)round(*alpha * before_shadow) : 0;
        }
    }
    if (plan->shadow.present) {
        ErTransformPose pose = er_clip_transform_at(&plan->clip, time - plan->clip.start);
        guint8 *shadowed = er_clip_render_shadow(*pixels, *width, *height, aspect,
                                                canvas_width, canvas_height, pose, &plan->shadow);
        if (!shadowed)
            return 1;
        int bytes = canvas_width * canvas_height * 4;
        if (opacity < 1) {
            for (int i = 3; i < bytes; i += 4)
                shadowed[i] = (guint8)round(shadowed[i] * opacity);
        }
        *width = canvas_width;
        *height = canvas_height;
        *pixels = shadowed;
        mlt_frame_set_image(frame, shadowed, bytes, g_free);
        mlt_properties_set_int(meta, "meta.media.width", plan->canvas_width);
        mlt_properties_set_int(meta, "meta.media.height", plan->canvas_height);
        mlt_frame_set_aspect_ratio(frame, 1);
    }
    /* The embedded alpha now supersedes any auxiliary alpha plane. */
    mlt_frame_set_alpha(frame, NULL, 0, NULL);
    return 0;
}

static mlt_frame fade_process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_audio(frame, filter);
    /* MLT's audio filters hand the callback to the frame as plain data. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    mlt_frame_push_audio(frame, (void *)fade_get_audio);
#pragma GCC diagnostic pop
    return frame;
}

static mlt_frame picture_envelope_process(mlt_filter filter, mlt_frame frame)
{
    const ClipEnvelope *plan = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-plan", NULL);
    if (plan->hlg)
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), ER_HLG_ALPHA_PROPERTY, 1);
    if (plan->shadow.present) {
        /* Advertise the finished layer's canvas. Save the source geometry
         * for decode, keying and masking inside the get-image stack. */
        mlt_properties meta = MLT_FRAME_PROPERTIES(frame);
        mlt_properties_set_int(meta, "editroom-native-width", mlt_properties_get_int(meta, "meta.media.width"));
        mlt_properties_set_int(meta, "editroom-native-height", mlt_properties_get_int(meta, "meta.media.height"));
        mlt_properties_set_double(meta, "editroom-native-sar", mlt_frame_get_aspect_ratio(frame));
        mlt_properties_set_int(meta, "meta.media.width", plan->canvas_width);
        mlt_properties_set_int(meta, "meta.media.height", plan->canvas_height);
        mlt_frame_set_aspect_ratio(frame, 1);
    }
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, fade_get_image);
    return frame;
}

static mlt_repository init_mlt_repository(void)
{
    const char *directory = g_getenv("MLT_REPOSITORY");
#ifdef G_OS_WIN32
    g_autofree char *installation = g_win32_get_package_installation_directory_of_module(NULL);
    g_autofree char *bundled_modules = installation
        ? g_build_filename(installation, "lib", "mlt", NULL) : NULL;
    const char *prefix = NULL;
    if (bundled_modules && g_file_test(bundled_modules, G_FILE_TEST_IS_DIR))
        prefix = installation;
#ifdef ER_MLT_DEVELOPMENT_PREFIX
    if (!prefix)
        prefix = ER_MLT_DEVELOPMENT_PREFIX;
#endif
    g_autofree char *modules = prefix ? g_build_filename(prefix, "lib", "mlt", NULL) : NULL;
    if (!directory || !*directory)
        directory = modules;
    /* Windows MLT modules read the data path as they register with the factory. */
    if (prefix && !g_getenv("MLT_DATA")) {
        g_autofree char *data = g_build_filename(prefix, "share", "mlt", NULL);
        g_setenv("MLT_DATA", data, FALSE);
    }
#endif
    mlt_repository repository = mlt_factory_init(directory && *directory ? directory : NULL);
    if (repository)
        er_text_register(repository);
    return repository;
}

static gboolean ensure_mlt(GError **error)
{
    static gsize initialized;
    if (g_once_init_enter(&initialized)) {
        gsize result = init_mlt_repository() ? 1 : 2;
        g_once_init_leave(&initialized, result);
    }
    if (initialized == 1)
        return TRUE;
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法初始化 MLT。");
    return FALSE;
}

static mlt_consumer create_consumer(mlt_profile profile, const char *service, const char *resource)
{
    g_mutex_lock(&factory_lock);
    mlt_consumer consumer = mlt_factory_consumer(profile, service, resource);
    g_mutex_unlock(&factory_lock);
    return consumer;
}

static void av_error(GError **error, const char *path, int code)
{
    char detail[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(code, detail, sizeof(detail));
    g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s：%s", path, detail);
}

static int open_media(AVFormatContext **format, const char *path)
{
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int result = avformat_open_input(format, path, NULL, &options);
    av_dict_free(&options);
    if (result >= 0)
        result = avformat_find_stream_info(*format, NULL);
    return result;
}

static AVStream *best_stream(AVFormatContext *format, enum AVMediaType kind)
{
    const AVCodec *decoder = NULL;
    int index = av_find_best_stream(format, kind, -1, -1, &decoder, 0);
    if (index < 0)
        return NULL;
    AVStream *stream = format->streams[index];
    if (!(stream->disposition & AV_DISPOSITION_ATTACHED_PIC))
        return stream;
    for (unsigned i = 0; i < format->nb_streams; i++) {
        stream = format->streams[i];
        if (stream->codecpar->codec_type == kind &&
            !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
            avcodec_find_decoder(stream->codecpar->codec_id))
            return stream;
    }
    return NULL;
}

#ifdef G_OS_WIN32
typedef struct {
    ErTimelineColor color;
    int stream, width, height;
    gboolean flat_geometry, native_hlg, convert;
} TimelineSource;

static const TimelineSource *timeline_source(GHashTable *sources, const ErAsset *asset, gboolean hlg,
                                             GError **error)
{
    const TimelineSource *cached = g_hash_table_lookup(sources, asset->path);
    if (cached)
        return cached;
    AVFormatContext *format = NULL;
    int status = open_media(&format, asset->path);
    if (status < 0) {
        av_error(error, asset->path, status);
        avformat_close_input(&format);
        return NULL;
    }
    AVStream *video = best_stream(format, AVMEDIA_TYPE_VIDEO);
    if (!video) {
        avformat_close_input(&format);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "没有可解码的视频轨道：%s", asset->name);
        return NULL;
    }
    const AVCodecParameters *p = video->codecpar;
    TimelineSource info = {.stream = video->index, .width = p->width, .height = p->height};
    ErTimelineColor *color = &info.color;
    int log_matrix, log_range;
    color->log = er_source_log_profile(asset->path, format, video, &log_matrix, &log_range, NULL);
    color->transfer = p->color_trc;
    color->matrix = p->color_space;
    color->primaries = p->color_primaries;
    color->full = p->color_range == AVCOL_RANGE_JPEG ||
        (p->color_range == AVCOL_RANGE_UNSPECIFIED && log_range == AVCOL_RANGE_JPEG);
    gboolean hdr = color->transfer == AVCOL_TRC_ARIB_STD_B67 || color->transfer == AVCOL_TRC_SMPTE2084;
    const AVPixFmtDescriptor *pixel = av_pix_fmt_desc_get(p->format);
    gboolean enough_bits = pixel && pixel->nb_components >= 3 && pixel->comp[0].depth >= 10;
    gboolean log = color->log == ER_LOG_APPLE || color->log == ER_LOG_APPLE_2;
    if (color->matrix == AVCOL_SPC_UNSPECIFIED)
        color->matrix = hdr ? AVCOL_SPC_BT2020_NCL : log ? log_matrix :
                        p->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    if (color->primaries == AVCOL_PRI_UNSPECIFIED)
        color->primaries = hdr || color->matrix == AVCOL_SPC_BT2020_NCL ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
    info.native_hlg = color->transfer == AVCOL_TRC_ARIB_STD_B67 && p->format == AV_PIX_FMT_YUV420P10LE &&
        p->color_range == AVCOL_RANGE_MPEG && p->color_primaries == AVCOL_PRI_BT2020 &&
        p->color_space == AVCOL_SPC_BT2020_NCL;
    info.convert = hlg ? !info.native_hlg : hdr || log ||
        (color->primaries == AVCOL_PRI_BT2020 && color->transfer != AVCOL_TRC_UNSPECIFIED);
    AVRational sar = video->sample_aspect_ratio.num > 0 ? video->sample_aspect_ratio : p->sample_aspect_ratio;
    const AVPacketSideData *rotation = av_packet_side_data_get(
        p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    gboolean unrotated = !rotation || (rotation->size >= 9 * sizeof(int32_t) &&
        fabs(av_display_rotation_get((const int32_t *)rotation->data)) < 1e-3);
    info.flat_geometry = (sar.num <= 0 || sar.num == sar.den) && unrotated;
    const char *reason = NULL;
    if (p->codec_id == AV_CODEC_ID_PRORES_RAW)
        reason = "暂不支持 ProRes RAW 时间线画面";
    else if (color->log == ER_LOG_UNSUPPORTED || color->transfer == AVCOL_TRC_LOG ||
             color->transfer == AVCOL_TRC_LOG_SQRT ||
             (log && (!enough_bits || color->transfer != AVCOL_TRC_UNSPECIFIED ||
                      color->matrix != AVCOL_SPC_BT2020_NCL || color->primaries != AVCOL_PRI_BT2020 ||
                      (p->color_range != AVCOL_RANGE_UNSPECIFIED && log_range != AVCOL_RANGE_UNSPECIFIED &&
                       (int)p->color_range != log_range))))
        reason = "Log 素材的曲线、位深或色彩标记不受支持";
    else if (hdr && (!enough_bits || color->primaries != AVCOL_PRI_BT2020 || color->matrix != AVCOL_SPC_BT2020_NCL))
        reason = "HLG/PQ 素材需要 10 位以上的 BT.2020 非恒定亮度色彩";
    else if (info.convert && ((pixel && (pixel->flags & AV_PIX_FMT_FLAG_ALPHA)) ||
                              !(color->matrix == AVCOL_SPC_BT709 || color->matrix == AVCOL_SPC_BT2020_NCL ||
                               color->matrix == AVCOL_SPC_SMPTE170M || color->matrix == AVCOL_SPC_BT470BG) ||
                              !(color->primaries == AVCOL_PRI_BT709 || color->primaries == AVCOL_PRI_BT2020) ||
                              (!hdr && !log && color->transfer != AVCOL_TRC_BT709 &&
                               color->transfer != AVCOL_TRC_IEC61966_2_1 && color->transfer != AVCOL_TRC_GAMMA22 &&
                               color->transfer != AVCOL_TRC_GAMMA28 && color->transfer != AVCOL_TRC_SMPTE170M &&
                               !(color->transfer == AVCOL_TRC_UNSPECIFIED && color->primaries == AVCOL_PRI_BT709))))
        reason = "视频的色域、矩阵或传递函数不受支持";
    avformat_close_input(&format);
    if (reason) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "%s：%s", reason, asset->name);
        return NULL;
    }
    TimelineSource *result = g_new(TimelineSource, 1);
    *result = info;
    g_hash_table_insert(sources, (gpointer)asset->path, result);
    return result;
}
#else
static gboolean hlg_asset_matches(const ErProject *project, const ErAsset *asset, GError **error)
{
    AVFormatContext *format = NULL;
    int result = open_media(&format, asset->path);
    if (result < 0) {
        av_error(error, asset->path, result);
        avformat_close_input(&format);
        return FALSE;
    }
    AVStream *video = best_stream(format, AVMEDIA_TYPE_VIDEO);
    const AVCodecParameters *p = video ? video->codecpar : NULL;
    AVRational sar = video ? video->sample_aspect_ratio : (AVRational){0, 1};
    if (p && sar.num <= 0)
        sar = p->sample_aspect_ratio;
    const AVPacketSideData *rotation = p ? av_packet_side_data_get(
        p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX) : NULL;
    double degrees = rotation && rotation->size >= 9 * sizeof(int32_t)
        ? av_display_rotation_get((const int32_t *)rotation->data) : 0;
    gboolean valid = p && p->width == project->width && p->height == project->height &&
        p->format == AV_PIX_FMT_YUV420P10LE && p->color_range == AVCOL_RANGE_MPEG &&
        p->color_trc == AVCOL_TRC_ARIB_STD_B67 && p->color_primaries == AVCOL_PRI_BT2020 &&
        p->color_space == AVCOL_SPC_BT2020_NCL &&
        (sar.num <= 0 || sar.num == sar.den) && fabs(degrees) < 1e-3;
    avformat_close_input(&format);
    if (!valid)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "HDR 素材需要与序列同尺寸的 10 位 BT.2020 HLG 4:2:0 视频（有限范围、方形像素、无旋转）：%s",
                    asset->name);
    return valid;
}
#endif

static gboolean hlg_project_ready(const ErProject *project, GHashTable *colors, gboolean *layers,
                                  GError **error)
{
    if (!project->hdr)
        return TRUE;
    if ((project->width % 2) || (project->height % 2)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "HDR 序列的宽和高必须为偶数。");
        return FALSE;
    }
    ErCaptionStyle captions;
#ifdef G_OS_WIN32
    *layers = er_project_get_caption_style(project, &captions) && !captions.hidden;
#else
    (void)layers;
    if (er_project_get_caption_style(project, &captions) && !captions.hidden) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "HDR 画面暂不支持显示字幕。");
        return FALSE;
    }
#endif
    g_autoptr(GHashTable) checked = g_hash_table_new(g_direct_hash, g_direct_equal);
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (!track || track->kind != ER_VIDEO || track->hidden)
            continue;
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
#ifdef G_OS_WIN32
        if (er_clip_transform_active(clip) || er_clip_effective_shadow(clip).present || clip->freeze) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "HDR 画面暂不支持片段变换、投影或冻结。");
            return FALSE;
        }
        gboolean graphic = clip->kind == ER_CLIP_SOLID || clip->kind == ER_CLIP_TEXT;
        *layers |= graphic || clip->fade_in > 0 || clip->fade_out > 0 || clip->transition_in ||
                   (clip->grade && !clip->grade->off) ||
                   (clip->hue_saturation.present && clip->hue_saturation.on) ||
                   (clip->levels.present && clip->levels.on) || (clip->mask.present && clip->mask.on) ||
                   (clip->chroma_key.present && clip->chroma_key.on);
        if (graphic)
            continue;
        if (!asset || asset->kind != ER_MEDIA_VIDEO || clip->kind != ER_CLIP_MEDIA) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "HDR 时间线支持视频、标题和纯色片段。");
            return FALSE;
        }
#else
        if (!asset || asset->kind != ER_MEDIA_VIDEO || clip->kind != ER_CLIP_MEDIA ||
            clip->freeze || clip->reversed || clip->has_ramp ||
            clip->speed != 1 ||
            clip->fade_in > 0 || clip->fade_out > 0 || clip->transition_in ||
            er_clip_transform_active(clip) || (clip->grade && !clip->grade->off) ||
            (clip->hue_saturation.present && clip->hue_saturation.on) || (clip->levels.present && clip->levels.on) ||
            (clip->mask.present && clip->mask.on) ||
            (clip->chroma_key.present && clip->chroma_key.on) ||
            er_clip_effective_shadow(clip).present) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "HDR 画面不支持反向、冻结、变速曲线或画面效果。");
            return FALSE;
        }
#endif
        if (g_hash_table_add(checked, (gpointer)asset)) {
#ifdef G_OS_WIN32
            const TimelineSource *source = timeline_source(colors, asset, TRUE, error);
            if (!source)
                return FALSE;
            if (!source->flat_geometry || source->width != project->width || source->height != project->height) {
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "HDR 素材需要与序列同尺寸的方形像素视频，且不能旋转：%s", asset->name);
                return FALSE;
            }
#else
            (void)colors;
            if (!hlg_asset_matches(project, asset, error))
                return FALSE;
#endif
        }
    }
    return TRUE;
}

static gboolean still_image(AVFormatContext *format)
{
    const char *name = format->iformat->name;
    return g_str_has_suffix(name, "_pipe") || g_str_equal(name, "image2");
}

ErAsset *er_media_probe(const char *path, GError **error)
{
    g_autofree char *filename = g_canonicalize_filename(path, NULL);
    if (!g_file_test(filename, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_NOENT, "找不到素材文件：%s", filename);
        return NULL;
    }
    AVFormatContext *format = NULL;
    int result = open_media(&format, filename);
    if (result < 0) {
        av_error(error, filename, result);
        avformat_close_input(&format);
        return NULL;
    }
    AVStream *video = best_stream(format, AVMEDIA_TYPE_VIDEO);
    AVStream *audio = best_stream(format, AVMEDIA_TYPE_AUDIO);
    gboolean image = video && !audio && still_image(format);
    AVStream *primary = video ? video : audio;
    double duration = 0.0;
    if (primary && primary->duration > 0)
        duration = primary->duration * av_q2d(primary->time_base);
    if (duration <= 0 && format->duration > 0)
        duration = (double)format->duration / AV_TIME_BASE;
    if (!primary || (!image && (!isfinite(duration) || duration <= 0)) ||
        (video && (video->codecpar->width <= 0 || video->codecpar->height <= 0))) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                    "无法读取素材的画面、声音或时长：%s", filename);
        avformat_close_input(&format);
        return NULL;
    }

    ErAsset *asset = g_new0(ErAsset, 1);
    asset->path = g_steal_pointer(&filename);
    asset->name = g_path_get_basename(asset->path);
    asset->kind = image ? ER_MEDIA_IMAGE : (video ? ER_MEDIA_VIDEO : ER_MEDIA_AUDIO);
    asset->duration = image ? 5.0 : duration;
    asset->has_audio = audio != NULL;
    if (audio && audio->duration > 0 && audio->time_base.den > 0)
        asset->audio_duration = audio->duration * av_q2d(audio->time_base);
    if (video) {
        AVCodecParameters *codec = video->codecpar;
        asset->width = codec->width;
        asset->height = codec->height;
        const AVPacketSideData *matrix = av_packet_side_data_get(
            codec->coded_side_data, codec->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
        if (matrix && matrix->size >= 9 * sizeof(int32_t)) {
            double rotation = av_display_rotation_get((const int32_t *)matrix->data);
            if (isfinite(rotation) && fabs(remainder(rotation, 180.0)) > 45.0) {
                asset->width = codec->height;
                asset->height = codec->width;
            }
        }
        AVRational rate = av_guess_frame_rate(format, video, NULL);
        if (!image && rate.num > 0 && rate.den > 0)
            asset->fps = av_q2d(rate);
    }
    avformat_close_input(&format);
    return asset;
}

static mlt_profile create_profile(const ErProject *project)
{
    mlt_profile profile = mlt_profile_init(NULL);
    if (!profile)
        return NULL;
    AVRational fps = av_d2q(project->fps, 1001000);
    AVRational aspect = av_make_q(project->width, project->height);
    av_reduce(&aspect.num, &aspect.den, aspect.num, aspect.den, G_MAXINT);
    profile->width = project->width;
    profile->height = project->height;
    profile->frame_rate_num = fps.num;
    profile->frame_rate_den = fps.den;
    profile->sample_aspect_num = 1;
    profile->sample_aspect_den = 1;
    profile->display_aspect_num = aspect.num;
    profile->display_aspect_den = aspect.den;
    profile->progressive = 1;
    profile->colorspace = project->hdr ? mlt_colorspace_bt2020_ncl : mlt_colorspace_bt709;
    profile->is_explicit = 1;
    return profile;
}

static mlt_position to_frame(ErMedia *media, double seconds)
{
    return (mlt_position)llround(seconds * mlt_profile_fps(media->profile));
}

static mlt_position clip_end_frame(ErMedia *media, const ErClip *clip)
{
    return MAX(to_frame(media, clip->start) + 1, to_frame(media, clip->start + clip->duration));
}

static gint compare_clips(gconstpointer a, gconstpointer b)
{
    const ErClip *left = *(const ErClip *const *)a;
    const ErClip *right = *(const ErClip *const *)b;
    return (left->start > right->start) - (left->start < right->start);
}

static gboolean attach_envelope(ErMedia *media, mlt_producer producer, const ErTrack *track,
                                 const ErClip *clip, const ErTransitionPlan *transition,
                                 mlt_position start, mlt_position in, mlt_position out)
{
    double db = track->kind == ER_AUDIO ? clip->gain_db + track->gain_db : 0;
    ErTextShadow shadow = track->kind == ER_VIDEO ? er_clip_effective_shadow(clip) : (ErTextShadow){0};
    GArray *duck_knots = track->kind == ER_AUDIO && media->building_duck_knots
        ? g_hash_table_lookup(media->building_duck_knots, clip) : NULL;
    if (!duck_knots && !shadow.present && !transition->reveal.kind && !transition->conceal.kind &&
        clip->fade_in <= 0 && clip->fade_out <= 0 && db == 0)
        return TRUE;
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    filter->process = track->kind == ER_AUDIO ? fade_process : picture_envelope_process;
    ClipEnvelope *envelope = g_new0(ClipEnvelope, 1);
    envelope->clip = (ErClip){.start = clip->start, .duration = clip->duration,
        .fade_in = clip->fade_in, .fade_out = clip->fade_out,
        .fade_in_curve = clip->fade_in_curve, .fade_out_curve = clip->fade_out_curve,
        .has_transform = clip->has_transform, .transform = clip->transform};
    envelope->transition = *transition;
    envelope->shadow = shadow;
    if (duck_knots)
        envelope->duck_knots = g_array_ref(duck_knots);
    envelope->canvas_width = media->profile->width;
    envelope->canvas_height = media->profile->height;
    envelope->fps = mlt_profile_fps(media->profile);
    envelope->start = start / envelope->fps;
    envelope->gain = pow(10, db / 20);
    envelope->canvas_aspect = (double)media->profile->width / media->profile->height;
    envelope->hlg = track->kind == ER_VIDEO && media->hdr_layers;
    envelope->color_failed = &media->color_failed;
    mlt_filter_set_in_and_out(filter, in, out);
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-plan", envelope, 0, free_envelope, NULL);
    gboolean attached = !mlt_producer_attach(producer, filter);
    mlt_filter_close(filter);
    return attached;
}

static mlt_frame ramp_picture_metadata(mlt_filter filter, mlt_frame frame)
{
    /* timeremap forwards decoder content lazily. Affine needs the input dimensions
     * and aspect before it requests that image. */
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    mlt_producer source = mlt_frame_get_original_producer(frame);
    mlt_properties native = source ? MLT_PRODUCER_PROPERTIES(source) : NULL;
    mlt_properties geometry = MLT_FILTER_PROPERTIES(filter);
    int width = native ? mlt_properties_get_int(native, "meta.media.width") : 0;
    int height = native ? mlt_properties_get_int(native, "meta.media.height") : 0;
    mlt_properties_set_int(properties, "meta.media.width",
                           width > 0 ? width : mlt_properties_get_int(geometry, "width"));
    mlt_properties_set_int(properties, "meta.media.height",
                           height > 0 ? height : mlt_properties_get_int(geometry, "height"));
    double aspect = native ? mlt_properties_get_double(native, "aspect_ratio") : 0;
    mlt_frame_set_aspect_ratio(frame, aspect > 0 ? aspect : 1);
    return frame;
}

static mlt_producer ramp_producer(mlt_profile profile, const ErAsset *asset, const ErTrack *track,
                                  const ErClip *clip, const char *resource, mlt_position frames,
                                  gboolean hlg, int video_index)
{
    mlt_producer source = mlt_factory_producer(profile, hlg ? "abnormal" : "loader-nogl", resource);
    if (!source)
        return NULL;
    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(source),
                           track->kind == ER_VIDEO ? "audio_index" : "video_index", -1);
    if (video_index >= 0)
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(source), "video_index", video_index);
    mlt_chain chain = mlt_chain_init(profile);
    mlt_link timeremap = mlt_factory_link("timeremap", NULL);
    if (!chain || !timeremap) {
        mlt_producer_close(source);
        mlt_chain_close(chain);
        mlt_link_close(timeremap);
        return NULL;
    }

    double fps = mlt_profile_fps(profile);
    double source_fps = asset->fps > 0 ? asset->fps : fps;
    ErClip clock = *clip;
    /* The reverse link reads the forward interval beginning at the mapped
     * position and then reverses it. Start audio at the low edge of its frame. */
    if (clip->reversed && track->kind == ER_AUDIO)
        clock.source_start = er_clip_source_time(clip, clip->start + 1 / fps);
    g_autoptr(GArray) samples = er_clip_sample_ramp(&clock, fps, frames, 0.01 / source_fps);
    g_autoptr(GString) map = g_string_new(NULL);
    for (guint i = 0; i < samples->len; i++) {
        ErRampSample point = g_array_index(samples, ErRampSample, i);
        double source_time = clip->reversed ? asset->duration - point.source - 1e-8 : point.source;
        source_time = CLAMP(source_time, 0, MAX(0, asset->duration - 1e-8));
        char seconds[G_ASCII_DTOSTR_BUF_SIZE];
        g_string_append_printf(map, "%s%" G_GINT64_FORMAT "=%s", i ? ";" : "", point.frame,
            g_ascii_dtostr(seconds, sizeof(seconds), source_time));
    }
    mlt_properties properties = MLT_LINK_PROPERTIES(timeremap);
    mlt_properties_set_lcnumeric(properties, "C");
    mlt_properties_set(properties, "time_map", map->str);
    if (hlg)
        mlt_properties_set(properties, "image_mode", "nearest");
    if (track->kind == ER_AUDIO) {
        mlt_filter pitch = mlt_factory_filter(profile, "rbpitch", NULL);
        if (pitch) {
            mlt_properties_set_int(properties, "pitch", 1);
            mlt_filter_close(pitch);
        }
    }
    mlt_chain_set_source(chain, source);
    mlt_producer_close(source);
    int result = mlt_chain_attach(chain, timeremap);
    mlt_link_close(timeremap);
    if (result) {
        mlt_chain_close(chain);
        return NULL;
    }
    mlt_properties_set_position(MLT_CHAIN_PROPERTIES(chain), "length", frames);
    mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), 0, frames - 1);
    if (track->kind == ER_VIDEO) {
        mlt_filter geometry = mlt_filter_new();
        if (!geometry) {
            mlt_chain_close(chain);
            return NULL;
        }
        geometry->process = ramp_picture_metadata;
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(geometry), "width", asset->width);
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(geometry), "height", asset->height);
        result = mlt_producer_attach(MLT_CHAIN_PRODUCER(chain), geometry);
        mlt_filter_close(geometry);
        if (result) {
            mlt_chain_close(chain);
            return NULL;
        }
    }
    return MLT_CHAIN_PRODUCER(chain);
}

static mlt_producer scalar_file_producer(mlt_profile profile, const ErAsset *asset, gboolean raw,
                                         const ErClip *clip, const char *resource)
{
    if (asset->kind != ER_MEDIA_IMAGE && (clip->speed != 1 || clip->reversed)) {
        /* Timewarp gives its inner producer a scaled clock while the playlist
         * slot continues to address frames on the sequence clock. */
        double rate = clip->reversed ? -clip->speed : clip->speed;
        /* MLT parses the rate in this runtime resource string with atof. */
        g_autofree char *warped = g_strdup_printf("%.17g:%s", rate, resource);
        return mlt_factory_producer(profile, "timewarp", warped);
    }
    return mlt_factory_producer(profile, raw ? "abnormal" : "loader-nogl", resource);
}

#ifdef G_OS_WIN32
static mlt_profile decode_profile(ErMedia *media, enum AVColorSpace matrix)
{
    int space = matrix == AVCOL_SPC_BT2020_NCL ? mlt_colorspace_bt2020_ncl :
                matrix == AVCOL_SPC_BT709 ? mlt_colorspace_bt709 : mlt_colorspace_bt601;
    if (space == media->profile->colorspace)
        return media->profile;
    mlt_profile profile = g_hash_table_lookup(media->color_profiles, GINT_TO_POINTER(space));
    if (!profile) {
        profile = mlt_profile_clone(media->profile);
        if (profile) {
            profile->colorspace = space;
            g_hash_table_insert(media->color_profiles, GINT_TO_POINTER(space), profile);
        }
    }
    return profile;
}
#endif

static mlt_producer file_producer(ErMedia *media, const ErAsset *asset, const ErTrack *track,
                                  const ErClip *clip,
                                  mlt_position frames, GError **error)
{
    if (!asset || !asset->path || !g_file_test(asset->path, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_NOENT, "找不到时间线素材：%s",
                    asset && asset->path ? asset->path : "未知素材");
        return NULL;
    }
    mlt_profile profile = media->profile;
    gboolean convert = FALSE;
    int video_index = -1;
#ifdef G_OS_WIN32
    const TimelineSource *color_source = NULL;
    if (track->kind == ER_VIDEO && asset->kind == ER_MEDIA_VIDEO) {
        color_source = timeline_source(media->building_colors, asset, media->hdr, error);
        if (!color_source)
            return NULL;
        convert = color_source->convert;
        if (convert || media->hdr)
            video_index = color_source->stream;
        if (convert && !(profile = decode_profile(media, color_source->color.matrix))) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法创建源视频色彩配置。");
            return NULL;
        }
    }
#endif
    if (!convert && media->building_proxy_paths && track->kind == ER_VIDEO && asset->kind == ER_MEDIA_VIDEO &&
        clip->speed > 0 && !clip->freeze && !clip->reversed && !clip->has_ramp) {
        const char *proxy_path = g_hash_table_lookup(media->building_proxy_paths, asset->id);
        if (proxy_path && g_file_test(proxy_path, G_FILE_TEST_IS_REGULAR)) {
            g_autofree char *proxy = g_strconcat("avformat:", proxy_path, NULL);
            mlt_producer producer = scalar_file_producer(profile, asset, FALSE, clip, proxy);
            if (producer) {
                media->uses_proxies = TRUE;
                return producer;
            }
        }
    }
    const char *source = asset->kind == ER_MEDIA_IMAGE ? "pixbuf:" : "avformat:";
    g_autofree char *resource = g_strconcat(source, asset->path, NULL);
    if (track->kind == ER_AUDIO && asset->kind != ER_MEDIA_IMAGE &&
        !clip->freeze && (clip->has_ramp || clip->speed != 1))
        return er_audio_retime_producer(media->profile, resource, asset->duration, clip, frames, error);
    mlt_producer producer;
    if (clip->freeze) {
        producer = mlt_factory_producer(profile, "hold", resource);
        if (producer) {
            mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);
            mlt_properties_set_position(properties, "frame",
                                        (mlt_position)floor(clip->source_start *
                                                            mlt_profile_fps(media->profile) + 1e-6));
            mlt_properties_set_position(properties, "length", frames);
            mlt_producer_set_in_and_out(producer, 0, frames - 1);
        }
    } else if (clip->has_ramp) {
        producer = ramp_producer(profile, asset, track, clip, resource, frames,
                                 media->hdr && track->kind == ER_VIDEO, video_index);
    } else {
        producer = scalar_file_producer(profile, asset, media->hdr && track->kind == ER_VIDEO, clip, resource);
    }
#ifdef G_OS_WIN32
    if (producer && !clip->has_ramp && video_index >= 0)
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(producer), "video_index", video_index);
    if (producer && convert &&
        !er_timeline_color_attach(producer, &color_source->color, media->hdr, media->hdr_layers,
                                  &media->color_failed)) {
        mlt_producer_close(producer);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立视频色彩转换：%s", asset->name);
        return NULL;
    }
#endif
    if (producer && !convert && media->hdr_layers && track->kind == ER_VIDEO &&
        !er_hlg_layer_attach(producer, FALSE, &media->color_failed)) {
        mlt_producer_close(producer);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立高位深 HDR 图层。");
        return NULL;
    }
    if (!producer)
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "MLT 无法读取素材：%s", asset->path);
    return producer;
}

static unsigned int color_byte(double value)
{
    return (unsigned int)round(CLAMP(value, 0, 1) * 255);
}

static mlt_producer clip_producer(ErMedia *media, const ErAsset *asset, const ErTrack *track,
                                  const ErClip *clip, mlt_position frames, mlt_position source_end,
                                  GError **error)
{
    mlt_producer producer;
    if (clip->kind == ER_CLIP_SOLID) {
        ErColor color = clip->color;
        g_autofree char *resource = g_strdup_printf("color:#%02X%02X%02X%02X", color_byte(color.a),
            color_byte(color.r), color_byte(color.g), color_byte(color.b));
        producer = mlt_factory_producer(media->profile, "loader-nogl", resource);
    } else if (clip->kind == ER_CLIP_TEXT) {
        producer = er_text_producer(media->profile, &clip->text);
    } else {
        producer = file_producer(media, asset, track, clip, frames, error);
        if (!producer)
            return NULL;
    }
    if (!producer) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "MLT 无法创建纯色或文字片段。");
        return NULL;
    }
    mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);
    mlt_properties_set_int(properties, track->kind == ER_VIDEO ? "audio_index" : "video_index", -1);
    if (source_end > mlt_producer_get_length(producer)) {
        /* Endpoints rounded on the sequence clock may need one extra frame. */
        mlt_properties_set_position(properties, "length", source_end);
        mlt_producer_set_in_and_out(producer, 0, source_end - 1);
    }
    if (media->hdr_layers && track->kind == ER_VIDEO && clip->kind != ER_CLIP_MEDIA &&
        !er_hlg_layer_attach(producer, TRUE, &media->color_failed)) {
        mlt_producer_close(producer);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立 HDR 文字或纯色图层。");
        return NULL;
    }
    if (track->kind == ER_VIDEO && !er_clip_attach_key_mask(producer, media->profile, clip, media->hdr_layers)) {
        mlt_producer_close(producer);
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法创建画面效果滤镜。");
        return NULL;
    }
    return producer;
}

typedef struct {
    mlt_playlist playlist;
    mlt_position cursor;
    gboolean first_frame_only;
} TrackRoll;

typedef struct {
    guint roll;
    mlt_position first, end;
    const ErClip *transform_clip;
} TrackInterval;

typedef struct {
    mlt_position frame;
    ErTransformPose pose;
} TransformPoint;

static TransformPoint sample_transform(const TrackInterval *slot, double fps, mlt_position frame)
{
    const ErClip *clip = slot->transform_clip;
    ErTransformPose pose = er_clip_transform_at(clip, (slot->first + frame) / fps - clip->start);
    /* Limit invisible offscreen translations before converting to pixel geometry. */
    pose.x = CLAMP(pose.x, -8, 8);
    pose.y = CLAMP(pose.y, -8, 8);
    return (TransformPoint){frame, pose};
}

static void append_transform_rect(GString *animation, mlt_profile profile, TransformPoint point)
{
    char x[G_ASCII_DTOSTR_BUF_SIZE], y[G_ASCII_DTOSTR_BUF_SIZE];
    char w[G_ASCII_DTOSTR_BUF_SIZE], h[G_ASCII_DTOSTR_BUF_SIZE];
    ErTransformPose pose = point.pose;
    g_string_append_printf(animation, "%s%" G_GINT64_FORMAT "=%s %s %s %s 1", animation->len ? ";" : "",
        (gint64)point.frame,
        g_ascii_dtostr(x, sizeof(x), profile->width * (0.5 + pose.x - pose.scale / 2)),
        g_ascii_dtostr(y, sizeof(y), profile->height * (0.5 + pose.y - pose.scale / 2)),
        g_ascii_dtostr(w, sizeof(w), profile->width * pose.scale),
        g_ascii_dtostr(h, sizeof(h), profile->height * pose.scale));
}

static void sample_transform_segment(GString *animation, mlt_profile profile, const TrackInterval *slot,
                                      TransformPoint from, TransformPoint to)
{
    mlt_position span = to.frame - from.frame;
    double fps = mlt_profile_fps(profile);
    for (int k = 1; k < 4 && span > 1; k++) {
        mlt_position next = from.frame + (mlt_position)(((gint64)span * k + 2) / 4);
        if (next <= from.frame || next >= to.frame)
            continue;
        ErTransformPose p = sample_transform(slot, fps, next).pose;
        double a = (double)(next - from.frame) / span;
        double scale_error = fabs(p.scale - ((1 - a) * from.pose.scale + a * to.pose.scale));
        double x_error = fabs(p.x - ((1 - a) * from.pose.x + a * to.pose.x));
        double y_error = fabs(p.y - ((1 - a) * from.pose.y + a * to.pose.y));
        if ((scale_error + x_error) * profile->width > 0.10 ||
            (scale_error + y_error) * profile->height > 0.10) {
            TransformPoint middle = sample_transform(slot, fps, from.frame + span / 2);
            sample_transform_segment(animation, profile, slot, from, middle);
            sample_transform_segment(animation, profile, slot, middle, to);
            return;
        }
    }
    append_transform_rect(animation, profile, to);
}

static gint compare_positions(gconstpointer first, gconstpointer second)
{
    mlt_position a = *(const mlt_position *)first, b = *(const mlt_position *)second;
    return (a > b) - (a < b);
}

static void configure_transform(mlt_properties properties, mlt_profile profile, const TrackInterval *slot)
{
    const ErClip *clip = slot->transform_clip;
    const ErClipTransform *transform = &clip->transform;
    double fps = mlt_profile_fps(profile);
    g_autoptr(GString) animation = g_string_new(NULL);
    TransformPoint previous = sample_transform(slot, fps, 0);
    append_transform_rect(animation, profile, previous);
    if (er_transform_animated(transform)) {
        /* Split at every motion breakpoint, including the frame before any
         * instantaneous change. Smooth parts are sampled at subpixel accuracy. */
        const ErTransformMotion *motions[] = {&transform->zoom, &transform->x_move, &transform->y_move};
        g_autoptr(GArray) points = g_array_new(FALSE, FALSE, sizeof(mlt_position));
        mlt_position last = slot->end - slot->first - 1;
        g_array_append_val(points, last);
        for (guint i = 0; i < G_N_ELEMENTS(motions); i++) {
            const ErTransformMotion *motion = motions[i];
            if (!motion->mode)
                continue;
            const double times[] = {motion->p1, motion->p2, motion->p3, motion->p4};
            for (guint p = 0; p < G_N_ELEMENTS(times); p++) {
                double position = (clip->start + times[p]) * fps - slot->first;
                double lower = floor(position);
                const double around[] = {lower - 1, lower, ceil(position)};
                for (guint j = 0; j < G_N_ELEMENTS(around); j++) {
                    mlt_position key = (mlt_position)CLAMP(around[j], 0, last);
                    g_array_append_val(points, key);
                }
            }
        }
        g_array_sort(points, compare_positions);
        for (guint i = 0; i < points->len; i++) {
            mlt_position frame = g_array_index(points, mlt_position, i);
            if (frame <= previous.frame)
                continue;
            TransformPoint point = sample_transform(slot, fps, frame);
            sample_transform_segment(animation, profile, slot, previous, point);
            previous = point;
        }
    }
    mlt_properties_set_lcnumeric(properties, "C");
    mlt_properties_set(properties, "rect", animation->str);
}

static void free_track_roll(gpointer data)
{
    TrackRoll *roll = data;
    mlt_playlist_close(roll->playlist);
    g_free(roll);
}

static guint track_roll(ErMedia *media, GPtrArray *rolls, mlt_position first)
{
    for (guint i = 0; i < rolls->len; i++) {
        const TrackRoll *roll = rolls->pdata[i];
        if (!roll->first_frame_only && roll->cursor <= first)
            return i;
    }
    mlt_playlist playlist = mlt_playlist_new(media->profile);
    if (!playlist)
        return G_MAXUINT;
    TrackRoll *roll = g_new0(TrackRoll, 1);
    roll->playlist = playlist;
    g_ptr_array_add(rolls, roll);
    return rolls->len - 1;
}

static gboolean append_interval(ErMedia *media, const ErProject *project, const ErTrack *track,
                                 TrackRoll *roll, const TrackInterval *slot, const ErClip *clip,
                                 const ErTransitionPlan *plan, GError **error)
{
    ErClip view = *clip;
    view.start -= plan->lead_in;
    view.duration += plan->lead_in + plan->tail_out;
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    if (asset && asset->kind != ER_MEDIA_IMAGE && !clip->freeze)
        view.source_start = MAX(0, er_clip_source_time(clip, view.start));
    double source_end = view.source_start + er_clip_source_length(&view);
    if (!isfinite(source_end) || view.source_start < 0 ||
        source_end * mlt_profile_fps(media->profile) > G_MAXINT32 - 2) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "素材取样位置超出媒体引擎的范围。");
        return FALSE;
    }
    if (slot->first > roll->cursor &&
        mlt_playlist_blank(roll->playlist, slot->first - roll->cursor - 1))
        return FALSE;
    mlt_position frames = slot->end - slot->first;
    mlt_position in = view.freeze || view.has_ramp || view.kind != ER_CLIP_MEDIA
        ? 0 : to_frame(media, view.source_start / view.speed);
    mlt_position out = in + frames - 1;
    mlt_producer source = clip_producer(media, asset, track, &view, frames, out + 1, error);
    if (!source)
        return FALSE;
    if (track->kind == ER_VIDEO && clip->kind != ER_CLIP_TEXT &&
        !er_grade_attach(source, clip->grade, project->directory, media->hdr_layers)) {
        mlt_producer_close(source);
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法建立调色滤镜。");
        return FALSE;
    }
    if (track->kind == ER_VIDEO && clip->kind != ER_CLIP_TEXT &&
        !er_clip_attach_adjust(source, clip, media->hdr_layers)) {
        mlt_producer_close(source);
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法建立色彩调整滤镜。");
        return FALSE;
    }
    gboolean ok = attach_envelope(media, source, track, clip, plan, slot->first, in, out) &&
                  !mlt_playlist_append_io(roll->playlist, source, in, out);
    mlt_producer_close(source);
    roll->cursor = slot->end;
    /* MLT treats a transition with out=0 as open ended. Leave the roll empty
     * after a single initial frame when compositing it on a timed transition. */
    roll->first_frame_only = track->kind == ER_VIDEO && slot->end == 1;
    return ok;
}

static mlt_frame choose_hlg_picture(mlt_transition transition, mlt_frame previous, mlt_frame current)
{
    (void)transition;
    (void)previous;
    /* HDR validation restricts these pictures to opaque, full-frame cuts. */
    return current;
}

static gboolean compose_roll(ErMedia *media, ErTrackKind kind, int index,
                              const TrackInterval *slot, GError **error)
{
    gboolean hlg = kind == ER_VIDEO && media->hdr;
    const char *service = kind == ER_VIDEO ? "affine" : "mix";
    mlt_transition transition = hlg ? mlt_transition_new() :
                                      mlt_factory_transition(media->profile, service, NULL);
    if (!transition) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "缺少 MLT 过渡组件：%s", service);
        return FALSE;
    }
    mlt_properties properties = MLT_TRANSITION_PROPERTIES(transition);
    if (hlg) {
        mlt_service_set_profile(MLT_TRANSITION_SERVICE(transition), media->profile);
        mlt_properties_set_int(properties, "_transition_type", 1);
        mlt_properties_set_data(properties, "editroom-hlg-failed", &media->color_failed, 0, NULL, NULL);
        transition->process = media->hdr_layers ? er_hlg_composite : choose_hlg_picture;
    }
    mlt_properties_set_int(properties, "always_active", slot == NULL);
    if (slot)
        mlt_transition_set_in_and_out(transition, slot->first, slot->end - 1);
    if (slot && slot->transform_clip)
        configure_transform(properties, media->profile, slot);
    if (kind == ER_VIDEO && !hlg) {
        mlt_properties_set_int(properties, "fill", 1);
        mlt_properties_set(properties, "halign", "center");
        mlt_properties_set(properties, "valign", "middle");
    } else if (kind == ER_AUDIO) {
        mlt_properties_set_int(properties, "sum", 1);
        mlt_properties_set_int(properties, "accepts_blanks", 1);
    }
    int result = mlt_field_plant_transition(mlt_tractor_field(media->tractor), transition, 0, index);
    mlt_transition_close(transition);
    if (!result)
        return TRUE;
    g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法连接 MLT 过渡组件：%s", service);
    return FALSE;
}

static gboolean add_track(ErMedia *media, const ErProject *project, const ErTrack *track,
                           int index, gboolean has_transitions, GError **error)
{
    gboolean video = track->kind == ER_VIDEO;
    if (video ? track->hidden : !er_project_track_audible(project, track))
        return TRUE;
    g_autoptr(GPtrArray) clips = g_ptr_array_new();
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        if (g_ascii_strcasecmp(clip->track_id, track->id) == 0)
            g_ptr_array_add(clips, clip);
    }
    g_ptr_array_sort(clips, compare_clips);
    g_autoptr(GPtrArray) rolls = g_ptr_array_new_with_free_func(free_track_roll);
    g_autoptr(GArray) slots = g_array_new(FALSE, FALSE, sizeof(TrackInterval));
    mlt_position nominal_end = 0;
    gboolean has_transform = FALSE;
    for (guint i = 0; i < clips->len; i++) {
        const ErClip *clip = clips->pdata[i];
        if (to_frame(media, clip->start) < nominal_end) {
            g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                                "同一轨道上的片段在转换为帧后发生重叠。");
            return FALSE;
        }
        nominal_end = clip_end_frame(media, clip);
        ErTransitionPlan plan = {0};
        if (has_transitions) {
            const ErClip *prev = i ? clips->pdata[i - 1] : NULL;
            const ErClip *next = i + 1 < clips->len ? clips->pdata[i + 1] : NULL;
            plan = video ? er_picture_transition(project, clip, prev, next)
                         : er_audio_transition(project, clip);
        }
        TrackInterval slot = {
            .first = MAX(0, to_frame(media, clip->start - plan.lead_in)),
            .end = MAX(nominal_end, to_frame(media, clip->start + clip->duration + plan.tail_out)),
            .transform_clip = video && er_clip_transform_active(clip) &&
                              !er_clip_effective_shadow(clip).present ? clip : NULL,
        };
        has_transform |= slot.transform_clip != NULL;
        slot.roll = track_roll(media, rolls, slot.first);
        if (slot.roll == G_MAXUINT || !append_interval(media, project, track, rolls->pdata[slot.roll],
                                                       &slot, clip, &plan, error))
            goto playlist_error;
        if (video) {
            TrackInterval *last = slots->len ? &g_array_index(slots, TrackInterval, slots->len - 1) : NULL;
            if (last && last->roll == slot.roll && !last->transform_clip && !slot.transform_clip)
                last->end = slot.end;
            else
                g_array_append_val(slots, slot);
        }
    }
    for (guint r = 0; r < rolls->len; r++) {
        TrackRoll *roll = rolls->pdata[r];
        mlt_properties_set_int(MLT_PLAYLIST_PROPERTIES(roll->playlist), "hide", video ? 2 : 1);
        if (mlt_tractor_set_track(media->tractor, MLT_PLAYLIST_PRODUCER(roll->playlist), index + r))
            goto playlist_error;
        if ((!video || (rolls->len == 1 && !has_transform)) &&
            !compose_roll(media, track->kind, index + r, NULL, error))
            return FALSE;
    }
    if (video && (rolls->len > 1 || has_transform)) {
        /* Independent rolls avoid overlapping clips in a playlist. Plant the
         * image layers in cut order, even when a later clip reuses a lower roll. */
        for (guint i = 0; i < slots->len; i++) {
            const TrackInterval *slot = &g_array_index(slots, TrackInterval, i);
            if (!compose_roll(media, ER_VIDEO, index + slot->roll, slot, error))
                return FALSE;
        }
    }
    return TRUE;

playlist_error:
    if (!error || !*error)
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "MLT 无法构建轨道。");
    return FALSE;
}

typedef enum { MEDIA_AUDIO_VIDEO, MEDIA_AUDIO_ONLY, MEDIA_VIDEO_ONLY } MediaTracks;

static gboolean build_graph(ErMedia *media, const ErProject *project, MediaTracks mode, GError **error)
{
    media->profile = create_profile(project);
    if (!media->profile)
        goto graph_error;
    media->length = 1;
    gboolean has_transitions = FALSE;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = g_ptr_array_index(project->clips, i);
        media->length = MAX(media->length, clip_end_frame(media, clip));
        has_transitions |= clip->transition_in != ER_TRANSITION_NONE;
    }
    media->tractor = mlt_tractor_new();
    if (!media->tractor)
        goto graph_error;
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(media->tractor), media->profile);

    /* Color already renders at the requested size. Loader normalizers would
     * render a sequence-sized black image, convert and downscale it per frame. */
    mlt_producer background = mlt_factory_producer(media->profile, "abnormal", "color:#000000");
    if (!background)
        goto graph_error;
    if (media->hdr_layers && !er_hlg_layer_attach(background, TRUE, &media->color_failed)) {
        mlt_producer_close(background);
        goto graph_error;
    }
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(background), "length", media->length);
    mlt_producer_set_in_and_out(background, 0, media->length - 1);
    int status = mlt_tractor_set_track(media->tractor, background, 0);
    mlt_producer_close(background);
    if (status)
        goto graph_error;

    GPtrArray *groups[] = {project->video_tracks, project->audio_tracks};
    mlt_multitrack tracks = mlt_tractor_multitrack(media->tractor);
    /* Retain the whole project's metadata for linked transitions and captions. */
    const guint first_group = mode == MEDIA_AUDIO_ONLY ? 1 : 0;
    const guint end_group = mode == MEDIA_VIDEO_ONLY ? 1 : G_N_ELEMENTS(groups);
    for (guint group = first_group; group < end_group; group++) {
        for (guint i = 0; i < groups[group]->len; i++) {
            const ErTrack *track = g_ptr_array_index(groups[group], i);
            if (!add_track(media, project, track, mlt_multitrack_count(tracks), has_transitions, error))
                return FALSE;
        }
    }
    mlt_tractor_refresh(media->tractor);
    return TRUE;

graph_error:
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "MLT 无法构建时间线。");
    return FALSE;
}

static ErMedia *media_new(const ErProject *project, gboolean captions,
                          GHashTable *proxy_paths, MediaTracks mode,
                          GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    double frames = er_project_duration(project) * project->fps;
    if (project->width < 2 || project->width > 8192 ||
        project->height < 2 || project->height > 8192 ||
        !isfinite(project->fps) || project->fps < 1.0 ||
        !isfinite(frames) || frames > G_MAXINT32 - 2) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "项目画幅或时长超出媒体引擎的范围。");
        return NULL;
    }
    g_autoptr(GHashTable) colors = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_free);
    gboolean layers = FALSE;
    if (!hlg_project_ready(project, colors, &layers, error) || !ensure_mlt(error))
        return NULL;
    g_autoptr(GHashTable) duck_knots = mode == MEDIA_VIDEO_ONLY ? NULL :
        er_audio_duck_prepare(project, cancellable);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;

    ErMedia *media = g_new0(ErMedia, 1);
    media->hdr = project->hdr;
    media->hdr_layers = layers;
    media->building_proxy_paths = project->hdr ? NULL : proxy_paths;
    media->building_duck_knots = duck_knots;
    media->building_colors = colors;
    media->color_profiles = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)mlt_profile_close);
    g_mutex_init(&media->frame_lock);
    g_mutex_lock(&factory_lock);
    gboolean built = build_graph(media, project, mode, error) &&
        (!captions || (er_caption_attach(MLT_TRACTOR_SERVICE(media->tractor), project, 0, 0,
                                         media->hdr_layers, media->hdr_layers ? &media->color_failed : NULL, error) &&
                      (!media->hdr_layers || er_hlg_output_attach(MLT_TRACTOR_SERVICE(media->tractor),
                          project->width, project->height, &media->color_failed, error))));
    g_mutex_unlock(&factory_lock);
    media->building_proxy_paths = NULL;
    media->building_duck_knots = NULL;
    media->building_colors = NULL;
    if (!built) {
        er_media_free(media);
        return NULL;
    }
    return media;
}

static ErProject audio_render_project(const ErProject *project)
{
    ErProject render = *project;
    render.width = render.height = 16;
    render.hdr = FALSE;
    return render;
}

static gboolean read_audio_mix(const ErProject *project, mlt_audio_format sample_format,
                               ErAudioMixSink sink, gpointer data, GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (!project->clips->len)
        return TRUE;

    ErProject render = audio_render_project(project);
    g_autoptr(ErMedia) media = media_new(&render, FALSE, NULL, MEDIA_AUDIO_ONLY, cancellable, error);
    if (!media)
        return FALSE;
    mlt_consumer reader = mlt_consumer_new(media->profile);
    if (!reader) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法创建时间线音频读取器。");
        return FALSE;
    }
    mlt_service_set_profile(MLT_CONSUMER_SERVICE(reader), media->profile);
    gboolean valid = !mlt_consumer_connect(reader, MLT_TRACTOR_SERVICE(media->tractor));
    const float fps = mlt_profile_fps(media->profile);
    gint64 total = mlt_audio_calculate_samples_to_position(fps, ER_AUDIO_MIX_RATE, media->length);
    mlt_producer producer = MLT_TRACTOR_PRODUCER(media->tractor);
    mlt_producer_seek(producer, 0);
    mlt_producer_set_speed(producer, 1);

    for (mlt_position position = 0; valid && position < media->length; position++) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error)) {
            valid = FALSE;
            break;
        }
        mlt_frame frame = mlt_consumer_get_frame(reader);
        if (!frame) {
            valid = FALSE;
            break;
        }
        void *pcm = NULL;
        mlt_audio_format format = sample_format;
        int rate = ER_AUDIO_MIX_RATE, channels = ER_AUDIO_MIX_CHANNELS;
        int samples = mlt_audio_calculate_frame_samples(fps, rate, position);
        /* A source can return a neighboring fractional-frame sample count.
         * Like the WAV consumer, forward the returned samples continuously. */
        valid = mlt_frame_get_position(frame) == position &&
                !mlt_frame_get_audio(frame, &pcm, &format, &rate, &channels, &samples) &&
                pcm && format == sample_format && rate == ER_AUDIO_MIX_RATE &&
                channels == ER_AUDIO_MIX_CHANNELS && samples > 0 &&
                sink(pcm, samples, total, data, error);
        mlt_frame_close(frame);
    }
    mlt_consumer_close(reader);
    if (!valid && (!error || !*error) && !g_cancellable_set_error_if_cancelled(cancellable, error))
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法读取完整的时间线混音。");
    return valid && !g_cancellable_set_error_if_cancelled(cancellable, error);
}

gboolean er_media_read_audio_mix(const ErProject *project, ErAudioMixSink sink, gpointer data,
                                 GCancellable *cancellable, GError **error)
{
    return read_audio_mix(project, mlt_audio_s32le, sink, data, cancellable, error);
}

gboolean er_media_read_audio_mix_float(const ErProject *project, ErAudioMixSink sink, gpointer data,
                                       GCancellable *cancellable, GError **error)
{
    return read_audio_mix(project, mlt_audio_f32le, sink, data, cancellable, error);
}

ErMedia *er_media_new(const ErProject *project, GError **error)
{
    return media_new(project, TRUE, NULL, MEDIA_AUDIO_VIDEO, NULL, error);
}

ErMedia *er_media_new_preview(const ErProject *project, GHashTable *proxy_paths, GError **error)
{
    return media_new(project, TRUE, proxy_paths, MEDIA_AUDIO_VIDEO, NULL, error);
}

ErMedia *er_media_new_scrub(const ErProject *project, GHashTable *proxy_paths, GError **error)
{
    return er_media_new_preview(project, proxy_paths, error);
}

gboolean er_media_uses_proxies(const ErMedia *media)
{
    return media && media->uses_proxies;
}

void er_media_free(ErMedia *media)
{
    if (!media)
        return;
    er_media_stop(media);
    if (media->tractor)
        mlt_tractor_close(media->tractor);
    g_clear_pointer(&media->color_profiles, g_hash_table_unref);
    if (media->profile)
        mlt_profile_close(media->profile);
    g_mutex_clear(&media->frame_lock);
    g_free(media);
}

static mlt_position seek_position(ErMedia *media, double seconds)
{
    double fps = mlt_profile_fps(media->profile);
    return (mlt_position)CLAMP(floor(seconds * fps + 1e-7), 0, media->length - 1);
}

static void preview_size(ErMedia *media, int max_width, int max_height, int *width, int *height)
{
    double horizontal = (double)MAX(2, max_width) / media->profile->width;
    double vertical = (double)MAX(2, max_height) / media->profile->height;
    double scale = MIN(1.0, MIN(horizontal, vertical));
    *width = MAX(2, (int)floor(media->profile->width * scale / 2) * 2);
    *height = MAX(2, (int)floor(media->profile->height * scale / 2) * 2);
}

static GBytes *frame_pixels(ErMedia *media, mlt_frame frame, int *width, int *height)
{
    if (media->hdr)
        return er_hdr_preview_frame(frame, width, height);
    uint8_t *pixels = NULL;
    mlt_image_format format = mlt_image_rgba;
    if (mlt_frame_get_image(frame, &pixels, &format, width, height, 0) || !pixels ||
        format != mlt_image_rgba || *width < 1 || *height < 1)
        return NULL;
    return g_bytes_new(pixels, (gsize)*width * (gsize)*height * 4);
}

static GBytes *seek_image(ErMedia *media, double seconds, int *width, int *height, GError **error)
{
    if (media->player || !isfinite(seconds)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "无法在当前播放状态下定位。");
        return NULL;
    }
    mlt_producer producer = MLT_TRACTOR_PRODUCER(media->tractor);
    g_atomic_int_set(&media->color_failed, FALSE);
    mlt_producer_seek(producer, seek_position(media, seconds));
    mlt_frame frame = NULL;
    int result = mlt_service_get_frame(MLT_TRACTOR_SERVICE(media->tractor), &frame, 0);
    GBytes *image = NULL;
    if (!result && frame) {
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
        mlt_properties_set(properties, "consumer.rescale", "bilinear");
        mlt_properties_set_int(properties, "consumer.progressive", 1);
        mlt_properties_set_double(properties, "consumer_aspect_ratio", 1.0);
        image = frame_pixels(media, frame, width, height);
    }
    if (frame)
        mlt_frame_close(frame);
    if (g_atomic_int_get(&media->color_failed)) {
        g_clear_pointer(&image, g_bytes_unref);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法转换当前帧的视频色彩。");
    } else if (!image)
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "MLT 无法解码预览帧。");
    return image;
}

GBytes *er_media_seek(ErMedia *media, double seconds, int max_width, int max_height,
                      int *width, int *height, GError **error)
{
    preview_size(media, max_width, max_height, width, height);
    return seek_image(media, seconds, width, height, error);
}

GBytes *er_media_snapshot(const ErProject *project, double seconds, int *width, int *height,
                          GCancellable *cancellable, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (!project->clips->len || !isfinite(seconds)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "没有可取帧的时间线或时间无效。");
        return NULL;
    }
    g_autoptr(ErMedia) media = media_new(project, TRUE, NULL, MEDIA_VIDEO_ONLY, cancellable, error);
    if (!media || g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    const double scale = MIN(1.0, 640.0 / MAX(project->width, project->height));
    *width = MAX(2, (int)lround(project->width * scale / 2) * 2);
    *height = MAX(2, (int)lround(project->height * scale / 2) * 2);
    const double last = MAX(0.0, er_project_duration(project) - 1.0 / mlt_profile_fps(media->profile));
    g_autoptr(GError) failure = NULL;
    g_autoptr(GBytes) image = seek_image(media, CLAMP(seconds, 0, last), width, height, &failure);
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    if (failure)
        g_propagate_error(error, g_steal_pointer(&failure));
    return g_steal_pointer(&image);
}

/* The caller holds frame_lock. */
static PlaybackFrame take_playback_frame(ErMedia *media)
{
    PlaybackFrame frame = media->play_frames[media->play_frame_start];
    media->play_frames[media->play_frame_start] = (PlaybackFrame){0};
    media->play_frame_start = (media->play_frame_start + 1) % G_N_ELEMENTS(media->play_frames);
    media->play_frame_count--;
    return frame;
}

static void playback_show(mlt_properties properties, void *context, mlt_event_data data)
{
    (void)properties;
    ErMedia *media = context;
    mlt_frame frame = mlt_event_data_to_frame(data);
    mlt_position position = mlt_frame_get_position(frame);
    double speed = mlt_properties_get_double(MLT_FRAME_PROPERTIES(frame), "_speed");
    int width = media->play_width;
    int height = media->play_height;
    GBytes *image = speed != 0.0 ? frame_pixels(media, frame, &width, &height) : NULL;

    g_mutex_lock(&media->frame_lock);
    gint64 previous_deadline = media->eof_at;
    if (speed == 0.0) {
        if (!media->eof_at) {
            /* The consumer can announce pause while the last presented frames are queued. */
            double fps = mlt_profile_fps(media->profile);
            mlt_position remaining = MAX(1, media->play_end - media->shown_position);
            media->eof_at = g_get_monotonic_time() + (gint64)(remaining * G_USEC_PER_SEC / fps);
        }
    } else {
        if (image) {
            /* Preserve short bursts for notified consumers. Polling callers
             * still take only the newest frame, so they cannot fall behind. */
            guint capacity = media->playback_notify ? G_N_ELEMENTS(media->play_frames) : 1;
            if (media->play_frame_count >= capacity)
                g_bytes_unref(take_playback_frame(media).pixels);
            guint tail = (media->play_frame_start + media->play_frame_count) %
                         G_N_ELEMENTS(media->play_frames);
            media->play_frames[tail] = (PlaybackFrame){image, position, width, height};
            media->play_frame_count++;
            media->latest_width = width;
            media->latest_height = height;
            media->latest_position = position;
        }
        media->shown_position = position;
        if (position >= media->play_end - 1) {
            double fps = mlt_profile_fps(media->profile);
            media->eof_at = g_get_monotonic_time() + (gint64)(G_USEC_PER_SEC / fps);
        }
    }
    gboolean frame_ready = image != NULL;
    ErMediaPlaybackNotify notify = frame_ready || previous_deadline != media->eof_at ||
        g_atomic_int_get(&media->color_failed) ? media->playback_notify : NULL;
    gpointer user_data = media->playback_notify_data;
    g_mutex_unlock(&media->frame_lock);

    if (notify)
        notify(user_data, frame_ready);
}

gboolean er_media_play_to_monitor(ErMedia *media, double seconds, double end, int max_width, int max_height,
                                  double volume, ErMediaPlaybackNotify notify, gpointer user_data, GError **error)
{
    if (!isfinite(seconds) || isnan(end) || end <= seconds) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "无效的播放位置。");
        return FALSE;
    }
    er_media_stop(media);
    g_atomic_int_set(&media->color_failed, FALSE);
    preview_size(media, max_width, max_height, &media->play_width, &media->play_height);
    /* Consumer dimensions modify its MLT profile. Affine rectangles and the
     * source graph still need the full sequence dimensions. */
    media->play_profile = mlt_profile_clone(media->profile);
    if (!media->play_profile)
        goto playback_error;
    media->play_profile->width = media->play_width;
    media->play_profile->height = media->play_height;
    media->player = create_consumer(media->play_profile, "sdl2_audio", NULL);
    if (!media->player)
        goto playback_error;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(media->player);
    mlt_properties_set_int(properties, "real_time", 1);
    mlt_properties_set_int(properties, "buffer", 4);
    mlt_properties_set_int(properties, "prefill", 1);
    er_media_monitor_volume(media, volume);
    mlt_properties_set(properties, "mlt_image_format", media->hdr ? "yuv420p10" : "rgba");
    mlt_events_listen(properties, media, "consumer-frame-show", playback_show);

    mlt_producer producer = MLT_TRACTOR_PRODUCER(media->tractor);
    media->latest_position = media->shown_position = seek_position(media, seconds);
    double frame = end * mlt_profile_fps(media->profile);
    media->play_end = (mlt_position)CLAMP(round(frame), media->latest_position + 1, media->length);
    if (media->play_end < media->length)
        mlt_producer_set_in_and_out(producer, 0, media->play_end - 1);
    mlt_producer_seek(producer, media->latest_position);
    mlt_producer_set_speed(producer, 1.0);
    media->playback_notify = notify;
    media->playback_notify_data = user_data;
    if (!mlt_consumer_connect(media->player, MLT_TRACTOR_SERVICE(media->tractor)) &&
        !mlt_consumer_start(media->player))
        return TRUE;

playback_error:
    er_media_stop(media);
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法启动 MLT 音画播放。");
    return FALSE;
}

void er_media_monitor_volume(ErMedia *media, double volume)
{
    if (media->player && isfinite(volume))
        mlt_properties_set_double(MLT_CONSUMER_PROPERTIES(media->player), "volume", CLAMP(volume, 0.0, 1.0));
}

gboolean er_media_play_to_notify(ErMedia *media, double seconds, double end, int max_width, int max_height,
                                 ErMediaPlaybackNotify notify, gpointer user_data, GError **error)
{
    return er_media_play_to_monitor(media, seconds, end, max_width, max_height, 1.0, notify, user_data, error);
}

gboolean er_media_play_to(ErMedia *media, double seconds, double end, int max_width, int max_height,
                          GError **error)
{
    return er_media_play_to_notify(media, seconds, end, max_width, max_height, NULL, NULL, error);
}

gboolean er_media_play(ErMedia *media, double seconds, int max_width, int max_height,
                       GError **error)
{
    return er_media_play_to(media, seconds, INFINITY, max_width, max_height, error);
}

GBytes *er_media_playback_frame(ErMedia *media, double *seconds, int *width, int *height,
                                gboolean *finished)
{
    g_mutex_lock(&media->frame_lock);
    PlaybackFrame frame = {NULL, media->latest_position, media->latest_width, media->latest_height};
    if (media->play_frame_count)
        frame = take_playback_frame(media);
    *seconds = frame.position / mlt_profile_fps(media->profile);
    *width = frame.width;
    *height = frame.height;
    if (media->eof_at && g_get_monotonic_time() >= media->eof_at)
        media->finished = TRUE;
    *finished = media->finished && !media->play_frame_count;
    g_mutex_unlock(&media->frame_lock);
    return frame.pixels;
}

gint64 er_media_playback_deadline(ErMedia *media)
{
    g_mutex_lock(&media->frame_lock);
    gint64 deadline = media->eof_at;
    g_mutex_unlock(&media->frame_lock);
    return deadline;
}

gboolean er_media_color_failed(ErMedia *media)
{
    return g_atomic_int_get(&media->color_failed);
}

void er_media_stop(ErMedia *media)
{
    g_mutex_lock(&media->frame_lock);
    media->playback_notify = NULL;
    media->playback_notify_data = NULL;
    g_mutex_unlock(&media->frame_lock);
    if (media->player) {
        mlt_consumer_stop(media->player);
        mlt_consumer_close(media->player);
        media->player = NULL;
    }
    g_clear_pointer(&media->play_profile, mlt_profile_close);
    if (media->play_end && media->play_end < media->length)
        mlt_producer_set_in_and_out(MLT_TRACTOR_PRODUCER(media->tractor), 0, media->length - 1);
    media->play_end = 0;
    g_mutex_lock(&media->frame_lock);
    while (media->play_frame_count)
        g_bytes_unref(take_playback_frame(media).pixels);
    media->play_frame_start = 0;
    media->finished = FALSE;
    media->eof_at = 0;
    g_mutex_unlock(&media->frame_lock);
}

static void export_failed(mlt_properties properties, void *context, mlt_event_data data)
{
    (void)properties;
    (void)data;
    gint *failed = context;
    g_atomic_int_set(failed, TRUE);
}

enum { EXPORT_AUDIO_RATE = ER_AUDIO_MIX_RATE, EXPORT_AUDIO_CHANNELS = ER_AUDIO_MIX_CHANNELS };

static gboolean hlg_frame_matches(const AVFrame *frame, int width, int height)
{
    return frame->format == AV_PIX_FMT_YUV420P10LE &&
           frame->width == width && frame->height == height &&
           frame->color_range == AVCOL_RANGE_MPEG && frame->color_trc == AVCOL_TRC_ARIB_STD_B67 &&
           frame->color_primaries == AVCOL_PRI_BT2020 && frame->colorspace == AVCOL_SPC_BT2020_NCL;
}

static gboolean decode_exported_hlg(AVFormatContext *format, const AVStream *video,
                                    GCancellable *cancellable)
{
    const AVCodec *hevc = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    AVCodecContext *decoder = hevc ? avcodec_alloc_context3(hevc) : NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    gboolean valid = FALSE;
    if (!decoder || !packet || !frame || avcodec_parameters_to_context(decoder, video->codecpar) < 0)
        goto done;
    decoder->thread_count = 1;
    if (avcodec_open2(decoder, hevc, NULL) < 0)
        goto done;

    int status = AVERROR(EAGAIN);
    while (status == AVERROR(EAGAIN) && !g_cancellable_is_cancelled(cancellable)) {
        int read = av_read_frame(format, packet);
        if (read < 0 && read != AVERROR_EOF)
            break;
        if (read == AVERROR_EOF || packet->stream_index == video->index) {
            status = avcodec_send_packet(decoder, read == AVERROR_EOF ? NULL : packet);
            if (status >= 0)
                status = avcodec_receive_frame(decoder, frame);
        }
        av_packet_unref(packet);
        if (read == AVERROR_EOF)
            break;
    }
    valid = status >= 0 && hlg_frame_matches(frame, video->codecpar->width, video->codecpar->height);

done:
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    return valid;
}

static gboolean validate_export(ErMedia *media, const char *path, ErExportFormat kind,
                                gboolean include_audio, const ErExportLayout *output,
                                GCancellable *cancellable)
{
    AVFormatContext *format = NULL;
    if (open_media(&format, path) < 0) {
        avformat_close_input(&format);
        return FALSE;
    }
    AVStream *video = best_stream(format, AVMEDIA_TYPE_VIDEO);
    AVStream *audio = best_stream(format, AVMEDIA_TYPE_AUDIO);
    gboolean audible_format = audio && audio->codecpar->sample_rate == EXPORT_AUDIO_RATE &&
                              audio->codecpar->ch_layout.nb_channels == EXPORT_AUDIO_CHANNELS;
    gboolean valid;
    if (kind == ER_EXPORT_WAV) {
        double expected = media->length / mlt_profile_fps(media->profile);
        valid = !video && audible_format && audio->codecpar->codec_id == AV_CODEC_ID_PCM_S24LE &&
                fabs(expected - audio->duration * av_q2d(audio->time_base)) <= 2.0 / EXPORT_AUDIO_RATE;
    } else {
        enum AVCodecID codec = kind == ER_EXPORT_HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
        gboolean audio_ok = include_audio ? audible_format && audio->codecpar->codec_id == AV_CODEC_ID_AAC
                                          : !audio;
        valid = video && video->codecpar->codec_id == codec &&
                video->codecpar->width == output->width && video->codecpar->height == output->height &&
                video->nb_frames == media->length && audio_ok;
        if (valid && media->hdr) {
            const AVCodecParameters *picture = video->codecpar;
            AVRational fps = {media->profile->frame_rate_num, media->profile->frame_rate_den};
            valid = picture->profile == AV_PROFILE_HEVC_MAIN_10 &&
                    picture->format == AV_PIX_FMT_YUV420P10LE &&
                    picture->color_range == AVCOL_RANGE_MPEG &&
                    picture->color_trc == AVCOL_TRC_ARIB_STD_B67 &&
                    picture->color_primaries == AVCOL_PRI_BT2020 &&
                    picture->color_space == AVCOL_SPC_BT2020_NCL &&
                    av_cmp_q(video->avg_frame_rate, fps) == 0 &&
                    decode_exported_hlg(format, video, cancellable);
        }
    }
    avformat_close_input(&format);
    return valid;
}

static gboolean same_path(const char *left, const char *right)
{
    g_autofree char *canonical = g_canonicalize_filename(left, NULL);
#ifdef G_OS_WIN32
    g_autofree gunichar2 *wide_left = g_utf8_to_utf16(canonical, -1, NULL, NULL, NULL);
    g_autofree gunichar2 *wide_right = g_utf8_to_utf16(right, -1, NULL, NULL, NULL);
    return wide_left && wide_right &&
           CompareStringOrdinal((LPCWCH)wide_left, -1, (LPCWCH)wide_right, -1, TRUE) == CSTR_EQUAL;
#else
    return g_str_equal(canonical, right);
#endif
}

static GFileInfo *file_identity(const char *path)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    return g_file_query_info(file, G_FILE_ATTRIBUTE_ID_FILESYSTEM "," G_FILE_ATTRIBUTE_ID_FILE,
                             G_FILE_QUERY_INFO_NONE, NULL, NULL);
}

static gboolean same_file(GFileInfo *output, const char *source_path)
{
    if (!output)
        return FALSE;
    const char *file_id = g_file_info_get_attribute_string(output, G_FILE_ATTRIBUTE_ID_FILE);
    const char *filesystem_id = g_file_info_get_attribute_string(output, G_FILE_ATTRIBUTE_ID_FILESYSTEM);
    if (!file_id || !filesystem_id)
        return FALSE;
    g_autoptr(GFileInfo) source = file_identity(source_path);
    return source &&
           g_strcmp0(file_id, g_file_info_get_attribute_string(source, G_FILE_ATTRIBUTE_ID_FILE)) == 0 &&
           g_strcmp0(filesystem_id, g_file_info_get_attribute_string(source, G_FILE_ATTRIBUTE_ID_FILESYSTEM)) == 0;
}

static gboolean has_audible_clip(const ErProject *project)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = g_ptr_array_index(project->clips, i);
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (track && er_project_track_audible(project, track)) {
            const ErAsset *asset = er_project_asset(project, clip->asset_id);
            if (asset && asset->has_audio)
                return TRUE;
        }
    }
    return FALSE;
}

static const char *export_video_encoder(ErExportFormat kind)
{
#ifdef ER_WINDOWS_RELEASE
    return kind == ER_EXPORT_HEVC ? "libkvazaar" : "h264_mf";
#else
    const char *software = kind == ER_EXPORT_HEVC ? "libx265" : "libx264";
#ifdef __APPLE__
    if (!avcodec_find_encoder_by_name(software))
        return kind == ER_EXPORT_HEVC ? "hevc_videotoolbox" : "h264_videotoolbox";
#endif
    return software;
#endif
}

static const AVCodec *hdr_software_encoder(void)
{
#ifdef ER_WINDOWS_RELEASE
    return NULL;
#else
    const AVCodec *encoder = avcodec_find_encoder_by_name("libx265");
    const void *configured = NULL;
    int count = 0;
    if (!encoder || avcodec_get_supported_config(NULL, encoder, AV_CODEC_CONFIG_PIX_FORMAT,
                                                 0, &configured, &count) < 0 || !configured)
        return NULL;
    const enum AVPixelFormat *formats = configured;
    for (int i = 0; i < count; i++)
        if (formats[i] == AV_PIX_FMT_YUV420P10LE)
            return encoder;
    return NULL;
#endif
}

static const char *const hdr_hardware_encoders[] = {
#ifdef G_OS_WIN32
    "hevc_nvenc", "hevc_amf",
#elif defined(__APPLE__)
    "hevc_videotoolbox",
#endif
    NULL,
};

gboolean er_media_hdr_export_supported(void)
{
    if (hdr_software_encoder())
        return TRUE;
    for (guint i = 0; hdr_hardware_encoders[i]; i++)
        if (avcodec_find_encoder_by_name(hdr_hardware_encoders[i]))
            return TRUE;
    return FALSE;
}

static void hdr_encoder_options(const char *name, gboolean web, AVDictionary **options)
{
    av_dict_set(options, "profile", "main10", 0);
    if (g_str_equal(name, "hevc_nvenc")) {
        av_dict_set(options, "preset", "p5", 0);
        av_dict_set(options, "rc", "constqp", 0);
        av_dict_set_int(options, "qp", web ? 18 : 12, 0);
    } else if (g_str_equal(name, "hevc_amf")) {
        av_dict_set_int(options, "bitdepth", 10, 0);
        av_dict_set(options, "rc", "cqp", 0);
        av_dict_set_int(options, "vbaq", 0, 0);
        av_dict_set_int(options, "qp_i", web ? 18 : 12, 0);
        av_dict_set_int(options, "qp_p", web ? 18 : 12, 0);
    } else if (g_str_equal(name, "hevc_videotoolbox")) {
        av_dict_set_int(options, "allow_sw", 1, 0);
    }
}

static int probe_luma(int x, int width)
{
    return 128 + 47 * (16 * x / width);
}

static int export_video_bitrate(mlt_profile output, gboolean web, gboolean hevc)
{
    const double bits_per_pixel = (web ? 0.085 : 0.2) * (hevc ? 0.62 : 1.0);
    const double bitrate = (double)output->width * output->height *
                           MIN(60.0, mlt_profile_fps(output)) * bits_per_pixel;
    return (int)MAX(100000, bitrate);
}

static gboolean probe_hdr_hardware(const AVCodec *codec, mlt_profile profile, gboolean web)
{
    const AVCodec *hevc = avcodec_find_decoder(AV_CODEC_ID_HEVC);
    AVCodecContext *encoder = avcodec_alloc_context3(codec);
    AVCodecContext *decoder = hevc ? avcodec_alloc_context3(hevc) : NULL;
    AVFrame *picture = av_frame_alloc();
    AVFrame *decoded = av_frame_alloc();
    AVPacket *packet = av_packet_alloc();
    AVDictionary *options = NULL;
    gboolean ready = FALSE;
    if (!encoder || !decoder || !picture || !decoded || !packet)
        goto done;

    int width = profile->width, height = profile->height;
    encoder->width = picture->width = width;
    encoder->height = picture->height = height;
    encoder->time_base = (AVRational){profile->frame_rate_den, profile->frame_rate_num};
    encoder->framerate = av_inv_q(encoder->time_base);
    encoder->gop_size = (int)lround(2 * mlt_profile_fps(profile));
    if (g_str_equal(codec->name, "hevc_videotoolbox"))
        encoder->bit_rate = export_video_bitrate(profile, web, TRUE);
    encoder->sample_aspect_ratio = picture->sample_aspect_ratio = (AVRational){1, 1};
    encoder->pix_fmt = picture->format = AV_PIX_FMT_P010LE;
    encoder->color_range = picture->color_range = AVCOL_RANGE_MPEG;
    encoder->color_trc = picture->color_trc = AVCOL_TRC_ARIB_STD_B67;
    encoder->color_primaries = picture->color_primaries = AVCOL_PRI_BT2020;
    encoder->colorspace = picture->colorspace = AVCOL_SPC_BT2020_NCL;
    encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    hdr_encoder_options(codec->name, web, &options);
    if (avcodec_open2(encoder, codec, &options) < 0 || options || !encoder->extradata_size ||
        av_frame_get_buffer(picture, 0) < 0)
        goto done;

    /* Exercise ten-bit luma values with neutral chroma on the requested canvas. */
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            AV_WL16(picture->data[0] + y * picture->linesize[0] + 2 * x, probe_luma(x, width) << 6);
    for (int y = 0; y < height / 2; y++)
        for (int x = 0; x < width; x++)
            AV_WL16(picture->data[1] + y * picture->linesize[1] + 2 * x, 512 << 6);
    picture->pts = 0;
    int status = avcodec_send_frame(encoder, picture);
    if (status >= 0)
        status = avcodec_receive_packet(encoder, packet);
    if (status == AVERROR(EAGAIN) && avcodec_send_frame(encoder, NULL) >= 0)
        status = avcodec_receive_packet(encoder, packet);
    if (status < 0)
        goto done;

    /* Give the decoder only the bitstream, so the encoder settings cannot mask missing tags. */
    decoder->thread_count = 1;
    decoder->extradata = av_mallocz((gsize)encoder->extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!decoder->extradata)
        goto done;
    decoder->extradata_size = encoder->extradata_size;
    memcpy(decoder->extradata, encoder->extradata, decoder->extradata_size);
    if (avcodec_open2(decoder, hevc, NULL) < 0 || avcodec_send_packet(decoder, packet) < 0)
        goto done;
    status = avcodec_receive_frame(decoder, decoded);
    if (status == AVERROR(EAGAIN) && avcodec_send_packet(decoder, NULL) >= 0)
        status = avcodec_receive_frame(decoder, decoded);
    if (status < 0 || decoder->profile != AV_PROFILE_HEVC_MAIN_10 ||
        !hlg_frame_matches(decoded, width, height))
        goto done;

    unsigned residues = 0, luma_error = 0;
    const uint8_t *luma = decoded->data[0] + (height / 2) * decoded->linesize[0];
    for (int x = 0; x < width; x++) {
        int sample = AV_RL16(luma + 2 * x);
        residues |= 1u << (sample & 3);
        luma_error += ABS(sample - probe_luma(x, width));
    }
    ready = (residues & (residues - 1)) != 0 && luma_error <= 16u * width;

done:
    av_dict_free(&options);
    av_packet_free(&packet);
    av_frame_free(&decoded);
    av_frame_free(&picture);
    avcodec_free_context(&decoder);
    avcodec_free_context(&encoder);
    return ready;
}

static const char *select_hdr_encoder(mlt_profile profile, gboolean web, GCancellable *cancellable,
                                      GError **error)
{
    const AVCodec *software = hdr_software_encoder();
    if (software)
        return software->name;
    for (guint i = 0; hdr_hardware_encoders[i]; i++) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error))
            return NULL;
        const AVCodec *codec = avcodec_find_encoder_by_name(hdr_hardware_encoders[i]);
        if (codec && probe_hdr_hardware(codec, profile, web))
            return codec->name;
    }
    if (!g_cancellable_set_error_if_cancelled(cancellable, error))
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "没有能以 %d × %d、%.6g fps 输出 10 位 BT.2020 HLG HEVC 的编码器。",
                    profile->width, profile->height, mlt_profile_fps(profile));
    return NULL;
}

static int even_dimension(double pixels)
{
    return MAX(2, (int)lround(pixels / 2) * 2);
}

gboolean er_media_export_layout(const ErProject *project, const ErExportOptions *options,
                                ErExportLayout *layout, GError **error)
{
    const int maximum = 8192;
    if (project->width < 2 || project->width > maximum || project->height < 2 ||
        project->height > maximum || options->height < 0 || options->height > maximum ||
        options->shape < ER_EXPORT_SEQUENCE || options->shape > ER_EXPORT_PORTRAIT ||
        (options->has_reframe && (!isfinite(options->center_x) || !isfinite(options->center_y)))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "导出的画幅或取景参数无效。");
        return FALSE;
    }
    double sequence_aspect = (double)project->width / project->height;
    ErExportLayout output = {0};
    if (options->shape == ER_EXPORT_SEQUENCE) {
        int height = options->height ? options->height : project->height;
        output.width = even_dimension(height * sequence_aspect);
        output.height = even_dimension(height);
    } else {
        const double tallness[] = {0, 16.0 / 9.0, 1.0, 5.0 / 4.0};
        int width = options->height ? options->height : MIN(project->width, project->height);
        output.width = even_dimension(width);
        output.height = even_dimension(width * tallness[options->shape]);
    }
    double output_aspect = (double)output.width / output.height;
    output.canvas_width = output.width;
    output.canvas_height = output.height;
    if (fabs(sequence_aspect - output_aspect) > 0.01) {
        if (sequence_aspect > output_aspect)
            output.canvas_width = even_dimension(output.height * sequence_aspect);
        else
            output.canvas_height = even_dimension(output.width / sequence_aspect);
    }
    if (output.canvas_width > maximum || output.canvas_height > maximum) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "取景后的画幅超出媒体引擎范围。");
        return FALSE;
    }
    double x = options->has_reframe ? CLAMP(options->center_x, 0.0, 1.0) : 0.5;
    double y = options->has_reframe ? CLAMP(options->center_y, 0.0, 1.0) : 0.5;
    output.x = CLAMP((int)lround(x * output.canvas_width - output.width / 2.0), 0,
                     output.canvas_width - output.width);
    output.y = CLAMP((int)lround(y * output.canvas_height - output.height / 2.0), 0,
                     output.canvas_height - output.height);
    *layout = output;
    return TRUE;
}

typedef struct {
    ErExportLayout layout;
    int frame_width, frame_height;
    gint *failed;
} OutputCrop;

static int crop_image(mlt_frame frame, uint8_t **image, mlt_image_format *format,
                      int *width, int *height, int writable)
{
    (void)writable;
    const OutputCrop *crop = mlt_frame_pop_service(frame);
    const ErExportLayout *output = &crop->layout;
    uint8_t *source = NULL;
    mlt_image_format rgba = mlt_image_rgba;
    int canvas_width = output->canvas_width, canvas_height = output->canvas_height;
    int result = mlt_frame_get_image(frame, &source, &rgba, &canvas_width, &canvas_height, 0);
    if (result || !source || rgba != mlt_image_rgba || canvas_width != output->canvas_width ||
        canvas_height != output->canvas_height) {
        g_atomic_int_set(crop->failed, TRUE);
        *image = NULL;
        return 1;
    }
    gsize visible_line = (gsize)output->width * 4;
    gsize line = (gsize)crop->frame_width * 4, size = line * crop->frame_height;
    uint8_t *pixels = g_try_malloc(size);
    if (!pixels) {
        g_atomic_int_set(crop->failed, TRUE);
        *image = NULL;
        return 1;
    }
    for (int y = 0; y < output->height; y++) {
        gsize offset = ((gsize)(output->y + y) * canvas_width + output->x) * 4;
        uint8_t *row = pixels + line * y;
        memcpy(row, source + offset, visible_line);
        /* Repeat the edge so 4:2:0 chroma near the visible border stays true. */
        for (gsize x = visible_line; x < line; x += 4)
            memcpy(row + x, row + visible_line - 4, 4);
    }
    for (int y = output->height; y < crop->frame_height; y++)
        memcpy(pixels + line * y, pixels + line * (output->height - 1), line);
    mlt_frame_set_image(frame, pixels, (int)size, g_free);
    mlt_frame_set_alpha(frame, NULL, 0, NULL);
    *image = pixels;
    *format = mlt_image_rgba;
    *width = crop->frame_width;
    *height = crop->frame_height;
    return 0;
}

static mlt_frame crop_output_frame(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-crop", NULL));
    mlt_frame_push_get_image(frame, crop_image);
    return frame;
}

static gboolean attach_output_crop(ErMedia *media, ErExportLayout layout, int frame_width,
                                   int frame_height, gint *failed, GError **error)
{
    mlt_filter filter = mlt_filter_new();
    if (filter) {
        filter->process = crop_output_frame;
        OutputCrop *crop = g_new(OutputCrop, 1);
        *crop = (OutputCrop){layout, frame_width, frame_height, failed};
        mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-crop", crop, 0, g_free, NULL);
        int result = mlt_service_attach(MLT_TRACTOR_SERVICE(media->tractor), filter);
        mlt_filter_close(filter);
        if (!result)
            return TRUE;
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立导出取景滤镜。");
    return FALSE;
}

static void configure_export(mlt_properties properties, mlt_profile output, const ErExportOptions *options,
                             const char *video_encoder, const char *audio_encoder, gboolean hdr)
{
    gboolean audio_only = options->format == ER_EXPORT_WAV;
    gboolean web = options->quality == ER_EXPORT_WEB;
    mlt_properties_set(properties, "f", audio_only ? "wav" : "mp4");
    if (audio_encoder)
        mlt_properties_set(properties, "acodec", audio_encoder);
    else
        mlt_properties_set_int(properties, "an", 1);
    if (audio_only) {
        mlt_properties_set_int(properties, "vn", 1);
        mlt_properties_set(properties, "rf64", "auto");
    } else {
        gboolean hevc = options->format == ER_EXPORT_HEVC;
        const gboolean videotoolbox = g_str_has_suffix(video_encoder, "_videotoolbox");
        double fps = mlt_profile_fps(output);
        mlt_properties_set(properties, "vcodec", video_encoder);
#ifdef G_OS_WIN32
        mlt_properties_set(properties, "movflags", "+faststart+write_colr");
#else
        mlt_properties_set(properties, "movflags", "+faststart");
#endif
        mlt_properties_set_int(properties, "g", (int)lround(2 * fps));
        mlt_properties_set_int(properties, "ab", web ? 160000 : 256000);
        if (hevc)
            mlt_properties_set(properties, "vtag", "hvc1");
        if (videotoolbox)
            mlt_properties_set_int(properties, "vb", export_video_bitrate(output, web, hevc));
#ifdef G_OS_WIN32
        if (!hdr) {
            mlt_properties_set_int(properties, "colorspace", mlt_colorspace_bt709);
            mlt_properties_set(properties, "color_trc", "bt709");
            mlt_properties_set(properties, "color_primaries", "bt709");
            mlt_properties_set(properties, "color_range", "tv");
        }
#endif
        if (hdr) {
            gboolean software = g_str_equal(video_encoder, "libx265");
            mlt_properties_set(properties, "pix_fmt", software ? "yuv420p10le" : "p010le");
            mlt_properties_set(properties, "mlt_image_format", "yuv420p10");
            mlt_properties_set_int(properties, "colorspace", mlt_colorspace_bt2020_ncl);
            mlt_properties_set(properties, "color_trc", "arib-std-b67");
            mlt_properties_set(properties, "color_primaries", "bt2020");
            mlt_properties_set(properties, "color_range", "tv");
            AVDictionary *codec_options = NULL;
            hdr_encoder_options(video_encoder, web, &codec_options);
            const AVDictionaryEntry *entry = NULL;
            while ((entry = av_dict_iterate(codec_options, entry))) {
                /* With no prefix, MLT also applies `profile` to the AAC encoder. */
                g_autofree char *key = g_strconcat("v", entry->key, NULL);
                mlt_properties_set(properties, key, entry->value);
            }
            av_dict_free(&codec_options);
            if (software) {
                mlt_properties_set(properties, "preset", "fast");
                mlt_properties_set_int(properties, "crf", web ? 27 : 22);
            }
        } else if (videotoolbox) {
            mlt_properties_set(properties, "pix_fmt", "nv12");
            mlt_properties_set_int(properties, "vallow_sw", 1);
        } else {
#ifdef ER_WINDOWS_RELEASE
            mlt_properties_set(properties, "pix_fmt", hevc ? "yuv420p" : "nv12");
            mlt_properties_set_int(properties, "vb", export_video_bitrate(output, web, hevc));
            if (!hevc)
                mlt_properties_set_int(properties, "hw_encoding", 0);
#else
            mlt_properties_set(properties, "pix_fmt", "yuv420p");
            mlt_properties_set(properties, "preset", "fast");
            mlt_properties_set_int(properties, "crf", (hevc ? 22 : 19) + (web ? 5 : 0));
#endif
        }
    }
    mlt_properties_set_int(properties, "frequency", EXPORT_AUDIO_RATE);
    mlt_properties_set_int(properties, "channels", EXPORT_AUDIO_CHANNELS);
    mlt_properties_set_int(properties, "real_time", -1);
    mlt_properties_set_int(properties, "terminate_on_pause", 1);
}

static char *new_export_temp(const char *directory, GError **error)
{
    g_autofree char *path = g_build_filename(directory, ".editroom-export-XXXXXX", NULL);
    int fd = g_mkstemp(path);
    if (fd < 0) {
        int saved_errno = errno;
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved_errno),
                    "无法创建导出文件：%s", g_strerror(saved_errno));
        return NULL;
    }
    g_close(fd, NULL);
    return g_steal_pointer(&path);
}

static int export_interrupted(void *data)
{
    return g_cancellable_is_cancelled(data);
}

static int write_export_packet(AVFormatContext *format, AVPacket *packet, int index, AVRational time_base)
{
    packet->stream_index = index;
    packet->pos = -1;
    av_packet_rescale_ts(packet, time_base, format->streams[index]->time_base);
    return av_interleaved_write_frame(format, packet);
}

static int write_hevc_crop_packets(AVFormatContext *format, AVBSFContext *bsf,
                                   AVPacket *packet, int stream_index)
{
    int result;
    while ((result = av_bsf_receive_packet(bsf, packet)) >= 0) {
        result = write_export_packet(format, packet, stream_index, bsf->time_base_out);
        if (result < 0)
            return result;
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF ? 0 : result;
}

/* Kvazaar only accepts multiples of eight. Rewrite the HEVC conformance window
 * on a packet copy, so the decoder and the MP4 both expose the requested size. */
static gboolean remux_hevc_crop(const char *source, const char *destination, const ErExportLayout *layout,
                                GCancellable *cancellable, GError **error)
{
    AVFormatContext *input = avformat_alloc_context(), *output = NULL;
    AVBSFContext *bsf = NULL;
    AVPacket *packet = av_packet_alloc();
    AVDictionary *options = NULL;
    int result = AVERROR(ENOMEM);
    if (!input || !packet)
        goto done;
    input->interrupt_callback = (AVIOInterruptCB){export_interrupted, cancellable};
    result = open_media(&input, source);
    if (result < 0)
        goto done;
    AVStream *video = best_stream(input, AVMEDIA_TYPE_VIDEO);
    if (!video || video->codecpar->codec_id != AV_CODEC_ID_HEVC) {
        result = AVERROR_INVALIDDATA;
        goto done;
    }
    const AVBitStreamFilter *filter = av_bsf_get_by_name("hevc_metadata");
    if (!filter) {
        result = AVERROR_BSF_NOT_FOUND;
        goto done;
    }
    result = av_bsf_alloc(filter, &bsf);
    if (result >= 0)
        result = avcodec_parameters_copy(bsf->par_in, video->codecpar);
    if (result >= 0)
        result = av_opt_set_int(bsf->priv_data, "crop_right", video->codecpar->width - layout->width, 0);
    if (result >= 0)
        result = av_opt_set_int(bsf->priv_data, "crop_bottom", video->codecpar->height - layout->height, 0);
    if (result < 0)
        goto done;
    bsf->time_base_in = video->time_base;
    result = av_bsf_init(bsf);
    if (result < 0)
        goto done;
    bsf->par_out->width = layout->width;
    bsf->par_out->height = layout->height;

    result = avformat_alloc_output_context2(&output, NULL, "mp4", destination);
    if (result < 0)
        goto done;
    output->interrupt_callback = (AVIOInterruptCB){export_interrupted, cancellable};
    for (unsigned int i = 0; i < input->nb_streams; i++) {
        AVStream *src = input->streams[i];
        AVStream *dst = avformat_new_stream(output, NULL);
        if (!dst) {
            result = AVERROR(ENOMEM);
            goto done;
        }
        result = avcodec_parameters_copy(dst->codecpar, src == video ? bsf->par_out : src->codecpar);
        if (result < 0)
            goto done;
        dst->time_base = src == video ? bsf->time_base_out : src->time_base;
        dst->avg_frame_rate = src->avg_frame_rate;
        dst->sample_aspect_ratio = src->sample_aspect_ratio;
        dst->disposition = src->disposition;
    }
    result = avio_open2(&output->pb, destination, AVIO_FLAG_WRITE, &output->interrupt_callback, NULL);
    if (result >= 0)
        result = av_dict_set(&options, "movflags", "+faststart", 0);
    if (result >= 0)
        result = avformat_write_header(output, &options);
    if (result < 0)
        goto done;
    while (!g_cancellable_is_cancelled(cancellable) && (result = av_read_frame(input, packet)) >= 0) {
        int index = packet->stream_index;
        if (index == video->index) {
            result = av_bsf_send_packet(bsf, packet);
            if (result >= 0)
                result = write_hevc_crop_packets(output, bsf, packet, index);
        } else {
            result = write_export_packet(output, packet, index, input->streams[index]->time_base);
        }
        if (result < 0)
            goto done;
    }
    if (g_cancellable_is_cancelled(cancellable)) {
        result = AVERROR_EXIT;
        goto done;
    }
    if (result != AVERROR_EOF)
        goto done;
    result = av_bsf_send_packet(bsf, NULL);
    if (result >= 0)
        result = write_hevc_crop_packets(output, bsf, packet, video->index);
    if (result >= 0)
        result = av_write_trailer(output);

done:
    av_dict_free(&options);
    av_packet_free(&packet);
    av_bsf_free(&bsf);
    avformat_close_input(&input);
    if (output) {
        int close_result = avio_closep(&output->pb);
        if (result >= 0)
            result = close_result;
        avformat_free_context(output);
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (result < 0)
        av_error(error, "无法写入 HEVC 显示尺寸", result);
    return result >= 0;
}

static gboolean publish_export(const char *ready, const char *filename, gboolean exclusive, GError **error)
{
    if (exclusive) {
#ifdef G_OS_WIN32
        g_autofree gunichar2 *source = g_utf8_to_utf16(ready, -1, NULL, NULL, error);
        g_autofree gunichar2 *destination = source ? g_utf8_to_utf16(filename, -1, NULL, NULL, error) : NULL;
        if (!destination)
            return FALSE;
        if (MoveFileW((LPCWSTR)source, (LPCWSTR)destination))
            return TRUE;
        const DWORD status = GetLastError();
        if (status == ERROR_ALREADY_EXISTS || status == ERROR_FILE_EXISTS) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_EXISTS, "导出目标已经存在。");
        } else {
            g_autofree char *detail = g_win32_error_message(status);
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法保存导出文件：%s", detail);
        }
        return FALSE;
#else
#ifdef __APPLE__
        if (renamex_np(ready, filename, RENAME_EXCL) == 0)
            return TRUE;
        if (errno != ENOTSUP && errno != EINVAL)
            goto report_error;
#endif
        if (link(ready, filename) == 0) {
            g_unlink(ready);
            return TRUE;
        }
#ifdef __APPLE__
report_error:
#endif
        if (errno == EEXIST) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_EXISTS, "导出目标已经存在。");
            return FALSE;
        }
#endif
    } else if (g_rename(ready, filename) == 0) {
        return TRUE;
    }
    const int saved = errno;
    g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved),
                "无法保存导出文件：%s", g_strerror(saved));
    return FALSE;
}

gboolean er_media_export_with_progress(const ErProject *project, const char *path,
                                       const ErExportOptions *options, GCancellable *cancellable,
                                       ErExportProgress progress, gpointer user_data,
                                       ErExportReport *report, GError **error)
{
    if (report)
        *report = (ErExportReport){0};
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (progress)
        progress(0, user_data);
    ErExportOptions selected;
    if (project->hdr && options->format == ER_EXPORT_H264) {
        /* The Swift exporter uses HEVC Main10 for an HDR sequence. */
        selected = *options;
        selected.format = ER_EXPORT_HEVC;
        options = &selected;
    }
    ErExportFormat kind = options->format;
    gboolean interchange = kind == ER_EXPORT_FCPXML;
    if (interchange && options->exclusive_destination) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "此导出格式不支持独占保存。");
        return FALSE;
    }
    if (!interchange && kind != ER_EXPORT_H264 && kind != ER_EXPORT_HEVC && kind != ER_EXPORT_WAV) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "不支持此导出格式。");
        return FALSE;
    }
    if (options->quality != ER_EXPORT_HIGH && options->quality != ER_EXPORT_WEB) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "不支持此导出质量选项。");
        return FALSE;
    }
    if (!project->clips->len) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "时间线上没有可导出的片段。");
        return FALSE;
    }
    gboolean audio_only = kind == ER_EXPORT_WAV;
    gboolean hdr = project->hdr && !audio_only && !interchange;
    gboolean include_audio = audio_only || options->include_audio;
    if (options->normalize_loudness && (interchange || !include_audio || !isfinite(options->target_lufs) ||
                                       options->target_lufs < -40 || options->target_lufs > -5)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "响度目标必须在 −40 至 −5 LUFS 之间并用于含音频的导出。");
        return FALSE;
    }
    ErExportLayout output = {0};
    if (!audio_only && !interchange && !er_media_export_layout(project, options, &output, error))
        return FALSE;
    if (hdr && (output.width != project->width || output.height != project->height ||
                output.canvas_width != project->width || output.canvas_height != project->height)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "HDR 导出当前需要保持序列尺寸和取景。");
        return FALSE;
    }
    if (hdr && !er_media_hdr_export_supported()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "当前构建没有可用的 10 位 HEVC Main10 编码器。");
        return FALSE;
    }
    if (audio_only && !has_audible_clip(project)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "时间线上没有可导出的声音。");
        return FALSE;
    }
    g_autofree char *filename = g_canonicalize_filename(path, NULL);
    g_autoptr(GFileInfo) existing = file_identity(filename);
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = g_ptr_array_index(project->assets, i);
        if (same_path(asset->path, filename) || same_file(existing, asset->path)) {
            g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "导出路径与素材路径相同。");
            return FALSE;
        }
    }
    if (interchange) {
        gboolean exported = !g_cancellable_set_error_if_cancelled(cancellable, error) &&
                            er_fcpxml_export(project, filename, error);
        if (exported && progress)
            progress(1, user_data);
        return exported;
    }
    const char *video_encoder = audio_only || hdr ? NULL : export_video_encoder(kind);
    const char *audio_encoder = audio_only ? "pcm_s24le" : include_audio ? "aac" : NULL;
    const char *missing = NULL;
    if (video_encoder && !avcodec_find_encoder_by_name(video_encoder))
        missing = video_encoder;
    else if (audio_encoder && !avcodec_find_encoder_by_name(audio_encoder))
        missing = audio_encoder;
    if (missing) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "FFmpeg 缺少编码器：%s。", missing);
        return FALSE;
    }
    ErExportLayout encoded = output;
    if (g_strcmp0(video_encoder, "libkvazaar") == 0) {
        encoded.width = (output.width + 7) & ~7;
        encoded.height = (output.height + 7) & ~7;
    }
    gboolean trim_hevc = encoded.width != output.width || encoded.height != output.height;
    if (trim_hevc && !av_bsf_get_by_name("hevc_metadata")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "当前 HEVC 编码器需要 8 像素对齐，且缺少 hevc_metadata。");
        return FALSE;
    }
    g_autoptr(ErExportAudio) normalized = NULL;
    if (options->normalize_loudness && has_audible_clip(project)) {
        normalized = er_export_audio_prepare(project, options->target_lufs, audio_only ? -1.1 : -1.5,
                                             cancellable, error);
        if (!normalized)
            return FALSE;
    }
    /* Keep the sequence length, including its blank regions, while skipping disabled tracks. */
    g_autoptr(GPtrArray) empty_tracks = !audio_only && !include_audio ? g_ptr_array_new() : NULL;
    ErProject render = audio_only ? audio_render_project(project) : *project;
    if (!audio_only) {
        if (!include_audio)
            render.audio_tracks = empty_tracks;
        render.width = output.canvas_width;
        render.height = output.canvas_height;
    }
    gint failed = FALSE;
    g_autoptr(ErMedia) media = media_new(&render, FALSE, NULL,
                                        audio_only ? MEDIA_AUDIO_ONLY : MEDIA_AUDIO_VIDEO, cancellable, error);
    if (!media || g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    if (normalized && !er_export_audio_attach(normalized, MLT_TRACTOR_SERVICE(media->tractor), &failed, error))
        return FALSE;
    if (hdr) {
        video_encoder = select_hdr_encoder(media->profile, options->quality == ER_EXPORT_WEB,
                                           cancellable, error);
        if (!video_encoder || g_cancellable_set_error_if_cancelled(cancellable, error))
            return FALSE;
        g_debug("HDR export encoder: %s", video_encoder);
    }
    gboolean crop = !audio_only && (trim_hevc || output.width != render.width || output.height != render.height);
    if (crop && !attach_output_crop(media, output, encoded.width, encoded.height, &failed, error))
        return FALSE;
    if (!audio_only && !er_caption_attach(MLT_TRACTOR_SERVICE(media->tractor), project,
                                          output.width, output.height, media->hdr_layers, &failed, error))
        return FALSE;
    if (media->hdr_layers && !er_hlg_output_attach(MLT_TRACTOR_SERVICE(media->tractor),
                                                    output.width, output.height, &media->color_failed, error))
        return FALSE;
    g_autofree char *directory = g_path_get_dirname(filename);
    g_autofree char *temp = new_export_temp(directory, error);
    if (!temp)
        return FALSE;

    ErProject target = render;
    target.width = encoded.width;
    target.height = encoded.height;
    mlt_profile output_profile = crop ? create_profile(&target) : media->profile;
    mlt_consumer consumer = output_profile ? create_consumer(output_profile, "avformat", temp) : NULL;
    gboolean have_consumer = consumer != NULL;
    if (have_consumer) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer);
        configure_export(properties, output_profile, options, video_encoder, audio_encoder, hdr);
        if (normalized)
            mlt_properties_set(properties, "mlt_audio_format", audio_only ? "s32le" : "f32le");
        if (trim_hevc)
            mlt_properties_set(properties, "movflags", NULL);
        mlt_events_listen(properties, &failed, "consumer-fatal-error", export_failed);
        mlt_producer_set_speed(MLT_TRACTOR_PRODUCER(media->tractor), 1.0);
        if (mlt_consumer_connect(consumer, MLT_TRACTOR_SERVICE(media->tractor)) ||
            mlt_consumer_start(consumer)) {
            g_atomic_int_set(&failed, TRUE);
        } else {
            mlt_position last_progress = -1;
            while (!g_atomic_int_get(&failed) && !er_media_color_failed(media) && !mlt_consumer_is_stopped(consumer) &&
                   !g_cancellable_is_cancelled(cancellable)) {
                if (progress) {
                    const mlt_position position = mlt_consumer_position(consumer);
                    if (position > last_progress) {
                        last_progress = position;
                        progress(0.97 * CLAMP((double)(position + 1) / media->length, 0, 1), user_data);
                    }
                }
                g_usleep(10000);
            }
        }
        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }
    if (crop && output_profile)
        mlt_profile_close(output_profile);

    gboolean complete = have_consumer && !g_atomic_int_get(&failed) && !er_media_color_failed(media) &&
                        !g_cancellable_is_cancelled(cancellable) &&
                        validate_export(media, temp, kind, include_audio, &encoded, cancellable);
    g_autofree char *remuxed = NULL;
    g_autoptr(GError) remux_error = NULL;
    if (complete && trim_hevc) {
        remuxed = new_export_temp(directory, &remux_error);
        complete = remuxed && remux_hevc_crop(temp, remuxed, &output, cancellable, &remux_error) &&
                   validate_export(media, remuxed, kind, include_audio, &output, cancellable);
    }
    const char *ready = remuxed ? remuxed : temp;
    if (complete && progress)
        progress(0.98, user_data);
    ErLoudnessResult measured = {0};
    if (complete && report && normalized)
        er_loudness_measure_export(ready, cancellable, &measured, NULL);
    gboolean success = FALSE;
    if (!g_cancellable_set_error_if_cancelled(cancellable, error)) {
        if (remux_error) {
            g_propagate_error(error, g_steal_pointer(&remux_error));
        } else if (er_media_color_failed(media)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法转换导出帧的视频色彩。");
        } else if (!complete) {
            g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "编码未完整结束（%s）。",
                        video_encoder ? video_encoder : audio_encoder);
        } else {
            success = publish_export(ready, filename, options->exclusive_destination, error);
            if (success && report && measured.valid) {
                report->loudness_valid = TRUE;
                report->loudness_lufs = measured.lufs;
                report->true_peak_dbtp = measured.true_peak_db;
            }
            if (success && progress)
                progress(1, user_data);
        }
    }
    if (!success || remuxed)
        g_unlink(temp);
    if (!success && remuxed)
        g_unlink(remuxed);
    return success;
}

gboolean er_media_export_with_options(const ErProject *project, const char *path,
                                      const ErExportOptions *options, GCancellable *cancellable,
                                      GError **error)
{
    return er_media_export_with_progress(project, path, options, cancellable, NULL, NULL, NULL, error);
}

gboolean er_media_export_as(const ErProject *project, const char *path, ErExportFormat kind,
                            GError **error)
{
    const ErExportOptions options = {.format = kind, .quality = ER_EXPORT_HIGH, .include_audio = TRUE};
    return er_media_export_with_options(project, path, &options, NULL, error);
}

gboolean er_media_export(const ErProject *project, const char *path, GError **error)
{
    return er_media_export_as(project, path, ER_EXPORT_H264, error);
}
