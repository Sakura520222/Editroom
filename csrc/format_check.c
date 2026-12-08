#include "format_check.h"

#include "clip_time.h"
#include "media.h"

#include <errno.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    AVStream *stream;
    AVCodecContext *decoder;
    gboolean decoded;
} StreamCheck;

static const char *known(const char *value)
{
    return value ? value : "unknown";
}

static AVStream *inspect_stream(AVFormatContext *format, enum AVMediaType type)
{
    const AVCodec *decoder = NULL;
    int index = av_find_best_stream(format, type, -1, -1, &decoder, 0);
    if (index < 0)
        return NULL;
    AVStream *stream = format->streams[index];
    if (!(stream->disposition & AV_DISPOSITION_ATTACHED_PIC))
        return stream;
    for (unsigned i = 0; i < format->nb_streams; i++) {
        stream = format->streams[i];
        if (stream->codecpar->codec_type == type && !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
            avcodec_find_decoder(stream->codecpar->codec_id))
            return stream;
    }
    return NULL;
}

static AVCodecContext *open_decoder(AVStream *stream)
{
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    AVCodecContext *decoder = codec ? avcodec_alloc_context3(codec) : NULL;
    if (decoder && (avcodec_parameters_to_context(decoder, stream->codecpar) < 0 ||
                    avcodec_open2(decoder, codec, NULL) < 0))
        avcodec_free_context(&decoder);
    return decoder;
}

static void decode_packet(StreamCheck *stream, const AVPacket *packet, AVFrame *frame)
{
    if (!stream->decoder || stream->decoded)
        return;
    int result = avcodec_send_packet(stream->decoder, packet);
    if ((result >= 0 || result == AVERROR(EAGAIN)) &&
        avcodec_receive_frame(stream->decoder, frame) >= 0) {
        stream->decoded = frame->nb_samples > 0 || (frame->width > 0 && frame->height > 0);
        av_frame_unref(frame);
    }
}

static gboolean inspect(const ErAsset *asset, gboolean report_metadata, GError **error)
{
    AVFormatContext *format = NULL;
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    int result = avformat_open_input(&format, asset->path, NULL, &options);
    av_dict_free(&options);
    if (result >= 0)
        result = avformat_find_stream_info(format, NULL);
    if (result < 0) {
        char message[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(result, message, sizeof message);
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, message);
        avformat_close_input(&format);
        return FALSE;
    }

    StreamCheck video = {.stream = inspect_stream(format, AVMEDIA_TYPE_VIDEO)};
    StreamCheck audio = {.stream = inspect_stream(format, AVMEDIA_TYPE_AUDIO)};
    if (report_metadata && video.stream) {
        const AVCodecParameters *codec = video.stream->codecpar;
        g_printerr("FORMAT %s: %s, colour %s / %s / %s (%s)\n", asset->name,
            avcodec_get_name(codec->codec_id), known(av_color_primaries_name(codec->color_primaries)),
            known(av_color_transfer_name(codec->color_trc)), known(av_color_space_name(codec->color_space)),
            known(av_color_range_name(codec->color_range)));
    }
    if (report_metadata && audio.stream) {
        const AVCodecParameters *codec = audio.stream->codecpar;
        g_printerr("FORMAT %s: audio %s %dch %dHz\n", asset->name,
            avcodec_get_name(codec->codec_id), codec->ch_layout.nb_channels, codec->sample_rate);
    }

    video.decoded = asset->kind == ER_MEDIA_AUDIO;
    audio.decoded = !asset->has_audio;
    if (!video.decoded && video.stream)
        video.decoder = open_decoder(video.stream);
    if (!audio.decoded && audio.stream)
        audio.decoder = open_decoder(audio.stream);
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    if (packet && frame) {
        while (((video.decoder && !video.decoded) || (audio.decoder && !audio.decoded)) &&
               av_read_frame(format, packet) >= 0) {
            if (video.decoder && packet->stream_index == video.stream->index)
                decode_packet(&video, packet, frame);
            if (audio.decoder && packet->stream_index == audio.stream->index)
                decode_packet(&audio, packet, frame);
            av_packet_unref(packet);
        }
        decode_packet(&video, NULL, frame);
        decode_packet(&audio, NULL, frame);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&video.decoder);
    avcodec_free_context(&audio.decoder);
    avformat_close_input(&format);
    if (!video.decoded || !audio.decoded) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
            "No decodable %s frame", video.decoded ? "audio" : "video");
        return FALSE;
    }
    return TRUE;
}

