#include "media.h"
#include "project.h"
#include "track_edit.h"
#include "clip_grade.h"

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

/* Red with a constant tone from the first frame, so fades sit on measurable content. */
static gboolean generate_fixture(const char *ffmpeg, const char *path, GError **error)
{
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=c=red:s=160x90:r=30:d=3",
        "-f", "lavfi", "-i", "aevalsrc=0.20*sin(2*PI*440*t):s=48000:d=3",
        "-c:v", "mpeg4", "-q:v", "1", "-g", "90", "-sc_threshold", "0", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-t", "3", path, NULL
    };
    return run_ffmpeg(command, error);
}

static void add_media(ErProject *project, const char *fixture)
{
    char *path = g_strdup(fixture);
    ErAsset source = {.path = path, .name = "红", .kind = ER_MEDIA_VIDEO,
                      .duration = 3, .fps = FPS, .width = WIDTH, .height = HEIGHT,
                      .has_audio = TRUE};
    g_autoptr(GError) error = NULL;
    const ErAsset *media = er_project_add_asset(project, &source, &error);
    g_assert_no_error(error);
    g_assert_nonnull(media);
}

static const ErClip *clip_on(const ErProject *project, const ErTrack *track, double start)
{
    for (guint index = 0; index < project->clips->len; ++index) {
        const ErClip *clip = g_ptr_array_index(project->clips, index);
        if (g_str_equal(clip->track_id, track->id) && fabs(clip->start - start) < 1e-6)
            return clip;
    }
    return NULL;
}

static void check_curve_math(void)
{
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_LINEAR, -1), ==, 0);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_LINEAR, 0.25), ==, 0.25);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_LINEAR, 2), ==, 1);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_EASE_IN, 0.5), ==, 0.125);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_EASE_OUT, 0.5), >, 0.87);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_EASE_OUT, 0.5), <, 0.88);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_SMOOTH, 0.5), ==, 0.5);
    g_assert_cmpfloat(er_fade_curve_apply(ER_FADE_SMOOTH, 0.25), ==, 0.15625);
}

