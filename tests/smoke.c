#include "media.h"
#include "project.h"

#include <glib/gstdio.h>
#include <libavformat/avformat.h>
#include <math.h>

enum { WIDTH = 160, HEIGHT = 90, FPS = 30, SAMPLE_RATE = 48000 };

#define CHECK(condition) do { \
    if (!(condition)) { \
        g_printerr("%s:%d: %s%s%s\n", G_STRFUNC, __LINE__, #condition, \
                   error ? ": " : "", error ? error->message : ""); \
        return FALSE; \
    } \
} while (0)

static gboolean run_ffmpeg(const char *const command[], GError **error)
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

static gboolean generate_fixture(const char *ffmpeg, const char *path, gboolean upper, GError **error)
{
    const char *video = upper
        ? "color=c=green:s=160x90:r=30:d=3,drawbox=c=blue:t=fill:enable=gte(t\\,1)"
        : "color=c=red:s=160x90:r=30:d=3";
    const char *audio = upper
        ? "aevalsrc=0.20*sin(2*PI*880*t)*gte(t\\,1)*lt(t\\,2):s=48000:d=3"
        : "aevalsrc=0.20*sin(2*PI*440*t)*gte(t\\,0.5)*lt(t\\,2.25):s=48000:d=3";
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", video, "-f", "lavfi", "-i", audio,
        "-c:v", "mpeg4", "-q:v", "1", "-g", "90", "-sc_threshold", "0", "-pix_fmt", "yuv420p", "-c:a", "aac",
        "-t", "3", path, NULL
    };
    return run_ffmpeg(command, error);
}

static const ErClip *clip_starting_at(const ErProject *project, const ErTrack *track, double start)
{
    for (guint index = 0; index < project->clips->len; ++index) {
        const ErClip *clip = g_ptr_array_index(project->clips, index);
        if (g_str_equal(clip->track_id, track->id) && fabs(clip->start - start) < 1e-6)
            return clip;
    }
    return NULL;
}

static gboolean check_pair(const ErProject *project, guint lane, double start,
                            double duration, double source_start)
{
    g_autoptr(GError) error = NULL;
    const ErClip *video = clip_starting_at(project, g_ptr_array_index(project->video_tracks, lane), start);
    const ErClip *audio = clip_starting_at(project, g_ptr_array_index(project->audio_tracks, lane), start);
    CHECK(video && audio);
    CHECK(video->linked_id && g_strcmp0(video->linked_id, audio->linked_id) == 0);
    CHECK(g_str_equal(video->asset_id, audio->asset_id));
    CHECK(fabs(video->duration - duration) < 1e-6 && fabs(audio->duration - duration) < 1e-6);
    CHECK(fabs(video->source_start - source_start) < 1e-6 && fabs(audio->source_start - source_start) < 1e-6);
    return TRUE;
}

static gboolean check_preview(const ErProject *project)
{
    static const struct { int frame, channel; } samples[] = {
        {0, 0}, {29, 0}, {30, 2}, {59, 2}, {60, 0}, {74, 0}, {30, 2}, {0, 0},
    };
    g_autoptr(GError) error = NULL;
    ErMedia *media = er_media_new(project, &error);
    CHECK(media);
    gboolean success = TRUE;
    for (guint index = 0; index < G_N_ELEMENTS(samples); ++index) {
        int width, height;
        g_autoptr(GBytes) image = er_media_seek(media, (double)samples[index].frame / FPS,
                                               WIDTH, HEIGHT, &width, &height, &error);
        gsize size;
        const guint8 *rgba = image ? g_bytes_get_data(image, &size) : NULL;
        if (!rgba || width != WIDTH || height != HEIGHT || size != WIDTH * HEIGHT * 4) {
            g_printerr("Preview frame %d: %s\n", samples[index].frame,
                       error ? error->message : "unexpected image dimensions");
            success = FALSE;
            break;
        }
        const guint8 *pixel = rgba + ((height / 2) * width + width / 2) * 4;
        int channel = samples[index].channel;
        if (pixel[channel] < 190 || pixel[1] > 50 || pixel[2 - channel] > 50 || pixel[3] < 250) {
            g_printerr("Preview frame %d: unexpected RGBA (%u, %u, %u, %u)\n",
                       samples[index].frame, pixel[0], pixel[1], pixel[2], pixel[3]);
            success = FALSE;
            break;
        }
    }
    er_media_free(media);
    return success;
}