static const ErClip *append_clip(ErProject *project, const ErAsset *asset,
                                 gboolean include_audio, double span, GError **error)
{
    const ErAsset *added = er_project_add_asset(project, asset, error);
    if (!added)
        return NULL;
    const ErTrack *audio = project->audio_tracks->pdata[0];
    const ErTrack *video = project->video_tracks->pdata[0];
    const ErTrack *target = asset->kind == ER_MEDIA_AUDIO ? audio : video;
    const char *link = include_audio && target == video && asset->has_audio ? audio->id : NULL;
    const ErClip *clip = er_project_place(project, added->id, target->id, link,
        er_project_duration(project), error);
    if (clip && clip->duration > span) {
        double length = floor(span * project->fps) / project->fps;
        if (!er_project_trim(project, clip->id, clip->start, clip->start + length, error))
            return NULL;
    }
    return clip;
}

static ErProject *single_clip(const ErAsset *asset, double span, GError **error)
{
    g_autoptr(ErProject) project = er_project_new();
    if (asset->kind != ER_MEDIA_AUDIO) {
        project->width = CLAMP(asset->width, 2, 8192) & ~1;
        project->height = CLAMP(asset->height, 2, 8192) & ~1;
        if (asset->fps >= 1 && asset->fps <= 1000)
            project->fps = asset->fps;
    }
    return append_clip(project, asset, TRUE, span, error) ? g_steal_pointer(&project) : NULL;
}

static gboolean report_frame(ErMedia *media, const char *name, const char *stage, double at)
{
    static const int expected[][3] = {
        {118, 118, 118}, {235, 235, 235}, {200, 40, 40},
        {40, 170, 60}, {40, 60, 200}, {224, 172, 105},
    };
    g_autoptr(GError) error = NULL;
    int width = 0, height = 0;
    g_autoptr(GBytes) frame = er_media_seek(media, at, 1920, 1080, &width, &height, &error);
    if (!frame) {
        g_printerr("FORMAT %s: %s NO FRAME (%s)\n", name, stage, error->message);
        return FALSE;
    }
    if (!g_str_has_prefix(name, "sdr_") && !g_str_has_prefix(name, "hlg_") &&
        !g_str_has_prefix(name, "pq_") && !g_str_has_prefix(name, "applelog_")) {
        g_printerr("FORMAT %s: %s frame ok (%dx%d)\n", name, stage, width, height);
        return TRUE;
    }
    const guint8 *rgba = g_bytes_get_data(frame, NULL);
    int worst = 0;
    g_autoptr(GString) samples = g_string_new(NULL);
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++) {
        const guint8 *pixel = rgba + 4 * ((height * 3 / 10) * width + (2 * i + 1) * width / 12);
        for (int channel = 0; channel < 3; channel++)
            worst = MAX(worst, abs(pixel[channel] - expected[i][channel]));
        g_string_append_printf(samples, "%s%d,%d,%d", i ? "  " : "", pixel[0], pixel[1], pixel[2]);
    }
    g_printerr("FORMAT %s: %s worst off by %d [%s]\n", name, stage, worst, samples->str);
    return TRUE;
}

static char *output_path(const char *directory, const char *stem, const char *ext)
{
    for (guint number = 1; ; number++) {
        g_autofree char *name = number == 1 ? g_strconcat(stem, ext, NULL) :
            g_strdup_printf("%s-%u%s", stem, number, ext);
        char *path = g_build_filename(directory, name, NULL);
        if (!g_file_test(path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
            return path;
        g_free(path);
    }
}

static gboolean check_export(const ErProject *project, const ErAsset *asset, const char *directory,
                              GError **error)
{
    g_autofree char *stem = g_strdup(asset->name);
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem)
        *dot = '\0';
    gboolean audio_only = asset->kind == ER_MEDIA_AUDIO;
    g_autofree char *path = output_path(directory, stem, audio_only ? ".wav" : ".mp4");
    if (!er_media_export_as(project, path, audio_only ? ER_EXPORT_WAV : ER_EXPORT_H264, error))
        return FALSE;
    g_autoptr(ErAsset) exported = er_media_probe(path, error);
    if (!exported || !inspect(exported, FALSE, error))
        return FALSE;
    if (asset->has_audio && !exported->has_audio) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Export has no audio stream");
        return FALSE;
    }
    g_printerr("FORMAT %s: export (%.2fs) decoded, %s\n", asset->name, exported->duration, path);
    if (audio_only)
        return TRUE;
    g_autoptr(ErProject) playback = single_clip(exported, 1.5, error);
    g_autoptr(ErMedia) media = playback ? er_media_new(playback, error) : NULL;
    return media && report_frame(media, asset->name, "export", MIN(0.5, exported->duration / 2));
}

