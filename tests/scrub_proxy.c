#include "media.h"
#include "scrub_proxy.h"
#include "clip_time.h"
#include "clip_transform.h"

#include <glib/gstdio.h>
#include <libavformat/avformat.h>
#include <math.h>
#include <string.h>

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

typedef struct {
    const char *directory;
    GCancellable *cancellable;
    gboolean saw_partial;
} ExportMonitor;

static gpointer cancel_when_writing(gpointer data)
{
    ExportMonitor *monitor = data;
    gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < deadline) {
        g_autoptr(GDir) dir = g_dir_open(monitor->directory, 0, NULL);
        const char *name;
        while (dir && (name = g_dir_read_name(dir))) {
            if (g_str_has_prefix(name, ".editroom-scrub-")) {
                monitor->saw_partial = TRUE;
                g_cancellable_cancel(monitor->cancellable);
                return NULL;
            }
        }
        g_usleep(1000);
    }
    return NULL;
}

static gboolean verify_cancellation(const char *source, const char *directory, const char *sentinel)
{
    g_autoptr(GError) error = NULL;
    CHECK(g_file_set_contents(sentinel, "previous file", -1, &error));
    g_autoptr(GCancellable) cancellable = g_cancellable_new();
    ExportMonitor monitor = {directory, cancellable, FALSE};
    GThread *thread = g_thread_new("cancel-proxy", cancel_when_writing, &monitor);
    gboolean result = er_scrub_proxy_generate(source, sentinel, cancellable, &error);
    g_thread_join(thread);
    CHECK(monitor.saw_partial && !result && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&error);
    g_autofree char *prior = NULL;
    CHECK(g_file_get_contents(sentinel, &prior, NULL, &error) && g_str_equal(prior, "previous file"));
    g_autoptr(GDir) dir = g_dir_open(directory, 0, &error);
    CHECK(dir);
    const char *name;
    while ((name = g_dir_read_name(dir)))
        CHECK(!g_str_has_prefix(name, ".editroom-scrub-"));
    return TRUE;
}