static gboolean check_play_range(const ErProject *project)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErMedia) media = er_media_new(project, &error);
    CHECK(media && er_media_play_to(media, 1.0, 1.5, WIDTH, HEIGHT, &error));
    gboolean finished = FALSE;
    guint received = 0;
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!finished && g_get_monotonic_time() < deadline) {
        double time;
        int width, height;
        g_autoptr(GBytes) picture = er_media_playback_frame(media, &time, &width, &height, &finished);
        if (picture) {
            CHECK(time >= 1.0 - 1e-6 && time < 1.5);
            received++;
        }
        g_usleep(5000);
    }
    CHECK(finished && received > 0);
    er_media_stop(media);
    int width, height;
    g_autoptr(GBytes) picture = er_media_seek(media, 2.25, WIDTH, HEIGHT, &width, &height, &error);
    CHECK(picture && width == WIDTH && height == HEIGHT);
    const guint8 *rgba = g_bytes_get_data(picture, NULL);
    CHECK(rgba[0] > 190 && rgba[2] < 50);
    return TRUE;
}

static gboolean check_overwrite(const ErProject *project, const char *asset_id)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) copy = er_project_copy(project);
    const ErTrack *video = g_ptr_array_index(copy->video_tracks, 0);
    const ErTrack *audio = g_ptr_array_index(copy->audio_tracks, 0);
    const ErClip *placed = er_project_place(copy, asset_id, video->id, audio->id, 1, &error);
    CHECK(placed && copy->clips->len == 6);
    CHECK(check_pair(copy, 0, 0, 1, 0));
    CHECK(check_pair(copy, 0, 1, 3, 0));
    CHECK(clip_starting_at(copy, video, 1.5) == NULL);
    CHECK(er_project_remove(copy, placed->id, &error));
    CHECK(copy->clips->len == 4);
    CHECK(check_pair(copy, 0, 0, 1, 0));
    CHECK(check_pair(copy, 1, 1, 1, 1));
    return TRUE;
}

static gboolean check_mp4_streams(const char *path, int frames)
{
    g_autoptr(GError) error = NULL;
    AVFormatContext *format = NULL;
    CHECK(avformat_open_input(&format, path, NULL, NULL) == 0);
    int stream_info = avformat_find_stream_info(format, NULL);
    int video = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    int audio = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    gboolean expected = stream_info >= 0 && video >= 0 && audio >= 0 && format->nb_streams == 2;
    if (expected) {
        const AVStream *v = format->streams[video];
        const AVStream *a = format->streams[audio];
        expected = v->codecpar->codec_id == AV_CODEC_ID_H264 && a->codecpar->codec_id == AV_CODEC_ID_AAC
            && v->codecpar->width == WIDTH && v->codecpar->height == HEIGHT
            && fabs(av_q2d(v->avg_frame_rate) - FPS) < 1e-6
            && v->nb_frames == frames
            && fabs((double)format->duration / AV_TIME_BASE - (double)frames / FPS) < 0.035;
    }
    avformat_close_input(&format);
    CHECK(expected);
    return TRUE;
}

static gboolean check_mp4_picture(const char *ffmpeg, const char *mp4, const char *raw,
                                  guint first_frame, guint frame_count)
{
    g_autoptr(GError) error = NULL;
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-i", mp4,
        "-map", "0:v:0", "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL
    };
    CHECK(run_ffmpeg(command, &error));
    g_autofree char *contents = NULL;
    gsize size;
    gsize frame_size = WIDTH * HEIGHT * 3;
    CHECK(g_file_get_contents(raw, &contents, &size, &error));
    CHECK(size == frame_count * frame_size);
    for (guint frame = 0; frame < frame_count; ++frame) {
        guint timeline_frame = first_frame + frame;
        int channel = timeline_frame >= 30 && timeline_frame < 60 ? 2 : 0;
        const guint8 *pixel = (guint8 *)contents + frame_size * frame + ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 3;
        if (pixel[channel] < 190 || pixel[1] > 50 || pixel[2 - channel] > 50) {
            g_printerr("Export frame %u: unexpected RGB (%u, %u, %u)\n",
                       frame, pixel[0], pixel[1], pixel[2]);
            return FALSE;
        }
    }
    return TRUE;
}

