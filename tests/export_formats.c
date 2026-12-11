#include "media.h"

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <libavformat/avformat.h>
#include <math.h>
#include <string.h>

enum { RATE = 48000, WIDTH = 160, HEIGHT = 88, FPS = 30, HDR_WIDTH = 256, HDR_HEIGHT = 144 };

#define CHECK(condition) do { \
    if (!(condition)) { \
        g_printerr("%s:%d: %s%s%s\n", G_STRFUNC, __LINE__, #condition, \
                   error ? ": " : "", error ? error->message : ""); \
        return FALSE; \
    } \
} while (0)

static gboolean ffmpeg_run(const char *const command[], GError **error)
{
    g_autofree char *diagnostics = NULL;
    int status;
    if (!g_spawn_sync(NULL, (char **)command, NULL, G_SPAWN_DEFAULT, NULL, NULL,
                      NULL, &diagnostics, &status, error))
        return FALSE;
    if (!g_spawn_check_wait_status(status, error)) {
        g_prefix_error(error, "%s: ", diagnostics);
        return FALSE;
    }
    return TRUE;
}

static gboolean verify_streams(const char *path, ErExportFormat format, gboolean with_audio,
                               int width, int height)
{
    g_autoptr(GError) error = NULL;
    AVFormatContext *container = NULL;
    CHECK(avformat_open_input(&container, path, NULL, NULL) == 0);
    gboolean ok = FALSE;
    if (avformat_find_stream_info(container, NULL) >= 0) {
        int ai = av_find_best_stream(container, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
        int vi = av_find_best_stream(container, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
        AVStream *audio = ai >= 0 ? container->streams[ai] : NULL;
        AVStream *video = vi >= 0 ? container->streams[vi] : NULL;
        gboolean rate_channels = audio && audio->codecpar->sample_rate == RATE &&
                                audio->codecpar->ch_layout.nb_channels == 2;
        if (format == ER_EXPORT_WAV) {
            ok = !video && rate_channels && audio->codecpar->codec_id == AV_CODEC_ID_PCM_S24LE &&
                 audio->codecpar->bits_per_coded_sample == 24 &&
                 av_rescale_q(audio->duration, audio->time_base, (AVRational){1, RATE}) == RATE;
        } else {
            enum AVCodecID codec = format == ER_EXPORT_HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
            ok = video && video->codecpar->codec_id == codec && video->nb_frames == FPS &&
                 video->codecpar->width == width && video->codecpar->height == height &&
                 (format != ER_EXPORT_HEVC || video->codecpar->codec_tag == MKTAG('h','v','c','1'));
            if (with_audio)
                ok = ok && rate_channels && audio->codecpar->codec_id == AV_CODEC_ID_AAC &&
                     fabs(audio->duration * av_q2d(audio->time_base) - 1) < 0.035;
            else
                ok = ok && !audio;
        }
    }
    avformat_close_input(&container);
    CHECK(ok);
    return TRUE;
}

static gboolean verify_picture(const char *ffmpeg, const char *path, const char *raw,
                               int width, int height)
{
    g_autoptr(GError) error = NULL;
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-i", path,
        "-map", "0:v:0", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL};
    CHECK(ffmpeg_run(command, &error));
    g_autofree char *data = NULL;
    gsize size;
    CHECK(g_file_get_contents(raw, &data, &size, &error));
    CHECK(size == (gsize)FPS * width * height * 3);
    for (int frame = 0; frame < FPS; frame++) {
        const guint8 *pixel = (const guint8 *)data +
            ((frame * height + height / 2) * width + width / 2) * 3;
        int channel = frame >= FPS / 2 ? 2 : 0;
        CHECK(pixel[channel] > 190 && pixel[1] < 50 && pixel[2 - channel] < 50);
    }
    return TRUE;
}

static double tone(const guint8 *samples, double start, double frequency)
{
    samples += (gsize)lround(start * RATE) * 2;
    double real = 0, imaginary = 0;
    const int count = RATE / 20;
    for (int i = 0; i < count; i++) {
        unsigned raw = samples[2 * i] | ((unsigned)samples[2 * i + 1] << 8);
        double sample = (raw < 32768 ? (int)raw : (int)raw - 65536) / 32768.0;
        double phase = 2 * G_PI * frequency * i / RATE;
        real += sample * cos(phase);
        imaginary += sample * sin(phase);
    }
    return 2 * hypot(real, imaginary) / count;
}

static gboolean verify_mix(const char *ffmpeg, const char *path, const char *raw)
{
    g_autoptr(GError) error = NULL;
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-i", path,
        "-map", "0:a:0", "-ac", "1", "-c:a", "pcm_s16le", "-f", "s16le", raw, NULL};
    CHECK(ffmpeg_run(command, &error));
    g_autofree char *data = NULL;
    gsize size;
    CHECK(g_file_get_contents(raw, &data, &size, &error));
    CHECK(size >= 2 * RATE && size <= 2 * (RATE + 1024));
    CHECK(tone((const guint8 *)data, 0.2, 440) > 0.1);
    CHECK(tone((const guint8 *)data, 0.2, 880) < 0.01);
    CHECK(tone((const guint8 *)data, 0.65, 440) > 0.1);
    CHECK(tone((const guint8 *)data, 0.65, 880) > 0.1);
    return TRUE;
}