static gboolean verify_unsupported(const char *source, const char *sentinel)
{
    g_autoptr(GError) error = NULL;
    CHECK(!er_scrub_proxy_generate(source, sentinel, NULL, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
    g_clear_error(&error);
    g_autofree char *prior = NULL;
    CHECK(g_file_get_contents(sentinel, &prior, NULL, &error) && g_str_equal(prior, "previous file"));
    return TRUE;
}

static int compare_pts(gconstpointer a, gconstpointer b)
{
    const int64_t left = *(const int64_t *)a, right = *(const int64_t *)b;
    return (left > right) - (left < right);
}

static GArray *read_clock(const char *path, AVRational *time_base, int64_t *end)
{
    AVFormatContext *format = NULL;
    AVPacket *packet = av_packet_alloc();
    g_autoptr(GArray) clock = g_array_new(FALSE, FALSE, sizeof(int64_t));
    gboolean valid = FALSE;
    if (!packet || avformat_open_input(&format, path, NULL, NULL) < 0 ||
        avformat_find_stream_info(format, NULL) < 0)
        goto done;
    int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (index < 0)
        goto done;
    *time_base = format->streams[index]->time_base;
    *end = format->streams[index]->duration;
    int result;
    while ((result = av_read_frame(format, packet)) >= 0) {
        if (packet->stream_index == index) {
            if (packet->pts == AV_NOPTS_VALUE)
                goto done;
            g_array_append_val(clock, packet->pts);
        }
        av_packet_unref(packet);
    }
    g_array_sort(clock, compare_pts);
    valid = result == AVERROR_EOF && clock->len > 2;

done:
    av_packet_free(&packet);
    avformat_close_input(&format);
    return valid ? g_steal_pointer(&clock) : NULL;
}

static gboolean verify_clock(const char *source, const char *proxy, gboolean variable_source)
{
    g_autoptr(GError) error = NULL;
    AVRational source_base, proxy_base;
    int64_t source_end, proxy_end;
    g_autoptr(GArray) a = read_clock(source, &source_base, &source_end);
    g_autoptr(GArray) b = read_clock(proxy, &proxy_base, &proxy_end);
    CHECK(a && b && a->len == b->len && av_compare_ts(source_end, source_base, proxy_end, proxy_base) == 0);
    gboolean variable = FALSE;
    int64_t step = g_array_index(a, int64_t, 1) - g_array_index(a, int64_t, 0);
    for (guint i = 0; i < a->len; i++) {
        int64_t expected = g_array_index(a, int64_t, i);
        CHECK(av_compare_ts(expected, source_base, g_array_index(b, int64_t, i), proxy_base) == 0);
        if (i)
            variable |= expected - g_array_index(a, int64_t, i - 1) != step;
    }
    CHECK(variable == variable_source);
    g_print("Preserved all %u %s display timestamps and the end of the source.\n",
            a->len, variable ? "variable" : "constant-rate");
    return TRUE;
}

static gboolean verify_scrub(const char *source, const char *proxy, const char *invalid,
                             const int *frames, gsize positions, double timeline_fps)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErAsset) picture = er_media_probe(source, &error);
    CHECK(picture && picture->kind == ER_MEDIA_VIDEO && picture->has_audio);
    g_autoptr(ErAsset) alternate = er_media_probe(proxy, &error);
    CHECK(alternate && alternate->width == 832 && alternate->height == 468 && !alternate->has_audio);
    CHECK(fabs(alternate->duration - picture->duration) < 1e-7);
    g_autoptr(ErProject) project = er_project_new();
    project->width = 1280;
    project->height = 720;
    project->fps = timeline_fps > 0 ? timeline_fps : picture->fps;
    const ErAsset *asset = er_project_add_asset(project, picture, &error);
    const ErTrack *video = project->video_tracks->pdata[0];
    const ErTrack *audio = project->audio_tracks->pdata[0];
    CHECK(asset && er_project_place(project, asset->id, video->id, audio->id, 0, &error));
    g_autoptr(GHashTable) paths = g_hash_table_new(g_str_hash, g_str_equal);
    g_hash_table_insert(paths, asset->id, (gpointer)proxy);
    g_autoptr(ErMedia) original = er_media_new(project, &error);
    CHECK(original);
    g_autoptr(ErMedia) scrub = er_media_new_scrub(project, paths, &error);
    CHECK(scrub && er_media_uses_proxies(scrub));
    g_hash_table_replace(paths, asset->id, (gpointer)invalid);
    g_autoptr(ErMedia) fallback = er_media_new_scrub(project, paths, &error);
    CHECK(fallback && !er_media_uses_proxies(fallback));
    gint64 original_time = 0, scrub_time = 0;
    for (gsize i = 0; i < positions; i++) {
        double time = frames[i] / project->fps;
        int width, height;
        gint64 start = g_get_monotonic_time();
        g_autoptr(GBytes) exact = er_media_seek(original, time, 320, 180, &width, &height, &error);
        original_time += g_get_monotonic_time() - start;
        CHECK(exact && width == 320 && height == 180);
        start = g_get_monotonic_time();
        g_autoptr(GBytes) fast = er_media_seek(scrub, time, 320, 180, &width, &height, &error);
        scrub_time += g_get_monotonic_time() - start;
        CHECK(fast && width == 320 && height == 180);
        g_autoptr(GBytes) backed = er_media_seek(fallback, time, 320, 180, &width, &height, &error);
        CHECK(backed && g_bytes_equal(backed, exact));
        const guint8 *a = g_bytes_get_data(exact, NULL), *b = g_bytes_get_data(fast, NULL);
        gsize pixel = (width * (height / 2) + width / 2) * 4;
        for (int channel = 0; channel < 3; channel++) {
            if (ABS(a[pixel + channel] - b[pixel + channel]) > 5)
                g_printerr("Frame %d at %.6g fps: original %u, proxy %u.\n",
                           frames[i], project->fps, a[pixel + channel], b[pixel + channel]);
            CHECK(ABS(a[pixel + channel] - b[pixel + channel]) <= 5);
        }
    }
    g_print("Source and proxy aligned at %zu non-monotonic timeline positions (%.6g fps). "
            "Seek time %.1f ms original, %.1f ms proxy.\n",
            positions, project->fps, original_time / 1000.0, scrub_time / 1000.0);
    return TRUE;
}

static const guint8 *center_pixel(GBytes *bytes, int width, int height)
{
    const guint8 *pixels = g_bytes_get_data(bytes, NULL);
    return pixels + (width * (height / 2) + width / 2) * 4;
}