static double tone_amplitude(const guint8 *pcm, double start, double frequency)
{
    // Over 50 ms, both test tones complete whole cycles, so one tone does not count as the other.
    const int count = SAMPLE_RATE / 20;
    const guint8 *window = pcm + 2 * (gsize)lround(start * SAMPLE_RATE);
    double real = 0.0, imaginary = 0.0;
    for (int index = 0; index < count; ++index) {
        int raw = window[2 * index] | (window[2 * index + 1] << 8);
        double sample = (raw < 32768 ? raw : raw - 65536) / 32768.0;
        double phase = 2 * G_PI * frequency * index / SAMPLE_RATE;
        real += sample * cos(phase);
        imaginary += sample * sin(phase);
    }
    return 2 * hypot(real, imaginary) / count;
}

static gboolean check_mp4_sound(const char *ffmpeg, const char *mp4, const char *raw)
{
    static const struct { double start; gboolean lower, upper; } samples[] = {
        {0.40, FALSE, FALSE}, {0.55, TRUE, FALSE}, {0.94, TRUE, FALSE}, {1.01, TRUE, TRUE},
        {1.44, TRUE, TRUE}, {1.51, TRUE, TRUE}, {1.94, TRUE, TRUE}, {2.01, TRUE, FALSE},
        {2.32, FALSE, FALSE},
    };
    g_autoptr(GError) error = NULL;
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-i", mp4,
        "-map", "0:a:0", "-ac", "1", "-ar", "48000", "-c:a", "pcm_s16le", "-f", "s16le", raw, NULL
    };
    CHECK(run_ffmpeg(command, &error));
    g_autofree char *contents = NULL;
    gsize size;
    CHECK(g_file_get_contents(raw, &contents, &size, &error));
    CHECK(size / 2 >= (gsize)(2.48 * SAMPLE_RATE) && size / 2 <= (gsize)(2.54 * SAMPLE_RATE));
    for (guint index = 0; index < G_N_ELEMENTS(samples); ++index) {
        double start = samples[index].start;
        double lower = tone_amplitude((guint8 *)contents, start, 440.0);
        double upper = tone_amplitude((guint8 *)contents, start, 880.0);
        if ((samples[index].lower ? lower < 0.035 : lower > 0.015) ||
            (samples[index].upper ? upper < 0.035 : upper > 0.015)) {
            g_printerr("Export audio at %.2f s: 440 Hz %.4f, 880 Hz %.4f\n", start, lower, upper);
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean make_cross_platform_document(const char *room, const char *cutplay)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonParser) parser = json_parser_new();
    CHECK(json_parser_load_from_file(parser, room, &error));
    JsonNode *root = json_parser_get_root(parser);
    CHECK(JSON_NODE_HOLDS_OBJECT(root));
    JsonObject *document = json_node_get_object(root);
    CHECK(json_object_get_int_member(document, "version") == 1);
    JsonObject *project = json_object_get_object_member(document, "project");
    CHECK(project);
    JsonArray *assets = json_object_get_array_member(project, "assets");
    CHECK(assets && json_array_get_length(assets) == 2);
    for (guint index = 0; index < json_array_get_length(assets); ++index) {
        JsonObject *asset = json_array_get_object_element(assets, index);
        const char *relative = json_object_get_string_member(asset, "relativePath");
        CHECK(relative && g_str_has_prefix(relative, "素材/"));
        g_autofree char *mac_path = g_strconcat("/Volumes/Editroom/", relative, NULL);
        json_object_set_string_member(asset, "path", mac_path);
    }
    // A known Swift document field that is outside this phase's editor controls.
    json_object_set_string_member(project, "exportName", "首剪");
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, root);
    CHECK(json_generator_to_file(generator, cutplay, &error));
    return TRUE;
}