typedef struct {
    const char *directory;
    GCancellable *cancellable;
    gboolean saw_temporary;
} ExportMonitor;

static gpointer cancel_when_writing(gpointer data)
{
    ExportMonitor *monitor = data;
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!monitor->saw_temporary && g_get_monotonic_time() < deadline) {
        g_autoptr(GDir) folder = g_dir_open(monitor->directory, 0, NULL);
        const char *name;
        while (folder && (name = g_dir_read_name(folder))) {
            if (g_str_has_prefix(name, ".editroom-export-")) {
                monitor->saw_temporary = TRUE;
                break;
            }
        }
        if (!monitor->saw_temporary)
            g_usleep(1000);
    }
    g_cancellable_cancel(monitor->cancellable);
    return NULL;
}

static gboolean verify_cancellation(const ErProject *project, const char *directory, const char *destination,
                                    const ErAsset *source, const ErExportOptions *options)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *before = NULL, *after = NULL;
    gsize before_size, after_size;
    CHECK(g_file_get_contents(destination, &before, &before_size, &error));
    g_autoptr(ErProject) copy = er_project_copy(project);
    const ErTrack *video = g_ptr_array_index(copy->video_tracks, 0);
    CHECK(er_project_place(copy, source->id, video->id, NULL, 120, &error));
    g_autoptr(GCancellable) cancellable = g_cancellable_new();
    ExportMonitor monitor = {directory, cancellable, FALSE};
    GThread *thread = g_thread_new("cancel-export", cancel_when_writing, &monitor);
    gboolean ok = er_media_export_with_options(copy, destination, options, cancellable, &error);
    g_thread_join(thread);
    CHECK(monitor.saw_temporary && !ok && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&error);
    CHECK(g_file_get_contents(destination, &after, &after_size, &error));
    CHECK(before_size == after_size && !memcmp(before, after, before_size));
    g_autoptr(GDir) folder = g_dir_open(directory, 0, NULL);
    CHECK(folder);
    const char *name;
    while ((name = g_dir_read_name(folder)))
        CHECK(!g_str_has_prefix(name, ".editroom-export-"));
    return TRUE;
}

