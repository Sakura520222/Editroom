#include "clip_time.h"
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

/* Red to blue at 1 s, 440 Hz to 660 Hz at 2.4 s. */
static gboolean generate_fixture(const char *ffmpeg, const char *path, GError **error)
{
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=c=red:s=160x90:r=30:d=3,drawbox=c=blue:t=fill:enable=gte(t\\,1)",
        "-f", "lavfi", "-i", "aevalsrc=0.20*sin(2*PI*if(lt(t\\,2.4)\\,440\\,660)*t):s=48000:d=3",
        "-c:v", "mpeg4", "-q:v", "1", "-g", "90", "-sc_threshold", "0", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-t", "3", path, NULL
    };
    return run_ffmpeg(command, error);
}

static void add_media(ErProject *project, const char *fixture)
{
    ErAsset source = {.path = (char *)fixture, .name = "红", .kind = ER_MEDIA_VIDEO,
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

static void check_model_speed(void)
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
    const ErClip *later = er_project_place(project, media->id, video->id, audio->id, 5, &error);
    g_assert_no_error(error);

    /* Retiming doubles the source pace and halves the span; untouched neighbours
     * keep their positions, exactly as Swift's retime leaves them. */
    g_assert_true(er_project_set_speed(project, placed->id, 2, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(placed->duration, ==, 1.5);
    g_assert_cmpfloat(placed->speed, ==, 2);
    g_assert_cmpfloat(later->start, ==, 5);
    g_assert_cmpfloat(er_clip_source_time(placed, 1), ==, 2);
    g_assert_cmpfloat(er_clip_source_length(placed), ==, 3);
    const ErClip *partner = NULL;
    for (guint i = 0; i < project->clips->len && !partner; i++) {
        const ErClip *clip = g_ptr_array_index(project->clips, i);
        if (clip != placed && g_strcmp0(clip->linked_id, placed->linked_id) == 0)
            partner = clip;
    }
    g_assert_nonnull(partner);
    g_assert_cmpfloat(partner->duration, ==, 1.5);
    g_assert_cmpfloat(partner->speed, ==, 2);

    /* Same speed again changes nothing; locked tracks and stills refuse. */
    g_assert_false(er_project_set_speed(project, placed->id, 2, NULL));
    g_assert_false(er_project_set_speed(project, placed->id, NAN, &error));
    g_clear_error(&error);

    /* A split takes source time at the clip's pace. */
    g_assert_true(er_project_split(project, placed->id, 0.5, &error));
    g_assert_no_error(error);
    const ErClip *right = clip_on(project, video, 0.5);
    g_assert_nonnull(right);
    g_assert_cmpfloat(right->duration, ==, 1);
    g_assert_cmpfloat(right->source_start, ==, 1);
    g_assert_cmpfloat(right->speed, ==, 2);

    /* Trims move the source start by the same pace. */
    g_assert_true(er_project_trim(project, right->id, 0.75, 1.25, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(right->source_start, ==, 1.5);
    g_assert_cmpfloat(right->duration, ==, 0.5);
    g_assert_false(er_project_trim(project, right->id, 0.75, 2, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_cmpfloat(right->duration, ==, 0.5);
    /* Trimming `later` (still at natural speed) so its source begins at the asset
     * end sets up the fit test. */
    g_assert_true(er_project_trim(project, later->id, 7, 7.25, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(later->source_start, ==, 2);

    /* A shorter asset trims clips that reach past it and drops those beyond it. */
    ((ErAsset *)media)->duration = 2;
    g_assert_cmpuint(er_project_fit_clips(project, media->id), >=, 2);
    g_assert_cmpfloat(placed->duration, ==, 0.5);
    g_assert_nonnull(clip_on(project, video, 0.75));
    g_assert_null(clip_on(project, video, 7));

    /* Round trip keeps the retime. */
    g_autofree char *directory = g_dir_make_tmp("editroom-speed-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *room = g_build_filename(directory, "变速.room", NULL);
    g_assert_true(er_project_save(project, room, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    g_assert_no_error(error);
    g_assert_nonnull(reopened);
    const ErClip *loaded = clip_on(reopened, g_ptr_array_index(reopened->video_tracks, 0), 0);
    g_assert_nonnull(loaded);
    g_assert_cmpfloat(loaded->speed, ==, 2);
    g_assert_cmpfloat(loaded->duration, ==, 0.5);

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

static double peak_sample(const guint8 *pcm, double start)
{
    int peak = 0;
    const guint8 *window = pcm + 2 * (gsize)lround(start * SAMPLE_RATE);
    for (int i = 0; i < SAMPLE_RATE / 20; i++) {
        int raw = window[2 * i] | (window[2 * i + 1] << 8);
        peak = MAX(peak, ABS(raw < 32768 ? raw : raw - 65536));
    }
    return peak / 32768.0;
}

typedef struct { int frame, channel; } ColorPoint;

static gboolean check_preview(const ErProject *project, const ColorPoint *frames, gsize count)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErMedia) media = er_media_new(project, &error);
    CHECK(media != NULL);
    for (gsize i = 0; i < count; i++) {
        int width, height;
        int max_width = i % 2 ? WIDTH : WIDTH / 2;
        g_autoptr(GBytes) pixels = er_media_seek(media, frames[i].frame / (double)FPS,
                                               max_width, HEIGHT, &width, &height, &error);
        CHECK(pixels && width == max_width && height <= HEIGHT);
        gsize size;
        const guint8 *data = g_bytes_get_data(pixels, &size);
        CHECK(size == (gsize)width * height * 4);
        const guint8 *pixel = data + 4 * ((height / 2) * width + width / 2);
        int channel = frames[i].channel;
        if (pixel[channel] < 190 || pixel[1] > 60 || pixel[2 - channel] > 60) {
            g_printerr("Preview frame %d: RGB (%u, %u, %u)\n",
                       frames[i].frame, pixel[0], pixel[1], pixel[2]);
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean check_picture(const char *ffmpeg, const char *mp4, const char *raw,
                              gsize count, const ColorPoint *frames, gsize sample_count)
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
    CHECK(size == count * frame_size);
    for (gsize index = 0; index < sample_count; ++index) {
        const guint8 *pixel = (guint8 *)contents + frame_size * frames[index].frame +
                              ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 3;
        if (pixel[frames[index].channel] < 190 || pixel[1] > 60 || pixel[2 - frames[index].channel] > 60) {
            g_printerr("Speed frame %d: RGB (%u, %u, %u)\n",
                       frames[index].frame, pixel[0], pixel[1], pixel[2]);
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean check_ramp_playback(const ErProject *project, double cut)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErMedia) media = er_media_new(project, &error);
    CHECK(media != NULL);
    CHECK(er_media_play_to(media, cut - 0.4, cut + 0.4, WIDTH, HEIGHT, &error));
    gboolean red = FALSE, blue = FALSE, finished = FALSE;
    gint64 limit = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!finished && g_get_monotonic_time() < limit) {
        int width, height;
        double time;
        g_autoptr(GBytes) pixels = er_media_playback_frame(media, &time, &width, &height, &finished);
        if (pixels) {
            const guint8 *data = g_bytes_get_data(pixels, NULL);
            const guint8 *pixel = data + ((height / 2) * width + width / 2) * 4;
            red |= time < cut && pixel[0] > 190 && pixel[2] < 60;
            blue |= time > cut && pixel[2] > 190 && pixel[0] < 60;
        }
        g_usleep(3000);
    }
    CHECK(red && blue && finished);
    return TRUE;
}

static char *decode_sound(const char *ffmpeg, const char *mp4, const char *raw,
                          gsize *size, GError **error)
{
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-i", mp4,
        "-map", "0:a:0", "-ac", "1", "-ar", "48000", "-c:a", "pcm_s16le", "-f", "s16le", raw, NULL
    };
    char *contents = NULL;
    if (!run_ffmpeg(command, error) || !g_file_get_contents(raw, &contents, size, error))
        return NULL;
    return contents;
}

static gboolean check_sound(const char *ffmpeg, const char *mp4, const char *raw,
                            double before, double silence, double after)
{
    g_autoptr(GError) error = NULL;
    gsize size;
    g_autofree char *contents = decode_sound(ffmpeg, mp4, raw, &size, &error);
    CHECK(contents != NULL);
    double last = MAX(before, MAX(silence, after));
    CHECK(size / 2 >= (gsize)((last + 0.25) * SAMPLE_RATE));
    const guint8 *samples = (guint8 *)contents;
    double fundamental = tone_amplitude(samples, before, 440.0);
    double octave = tone_amplitude(samples, before, 880.0);
    g_print("2x at %.2f s: 440 Hz amplitude %.4f, 880 Hz amplitude %.4f\n", before, fundamental, octave);
    CHECK(fundamental >= 0.03 && fundamental > octave * 4);
    if (silence > 0) {
        CHECK(tone_amplitude(samples, silence, 440.0) < 0.006);
        CHECK(tone_amplitude(samples, after, 440.0) >= 0.03);
    }
    return TRUE;
}

static gboolean pitch_tone(const guint8 *pcm, double at, double fundamental, double speed, gboolean reversed)
{
    double amplitude = tone_amplitude(pcm, at, fundamental);
    double shifted = tone_amplitude(pcm, at, fundamental * speed);
    g_print("%.2fx %s audio at %.3fs: %.0fHz %.4f, %.0fHz %.4f\n",
            speed, reversed ? "reverse" : "forward", at, fundamental, amplitude,
            fundamental * speed, shifted);
    return amplitude > 0.07 && amplitude > shifted * 4;
}

static gboolean check_pitch_range(const char *ffmpeg, const ErProject *project, const char *ranged,
                                  const char *raw, const char *full, gsize full_bytes, double start, double end)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) crop = er_project_crop(project, start, end);
    CHECK(crop && er_media_export_as(crop, ranged, ER_EXPORT_WAV, &error));
    gsize range_bytes = 0;
    g_autofree char *range = decode_sound(ffmpeg, ranged, raw, &range_bytes, &error);
    gsize offset = 2 * llround(start * SAMPLE_RATE);
    CHECK(range && range_bytes == 2 * (gsize)llround((end - start) * SAMPLE_RATE));
    CHECK(full_bytes >= offset + range_bytes && memcmp(range, full + offset, range_bytes) == 0);
    return TRUE;
}

static gboolean check_curve_pitch(const char *ffmpeg, const ErAsset *imported, const char *output,
                                  const char *ranged, const char *raw)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    const ErTrack *video = project->video_tracks->pdata[0];
    const ErTrack *audio = project->audio_tracks->pdata[0];
    const ErAsset *media = er_project_add_asset(project, imported, &error);
    CHECK(media != NULL);
    const ErClip *clip = er_project_place(project, media->id, video->id, audio->id, 0, &error);
    const double points[] = {0.10, 0.45, 0.55, 0.90};
    CHECK(clip && er_project_set_ramp(project, clip->id, 1.25, points, 0.55, 2.4, &error));

    for (int reversed = 0; reversed < 2; reversed++) {
        if (reversed)
            CHECK(er_project_reverse_clip(project, clip->id, &error));
        CHECK(er_media_export_as(project, output, ER_EXPORT_WAV, &error));
        gsize bytes = 0;
        g_autofree char *full = decode_sound(ffmpeg, output, raw, &bytes, &error);
        CHECK(full && bytes / 2 >= (gsize)((clip->duration - 0.02) * SAMPLE_RATE));
        const guint8 *pcm = (const guint8 *)full;
        const double tones[] = {reversed ? 880 : 440, 660, reversed ? 440 : 880};

        // One tone on each continuously changing part of the speed curve.
        const double source_times[] = {0.64, 2.36};
        for (guint i = 0; i < G_N_ELEMENTS(source_times); i++) {
            double source_time = source_times[i];
            double at = er_clip_timeline_span(clip, clip->source_start, source_time);
            CHECK(pitch_tone(pcm, at, tones[i * 2], er_clip_speed_at_source(clip, source_time), reversed));
        }
        const double seam = 0.975;
        double seam_source = er_clip_source_time(clip, seam);
        CHECK(pitch_tone(pcm, seam, tones[reversed ? 1 : 0],
                         er_clip_speed_at_source(clip, seam_source), reversed));

        for (int i = 0; i < 2; i++) {
            double cut = er_clip_timeline_span(clip, clip->source_start, i + 1);
            double before = tone_amplitude(pcm, cut - 0.08, tones[i]);
            double after = tone_amplitude(pcm, cut + 0.03, tones[i + 1]);
            g_print("%s curve landmark %.3fs: %.0fHz %.4f -> %.0fHz %.4f\n",
                    reversed ? "Reverse" : "Forward", cut, tones[i], before, tones[i + 1], after);
            CHECK(before > 0.07 && before > 4 * tone_amplitude(pcm, cut - 0.08, tones[i + 1]));
            CHECK(after > 0.07 && after > 4 * tone_amplitude(pcm, cut + 0.03, tones[i]));
        }
        // Two ranges start on different sides of the first processing block.
        CHECK(check_pitch_range(ffmpeg, project, ranged, raw, full, bytes, 0.9, 1.3));
        CHECK(check_pitch_range(ffmpeg, project, ranged, raw, full, bytes, 1.9, 2.4));
        g_print("%s curve WAV ranges match the corresponding full PCM.\n", reversed ? "Reverse" : "Forward");
    }
    return TRUE;
}

static gboolean check_variable_rate_pitch(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *source = g_build_filename(directory, "变帧率.mp4", NULL);
    g_autofree char *output = g_build_filename(directory, "音高.wav", NULL);
    g_autofree char *ranged = g_build_filename(directory, "音高范围.wav", NULL);
    g_autofree char *raw = g_build_filename(directory, "pitch.raw", NULL);
    const char *const command[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "lavfi", "-i", "color=red:s=160x90:r=30:d=3",
        "-f", "lavfi", "-i",
        "aevalsrc='0.17*sin(2*PI*if(lt(t,1),440,if(lt(t,2),660,880))*t)':s=44100:d=3",
        "-vf", "select='not(mod(n,3))+gte(t,1)'", "-fps_mode", "vfr",
        "-c:v", "mpeg4", "-g", "90", "-sc_threshold", "0", "-c:a", "aac", "-t", "3", source, NULL,
    };
    CHECK(run_ffmpeg(command, &error));
    g_autoptr(ErAsset) imported = er_media_probe(source, &error);
    CHECK(imported && imported->has_audio);
    for (guint i = 0; i < 3; i++) {
        const double rates[] = {1.5, 0.75, 2.5};
        double speed = rates[i];
        gboolean reversed = i == 1;
        g_autoptr(ErProject) project = er_project_new();
        project->width = WIDTH;
        project->height = HEIGHT;
        project->fps = FPS;
        const ErTrack *video = project->video_tracks->pdata[0];
        const ErTrack *audio = project->audio_tracks->pdata[0];
        const ErAsset *media = er_project_add_asset(project, imported, &error);
        CHECK(media != NULL);
        const ErClip *placed = er_project_place(project, media->id, video->id, audio->id, 0, &error);
        CHECK(placed && er_project_set_speed(project, placed->id, speed, &error));
        if (reversed)
            CHECK(er_project_reverse_clip(project, placed->id, &error));
        CHECK(er_media_export_as(project, output, ER_EXPORT_WAV, &error));
        gsize bytes = 0;
        g_autofree char *full = decode_sound(ffmpeg, output, raw, &bytes, &error);
        CHECK(full && bytes / 2 >= (gsize)((placed->duration - 0.01) * SAMPLE_RATE));
        const guint8 *pcm = (const guint8 *)full;
        double first_cut = 1 / speed;
        CHECK(pitch_tone(pcm, first_cut - 0.10, reversed ? 880 : 440, speed, reversed));
        CHECK(pitch_tone(pcm, first_cut + 0.04, 660, speed, reversed));
        CHECK(pitch_tone(pcm, 2 / speed + 0.08, reversed ? 440 : 880, speed, reversed));

        if (i == 0) {
            CHECK(pitch_tone(pcm, 0.975, 660, speed, FALSE));
            CHECK(check_pitch_range(ffmpeg, project, ranged, raw, full, bytes, 0.9, 1.3));
        }
    }
    CHECK(check_curve_pitch(ffmpeg, imported, output, ranged, raw));
    g_unlink(source);
    g_unlink(output);
    g_unlink(ranged);
    g_unlink(raw);
    return TRUE;
}

static gboolean check_reverse(const char *ffmpeg, const char *directory)
{
    g_autofree char *fixture = g_build_filename(directory, "红.mp4", NULL);
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    add_media(project, fixture);
    const ErTrack *video = g_ptr_array_index(project->video_tracks, 0);
    const ErTrack *audio = g_ptr_array_index(project->audio_tracks, 0);
    const ErAsset *asset = g_ptr_array_index(project->assets, 0);
    g_autoptr(GError) error = NULL;
    const ErClip *placed = er_project_place(project, asset->id, video->id, audio->id, 0, &error);
    CHECK(placed != NULL);
    CHECK(er_project_trim(project, placed->id, 0.4, 2.8, &error));
    CHECK(er_project_reverse_clip(project, placed->id, &error));
    CHECK(placed->reversed && fabs(placed->source_start - 0.2) < 1e-6);
    const ErClip *partner = clip_on(project, audio, 0.4);
    CHECK(partner && partner->reversed && fabs(partner->source_start - 0.2) < 1e-6);
    CHECK(er_project_reverse_clip(project, placed->id, &error));
    CHECK(!placed->reversed && fabs(placed->source_start - 0.4) < 1e-6);
    CHECK(er_project_reverse_clip(project, placed->id, &error));
    CHECK(er_project_split(project, placed->id, 1.4, &error));
    const ErClip *right = clip_on(project, video, 1.4);
    CHECK(right && right->reversed && fabs(right->source_start - 1.2) < 1e-6);

    g_autofree char *room = g_build_filename(directory, "倒放.room", NULL);
    g_autofree char *mp4 = g_build_filename(directory, "倒放.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "reverse.raw", NULL);
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened != NULL);
    static const ColorPoint samples[] = {{14, 2}, {40, 2}, {44, 2}, {64, 2}, {69, 0}, {81, 0}};
    static const ColorPoint seek_samples[] = {{81, 0}, {14, 2}, {69, 0}, {40, 2}, {64, 2}};
    CHECK(check_preview(reopened, seek_samples, G_N_ELEMENTS(seek_samples)));
    CHECK(er_media_export_as(reopened, mp4, ER_EXPORT_H264, &error));
    CHECK(check_picture(ffmpeg, mp4, raw, 84, samples, G_N_ELEMENTS(samples)));
    gsize size;
    g_autofree char *contents = decode_sound(ffmpeg, mp4, raw, &size, &error);
    CHECK(contents && size / 2 >= 2.6 * SAMPLE_RATE);
    const guint8 *pcm = (guint8 *)contents;
    double early = tone_amplitude(pcm, 0.56, 660);
    double late = tone_amplitude(pcm, 2.48, 440);
    g_print("Reverse audio: 660 Hz amplitude %.4f early, 440 Hz amplitude %.4f late\n", early, late);
    CHECK(early > 0.04 && early > 4 * tone_amplitude(pcm, 0.56, 440));
    CHECK(late > 0.04 && late > 4 * tone_amplitude(pcm, 2.48, 660));
    g_unlink(room);
    g_unlink(mp4);
    g_unlink(raw);
    return TRUE;
}

static gboolean check_render(const char *ffmpeg, const char *directory)
{
    g_autofree char *fixture = g_build_filename(directory, "红.mp4", NULL);
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    add_media(project, fixture);
    const ErTrack *video = g_ptr_array_index(project->video_tracks, 0);
    const ErTrack *audio = g_ptr_array_index(project->audio_tracks, 0);
    const ErAsset *media = g_ptr_array_index(project->assets, 0);
    g_autoptr(GError) error = NULL;
    const ErClip *placed = er_project_place(project, media->id, video->id, audio->id, 0, &error);
    g_assert_no_error(error);
    g_autofree char *mp4 = g_build_filename(directory, "变速.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "speed.raw", NULL);
    CHECK(er_media_export_as(project, mp4, ER_EXPORT_H264, &error));
    gsize size;
    g_autofree char *identity = decode_sound(ffmpeg, mp4, raw, &size, &error);
    CHECK(identity && size / 2 >= SAMPLE_RATE);
    double reference = tone_amplitude((const guint8 *)identity, 0.5, 440.0);
    g_print("1x at 0.50 s: 440 Hz amplitude %.4f\n", reference);
    CHECK(reference > 0.08);
    g_assert_true(er_project_set_speed(project, placed->id, 2, &error));
    g_assert_no_error(error);

    static const ColorPoint speed_samples[] = {{12, 0}, {14, 0}, {17, 2}, {19, 2}};
    CHECK(er_media_export_as(project, mp4, ER_EXPORT_H264, &error));
    CHECK(check_picture(ffmpeg, mp4, raw, 45, speed_samples, G_N_ELEMENTS(speed_samples)));
    CHECK(check_sound(ffmpeg, mp4, raw, 0.5, 0, 0));

    g_autofree char *freeze_id = er_project_insert_freeze(project, placed->id, 0.4, 2, &error);
    CHECK(freeze_id != NULL);
    CHECK(project->clips->len == 5);
    const ErClip *hold = er_project_clip(project, freeze_id);
    CHECK(hold && hold->freeze && hold->linked_id == NULL);
    CHECK(fabs(er_clip_source_time(hold, 1.5) - 0.8) < 1e-6);
    const ErClip *video_right = clip_on(project, video, 2.4);
    const ErClip *audio_right = clip_on(project, audio, 2.4);
    CHECK(video_right && audio_right && video_right->linked_id);
    CHECK(g_str_equal(video_right->linked_id, audio_right->linked_id));
    CHECK(fabs(video_right->source_start - 0.8) < 1e-6);

    g_autofree char *room = g_build_filename(directory, "冻结.room", NULL);
    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened != NULL);
    const ErClip *loaded_hold = er_project_clip(reopened, freeze_id);
    CHECK(loaded_hold && loaded_hold->freeze && fabs(loaded_hold->source_start - 0.8) < 1e-6);
    g_autoptr(ErProject) cropped = er_project_crop(reopened, 1, 2);
    const ErClip *cropped_hold = er_project_clip(cropped, freeze_id);
    CHECK(cropped_hold && cropped_hold->freeze && fabs(cropped_hold->source_start - 0.8) < 1e-6);

    static const ColorPoint freeze_samples[] = {{8, 0}, {13, 0}, {40, 0}, {70, 0}, {73, 0}, {77, 2}};
    static const ColorPoint seek_samples[] = {{77, 2}, {40, 0}, {8, 0}, {73, 0}, {70, 0}};
    CHECK(check_preview(reopened, seek_samples, G_N_ELEMENTS(seek_samples)));
    CHECK(er_media_export_as(reopened, mp4, ER_EXPORT_H264, &error));
    CHECK(check_picture(ffmpeg, mp4, raw, 105, freeze_samples, G_N_ELEMENTS(freeze_samples)));
    CHECK(check_sound(ffmpeg, mp4, raw, 0.08, 1.0, 2.65));
    g_unlink(room);
    g_unlink(mp4);
    g_unlink(raw);
    return TRUE;
}

static gboolean check_ramp(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *fixture = g_build_filename(directory, "红.mp4", NULL);
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    project->fps = FPS;
    add_media(project, fixture);
    const ErTrack *video = project->video_tracks->pdata[0];
    const ErTrack *audio = project->audio_tracks->pdata[0];
    const ErAsset *asset = project->assets->pdata[0];
    const ErClip *clip = er_project_place(project, asset->id, video->id, audio->id, 0, &error);
    CHECK(clip != NULL);
    const double points[] = {0.15, 0.35, 0.65, 0.85};
    CHECK(er_project_set_ramp(project, clip->id, 1, points, 0.5, 2, &error));
    CHECK(clip->has_ramp && fabs(clip->ramp.in_from - 0.45) < 1e-6);
    CHECK(clip->duration > 3 && clip->duration < 4);
    CHECK(fabs(er_clip_source_time(clip, 0.5) - 0.25) < 1e-8);
    const ErClip *linked = clip_on(project, audio, 0);
    CHECK(linked && er_clip_same_ramp(clip, linked));
    double step = er_clip_timeline_span(clip, 0, 1);
    CHECK(step > 1.55 && step < 1.8);
    CHECK(fabs(er_clip_source_time(clip, step) - 1) < 1e-8);
    double late = er_clip_timeline_span(clip, 0, 2.65);
    double middle = er_clip_timeline_span(clip, 0, 1.3);
    CHECK(fabs(er_clip_source_time(clip, late) - 2.65) < 1e-8);

    double split = 29.0 / FPS;
    double source_at_split = er_clip_source_time(clip, split);
    int frame_count = (int)lround(clip->duration * FPS);
    CHECK(er_project_split(project, clip->id, split, &error));
    const ErClip *right = clip_on(project, video, split);
    CHECK(right && fabs(right->source_start - source_at_split) < 1e-8 && er_clip_same_ramp(clip, right));
    CHECK(fabs(er_clip_source_time(right, step) - 1) < 1e-7);
    g_autofree char *room = g_build_filename(directory, "曲线.room", NULL);
    g_autofree char *mp4 = g_build_filename(directory, "曲线.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "ramp.raw", NULL);
    CHECK(er_project_reverse_clip(project, right->id, &error));
    CHECK(right->reversed && fabs(right->ramp.in_from - 0.45) < 1e-7 && right->ramp.start_speed == 2);
    const ColorPoint reverse[] = {{34, 2}, {frame_count - 5, 0}};
    CHECK(check_preview(project, reverse, G_N_ELEMENTS(reverse)));
    CHECK(er_media_export_as(project, mp4, ER_EXPORT_H264, &error));
    CHECK(check_picture(ffmpeg, mp4, raw, frame_count, reverse, G_N_ELEMENTS(reverse)));
    gsize size;
    g_autofree char *reverse_audio = decode_sound(ffmpeg, mp4, raw, &size, &error);
    CHECK(reverse_audio && size / 2 >= 2 * SAMPLE_RATE);
    const guint8 *backwards = (const guint8 *)reverse_audio;
    CHECK(pitch_tone(backwards, 1.05, 660, 2, TRUE));
    CHECK(er_project_reverse_clip(project, right->id, &error));
    CHECK(!right->reversed && fabs(right->source_start - source_at_split) < 0.04);

    CHECK(er_project_save(project, room, &error));
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    CHECK(reopened != NULL);
    const ErClip *loaded = er_project_clip(reopened, right->id);
    CHECK(loaded && er_clip_same_ramp(right, loaded));
    int cut_frame = (int)ceil(step * FPS);
    const ColorPoint frames[] = {{cut_frame + 3, 2}, {15, 0}, {cut_frame - 3, 0}, {frame_count - 4, 2}};
    CHECK(check_preview(reopened, frames, G_N_ELEMENTS(frames)));
    CHECK(check_ramp_playback(reopened, step));
    CHECK(er_media_export_as(reopened, mp4, ER_EXPORT_H264, &error));
    CHECK(check_picture(ffmpeg, mp4, raw, frame_count, frames, G_N_ELEMENTS(frames)));
    g_autofree char *contents = decode_sound(ffmpeg, mp4, raw, &size, &error);
    CHECK(contents && size / 2 >= (late + 0.05) * SAMPLE_RATE);
    const guint8 *pcm = (guint8 *)contents;
    double slow_original = tone_amplitude(pcm, 0.25, 440);
    double slow_shifted = tone_amplitude(pcm, 0.25, 220);
    double original = tone_amplitude(pcm, middle, 440);
    double fast_original = tone_amplitude(pcm, late, 660);
    double fast_shifted = tone_amplitude(pcm, late, 1320);
    g_print("Ramp audio: 0.5x 220Hz %.4f / 440Hz %.4f; 1x 440Hz %.4f; 2x 660Hz %.4f / 1320Hz %.4f\n",
            slow_shifted, slow_original, original, fast_original, fast_shifted);
    CHECK(slow_original > 0.07 && slow_original > 4 * slow_shifted && original > 0.07 &&
          fast_original > 0.07 && fast_original > 4 * fast_shifted);
    CHECK(peak_sample(pcm, 1.15) > 0.04 && peak_sample(pcm, 2.7) > 0.04);
    CHECK(er_project_set_ramp(reopened, loaded->id, 1, NULL, 1, 1, &error));
    CHECK(!loaded->has_ramp && loaded->speed == 1);
    CHECK(er_project_save(reopened, room, &error));
    g_autoptr(ErProject) cleared = er_project_load(room, &error);
    CHECK(cleared != NULL);
    const ErClip *cleared_clip = er_project_clip(cleared, loaded->id);
    CHECK(cleared_clip && !cleared_clip->has_ramp && cleared_clip->speed == 1);

    g_unlink(room);
    g_unlink(mp4);
    g_unlink(raw);
    return TRUE;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        g_printerr("Usage: %s /path/to/ffmpeg\n", argv[0]);
        return 1;
    }
    g_setenv("SDL_AUDIODRIVER", "dummy", TRUE);
    check_model_speed();
    g_print("Model speed checks passed.\n");
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-speed-media-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *fixture = g_build_filename(directory, "红.mp4", NULL);
    if (!generate_fixture(argv[1], fixture, &error)) {
        g_printerr("%s\n", error ? error->message : "fixture failed");
        return 1;
    }
    gboolean success = check_render(argv[1], directory) && check_reverse(argv[1], directory) &&
                       check_ramp(argv[1], directory) && check_variable_rate_pitch(argv[1], directory);
    if (!success)
        g_printerr("%s\n", error ? error->message : "render check failed");
    g_unlink(fixture);
    g_rmdir(directory);
    g_print("%s\n", success ? "Verified speed, ramp, freeze, and reverse against the source frames and audio."
                            : "Clip timing render verification failed.");
    return success ? 0 : 1;
}