static gboolean smoke(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *original = g_build_filename(directory, "original", NULL);
    g_autofree char *moved = g_build_filename(directory, "moved", NULL);
    g_autofree char *source_dir = g_build_filename(original, "素材", NULL);
    g_autofree char *lower_path = g_build_filename(source_dir, "下层.mp4", NULL);
    g_autofree char *upper_path = g_build_filename(source_dir, "上层.mp4", NULL);
    g_autofree char *room = g_build_filename(original, "timeline.room", NULL);
    g_autofree char *moved_room = g_build_filename(moved, "timeline.room", NULL);
    g_autofree char *cutplay = g_build_filename(moved, "timeline.cutplay", NULL);
    g_autofree char *export_path = g_build_filename(moved, "timeline.mp4", NULL);
    g_autofree char *range_path = g_build_filename(moved, "range.mp4", NULL);
    g_autofree char *video_raw = g_build_filename(moved, "timeline.rgb", NULL);
    g_autofree char *audio_raw = g_build_filename(moved, "timeline.pcm", NULL);
    CHECK(g_mkdir_with_parents(source_dir, 0700) == 0);
    CHECK(generate_fixture(ffmpeg, lower_path, FALSE, &error));
    CHECK(generate_fixture(ffmpeg, upper_path, TRUE, &error));

    g_autoptr(ErAsset) lower = er_media_probe(lower_path, &error);
    CHECK(lower && lower->has_audio && lower->kind == ER_MEDIA_VIDEO && lower->width == WIDTH);
    g_autoptr(ErAsset) upper = er_media_probe(upper_path, &error);
    CHECK(upper && upper->has_audio && upper->kind == ER_MEDIA_VIDEO && upper->height == HEIGHT);
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    CHECK(project->video_tracks->len == 2 && project->audio_tracks->len == 2);
    const ErTrack *v1 = g_ptr_array_index(project->video_tracks, 0);
    const ErTrack *v2 = g_ptr_array_index(project->video_tracks, 1);
    const ErTrack *a1 = g_ptr_array_index(project->audio_tracks, 0);
    const ErTrack *a2 = g_ptr_array_index(project->audio_tracks, 1);
    const ErAsset *asset_a = er_project_add_asset(project, lower, &error);
    CHECK(asset_a);
    const ErAsset *asset_b = er_project_add_asset(project, upper, &error);
    CHECK(asset_b);
    const ErClip *clip_a = er_project_place(project, asset_a->id, v1->id, a1->id, 0, &error);
    CHECK(clip_a && check_pair(project, 0, 0, 3, 0));
    CHECK(er_project_split(project, clip_a->id, 1.5, &error));
    const ErClip *right = clip_starting_at(project, v1, 1.5);
    CHECK(right && er_project_trim(project, right->id, 1.5, 2.5, &error));
    const ErClip *clip_b = er_project_place(project, asset_b->id, v2->id, a2->id, 0, &error);
    CHECK(clip_b && er_project_trim(project, clip_b->id, 1, 2, &error));
    CHECK(project->clips->len == 6 && fabs(er_project_duration(project) - 2.5) < 1e-6);
    CHECK(check_pair(project, 0, 0, 1.5, 0));
    CHECK(check_pair(project, 0, 1.5, 1, 1.5));
    CHECK(check_pair(project, 1, 1, 1, 1));
    CHECK(!g_str_equal(clip_starting_at(project, v1, 0)->linked_id,
                       clip_starting_at(project, v1, 1.5)->linked_id));

    CHECK(er_project_add_marker(project, 0.25));
    const ErMarker *cut = er_project_add_marker(project, 1.5);
    CHECK(cut && er_project_add_marker(project, 1.501) == cut && project->markers->len == 2);
    g_autofree char *marker_id = g_strdup(cut->id);
    CHECK(er_project_update_marker(project, marker_id, 1.5, "叠轨切点", ER_MARKER_BLUE));
    double first, end;
    er_project_set_range_edge(project, FALSE, 0.5);
    er_project_set_range_edge(project, TRUE, 20.0 / FPS);
    CHECK(isnan(project->out_point));
    CHECK(er_project_range(project, &first, &end) && fabs(end - 2.5) < 1e-6);
    er_project_set_range_edge(project, FALSE, 67.0 / FPS);
    CHECK(er_project_save(project, room, &error));
    CHECK(g_rename(original, moved) == 0);
    g_autoptr(ErProject) reopened = er_project_load(moved_room, &error);
    CHECK(reopened && reopened->clips->len == 6);
    const ErAsset *moved_a = er_project_asset(reopened, asset_a->id);
    CHECK(moved_a && g_strcmp0(moved_a->path, lower_path) != 0 && g_file_test(moved_a->path, G_FILE_TEST_IS_REGULAR));

    CHECK(make_cross_platform_document(moved_room, cutplay));
    g_autoptr(ErProject) cross_platform = er_project_load(cutplay, &error);
    CHECK(cross_platform && cross_platform->clips->len == 6);
    const ErAsset *moved_b = er_project_asset(cross_platform, asset_b->id);
    CHECK(moved_b && g_file_test(moved_b->path, G_FILE_TEST_IS_REGULAR));
    CHECK(check_pair(cross_platform, 0, 0, 1.5, 0));
    CHECK(check_pair(cross_platform, 0, 1.5, 1, 1.5));
    CHECK(check_pair(cross_platform, 1, 1, 1, 1));
    cut = er_project_marker(cross_platform, marker_id);
    CHECK(cut && cut->tint == ER_MARKER_BLUE && g_str_equal(cut->name, "叠轨切点"));
    CHECK(er_project_range(cross_platform, &first, &end));
    CHECK(fabs(first - 20.0 / FPS) < 1e-6 && fabs(end - 67.0 / FPS) < 1e-6);
    g_autoptr(ErProject) range = er_project_crop(cross_platform, first, end);
    CHECK(range && !er_project_range(range, &first, &end) && range->markers->len == 1);
    cut = er_project_marker(range, marker_id);
    CHECK(cut && fabs(cut->time - 25.0 / FPS) < 1e-6);
    CHECK(check_pair(range, 0, 0, 25.0 / FPS, 20.0 / FPS));
    CHECK(check_pair(range, 1, 10.0 / FPS, 1, 1));
    CHECK(check_overwrite(cross_platform, moved_b->id));
    CHECK(er_project_save(cross_platform, moved_room, &error));
    g_autoptr(JsonParser) parser = json_parser_new();
    CHECK(json_parser_load_from_file(parser, moved_room, &error));
    JsonObject *root = json_node_get_object(json_parser_get_root(parser));
    JsonObject *saved = json_object_get_object_member(root, "project");
    CHECK(g_strcmp0(json_object_get_string_member(saved, "exportName"), "首剪") == 0);
    g_print("Project: linked edits, .room/.cutplay, relative media relocation verified\n");

    CHECK(check_preview(cross_platform));
    CHECK(check_play_range(cross_platform));
    g_print("Preview: both video tracks and forward/backward seeks at cut frames verified\n");
    CHECK(er_media_export(cross_platform, export_path, &error));
    CHECK(check_mp4_streams(export_path, 75));
    CHECK(check_mp4_picture(ffmpeg, export_path, video_raw, 0, 75));
    CHECK(check_mp4_sound(ffmpeg, export_path, audio_raw));
    g_print("Export: 75 H.264 frames at 30 fps, AAC mix and sound at cuts verified\n");
    CHECK(er_media_export(range, range_path, &error));
    CHECK(check_mp4_streams(range_path, 47));
    CHECK(check_mp4_picture(ffmpeg, range_path, video_raw, 20, 47));
    g_print("In/out: marker and range round trip, bounded playback and 47 rebased export frames verified\n");
    return TRUE;
}