static gboolean verify_crop_picture(const char *ffmpeg, const char *path, const char *raw,
                                    int width, int height, int left, int right)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErAsset) output = er_media_probe(path, &error);
    CHECK(output && output->width == width && output->height == height);
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-i", path,
        "-map", "0:v:0", "-frames:v", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL};
    CHECK(ffmpeg_run(command, &error));
    g_autofree char *data = NULL;
    gsize size;
    CHECK(g_file_get_contents(raw, &data, &size, &error));
    CHECK(size == (gsize)width * height * 3);
    const guint8 *lhs = (const guint8 *)data + ((height / 2) * width + width / 4) * 3;
    const guint8 *rhs = (const guint8 *)data + ((height / 2) * width + width * 3 / 4) * 3;
    CHECK(lhs[left] > 180 && lhs[2-left] < 60 && lhs[1] < 60);
    CHECK(rhs[right] > 180 && rhs[2-right] < 60 && rhs[1] < 60);
    return TRUE;
}

static gboolean verify_reframe(const char *ffmpeg, const char *dir)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *fixture = g_build_filename(dir, "framing.mp4", NULL);
    g_autofree char *encoded = g_build_filename(dir, "framed.mp4", NULL);
    g_autofree char *raw = g_build_filename(dir, "framed.rgb", NULL);
    const char *const make_fixture[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "color=c=red:s=160x88:r=30:d=0.5,drawbox=x=80:y=0:w=80:h=88:c=blue:t=fill",
        "-c:v", "mpeg4", fixture, NULL};
    CHECK(ffmpeg_run(make_fixture, &error));
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    g_autoptr(ErAsset) source = er_media_probe(fixture, &error);
    CHECK(source);
    const ErAsset *asset = er_project_add_asset(project, source, &error);
    const ErTrack *video = project->video_tracks->pdata[0];
    CHECK(asset && er_project_place(project, asset->id, video->id, NULL, 0, &error));

    ErExportOptions options = {.format = ER_EXPORT_H264, .quality = ER_EXPORT_WEB,
                              .shape = ER_EXPORT_VERTICAL, .height = 50,
                              .has_reframe = TRUE, .center_x = 0, .center_y = 0.5};
    ErExportLayout layout;
    CHECK(er_media_export_layout(project, &options, &layout, &error));
    CHECK(layout.width == 50 && layout.height == 88 && layout.canvas_width == 160 && layout.x == 0);
    CHECK(er_media_export_with_options(project, encoded, &options, NULL, &error));
    CHECK(verify_crop_picture(ffmpeg, encoded, raw, 50, 88, 0, 0));
    options.center_x = 1;
    CHECK(er_media_export_with_options(project, encoded, &options, NULL, &error));
    CHECK(verify_crop_picture(ffmpeg, encoded, raw, 50, 88, 2, 2));
    options.shape = ER_EXPORT_SQUARE;
    options.height = 64;
    options.has_reframe = FALSE;
    CHECK(er_media_export_with_options(project, encoded, &options, NULL, &error));
    CHECK(verify_crop_picture(ffmpeg, encoded, raw, 64, 64, 0, 2));
    options.shape = ER_EXPORT_SEQUENCE;
    options.height = 44;
    CHECK(er_media_export_with_options(project, encoded, &options, NULL, &error));
    CHECK(verify_crop_picture(ffmpeg, encoded, raw, 80, 44, 0, 2));
    options.format = ER_EXPORT_HEVC;
    options.shape = ER_EXPORT_PORTRAIT;
    options.height = 80;
    CHECK(er_media_export_with_options(project, encoded, &options, NULL, &error));
    CHECK(verify_crop_picture(ffmpeg, encoded, raw, 80, 100, 0, 2));
    CHECK(project->width == WIDTH && project->height == HEIGHT);
    return TRUE;
}