static gboolean check_file(const ErAsset *asset, const char *directory, GError **error)
{
    if (!inspect(asset, TRUE, error))
        return FALSE;
    g_autoptr(ErProject) project = single_clip(asset, 1.5, error);
    if (!project)
        return FALSE;
    gboolean success = TRUE;
    if (asset->kind != ER_MEDIA_AUDIO) {
        g_autoptr(ErMedia) media = er_media_new(project, error);
        if (!media)
            return FALSE;
        double duration = er_project_duration(project);
        double at = MIN(0.5, duration / 2);
        success &= report_frame(media, asset->name, "playback", at);
        success &= report_frame(media, asset->name, "preview (early)", MIN(0.2, duration / 4));
        success &= report_frame(media, asset->name, "preview (late)", MIN(1, duration * 0.6));
        if (asset->kind == ER_MEDIA_VIDEO) {
            g_autoptr(ErProject) reverse = er_project_copy(project);
            const ErClip *clip = reverse->clips->pdata[0];
            if (!er_project_reverse_clip(reverse, clip->id, error))
                return FALSE;
            g_autoptr(ErMedia) backwards = er_media_new(reverse, error);
            if (!backwards)
                return FALSE;
            success &= report_frame(backwards, asset->name, "reversed", at);
        }
    }
    return check_export(project, asset, directory, error) && success;
}

static gboolean check_mixed(ErProject *project, const char *directory, GError **error)
{
    gboolean success = TRUE;
    if (project->clips->len) {
        g_autoptr(ErMedia) media = er_media_new(project, error);
        if (!media)
            return FALSE;
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            const ErAsset *asset = er_project_asset(project, clip->asset_id);
            double position = clip->start + MIN(1.0, clip->duration / 2);
            success &= report_frame(media, asset->name, "mixed timeline", position);
        }
    }
    g_autofree char *path = output_path(directory, "formats", ".room");
    return er_project_save(project, path, error) && success;
}

int er_format_check(int argc, char *const *argv)
{
    if (argc < 2 || !*argv[0]) {
        g_printerr("Usage: editroom --format-check <outDir> <file>...\n");
        return 2;
    }
    if (g_mkdir_with_parents(argv[0], 0755) < 0) {
        g_printerr("FORMAT %s: could not create output directory (%s)\n", argv[0], g_strerror(errno));
        return 2;
    }
    g_autoptr(ErProject) mixed = er_project_new();
    gboolean success = TRUE;
    for (int i = 1; i < argc; i++) {
        g_autoptr(GError) error = NULL;
        gint64 start = g_get_monotonic_time();
        g_autoptr(ErAsset) asset = er_media_probe(argv[i], &error);
        if (!asset) {
            g_printerr("FORMAT %s: IMPORT FAILED (%s)\n", argv[i], error->message);
            success = FALSE;
            continue;
        }
        const char *kind = asset->kind == ER_MEDIA_VIDEO ? "video" :
            (asset->kind == ER_MEDIA_IMAGE ? "image" : "audio");
        g_printerr("FORMAT %s: imported in %.2fs as %s %dx%d %.3f fps %.2fs\n", asset->name,
            (g_get_monotonic_time() - start) / (double)G_USEC_PER_SEC,
            kind, asset->width, asset->height, asset->fps, asset->duration);
        if (!check_file(asset, argv[0], &error)) {
            if (error)
                g_printerr("FORMAT %s: CHECK FAILED (%s)\n", asset->name, error->message);
            g_clear_error(&error);
            success = FALSE;
        }
        gboolean added = asset->kind == ER_MEDIA_AUDIO ?
            er_project_add_asset(mixed, asset, &error) != NULL :
            append_clip(mixed, asset, FALSE, 2, &error) != NULL;
        if (!added) {
            g_printerr("FORMAT %s: could not add to formats.room (%s)\n", asset->name, error->message);
            success = FALSE;
        }
    }
    g_autoptr(GError) error = NULL;
    if (mixed->assets->len && !check_mixed(mixed, argv[0], &error)) {
        if (error)
            g_printerr("FORMAT mixed timeline: %s\n", error->message);
        success = FALSE;
    }
    return success ? 0 : 1;
}