static void remove_fixtures(const char *directory)
{
    const char *folders[] = {"original", "moved"};
    const char *files[] = {"timeline.room", "timeline.cutplay", "timeline.mp4", "range.mp4", "timeline.rgb", "timeline.pcm"};
    for (guint index = 0; index < G_N_ELEMENTS(folders); ++index) {
        g_autofree char *folder = g_build_filename(directory, folders[index], NULL);
        for (guint file = 0; file < G_N_ELEMENTS(files); ++file) {
            g_autofree char *path = g_build_filename(folder, files[file], NULL);
            g_remove(path);
        }
        g_autofree char *source_dir = g_build_filename(folder, "素材", NULL);
        g_autofree char *lower = g_build_filename(source_dir, "下层.mp4", NULL);
        g_autofree char *upper = g_build_filename(source_dir, "上层.mp4", NULL);
        g_remove(lower);
        g_remove(upper);
        g_rmdir(source_dir);
        g_rmdir(folder);
    }
    g_rmdir(directory);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        g_printerr("Usage: %s /path/to/ffmpeg\n", argv[0]);
        return 2;
    }
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-smoke-XXXXXX", &error);
    if (!directory) {
        g_printerr("Cannot create test directory: %s\n", error->message);
        return 1;
    }
    gboolean success = smoke(argv[1], directory);
    remove_fixtures(directory);
    return success ? 0 : 1;
}