static gboolean export_formats(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *source = g_build_filename(directory, "red.mp4", NULL);
    g_autofree char *sound = g_build_filename(directory, "tone.wav", NULL);
    g_autofree char *hevc = g_build_filename(directory, "画面.mp4", NULL);
    g_autofree char *silent = g_build_filename(directory, "无声画面.mp4", NULL);
    g_autofree char *wav = g_build_filename(directory, "混音.wav", NULL);
    g_autofree char *raw = g_build_filename(directory, "mix.pcm", NULL);
    const char *const make_video[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "color=c=red:s=160x88:r=30:d=1,drawbox=c=blue:t=fill:enable=gte(t\\,0.5)",
        "-f", "lavfi", "-i", "aevalsrc=0.2*sin(2*PI*440*t):s=48000:d=1",
        "-c:v", "mpeg4", "-c:a", "aac", source, NULL};
    const char *const make_audio[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "aevalsrc=0.2*sin(2*PI*880*t):s=48000:d=0.5", "-c:a", "pcm_s24le", sound, NULL};
    CHECK(ffmpeg_run(make_video, &error));
    CHECK(ffmpeg_run(make_audio, &error));

    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    ErTrack *v1 = g_ptr_array_index(project->video_tracks, 0);
    ErTrack *a1 = g_ptr_array_index(project->audio_tracks, 0);
    ErTrack *a2 = g_ptr_array_index(project->audio_tracks, 1);
    g_autoptr(ErAsset) video = er_media_probe(source, &error);
    CHECK(video);
    g_autoptr(ErAsset) audio = er_media_probe(sound, &error);
    CHECK(audio);
    const ErAsset *video_source = er_project_add_asset(project, video, &error);
    CHECK(video_source && er_project_place(project, video_source->id, v1->id, a1->id, 0, &error));
    const ErAsset *asset = er_project_add_asset(project, audio, &error);
    CHECK(asset && er_project_place(project, asset->id, a2->id, NULL, 0.5, &error));

    CHECK(er_media_export_as(project, wav, ER_EXPORT_WAV, &error));
    CHECK(verify_streams(wav, ER_EXPORT_WAV, TRUE, 0, 0) && verify_mix(ffmpeg, wav, raw));
    CHECK(er_media_export_as(project, hevc, ER_EXPORT_HEVC, &error));
    CHECK(verify_streams(hevc, ER_EXPORT_HEVC, TRUE, WIDTH, HEIGHT) &&
          verify_picture(ffmpeg, hevc, raw, WIDTH, HEIGHT) &&
          verify_mix(ffmpeg, hevc, raw));
    const ErExportOptions portrait = {.format = ER_EXPORT_HEVC, .include_audio = TRUE,
                                      .shape = ER_EXPORT_PORTRAIT, .height = 82};
    CHECK(er_media_export_with_options(project, hevc, &portrait, NULL, &error));
    CHECK(verify_cancellation(project, directory, hevc, video_source, &portrait));
    CHECK(verify_streams(hevc, ER_EXPORT_HEVC, TRUE, 82, 102) &&
          verify_picture(ffmpeg, hevc, raw, 82, 102) && verify_mix(ffmpeg, hevc, raw));
    const ErExportOptions web = {.format = ER_EXPORT_H264, .quality = ER_EXPORT_WEB};
    CHECK(er_media_export_with_options(project, silent, &web, NULL, &error));
    CHECK(verify_cancellation(project, directory, silent, video_source, &web));
    CHECK(verify_streams(silent, ER_EXPORT_H264, FALSE, WIDTH, HEIGHT) &&
          verify_picture(ffmpeg, silent, raw, WIDTH, HEIGHT));

    g_autoptr(GCancellable) cancelled = g_cancellable_new();
    g_cancellable_cancel(cancelled);
    CHECK(!er_media_export_with_options(project, wav, &web, cancelled, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&error);
    a1->muted = a2->muted = TRUE;
    CHECK(!er_media_export_as(project, wav, ER_EXPORT_WAV, &error));
    CHECK(g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_INVAL));
    CHECK(verify_streams(wav, ER_EXPORT_WAV, TRUE, 0, 0) && verify_mix(ffmpeg, wav, raw));
    g_print("Verified mixed PCM WAV, exact-size HEVC/AAC, video-only Web H.264, and cancellation.\n");
    return TRUE;
}