static void check_model_fades(void)
{
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    add_media(project, g_canonicalize_filename("红.mp4", NULL));
    const ErTrack *video = g_ptr_array_index(project->video_tracks, 0);
    const ErTrack *audio = g_ptr_array_index(project->audio_tracks, 0);
    const ErAsset *media = g_ptr_array_index(project->assets, 0);
    g_autoptr(GError) error = NULL;
    const ErClip *placed = er_project_place(project, media->id, video->id, audio->id, 0, &error);
    g_assert_no_error(error);
    g_assert_nonnull(placed);
    g_assert_cmpfloat(placed->fade_in, ==, 0);
    g_assert_cmpfloat(placed->fade_out, ==, 0);

    /* Out fades longer than the clip clamp against what the in fade leaves. */
    g_assert_true(er_project_set_fade(project, placed->id, 1, 12, ER_FADE_EASE_IN,
                                      ER_FADE_SMOOTH, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(placed->fade_in, ==, 1);
    g_assert_cmpfloat(placed->fade_out, ==, 2);
    g_assert_true(placed->fade_in_curve == ER_FADE_EASE_IN && placed->fade_out_curve == ER_FADE_SMOOTH);
    const ErClip *partner = clip_on(project, audio, 0);
    g_assert_nonnull(partner);
    g_assert_true(partner != placed);
    g_assert_cmpfloat(partner->fade_in, ==, 0);
    g_assert_cmpfloat(partner->fade_out, ==, 0);

    g_assert_false(er_project_set_fade(project, placed->id, NAN, 0, ER_FADE_LINEAR,
                                       ER_FADE_LINEAR, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(er_project_set_fade(project, "00000000-0000-0000-0000-000000000000", 1, 1,
                                       ER_FADE_LINEAR, ER_FADE_LINEAR, &error));
    g_clear_error(&error);
    g_assert_cmpfloat(er_clip_fade_gain(placed, -1), ==, 0);
    g_assert_cmpfloat(er_clip_fade_gain(placed, 0), ==, 0);
    g_assert_cmpfloat(er_clip_fade_gain(placed, 0.5), ==, 0.125);
    g_assert_cmpfloat(er_clip_fade_gain(placed, 1), ==, 1);
    g_assert_cmpfloat(er_clip_fade_gain(placed, 1.5), ==, 0.84375);
    g_assert_cmpfloat(er_clip_fade_gain(placed, 2.5), ==, 0.15625);
    g_assert_cmpfloat(er_clip_fade_gain(placed, 4), ==, 0);

    /* A split drops the fade on each side of the cut, keeping the outer ones. */
    g_assert_true(er_project_split(project, placed->id, 2, &error));
    g_assert_no_error(error);
    const ErClip *left = clip_on(project, video, 0);
    const ErClip *right = clip_on(project, video, 2);
    g_assert_nonnull(left);
    g_assert_nonnull(right);
    g_assert_cmpfloat(left->fade_in, ==, 1);
    g_assert_cmpfloat(left->fade_out, ==, 0);
    g_assert_cmpfloat(right->fade_in, ==, 0);
    g_assert_cmpfloat(right->fade_out, ==, 1);

    /* Trims shorten a clip and its fades together. */
    g_assert_true(er_project_trim(project, right->id, 2.5, 2.9, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(fabs(right->fade_out - 0.4), <, 1e-9);

    /* A clip that never got a fade keeps the linear default and omits the curve members. */
    const ErClip *plain = er_project_place(project, media->id, video->id, NULL, 4, &error);
    g_assert_no_error(error);
    g_assert_nonnull(plain);

    /* Round trip keeps the durations, the curves and the linear default. */
    g_autofree char *directory = g_dir_make_tmp("editroom-fades-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *room = g_build_filename(directory, "淡变.room", NULL);
    g_assert_true(er_project_save(project, room, &error));
    g_assert_no_error(error);
    g_autoptr(JsonParser) parser = json_parser_new();
    g_assert_true(json_parser_load_from_file(parser, room, &error));
    g_assert_no_error(error);
    JsonObject *document = json_node_get_object(json_parser_get_root(parser));
    JsonObject *saved = json_object_get_object_member(document, "project");
    JsonArray *clips = json_object_get_array_member(saved, "clips");
    g_assert_cmpuint(json_array_get_length(clips), ==, 5);
    JsonObject *first = NULL, *second = NULL, *plain_object = NULL;
    for (guint i = 0; i < json_array_get_length(clips); i++) {
        JsonObject *object = json_array_get_object_element(clips, i);
        const char *id = json_object_get_string_member(object, "id");
        if (g_strcmp0(id, left->id) == 0)
            first = object;
        if (g_strcmp0(id, right->id) == 0)
            second = object;
        if (g_strcmp0(id, plain->id) == 0)
            plain_object = object;
    }
    g_assert_nonnull(first);
    g_assert_nonnull(second);
    g_assert_nonnull(plain_object);
    g_assert_cmpfloat(json_object_get_double_member(first, "fadeIn"), ==, 1);
    g_assert_cmpfloat(json_object_get_double_member(first, "fadeOut"), ==, 0);
    g_assert_cmpstr(json_object_get_string_member(first, "fadeInCurve"), ==, "easeIn");
    g_assert_cmpstr(json_object_get_string_member(first, "fadeOutCurve"), ==, "smooth");
    g_assert_cmpfloat(fabs(json_object_get_double_member(second, "fadeOut") - 0.4), <, 1e-9);
    g_assert_cmpstr(json_object_get_string_member(second, "fadeOutCurve"), ==, "smooth");
    g_assert_cmpfloat(json_object_get_double_member(plain_object, "fadeIn"), ==, 0);
    g_assert_false(json_object_has_member(plain_object, "fadeInCurve"));
    g_assert_false(json_object_has_member(plain_object, "fadeOutCurve"));

    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    g_assert_no_error(error);
    g_assert_nonnull(reopened);
    const ErClip *loaded = clip_on(reopened, reopened->video_tracks->pdata[0], 0);
    const ErClip *loaded_right = clip_on(reopened, reopened->video_tracks->pdata[0], 2.5);
    g_assert_nonnull(loaded);
    g_assert_nonnull(loaded_right);
    g_assert_cmpfloat(loaded->fade_in, ==, 1);
    g_assert_true(loaded->fade_in_curve == ER_FADE_EASE_IN);
    g_assert_cmpfloat(er_clip_fade_gain(loaded, 0.5), ==, 0.125);
    g_assert_cmpfloat(fabs(loaded_right->fade_out - 0.4), <, 1e-9);
    g_assert_true(loaded_right->fade_out_curve == ER_FADE_SMOOTH);

    /* A hand-written curve value the Swift app cannot decode opens as an error too. */
    json_object_set_string_member(first, "fadeInCurve", "spiral");
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, json_parser_get_root(parser));
    g_assert_true(json_generator_to_file(generator, room, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) rejected = er_project_load(room, &error);
    g_assert_null(rejected);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);

    g_unlink(room);
    g_rmdir(directory);
}

static double tone_amplitude(const guint8 *pcm, double start, double frequency)
{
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

static gboolean check_picture(const char *ffmpeg, const char *mp4, const char *raw)
{
    static const struct { int frame; double least, greatest; } frames[] = {
        {0, 0, 45}, {15, 15, 60}, {25, 120, 175}, {29, 190, 256}, {59, 190, 256},
        {60, 190, 256}, {75, 90, 170}, {87, 0, 45},
    };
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
    CHECK(size == 90 * frame_size);
    for (guint index = 0; index < G_N_ELEMENTS(frames); ++index) {
        const guint8 *pixel = (guint8 *)contents + frame_size * frames[index].frame +
                              ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 3;
        if (pixel[0] < frames[index].least || pixel[0] > frames[index].greatest ||
            pixel[1] > 60 || pixel[2] > 60) {
            g_printerr("Fade frame %d: RGB (%u, %u, %u) outside [%.0f, %.0f]\n",
                       frames[index].frame, pixel[0], pixel[1], pixel[2],
                       frames[index].least, frames[index].greatest);
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean check_sound(const char *ffmpeg, const char *mp4, const char *raw)
{
    static const struct { double start; double least, greatest; } windows[] = {
        /* The mono source mixes down to stereo 3 dB softer, and the track adds -6 dB
         * through the in-process gain filter, before the fade applies. */
        {0.7, 0.018, 0.040}, {1.6, 0.063, 0.079},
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
    CHECK(size / 2 >= (gsize)(2.5 * SAMPLE_RATE));
    for (guint index = 0; index < G_N_ELEMENTS(windows); ++index) {
        double amplitude = tone_amplitude((guint8 *)contents, windows[index].start, 440);
        if (amplitude < windows[index].least || amplitude > windows[index].greatest) {
            g_printerr("Fade audio at %.2f s: amplitude %.4f outside [%.3f, %.3f]\n",
                       windows[index].start, amplitude, windows[index].least, windows[index].greatest);
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean check_render(const char *ffmpeg, const char *directory)
{
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    g_autofree char *fixture = g_build_filename(directory, "红.mp4", NULL);
    add_media(project, fixture);
    const ErTrack *video = g_ptr_array_index(project->video_tracks, 0);
    const ErTrack *audio = g_ptr_array_index(project->audio_tracks, 0);
    const ErAsset *media = g_ptr_array_index(project->assets, 0);
    g_autoptr(GError) error = NULL;
    const ErClip *placed = er_project_place(project, media->id, video->id, audio->id, 0, &error);
    g_assert_no_error(error);
    g_assert_nonnull(placed);
    g_assert_nonnull(placed->linked_id);
    const ErClip *partner = NULL;
    for (guint i = 0; i < project->clips->len && !partner; i++) {
        const ErClip *clip = g_ptr_array_index(project->clips, i);
        if (clip != placed && g_strcmp0(clip->linked_id, placed->linked_id) == 0)
            partner = clip;
    }
    g_assert_nonnull(partner);
    /* Picture and sound have separate controls even though the clips are linked. */
    g_assert_true(er_project_set_fade(project, placed->id, 1, 1, ER_FADE_EASE_IN,
                                      ER_FADE_SMOOTH, &error));
    g_assert_true(er_project_set_fade(project, partner->id, 1, 1, ER_FADE_EASE_IN,
                                      ER_FADE_SMOOTH, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(partner->fade_in, ==, 1);
    g_assert_true(partner->fade_in_curve == ER_FADE_EASE_IN);
    /* The audio track rides 6 dB down through the same in-process gain path. */
    g_assert_true(er_project_set_track_gain(project, audio->id, -6, &error));
    g_assert_no_error(error);

    g_autofree char *mp4 = g_build_filename(directory, "淡变.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "fades.raw", NULL);
    CHECK(er_media_export_as(project, mp4, ER_EXPORT_H264, &error));
    CHECK(check_picture(ffmpeg, mp4, raw));
    CHECK(check_sound(ffmpeg, mp4, raw));
    g_unlink(mp4);
    g_unlink(raw);
    return TRUE;
}

static gboolean check_title_pixels(const guint8 *pixels, int width, int height, int channels)
{
    guint fill = 0, outline = 0, shadow = 0;
    double total_x = 0, total_y = 0;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const guint8 *pixel = pixels + (y * width + x) * channels;
            if (pixel[0] > 205 && pixel[1] > 205 && pixel[2] > 205) {
                fill++;
                total_x += x;
                total_y += y;
            } else if (pixel[2] > 140 && pixel[2] > pixel[1] + 50 && pixel[2] > pixel[0] + 50) {
                outline++;
            } else if (y > height / 2 && pixel[0] > pixel[1] + 40 && pixel[2] < 100) {
                shadow++;
            }
        }
    }
    const guint8 *background = pixels + ((height / 10) * width + width / 10) * channels;
    gboolean valid = fill >= 8 && outline >= 8 && shadow >= 5 &&
        total_x / fill > 0.53 * width && total_x / fill < 0.78 * width &&
        total_y / fill > 0.18 * height && total_y / fill < 0.54 * height &&
        background[0] < 35 && background[1] > 150 && background[2] < 35;
    if (!valid)
        g_printerr("Title render %dx%d: fill %u, outline %u, shadow %u, corner %u,%u,%u\n",
                   width, height, fill, outline, shadow, background[0], background[1], background[2]);
    return valid;
}

static gboolean check_generated(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    ErColor background = {.g = 0.8, .a = 1};
    ErColor foreground = {.r = 1, .a = 0.5};
    CHECK(er_project_add_solid(project, 0, 3, &background, NULL, &error));
    const ErClip *solid = er_project_add_solid(project, 0.5, 1, &foreground, NULL, &error);
    CHECK(solid != NULL);
    CHECK(er_project_set_fade(project, solid->id, 0.5, 0, ER_FADE_LINEAR, ER_FADE_LINEAR, &error));
    ErTextStyle style = *er_text_style_default();
    style.string = "Title";
    style.size = 360;
    style.x = 0.66;
    style.y = 0.38;
    style.outline = (ErTextOutline) { .present = TRUE, .on = TRUE, .color = {0, 0, 1, 1}, .width = 48 };
    style.shadow = (ErTextShadow) { .present = TRUE, .on = TRUE, .color = {1, 0, 0, 1},
                                    .opacity = 0.9, .blur = 44, .distance = 260 };
    CHECK(er_project_add_text(project, 1.5, 1, &style, NULL, &error));
    g_autofree char *room = g_build_filename(directory, "标题.room", NULL);
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened && !reopened->assets->len);
    g_autoptr(ErMedia) media = er_media_new(reopened, &error);
    CHECK(media != NULL);
    for (int preview = WIDTH; preview >= WIDTH / 2; preview /= 2) {
        int width, height;
        g_autoptr(GBytes) bytes = er_media_seek(media, 1.8, preview, HEIGHT, &width, &height, &error);
        CHECK(bytes && width == preview);
        gsize length;
        const guint8 *pixels = g_bytes_get_data(bytes, &length);
        CHECK(length == (gsize)width * height * 4);
        CHECK(check_title_pixels(pixels, width, height, 4));
    }

    g_autofree char *mp4 = g_build_filename(directory, "标题.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "titles.raw", NULL);
    ErExportOptions options = {.format = ER_EXPORT_H264, .quality = ER_EXPORT_HIGH, .include_audio = FALSE};
    CHECK(er_media_export_with_options(reopened, mp4, &options, NULL, &error));
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-i", mp4,
        "-map", "0:v:0", "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL
    };
    CHECK(run_ffmpeg(command, &error));
    g_autofree char *contents = NULL;
    gsize size;
    CHECK(g_file_get_contents(raw, &contents, &size, &error));
    const gsize frame_size = WIDTH * HEIGHT * 3;
    CHECK(size == 90 * frame_size);
    const guint8 *all = (guint8 *)contents;
    const guint8 *ramp = all + 22 * frame_size;
    const guint8 *blended = all + 36 * frame_size;
    CHECK(ramp[0] > 35 && ramp[0] < 90 && ramp[1] > 125 && ramp[2] < 35);
    CHECK(blended[0] > 100 && blended[0] < 155 && blended[1] > 75 &&
          blended[1] < 135 && blended[2] < 35);
    CHECK(check_title_pixels(all + 54 * frame_size, WIDTH, HEIGHT, 3));
    CHECK((all + 80 * frame_size)[1] > 150);
    g_unlink(room);
    g_unlink(mp4);
    g_unlink(raw);
    return TRUE;
}

static gboolean check_cut(const char *ffmpeg, const char *output, const char *raw, ErTransitionKind kind,
                           double transition_start)
{
    g_autoptr(GError) error = NULL;
    const char *const video[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-i", output, "-map", "0:v:0", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL};
    CHECK(run_ffmpeg(video, &error));
    g_autofree char *pixels = NULL;
    gsize size = 0, frame_size = WIDTH * HEIGHT * 3;
    CHECK(g_file_get_contents(raw, &pixels, &size, &error));
    CHECK(size == 90 * frame_size);
    const guint8 *before = (guint8 *)pixels + 24 * frame_size + ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 3;
    const guint8 *after = (guint8 *)pixels + 66 * frame_size + ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 3;
    CHECK(before[0] > 190 && before[1] < 50 && before[2] < 50);
    CHECK(after[2] > 190 && after[0] < 50 && after[1] < 50);
    int probe = kind == ER_TRANSITION_DIP_TO_BLACK ? 45 : (int)round(transition_start * FPS) + 8;
    const guint8 *left = (guint8 *)pixels + probe * frame_size + ((HEIGHT / 2) * WIDTH + WIDTH / 4) * 3;
    const guint8 *right = left + (WIDTH / 2) * 3;
    g_print("Transition %d frame %d: left %u,%u,%u, right %u,%u,%u\n",
            kind, probe, left[0], left[1], left[2], right[0], right[1], right[2]);
    if (kind == ER_TRANSITION_WIPE) {
        CHECK(left[2] > 190 && left[0] < 50 && right[0] > 190 && right[2] < 50);
    } else if (kind == ER_TRANSITION_DIP_TO_BLACK) {
        CHECK(left[0] < 25 && left[1] < 25 && left[2] < 25);
    } else {
        CHECK(left[0] > 65 && left[0] < 165 && left[2] > 85 && left[2] < 190 && left[1] < 45);
    }

    const char *const audio[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-i", output, "-map", "0:a:0", "-ac", "1", "-ar", "48000",
        "-c:a", "pcm_s16le", "-f", "s16le", raw, NULL};
    CHECK(run_ffmpeg(audio, &error));
    g_autofree char *samples = NULL;
    CHECK(g_file_get_contents(raw, &samples, &size, &error));
    CHECK(size / 2 >= 2.5 * SAMPLE_RATE);
    guint8 *pcm = (guint8 *)samples;
    double normal = tone_amplitude(pcm, 0.7, 440), normal_in = tone_amplitude(pcm, 2.2, 880);
    gboolean dip = kind == ER_TRANSITION_DIP_TO_BLACK;
    double fade = tone_amplitude(pcm, dip ? 1.35 : transition_start + 0.23, 440);
    double fade_in = tone_amplitude(pcm, dip ? 1.60 : transition_start + 0.23, 880);
    double expected = dip ? 0.50 : sqrt(0.5);
    g_print("Transition %d audio envelope: out %.4f / %.4f, in %.4f / %.4f\n",
            kind, fade, normal, fade_in, normal_in);
    CHECK(normal > 0.075 && normal_in > 0.075);
    CHECK(fabs(fade / normal - expected) < 0.12 && fabs(fade_in / normal_in - expected) < 0.12);
    CHECK(tone_amplitude(pcm, 2.2, 440) < 0.015);
    return TRUE;
}

static gboolean check_transitions(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *red = g_build_filename(directory, "红.mp4", NULL);
    g_autofree char *blue = g_build_filename(directory, "蓝.mp4", NULL);
    g_autofree char *output = g_build_filename(directory, "转场.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "transitions.raw", NULL);
    g_autofree char *room = g_build_filename(directory, "转场.room", NULL);
    const char *const command[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=c=blue:s=160x90:r=30:d=3",
        "-f", "lavfi", "-i", "aevalsrc=0.20*sin(2*PI*880*t):s=48000:d=3",
        "-c:v", "mpeg4", "-g", "90", "-pix_fmt", "yuv420p", "-c:a", "aac", "-t", "3", blue, NULL};
    CHECK(run_ffmpeg(command, &error));

    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    add_media(project, red);
    add_media(project, blue);
    const ErTrack *video = project->video_tracks->pdata[0];
    const ErTrack *audio = project->audio_tracks->pdata[0];
    const ErAsset *red_asset = project->assets->pdata[0];
    const ErAsset *blue_asset = project->assets->pdata[1];
    const ErClip *before = er_project_place(project, red_asset->id, video->id, audio->id, 0, &error);
    CHECK(before && er_project_trim(project, before->id, 0, 1.5, &error));
    const ErClip *after = er_project_place(project, blue_asset->id, video->id, audio->id, 1.5, &error);
    CHECK(after && er_project_trim(project, after->id, 2, 3.5, &error));
    g_autofree char *after_id = g_strdup(after->id);
    CHECK(er_project_move_clip(project, after_id, 0, 1.5, FALSE, &error));
    for (int i = ER_TRANSITION_DISSOLVE; i <= ER_TRANSITION_WIPE; i++) {
        ErTransitionKind kind = (ErTransitionKind)i;
        double start, end;
        CHECK(er_project_set_transition(project, after_id, kind, 0.5, &error));
        CHECK(er_project_transition_span(project, after_id, &start, &end));
        CHECK(fabs(start - (kind == ER_TRANSITION_DIP_TO_BLACK ? 1.25 : 1)) < 1e-6);
        CHECK(fabs(end - (kind == ER_TRANSITION_DIP_TO_BLACK ? 1.75 : 1.5)) < 1e-6);
        CHECK(er_project_save(project, room, &error));
        g_autoptr(ErProject) reopened = er_project_load(room, &error);
        CHECK(reopened && er_project_clip(reopened, after_id)->transition_in == kind);
        CHECK(er_media_export_as(reopened, output, ER_EXPORT_H264, &error));
        CHECK(check_cut(ffmpeg, output, raw, kind, start));
    }

    /* No incoming handle: use the outgoing tail, then reuse its lower roll for
     * the next wipe and still place the newest image above the outgoing layer. */
    CHECK(er_project_set_transition(project, after_id, ER_TRANSITION_NONE, 0, &error));
    CHECK(er_project_move_clip(project, after_id, 0, 2, FALSE, &error));
    CHECK(er_project_trim(project, after_id, 1.5, 3, &error));
    CHECK(er_project_set_transition(project, after_id, ER_TRANSITION_DISSOLVE, 0.5, &error));
    double start, end;
    CHECK(er_project_transition_span(project, after_id, &start, &end) && start == 1.5 && end == 2);
    CHECK(er_media_export_as(project, output, ER_EXPORT_H264, &error));
    CHECK(check_cut(ffmpeg, output, raw, ER_TRANSITION_DISSOLVE, start));
    const ErClip *third = er_project_place(project, red_asset->id, video->id, audio->id, 3, &error);
    CHECK(third && er_project_trim(project, third->id, 3.5, 5, &error));
    g_autofree char *third_id = g_strdup(third->id);
    CHECK(er_project_move_clip(project, third_id, 0, 3, FALSE, &error));
    CHECK(er_project_set_transition(project, third_id, ER_TRANSITION_WIPE, 0.5, &error));
    g_autoptr(ErMedia) media = er_media_new(project, &error);
    CHECK(media != NULL);
    int width, height;
    g_autoptr(GBytes) preview = er_media_seek(media, 2.77, WIDTH, HEIGHT, &width, &height, &error);
    CHECK(preview && width == WIDTH && height == HEIGHT);
    const guint8 *pixels = g_bytes_get_data(preview, NULL);
    const guint8 *left = pixels + ((height / 2) * width + width / 4) * 4;
    const guint8 *right = left + width / 2 * 4;
    CHECK(left[0] > 190 && left[2] < 50 && right[2] > 190 && right[0] < 50);
    CHECK(er_project_remove(project, third_id, &error));

    /* Without either handle, reserve footage on the incoming clip and its
     * linked audio, and close the new gap on the affected video lane. */
    CHECK(er_project_set_transition(project, after_id, ER_TRANSITION_NONE, 0, &error));
    ((ErClip *)before)->source_start = 1.5;
    ErClip *earlier_audio = (ErClip *)clip_on(project, audio, 0);
    CHECK(earlier_audio != NULL);
    earlier_audio->source_start = 1.5;
    const ErClip *following = er_project_add_solid(project, 3, 1, NULL, NULL, &error);
    CHECK(following != NULL);
    ((ErTrack *)video)->locked = TRUE;
    CHECK(!er_project_set_transition(project, after_id, ER_TRANSITION_WIPE, 0.5, &error));
    CHECK(error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT));
    g_clear_error(&error);
    ((ErTrack *)video)->locked = FALSE;
    CHECK(er_project_set_transition(project, after_id, ER_TRANSITION_WIPE, 0.5, &error));
    const ErClip *shortened = er_project_clip(project, after_id);
    const ErClip *shortened_audio = clip_on(project, audio, 1.5);
    CHECK(shortened && shortened->duration == 1 && shortened->source_start == 0.5);
    CHECK(shortened_audio && shortened_audio->duration == 1 && shortened_audio->source_start == 0.5);
    CHECK(following->start == 2.5);
    CHECK(er_project_transition_span(project, after_id, &start, &end) && start == 1 && end == 1.5);
    g_unlink(blue);
    g_unlink(output);
    g_unlink(raw);
    g_unlink(room);
    return TRUE;
}

typedef struct { int frame, x, y, channel; } TransformProbe;

static gboolean transform_pixel(const guint8 *image, int width, int height, int stride,
                                 const TransformProbe *probe)
{
    const guint8 *pixel = image + ((height * probe->y / 100) * width + width * probe->x / 100) * stride;
    int channel = probe->channel;
    if (pixel[channel] > 140 && pixel[(channel + 1) % 3] < 55 && pixel[(channel + 2) % 3] < 55)
        return TRUE;
    g_printerr("Transform frame %d at %d%%,%d%%: RGB %u,%u,%u expected channel %d\n",
               probe->frame, probe->x, probe->y, pixel[0], pixel[1], pixel[2], channel);
    return FALSE;
}

static gboolean check_transforms(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    ErColor green = {.g = 0.8, .a = 1}, red = {.r = 1, .a = 1};
    CHECK(er_project_add_solid(project, 0, 4.5, &green, NULL, &error));
    const ErClip *fixed = er_project_add_solid(project, 0, 0.9, &red, NULL, &error);
    CHECK(fixed != NULL);
    ErClipTransform geometry = er_clip_transform_default();
    geometry.scale = 0.5;
    geometry.x = 0.25;
    geometry.y = -0.25;
    CHECK(er_project_set_transform(project, fixed->id, &geometry, &error));
    CHECK(!er_project_set_transform(project, fixed->id, &geometry, &error) && !error);
    const ErClip *animated = er_project_add_solid(project, 1, 2, &red, NULL, &error);
    CHECK(animated != NULL);
    geometry.scale = 0.9;
    geometry.y = 0.10;
    geometry.zoom = (ErTransformMotion){.mode = ER_MOTION_IN_OUT, .from = 0.5,
        .p2 = 0.5, .p3 = 1.4, .p4 = 1.8, .smooth = TRUE};
    geometry.x_move = geometry.zoom;
    geometry.x_move.from = -0.25;
    geometry.x_move.smooth = FALSE;
    geometry.y_move = geometry.zoom;
    geometry.y_move.from = 0;
    CHECK(er_project_set_transform(project, animated->id, &geometry, &error));
    ErTransformPose quarter = er_clip_transform_at(animated, 0.125);
    CHECK(fabs(quarter.scale - 0.5625) < 1e-8);
    CHECK(fabs(quarter.x - (-0.125)) < 1e-8);
    CHECK(fabs(quarter.y - 0.015625) < 1e-8);
    ErTransformPose end = er_clip_transform_at(animated, 1.9);
    CHECK(end.scale == 0.5 && end.x == -0.25 && end.y == 0);

    g_autofree char *source = g_build_filename(directory, "窄幅.mp4", NULL);
    const char *const command[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=c=blue:s=80x90:r=30:d=1",
        "-c:v", "mpeg4", "-pix_fmt", "yuv420p", source, NULL};
    CHECK(run_ffmpeg(command, &error));
    g_autoptr(ErAsset) imported = er_media_probe(source, &error);
    CHECK(imported != NULL);
    const ErAsset *asset = er_project_add_asset(project, imported, &error);
    const ErTrack *video = project->video_tracks->pdata[1];
    CHECK(asset != NULL);
    const ErClip *zoom = er_project_place(project, asset->id, video->id, NULL, 3, &error);
    CHECK(zoom != NULL);
    geometry = er_clip_transform_default();
    geometry.scale = 2;
    geometry.zoom = er_transform_starter(ER_MOTION_IN, 1, zoom->duration);
    CHECK(er_project_set_transform(project, zoom->id, &geometry, &error));

    g_autofree char *room = g_build_filename(directory, "缩放.room", NULL);
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened != NULL);
    const ErClip *loaded = er_project_clip(reopened, animated->id);
    const ErClip *loaded_zoom = er_project_clip(reopened, zoom->id);
    CHECK(loaded && loaded->has_transform && loaded->transform.y_move.mode == ER_MOTION_IN_OUT);
    CHECK(loaded_zoom && loaded_zoom->transform.zoom.from == 1);
    g_autoptr(ErProject) window = er_project_crop(reopened, 1.2, 2.5);
    const ErClip *cropped = er_project_clip(window, animated->id);
    CHECK(cropped && fabs(cropped->transform.zoom.p2 - 0.3) < 1e-8);
    CHECK(fabs(cropped->transform.zoom.p4 - cropped->duration) < 1e-8);

    /* Static picture-in-picture, both ends of the motion, then a portrait
     * source fitting the frame before zoom fills its side margins. */
    const TransformProbe probes[] = {
        {10, 75, 25, 0}, {10, 25, 25, 1}, {10, 75, 75, 1},
        {30, 25, 50, 0}, {30, 75, 50, 1},
        {34, 12, 50, 0}, {34, 7, 50, 1}, {34, 71, 50, 1},
        {60, 78, 50, 0}, {60, 12, 50, 1},
        {87, 25, 50, 0}, {87, 75, 50, 1},
        {90, 10, 50, 1}, {90, 50, 50, 2}, {113, 10, 50, 2},
        {125, 50, 50, 1},
    };
    g_autoptr(ErMedia) media = er_media_new(reopened, &error);
    CHECK(media != NULL);
    for (guint i = 0; i < G_N_ELEMENTS(probes); i++) {
        int width, height;
        const TransformProbe *probe = &probes[i];
        int maximum = i % 2 ? WIDTH / 2 : WIDTH;
        g_autoptr(GBytes) preview = er_media_seek(media, probe->frame / (double)FPS,
                                                maximum, HEIGHT, &width, &height, &error);
        CHECK(preview && width == maximum);
        CHECK(transform_pixel(g_bytes_get_data(preview, NULL), width, height, 4, probe));
    }
    g_autofree char *output = g_build_filename(directory, "缩放.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "transform.raw", NULL);
    ErExportOptions options = {.format = ER_EXPORT_H264};
    CHECK(er_media_export_with_options(reopened, output, &options, NULL, &error));
    const char *const decode[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-i", output, "-map", "0:v:0", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL};
    CHECK(run_ffmpeg(decode, &error));
    g_autofree char *pixels = NULL;
    gsize size, frame_size = WIDTH * HEIGHT * 3;
    CHECK(g_file_get_contents(raw, &pixels, &size, &error));
    CHECK(size == 135 * frame_size);
    for (guint i = 0; i < G_N_ELEMENTS(probes); i++)
        CHECK(transform_pixel((guint8 *)pixels + probes[i].frame * frame_size, WIDTH, HEIGHT, 3, &probes[i]));
    g_clear_pointer(&media, er_media_free);
    g_unlink(room);
    g_unlink(output);
    g_unlink(raw);
    g_unlink(source);
    return TRUE;
}

typedef struct { int frame, x, y, type; } EffectProbe;

static gboolean effect_pixel(const guint8 *image, int width, int height, int stride,
                              const EffectProbe *probe)
{
    const guint8 *pixel = image + ((height * probe->y / 100) * width + width * probe->x / 100) * stride;
    gboolean match;
    if (probe->type < 3) {
        int channel = probe->type;
        match = pixel[channel] > 135 && pixel[(channel + 1) % 3] < 55 && pixel[(channel + 2) % 3] < 55;
    } else if (probe->type == 3) {
        match = pixel[0] > 220 && pixel[1] > 220 && pixel[2] > 220;
    } else if (probe->type == 4) {
        match = pixel[0] > 90 && pixel[0] < 218 &&
                ABS((int)pixel[0] - pixel[1]) < 20 && ABS((int)pixel[0] - pixel[2]) < 20;
    } else {
        match = pixel[0] < 35 && pixel[1] < 35 && pixel[2] < 35;
    }
    if (!match)
        g_printerr("Effect frame %d at %d%%,%d%%: RGB %u,%u,%u expected type %d\n",
                   probe->frame, probe->x, probe->y, pixel[0], pixel[1], pixel[2], probe->type);
    return match;
}

static gboolean check_visual_effects(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *source = g_build_filename(directory, "抠像.mp4", NULL);
    const char *const command[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=c=0x00FF00:s=160x90:r=30:d=1,"
        "drawbox=x=80:y=0:w=80:h=90:color=blue:t=fill,drawbox=x=58:y=25:w=44:h=40:color=red:t=fill",
        "-c:v", "mpeg4", "-q:v", "1", "-pix_fmt", "yuv420p", source, NULL};
    CHECK(run_ffmpeg(command, &error));

    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    ErColor white = {1, 1, 1, 1}, red = {1, 0, 0, 1};
    CHECK(er_project_add_solid(project, 0, 7, &white, NULL, &error));
    g_autoptr(ErAsset) input = er_media_probe(source, &error);
    CHECK(input != NULL);
    const ErAsset *asset = er_project_add_asset(project, input, &error);
    CHECK(asset != NULL);
    const ErTrack *overlay = project->video_tracks->pdata[1];
    for (int i = 0; i < 2; i++) {
        const ErClip *keyed = er_project_place(project, asset->id, overlay->id, NULL, i, &error);
        CHECK(keyed != NULL);
        ErChromaKey key = er_chroma_key_default();
        key.blue = i != 0;
        CHECK(er_project_set_chroma_key(project, keyed->id, &key, &error));
        const ErHueSaturation hue = {.present = TRUE, .on = TRUE,
            .shifts = {[ER_HUE_REDS] = {.present = TRUE, .hue = 120}}};
        CHECK(er_project_set_hue_saturation(project, keyed->id, &hue, &error));
        const ErLevelsAdjust levels = {.present = TRUE, .on = TRUE, .white = 255, .gamma = 2};
        CHECK(er_project_set_levels(project, keyed->id, &levels, &error));
    }

    ErClipMask mask = er_clip_mask_default();
    mask.width = 0.6;
    mask.height = 0.25;
    mask.rotation = 90;
    mask.feather = 30;
    mask.corners = 100;
    for (int i = 2; i < 4; i++) {
        const ErClip *masked = er_project_add_solid(project, i, 1, &red, NULL, &error);
        CHECK(masked != NULL);
        mask.keep_outside = i == 3;
        CHECK(er_project_set_mask(project, masked->id, &mask, &error));
    }
    mask = er_clip_mask_default();
    ErClipTransform transform = er_clip_transform_default();
    transform.scale = 0.6;
    transform.x = 0.15;
    transform.y = -0.15;
    ErTextShadow shadow = er_clip_shadow_default();
    shadow.color = (ErColor){0, 0, 0.8, 1};
    shadow.opacity = 1;
    shadow.blur = 20;
    shadow.distance = 60;
    g_autofree char *shadow_id = NULL;
    for (int i = 4; i < 6; i++) {
        const ErClip *shadowed = er_project_add_solid(project, i, 1, &red, NULL, &error);
        CHECK(shadowed != NULL);
        mask.shadow = i == 5 ? 100 : 0;
        CHECK(er_project_set_mask(project, shadowed->id, &mask, &error));
        CHECK(er_project_set_transform(project, shadowed->id, &transform, &error));
        CHECK(er_project_set_drop_shadow(project, shadowed->id, &shadow, &error));
        if (i == 5)
            shadow_id = g_strdup(shadowed->id);
    }

    g_autofree char *portrait = g_build_filename(directory, "窄幅阴影.mp4", NULL);
    const char *const narrow[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=c=blue:s=80x90:r=30:d=1",
        "-c:v", "mpeg4", "-pix_fmt", "yuv420p", portrait, NULL};
    CHECK(run_ffmpeg(narrow, &error));
    g_autoptr(ErAsset) narrow_input = er_media_probe(portrait, &error);
    CHECK(narrow_input != NULL);
    const ErAsset *narrow_asset = er_project_add_asset(project, narrow_input, &error);
    CHECK(narrow_asset != NULL);
    const ErClip *narrow_clip = er_project_place(project, narrow_asset->id, overlay->id, NULL, 6, &error);
    CHECK(narrow_clip != NULL);
    transform.y = 0;
    CHECK(er_project_set_transform(project, narrow_clip->id, &transform, &error));
    shadow.color = (ErColor){0, 0, 0, 1};
    shadow.blur = 0;
    CHECK(er_project_set_drop_shadow(project, narrow_clip->id, &shadow, &error));

    g_autofree char *room = g_build_filename(directory, "效果.room", NULL);
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened != NULL);
    const ErClip *loaded = er_project_clip(reopened, shadow_id);
    CHECK(loaded && loaded->mask.present && loaded->mask.shadow == 100 && loaded->drop_shadow.present);
    CHECK(loaded->drop_shadow.color.b == 0.8 && loaded->drop_shadow.distance == 60);
    const EffectProbe probes[] = {
        {15, 16, 25, 3}, {15, 85, 25, 2}, {15, 50, 50, 1},
        {45, 16, 25, 1}, {45, 85, 25, 3}, {45, 50, 50, 1},
        {75, 50, 20, 0}, {75, 70, 50, 3}, {75, 50, 50, 0},
        {105, 50, 20, 3}, {105, 70, 50, 0}, {105, 50, 50, 3},
        {135, 65, 35, 0}, {135, 65, 55, 2}, {135, 50, 75, 3},
        {165, 65, 35, 0}, {165, 65, 56, 4}, {165, 50, 75, 3},
        {195, 65, 50, 2}, {195, 40, 50, 3}, {195, 65, 83, 5}
    };
    g_autoptr(ErMedia) media = er_media_new(reopened, &error);
    CHECK(media != NULL);
    for (guint i = 0; i < G_N_ELEMENTS(probes); i++) {
        int width, height;
        const EffectProbe *probe = &probes[i];
        g_autoptr(GBytes) preview = er_media_seek(media, probe->frame / (double)FPS,
                                                WIDTH, HEIGHT, &width, &height, &error);
        CHECK(preview && width == WIDTH && height == HEIGHT);
        CHECK(effect_pixel(g_bytes_get_data(preview, NULL), width, height, 4, probe));
    }
    int scaled_w, scaled_h;
    g_autoptr(GBytes) scaled = er_media_seek(media, 6.5, WIDTH / 2, HEIGHT, &scaled_w, &scaled_h, &error);
    CHECK(scaled && scaled_w == WIDTH / 2);
    CHECK(effect_pixel(g_bytes_get_data(scaled, NULL), scaled_w, scaled_h, 4, &probes[G_N_ELEMENTS(probes) - 3]));
    g_autofree char *output = g_build_filename(directory, "效果.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "effects.raw", NULL);
    ErExportOptions options = {.format = ER_EXPORT_H264};
    CHECK(er_media_export_with_options(reopened, output, &options, NULL, &error));
    const char *const decode[] = {ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-i", output, "-map", "0:v:0", "-pix_fmt", "rgb24", "-f", "rawvideo", raw, NULL};
    CHECK(run_ffmpeg(decode, &error));
    g_autofree char *pixels = NULL;
    gsize size, frame_size = WIDTH * HEIGHT * 3;
    CHECK(g_file_get_contents(raw, &pixels, &size, &error));
    CHECK(size == 210 * frame_size);
    for (guint i = 0; i < G_N_ELEMENTS(probes); i++)
        CHECK(effect_pixel((guint8 *)pixels + probes[i].frame * frame_size, WIDTH, HEIGHT, 3, &probes[i]));
    g_clear_pointer(&media, er_media_free);
    g_unlink(room);
    g_unlink(output);
    g_unlink(raw);
    g_unlink(source);
    g_unlink(portrait);
    return TRUE;
}

static gboolean check_adjustments(const char *ffmpeg, const char *directory)
{
    /* Swift SelfTest's HSL/lightness and 32³ Levels cases, using a lossless
     * input image and the actual MLT graph rather than a second copy of HSL. */
    const guint8 colors[][3] = {{204, 76, 51}, {229, 25, 25}, {25, 51, 229},
        {51, 51, 51}, {204, 204, 204}, {128, 128, 128}, {64, 128, 0}};
    g_autoptr(GError) error = NULL;
    g_autofree char *source = g_build_filename(directory, "色彩测试.ppm", NULL);
    g_autoptr(GString) ppm = g_string_new("P6\n160 90\n255\n");
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++)
            g_string_append_len(ppm, (const char *)colors[MIN((guint)x / 22, G_N_ELEMENTS(colors) - 1)], 3);
    CHECK(g_file_set_contents(source, ppm->str, ppm->len, &error));
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    g_autoptr(ErAsset) input = er_media_probe(source, &error);
    CHECK(input != NULL);
    const ErAsset *asset = er_project_add_asset(project, input, &error);
    CHECK(asset != NULL);
    const ErClip *clip = er_project_place(project, asset->id,
        ((ErTrack *)project->video_tracks->pdata[0])->id, NULL, 0, &error);
    CHECK(clip != NULL);
    CHECK(er_project_trim(project, clip->id, 0, 0.5, &error));
    const ErHueSaturation reds = {.present = TRUE, .on = TRUE,
        .shifts = {[ER_HUE_REDS] = {.present = TRUE, .hue = 120}}};
    CHECK(er_project_set_hue_saturation(project, clip->id, &reds, &error));
    g_autoptr(ErMedia) hue_media = er_media_new(project, &error);
    CHECK(hue_media != NULL);
    int width, height;
    g_autoptr(GBytes) hue_frame = er_media_seek(hue_media, 0.25, WIDTH, HEIGHT, &width, &height, &error);
    CHECK(hue_frame && width == WIDTH && height == HEIGHT);
    const guint8 *pixels = g_bytes_get_data(hue_frame, NULL);
    const guint8 *turned = pixels + ((HEIGHT / 2) * WIDTH + 33) * 4;
    const guint8 *blue = pixels + ((HEIGHT / 2) * WIDTH + 55) * 4;
    CHECK(turned[1] > 200 && turned[0] < 45 && turned[2] < 45);
    CHECK(ABS(blue[0] - 25) < 5 && ABS(blue[1] - 51) < 5 && ABS(blue[2] - 229) < 5);

    ErHueSaturation grey = {.present = TRUE, .on = TRUE,
        .shifts = {[ER_HUE_MASTER] = {.present = TRUE, .saturation = -100}}};
    CHECK(er_project_set_hue_saturation(project, clip->id, &grey, &error));
    g_autoptr(ErMedia) grey_media = er_media_new(project, &error);
    g_autoptr(GBytes) grey_frame = grey_media ? er_media_seek(grey_media, 0.25, WIDTH, HEIGHT, &width, &height, &error) : NULL;
    CHECK(grey_frame != NULL);
    pixels = g_bytes_get_data(grey_frame, NULL);
    const guint8 *desaturated = pixels + ((HEIGHT / 2) * WIDTH + 11) * 4;
    CHECK(ABS(desaturated[0] - desaturated[1]) < 2 && ABS(desaturated[1] - desaturated[2]) < 2);
    CHECK(ABS(desaturated[0] - 127) < 5); /* HSL lightness, not Rec.709 luma. */

    grey = (ErHueSaturation){.present = TRUE, .on = TRUE, .shifts = {
        [ER_HUE_YELLOWS] = {.present = TRUE, .saturation = -100},
        [ER_HUE_GREENS] = {.present = TRUE, .saturation = -100}}};
    CHECK(er_project_set_hue_saturation(project, clip->id, &grey, &error));
    g_autoptr(ErMedia) overlap_media = er_media_new(project, &error);
    g_autoptr(GBytes) overlap_frame = overlap_media ? er_media_seek(overlap_media, 0.25, WIDTH, HEIGHT,
        &width, &height, &error) : NULL;
    CHECK(overlap_frame != NULL);
    pixels = g_bytes_get_data(overlap_frame, NULL);
    const guint8 *overlap = pixels + ((HEIGHT / 2) * WIDTH + 143) * 4;
    CHECK(ABS(overlap[0] - overlap[1]) < 3 && ABS(overlap[1] - overlap[2]) < 3);
    CHECK(ABS(overlap[0] - 64) < 5); /* Half of Yellows + half of Greens is full desaturation. */
    CHECK(er_project_set_hue_saturation(project, clip->id, NULL, &error));
    ErLevelsAdjust levels = {.present = TRUE, .on = TRUE, .black = 64, .white = 191, .gamma = 1};
    CHECK(er_project_set_levels(project, clip->id, &levels, &error));
    for (int pass = 0; pass < 3; pass++) {
        levels.gamma = pass == 0 ? 1 : pass == 1 ? 2 : 0.5;
        if (pass)
            CHECK(er_project_set_levels(project, clip->id, &levels, &error));
        g_autoptr(ErMedia) graph = er_media_new(project, &error);
        CHECK(graph != NULL);
        g_autoptr(GBytes) bytes = er_media_seek(graph, 0.25, WIDTH, HEIGHT, &width, &height, &error);
        CHECK(bytes != NULL);
        pixels = g_bytes_get_data(bytes, NULL);
        const guint8 *dark = pixels + ((HEIGHT / 2) * WIDTH + 77) * 4;
        const guint8 *light = pixels + ((HEIGHT / 2) * WIDTH + 99) * 4;
        const guint8 *middle = pixels + ((HEIGHT / 2) * WIDTH + 121) * 4;
        CHECK(dark[0] < 5 && light[0] > 250);
        const double expected = pow((128.0 - 64) / (191 - 64), 1 / levels.gamma) * 255;
        CHECK(fabs(middle[0] - expected) < 5 && ABS(middle[0] - middle[1]) < 3 && middle[3] == 255);
    }
    g_autofree char *room = g_build_filename(directory, "色阶.room", NULL);
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened != NULL);
    const ErClip *loaded = er_project_clip(reopened, clip->id);
    CHECK(loaded && loaded->levels.present && loaded->levels.gamma == 0.5);
    CHECK(!loaded->hue_saturation.present);

    /* Grade must run before Levels: exposure and gamma/black-point do not
     * commute. Derive the grade with its public LUT and assert Levels last. */
    ErColorGrade grade = er_color_grade_default();
    grade.exposure = 0.7;
    CHECK(er_project_set_grade(project, clip->id, &grade, &error));
    levels.black = 20;
    levels.white = 230;
    levels.gamma = 2;
    CHECK(er_project_set_levels(project, clip->id, &levels, &error));
    g_autoptr(ErGradeLut) grade_lut = er_grade_bake(&grade, NULL);
    CHECK(grade_lut != NULL);
    guint8 graded[] = {128, 128, 128, 255};
    er_grade_apply_rgba(grade_lut, graded, 1);
    const double after_grade = pow(CLAMP((graded[0] - 20.0) / 210, 0, 1), 0.5) * 255;
    g_autoptr(ErMedia) stacked = er_media_new(project, &error);
    CHECK(stacked != NULL);
    g_autoptr(GBytes) stacked_frame = er_media_seek(stacked, 0.25, WIDTH, HEIGHT, &width, &height, &error);
    CHECK(stacked_frame != NULL);
    pixels = g_bytes_get_data(stacked_frame, NULL);
    CHECK(fabs(pixels[((HEIGHT / 2) * WIDTH + 121) * 4] - after_grade) < 5);

    /* Disabled and neutral adjustments retain their model but do not alter
     * pixels (including when an adjacent grade is still enabled). */
    levels.on = FALSE;
    CHECK(er_project_set_levels(project, clip->id, &levels, &error));
    g_autoptr(ErMedia) disabled = er_media_new(project, &error);
    g_autoptr(GBytes) disabled_frame = disabled ? er_media_seek(disabled, 0.25, WIDTH, HEIGHT,
        &width, &height, &error) : NULL;
    CHECK(disabled_frame != NULL);
    pixels = g_bytes_get_data(disabled_frame, NULL);
    CHECK(ABS(pixels[((HEIGHT / 2) * WIDTH + 121) * 4] - graded[0]) < 3);
    levels = (ErLevelsAdjust){.present = TRUE, .on = TRUE, .white = 255, .gamma = 1.004};
    CHECK(er_project_set_levels(project, clip->id, &levels, &error));
    grey = (ErHueSaturation){.present = TRUE, .on = TRUE};
    CHECK(er_project_set_hue_saturation(project, clip->id, &grey, &error));
    g_autoptr(ErMedia) neutral = er_media_new(project, &error);
    g_autoptr(GBytes) neutral_frame = neutral ? er_media_seek(neutral, 0.25, WIDTH, HEIGHT,
        &width, &height, &error) : NULL;
    CHECK(neutral_frame != NULL);
    CHECK(g_bytes_equal(disabled_frame, neutral_frame));
    g_clear_pointer(&hue_media, er_media_free);
    g_clear_pointer(&grey_media, er_media_free);
    g_clear_pointer(&overlap_media, er_media_free);
    g_unlink(room);
    g_unlink(source);
    (void)ffmpeg;
    return TRUE;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        g_printerr("Usage: %s /path/to/ffmpeg\n", argv[0]);
        return 1;
    }
    check_curve_math();
    check_model_fades();
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-fade-media-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *fixture = g_build_filename(directory, "红.mp4", NULL);
    if (!generate_fixture(argv[1], fixture, &error)) {
        g_printerr("%s\n", error ? error->message : "fixture failed");
        return 1;
    }
    gboolean success = check_render(argv[1], directory) && check_generated(argv[1], directory) &&
                       check_transitions(argv[1], directory) && check_transforms(argv[1], directory) &&
                        check_visual_effects(argv[1], directory) && check_adjustments(argv[1], directory);
    if (!success)
        g_printerr("%s\n", error ? error->message : "render check failed");
    g_unlink(fixture);
    g_rmdir(directory);
    g_print("%s\n", success ? "Verified fades, layers, transitions, transforms and clip effects in rendered output."
                            : "Fade or generated media verification failed.");
    return success ? 0 : 1;
}