static void playback_notify(gpointer queue, gboolean frame_ready)
{
    g_async_queue_push(queue, GINT_TO_POINTER(frame_ready ? 1 : 2));
}

static gboolean verify_playback(ErMedia *playing, ErMedia *reference, double fps, GAsyncQueue *wake)
{
    enum { START = 4, END = 20, WIDTH = 160, HEIGHT = 90 };
    g_autoptr(GError) error = NULL;
    guint8 expected[END - START][3];
    for (int frame = START; frame < END; frame++) {
        int width, height;
        g_autoptr(GBytes) picture = er_media_seek(reference, frame / fps, WIDTH, HEIGHT, &width, &height, &error);
        CHECK(picture && width == WIDTH && height == HEIGHT);
        memcpy(expected[frame - START], center_pixel(picture, width, height), 3);
    }

    gint64 started = g_get_monotonic_time();
    if (wake) {
        CHECK(er_media_play_to_notify(playing, START / fps, END / fps, WIDTH, HEIGHT,
                                       playback_notify, wake, &error));
    } else {
        CHECK(er_media_play_to(playing, START / fps, END / fps, WIDTH, HEIGHT, &error));
    }
    gint64 deadline = started + 5 * G_USEC_PER_SEC;
    gboolean finished = FALSE;
    int previous = START - 1, shown = 0, frame_wakes = 0;
    int buffered = 0;
    if (wake) {
        /* The owner can be busy when two successive frames are delivered. */
        for (; buffered < 2; buffered++)
            CHECK(GPOINTER_TO_INT(g_async_queue_timeout_pop(wake, G_USEC_PER_SEC)) == 1);
        frame_wakes = buffered;
    } else {
        g_usleep(70000);
    }
    while (!finished && g_get_monotonic_time() < deadline) {
        gboolean must_have_frame = buffered > 0;
        if (must_have_frame) {
            buffered--;
        } else if (wake) {
            gint64 end_at = er_media_playback_deadline(playing);
            gint64 wait_until = end_at ? MIN(end_at, deadline) : deadline;
            gint64 remaining = wait_until - g_get_monotonic_time();
            gpointer notification = remaining > 0 ? g_async_queue_timeout_pop(wake, remaining)
                                                   : g_async_queue_try_pop(wake);
            if (GPOINTER_TO_INT(notification) == 2)
                CHECK(er_media_playback_deadline(playing) > 0);
            else if (notification)
                frame_wakes++;
        }
        double time;
        int width, height;
        g_autoptr(GBytes) picture = er_media_playback_frame(playing, &time, &width, &height, &finished);
        CHECK(!must_have_frame || picture);
        if (picture) {
            int frame = (int)lround(time * fps);
            CHECK(frame > previous && frame < END && fabs(time * fps - frame) < 1e-6);
            CHECK(width == WIDTH && height == HEIGHT);
            const guint8 *pixel = center_pixel(picture, width, height);
            for (int i = 0; i < 3; i++)
                CHECK(ABS(pixel[i] - expected[frame - START][i]) <= 5);
            previous = frame;
            shown++;
        }
        if (!wake)
            g_usleep(2000);
    }
    double elapsed = (g_get_monotonic_time() - started) / (double)G_USEC_PER_SEC;
    CHECK(finished && shown >= 3 && previous >= END - 3);
    CHECK(elapsed + 1 / fps >= (END - START) / fps);
    er_media_stop(playing);
    int width, height;
    g_autoptr(GBytes) after = er_media_seek(playing, (END + 2) / fps, 2 * WIDTH, 2 * HEIGHT,
                                          &width, &height, &error);
    CHECK(after && width == 2 * WIDTH && height == 2 * HEIGHT);
    if (wake) {
        CHECK(frame_wakes > 0 && er_media_playback_deadline(playing) == 0);
        while (g_async_queue_try_pop(wake)) {}
        CHECK(er_media_play_to_notify(playing, 0, INFINITY, WIDTH, HEIGHT, playback_notify, wake, &error));
        CHECK(GPOINTER_TO_INT(g_async_queue_timeout_pop(wake, 2 * G_USEC_PER_SEC)) == 1);
        er_media_stop(playing);
        int pending = g_async_queue_length(wake);
        g_usleep(80000);
        CHECK(g_async_queue_length(wake) == pending && er_media_playback_deadline(playing) == 0);
    }
    g_print("%s playback returned %d correct frame timestamps and reached the range end in %.3f s.\n",
            er_media_uses_proxies(playing) ? "Proxy" : "Original", shown, elapsed);
    return TRUE;
}