static gboolean make_hlg_fixture(const char *ffmpeg, const char *path, const char *luma, GError **error)
{
    g_autofree char *source = g_strdup_printf(
        "nullsrc=s=%dx%d:r=30:d=0.4,format=yuv420p10le,geq=lum='%s':cb=512:cr=512,"
        "setparams=range=tv:color_primaries=bt2020:color_trc=arib-std-b67:colorspace=bt2020nc",
        HDR_WIDTH, HDR_HEIGHT, luma);
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i", source,
        "-c:v", "ffv1", "-pix_fmt", "yuv420p10le", "-color_range", "tv", "-colorspace", "bt2020nc",
        "-color_primaries", "bt2020", "-color_trc", "arib-std-b67", path, NULL};
    return ffmpeg_run(command, error);
}

static guint16 hdr_sample(const guint8 *data, int frame, int x, int y)
{
    gsize offset = ((gsize)frame * HDR_WIDTH * HDR_HEIGHT * 3 / 2 + y * HDR_WIDTH + x) * 2;
    return data[offset] | (data[offset + 1] << 8);
}

static gboolean verify_hdr_output(const char *ffmpeg, const char *output, const char *raw)
{
    g_autoptr(GError) error = NULL;
    AVFormatContext *container = NULL;
    CHECK(avformat_open_input(&container, output, NULL, NULL) == 0);
    gboolean valid = FALSE;
    if (avformat_find_stream_info(container, NULL) >= 0) {
        int video = av_find_best_stream(container, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
        int audio = av_find_best_stream(container, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
        const AVCodecParameters *p = video >= 0 ? container->streams[video]->codecpar : NULL;
        valid = p && audio >= 0 && p->codec_id == AV_CODEC_ID_HEVC &&
            p->profile == AV_PROFILE_HEVC_MAIN_10 && p->format == AV_PIX_FMT_YUV420P10LE &&
            p->width == HDR_WIDTH && p->height == HDR_HEIGHT &&
            p->color_range == AVCOL_RANGE_MPEG && p->color_trc == AVCOL_TRC_ARIB_STD_B67 &&
            p->color_primaries == AVCOL_PRI_BT2020 && p->color_space == AVCOL_SPC_BT2020_NCL &&
            container->streams[video]->nb_frames == 30;
    }
    avformat_close_input(&container);
    CHECK(valid);
    const char *const decode[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-i", output,
        "-map", "0:v:0", "-pix_fmt", "yuv420p10le", "-f", "rawvideo", raw, NULL};
    CHECK(ffmpeg_run(decode, &error));
    g_autofree char *bits = NULL;
    gsize count;
    CHECK(g_file_get_contents(raw, &bits, &count, &error));
    CHECK(count == (gsize)30 * HDR_WIDTH * HDR_HEIGHT * 3);
    const guint8 *samples = (const guint8 *)bits;
    unsigned bright = hdr_sample(samples, 3, 120, 44), dim = hdr_sample(samples, 18, 120, 44);
    unsigned gap = hdr_sample(samples, 13, 120, 44), tail = hdr_sample(samples, 28, 120, 44);
    unsigned overlap = hdr_sample(samples, 10, 120, 44);
    unsigned low_bits = 0x0;
    for (int x = 12; x < HDR_WIDTH - 12; x++)
        low_bits |= 1u << (hdr_sample(samples, 3, x, 44) & 3);
    g_print("Decoded HLG luma: bright %u, dim %u, upper cut %u, gap %u, tail %u, low bits 0x%x.\n",
            bright, dim, overlap, gap, tail, low_bits);
    CHECK(ABS((int)bright - 820) <= 6 && ABS((int)dim - 260) <= 6 && ABS((int)overlap - 260) <= 6);
    CHECK(ABS((int)gap - 64) <= 2 && ABS((int)tail - 64) <= 2);
    CHECK(low_bits == 15);
    CHECK(verify_mix(ffmpeg, output, raw));
    return TRUE;
}

static gboolean verify_hdr(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *sun = g_build_filename(directory, "高光.mkv", NULL);
    g_autofree char *shade = g_build_filename(directory, "阴影.mkv", NULL);
    g_autofree char *audio = g_build_filename(directory, "red.mp4", NULL);
    g_autofree char *music = g_build_filename(directory, "tone.wav", NULL);
    g_autofree char *room = g_build_filename(directory, "高光.cutplay", NULL);
    g_autofree char *output = g_build_filename(directory, "合成-HLG.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "hlg.raw", NULL);
    CHECK(make_hlg_fixture(ffmpeg, sun, "760+floor(X/2)", &error));
    CHECK(make_hlg_fixture(ffmpeg, shade, "230+floor(X/4)", &error));
    g_autoptr(ErProject) project = er_project_new();
    project->hdr = TRUE;
    project->width = HDR_WIDTH;
    project->height = HDR_HEIGHT;
    project->fps = FPS;
    const char *paths[] = {sun, shade, audio, music};
    double starts[] = {0, 0.5, 0, 0.5};
    for (guint i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_autoptr(ErAsset) source = er_media_probe(paths[i], &error);
        CHECK(source);
        const ErAsset *asset = er_project_add_asset(project, source, &error);
        /* Put the second picture on the upper track to check opaque selection. */
        const ErTrack *track = i < 2 ? project->video_tracks->pdata[i] : project->audio_tracks->pdata[i - 2];
        CHECK(asset);
        if (i == 1) {
            const ErClip *overlap = er_project_place(project, asset->id, track->id, NULL, 0.3, &error);
            CHECK(overlap && er_project_trim(project, overlap->id, 0.3, 0.4, &error));
        }
        CHECK(er_project_place(project, asset->id, track->id, NULL, starts[i], &error));
    }
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened && reopened->hdr);
    g_autoptr(ErProject) copied = er_project_copy(reopened);
    CHECK(copied && copied->hdr);
    g_autoptr(ErMedia) media = er_media_new(reopened, &error);
    CHECK(media);
    int luma[4], width, height;
    const double times[] = {0.1, 0.6, 0.45, 0.35};
    for (guint i = 0; i < G_N_ELEMENTS(times); i++) {
        g_autoptr(GBytes) pixels = er_media_seek(media, times[i], HDR_WIDTH / 2, HDR_HEIGHT,
                                                &width, &height, &error);
        CHECK(pixels && width == HDR_WIDTH / 2 && height == HDR_HEIGHT / 2);
        const guint8 *data = g_bytes_get_data(pixels, NULL);
        luma[i] = data[((height / 2) * width + width * 3 / 4) * 4];
    }
    CHECK(luma[0] > luma[1] + 75 && luma[2] <= 2 && ABS(luma[1] - luma[3]) < 5);
    int snapshot_width, snapshot_height;
    g_autoptr(GBytes) snapshot = er_media_snapshot(reopened, 0.1, &snapshot_width, &snapshot_height, NULL, &error);
    g_autoptr(GBytes) reference = snapshot ?
        er_media_seek(media, 0.1, 640, 640, &width, &height, &error) : NULL;
    CHECK(snapshot && reference && snapshot_width == HDR_WIDTH && snapshot_height == HDR_HEIGHT &&
          snapshot_width == width && snapshot_height == height && g_bytes_equal(snapshot, reference));
    CHECK(er_media_play_to(media, 0.05, 0.25, HDR_WIDTH / 2, HDR_HEIGHT / 2, &error));
    gboolean saw_picture = FALSE, finished = FALSE;
    gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!finished && g_get_monotonic_time() < deadline) {
        double time;
        g_autoptr(GBytes) frame = er_media_playback_frame(media, &time, &width, &height, &finished);
        if (frame) {
            const guint8 *data = g_bytes_get_data(frame, NULL);
            saw_picture |= width == HDR_WIDTH / 2 && height == HDR_HEIGHT / 2 &&
                data[((height / 2) * width + width * 3 / 4) * 4] >= luma[0] - 4;
        }
        g_usleep(3000);
    }
    CHECK(saw_picture && finished);
    g_clear_pointer(&media, er_media_free);
    g_autofree char *wav = g_build_filename(directory, "高光-音频.wav", NULL);
    CHECK(er_media_export_as(reopened, wav, ER_EXPORT_WAV, &error));
    CHECK(verify_mix(ffmpeg, wav, raw));
    g_unlink(wav);
    g_unlink(raw);

    const ErExportOptions reframe = {.format = ER_EXPORT_HEVC, .height = 44};
    CHECK(!er_media_export_with_options(reopened, output, &reframe, NULL, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
    g_clear_error(&error);

    CHECK(g_file_set_contents(output, "original output", -1, &error));
    /* Even a H.264 request should follow the Swift HDR route to Main10. */
    if (er_media_export_as(reopened, output, ER_EXPORT_H264, &error)) {
        CHECK(er_media_hdr_export_supported());
        CHECK(verify_hdr_output(ffmpeg, output, raw));
        const ErExportOptions web = {.format = ER_EXPORT_HEVC, .quality = ER_EXPORT_WEB,
                                     .include_audio = TRUE};
        CHECK(er_media_export_with_options(reopened, output, &web, NULL, &error));
        CHECK(verify_hdr_output(ffmpeg, output, raw));
        const ErAsset *picture_source = reopened->assets->pdata[0];
        CHECK(verify_cancellation(reopened, directory, output, picture_source, &web));
        g_unlink(raw);
    } else {
        CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
        g_clear_error(&error);
        g_autofree char *original = NULL;
        CHECK(g_file_get_contents(output, &original, NULL, &error));
        CHECK(g_str_equal(original, "original output"));
        g_print("HLG preview works. The destination was preserved without a usable Main10 encoder.\n");
    }
    const ErAsset *sdr = copied->assets->pdata[2];
    const ErTrack *picture = copied->video_tracks->pdata[0];
    CHECK(er_project_place(copied, sdr->id, picture->id, NULL, 1.1, &error));
    /* This small SDR source differs from the fixed sequence canvas. */
    CHECK(!er_media_new(copied, &error) && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
    g_clear_error(&error);
    const ErClip *clip = reopened->clips->pdata[0];
    for (guint i = 0; i < reopened->clips->len; i++) {
        const ErClip *item = reopened->clips->pdata[i];
        if (er_project_track(reopened, item->track_id)->kind == ER_VIDEO) {
            clip = item;
            break;
        }
    }
    CHECK(er_project_set_fade(reopened, clip->id, 0.1, 0, ER_FADE_LINEAR, ER_FADE_LINEAR, &error));
#ifdef G_OS_WIN32
    g_autoptr(ErMedia) faded = er_media_new(reopened, &error);
    CHECK(faded);
    int faded_width, faded_height;
    g_autoptr(GBytes) faded_frame = er_media_seek(faded, 0.05, HDR_WIDTH, HDR_HEIGHT,
                                                &faded_width, &faded_height, &error);
    CHECK(faded_frame);
#else
    CHECK(!er_media_new(reopened, &error) && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
#endif
    g_unlink(sun);
    g_unlink(shade);
    g_unlink(room);
    g_unlink(output);
    return TRUE;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        g_printerr("Usage: %s <ffmpeg>\n", argv[0]);
        return 2;
    }
    g_setenv("SDL_AUDIODRIVER", "dummy", TRUE);
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-export-formats-XXXXXX", &error);
    if (!directory) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (!export_formats(argv[1], directory) || !verify_reframe(argv[1], directory) ||
        !verify_hdr(argv[1], directory)) {
        g_printerr("Export fixtures retained in %s\n", directory);
        return 1;
    }
    const char *files[] = {"red.mp4", "tone.wav", "画面.mp4", "无声画面.mp4", "混音.wav", "mix.pcm",
                           "framing.mp4", "framed.mp4", "framed.rgb"};
    for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
        g_autofree char *path = g_build_filename(directory, files[i], NULL);
        g_unlink(path);
    }
    g_rmdir(directory);
    return 0;
}