static gboolean verify_retimed_scrub(const char *source, const char *proxy, const char *invalid)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErAsset) picture = er_media_probe(source, &error);
    CHECK(picture && picture->has_audio);
    g_autoptr(ErProject) project = er_project_new();
    project->width = 1280;
    project->height = 720;
    project->fps = picture->fps;
    const ErAsset *asset = er_project_add_asset(project, picture, &error);
    CHECK(asset);
    const ErTrack *video = project->video_tracks->pdata[0], *audio = project->audio_tracks->pdata[0];
    const ErClip *clip = er_project_place(project, asset->id, video->id, audio->id, 0, &error);
    CHECK(clip);
    ErClipTransform transform = er_clip_transform_default();
    transform.scale = 0.5;
    CHECK(er_project_set_transform(project, clip->id, &transform, &error));
    g_autoptr(GHashTable) paths = g_hash_table_new(g_str_hash, g_str_equal);
    g_hash_table_insert(paths, asset->id, (gpointer)proxy);

    const double speeds[] = {1.25, 0.5};
    const int frames[] = {0, 27, 3, 54, 12, 42, 1};
    for (guint speed = 0; speed < G_N_ELEMENTS(speeds); speed++) {
        CHECK(er_project_set_speed(project, clip->id, speeds[speed], &error));
        g_autoptr(GAsyncQueue) wake = speed == 0 ? g_async_queue_new() : NULL;
        g_autoptr(ErMedia) original = er_media_new(project, &error);
        CHECK(original && !er_media_uses_proxies(original));
        g_autoptr(ErMedia) preview = er_media_new_preview(project, paths, &error);
        CHECK(preview && er_media_uses_proxies(preview));
        for (guint i = 0; i < G_N_ELEMENTS(frames); i++) {
            double time = frames[i] / project->fps;
            int width, height;
            g_autoptr(GBytes) a = er_media_seek(original, time, 320, 180, &width, &height, &error);
            CHECK(a && width == 320 && height == 180);
            g_autoptr(GBytes) b = er_media_seek(preview, time, 320, 180, &width, &height, &error);
            CHECK(b && width == 320 && height == 180);
            const guint8 *first = center_pixel(a, width, height), *second = center_pixel(b, width, height);
            for (int c = 0; c < 3; c++)
                CHECK(ABS(first[c] - second[c]) <= 5);
        }
        if (speed == 0) {
            g_autoptr(ErMedia) expected = er_media_new(project, &error);
            CHECK(expected && verify_playback(original, expected, project->fps, NULL));
            CHECK(verify_playback(preview, expected, project->fps, wake));
        }
    }

    g_hash_table_replace(paths, asset->id, (gpointer)invalid);
    g_autoptr(ErMedia) fallback = er_media_new_preview(project, paths, &error);
    CHECK(fallback && !er_media_uses_proxies(fallback));
    g_hash_table_replace(paths, asset->id, (gpointer)proxy);
    CHECK(er_project_reverse_clip(project, clip->id, &error));
    g_autoptr(ErMedia) reversed = er_media_new_preview(project, paths, &error);
    CHECK(reversed && !er_media_uses_proxies(reversed));
    CHECK(er_project_reverse_clip(project, clip->id, &error));
    double points[] = {0.0, 0.2, 0.8, 1.0};
    CHECK(er_project_set_ramp(project, clip->id, 2.0, points, 1.0, 1.0, &error));
    g_autoptr(ErMedia) ramp = er_media_new_preview(project, paths, &error);
    CHECK(ramp && !er_media_uses_proxies(ramp));
    return TRUE;
}

static gboolean scrub_proxy(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *source = g_build_filename(directory, "原始-4K.mp4", NULL);
    g_autofree char *proxy = g_build_filename(directory, "代理.mp4", NULL);
    g_autofree char *sentinel = g_build_filename(directory, "原有.mp4", NULL);
    g_autofree char *vfr = g_build_filename(directory, "vfr.mp4", NULL);
    g_autofree char *vfr_proxy = g_build_filename(directory, "vfr-proxy.mp4", NULL);
    g_autofree char *vfr_copy = g_build_filename(directory, "other-source.mp4", NULL);
    g_autofree char *jitter = g_build_filename(directory, "irregular-subframes.mp4", NULL);
    g_autofree char *jitter_proxy = g_build_filename(directory, "irregular-subframes-proxy.mp4", NULL);
    g_autofree char *collision = g_build_filename(directory, "incompatible-clock.mp4", NULL);
    g_autofree char *avi = g_build_filename(directory, "constant-rate.avi", NULL);
    g_autofree char *avi_proxy = g_build_filename(directory, "constant-rate-proxy.mp4", NULL);
    g_autofree char *rotated = g_build_filename(directory, "rotated.mp4", NULL);
    g_autofree char *anamorphic = g_build_filename(directory, "anamorphic.mp4", NULL);
    g_autofree char *hdr = g_build_filename(directory, "hlg.mov", NULL);
    const char *const make_4k[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "nullsrc=s=64x36:r=30000/1001:d=3,format=yuv420p,geq=lum='28+9*mod(N,22)':cb=109:cr=145,"
        "scale=3840:2160:flags=neighbor", "-f", "lavfi", "-i", "sine=r=48000:d=3",
        "-c:v", "mpeg4", "-g", "120", "-bf", "2", "-sc_threshold", "1000000", "-q:v", "3",
        "-threads", "4", "-c:a", "aac", "-colorspace", "bt709", "-color_trc", "bt709",
        "-color_primaries", "bt709", "-color_range", "tv", "-movflags", "+write_colr", source, NULL};
    const char *const make_vfr[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "nullsrc=s=64x36:r=30000/1001:d=2.2,format=yuv420p,geq=lum='28+9*mod(N,22)':cb=109:cr=145,"
        "setpts=N+floor(N/3)+2*floor(N/7),scale=1280:720:flags=neighbor",
        "-f", "lavfi", "-i", "sine=r=48000:d=3.8", "-fps_mode", "passthrough", "-c:v", "mpeg4", "-g", "120",
        "-bf", "2", "-sc_threshold", "1000000", "-q:v", "3", "-threads", "4", "-c:a", "aac",
        "-colorspace", "bt709", "-color_trc", "bt709", "-color_primaries", "bt709", "-color_range", "tv",
        "-movflags", "+write_colr", vfr, NULL};
    const char *const make_collision[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "testsrc2=s=320x180:r=30:d=1.2,settb=1/30000,setpts=floor(N/2)*2000+mod(N\\,2)*100",
        "-enc_time_base:v", "1:30000", "-fps_mode", "passthrough", "-c:v", "mpeg4", "-bf", "0", collision, NULL};
    const char *const make_jitter[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "nullsrc=s=64x36:r=30:d=1.8,format=yuv420p,geq=lum='28+9*mod(N,22)':cb=109:cr=145,"
        "settb=1/30000,setpts=N*1000+mod(N\\,7)*53,scale=1280:720:flags=neighbor",
        "-f", "lavfi", "-i", "sine=r=48000:d=2", "-fps_mode", "passthrough", "-enc_time_base:v", "1:30000",
        "-c:v", "mpeg4", "-g", "120", "-bf", "2", "-sc_threshold", "1000000", "-q:v", "3", "-threads", "4",
        "-c:a", "aac", "-colorspace", "bt709", "-color_trc", "bt709", "-color_primaries", "bt709",
        "-color_range", "tv", "-movflags", "+write_colr", jitter, NULL};
    const char *const make_avi[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "testsrc2=s=320x180:r=30000/1001:d=0.6", "-c:v", "mpeg4", "-bf", "0", avi, NULL};
    const char *const make_rotated[] = {ffmpeg, "-nostdin", "-v", "error", "-y",
        "-display_rotation:v:0", "90", "-i", source, "-c", "copy", rotated, NULL};
    const char *const make_anamorphic[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "testsrc2=s=160x90:r=30:d=0.5", "-vf", "setsar=4/3", "-c:v", "mpeg4", anamorphic, NULL};
    const char *const make_hdr[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "nullsrc=s=160x90:r=30:d=0.5,format=yuv422p10le,geq=lum='100+3*X+mod(Y,4)':cb=512:cr=512",
        "-c:v", "prores_ks", "-profile:v", "2", "-pix_fmt", "yuv422p10le", "-colorspace", "bt2020nc",
        "-color_primaries", "bt2020", "-color_trc", "arib-std-b67", "-movflags", "+write_colr", hdr, NULL};
    CHECK(ffmpeg_run(make_4k, &error) && ffmpeg_run(make_vfr, &error) && ffmpeg_run(make_jitter, &error) &&
          ffmpeg_run(make_collision, &error) &&
          ffmpeg_run(make_avi, &error) && ffmpeg_run(make_rotated, &error) &&
          ffmpeg_run(make_anamorphic, &error) && ffmpeg_run(make_hdr, &error));
    CHECK(!er_scrub_proxy_generate(source, source, NULL, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT));
    g_clear_error(&error);
    gint64 start = g_get_monotonic_time();
    CHECK(er_scrub_proxy_generate(source, proxy, NULL, &error));
    g_print("Generated 4K source proxy in %.1f ms.\n", (g_get_monotonic_time() - start) / 1000.0);
    CHECK(er_scrub_proxy_is_compatible(source, proxy, NULL, &error));
    CHECK(verify_cancellation(source, directory, sentinel));
    const int cfr_frames[] = {0, 17, 61, 32, 87, 43, 4, 76};
    CHECK(verify_scrub(source, proxy, sentinel, cfr_frames, G_N_ELEMENTS(cfr_frames), 0));
    CHECK(er_scrub_proxy_generate(vfr, vfr_proxy, NULL, &error));
    CHECK(er_scrub_proxy_is_compatible(vfr, vfr_proxy, NULL, &error));
    CHECK(verify_clock(vfr, vfr_proxy, TRUE));
    const int vfr_frames[] = {0, 2, 3, 4, 5, 11, 10, 17, 16, 11, 27, 26, 44, 42, 13, 105, 65, 63, 78, 72, 83};
    CHECK(verify_scrub(vfr, vfr_proxy, sentinel, vfr_frames, G_N_ELEMENTS(vfr_frames), 0));
    CHECK(verify_scrub(vfr, vfr_proxy, sentinel, vfr_frames, G_N_ELEMENTS(vfr_frames), 24));
    CHECK(verify_retimed_scrub(vfr, vfr_proxy, sentinel));
    CHECK(er_scrub_proxy_generate(jitter, jitter_proxy, NULL, &error));
    CHECK(verify_clock(jitter, jitter_proxy, TRUE));
    const int jitter_frames[] = {0, 2, 7, 6, 18, 4, 22, 16, 38, 26, 46, 29, 54, 35};
    CHECK(verify_scrub(jitter, jitter_proxy, sentinel, jitter_frames, G_N_ELEMENTS(jitter_frames), 30));
    g_autoptr(GFile) vfr_file = g_file_new_for_path(vfr);
    g_autoptr(GFile) copy_file = g_file_new_for_path(vfr_copy);
    CHECK(g_file_copy(vfr_file, copy_file, G_FILE_COPY_NONE, NULL, NULL, NULL, &error));
    CHECK(!er_scrub_proxy_is_compatible(vfr_copy, vfr_proxy, NULL, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
    g_clear_error(&error);
    CHECK(er_scrub_proxy_generate(avi, avi_proxy, NULL, &error));
    CHECK(er_scrub_proxy_is_compatible(avi, avi_proxy, NULL, &error));
    CHECK(verify_clock(avi, avi_proxy, FALSE));
    CHECK(verify_unsupported(collision, sentinel) && verify_unsupported(rotated, sentinel) &&
          verify_unsupported(anamorphic, sentinel) && verify_unsupported(hdr, sentinel));
    CHECK(!er_scrub_proxy_is_compatible(source, sentinel, NULL, &error));
    g_clear_error(&error);
    const char *files[] = {source, proxy, sentinel, vfr, vfr_proxy, vfr_copy, jitter, jitter_proxy, collision,
                           avi, avi_proxy, rotated, anamorphic, hdr};
    for (guint i = 0; i < G_N_ELEMENTS(files); i++)
        g_unlink(files[i]);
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
    g_autofree char *directory = g_dir_make_tmp("editroom-scrub-proxy-XXXXXX", &error);
    if (!directory) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (!scrub_proxy(argv[1], directory)) {
        g_printerr("Scrub fixtures retained in %s\n", directory);
        return 1;
    }
    g_rmdir(directory);
    return 0;
}

