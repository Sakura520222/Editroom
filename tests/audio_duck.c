#include "clip_time.h"
#include "media.h"
#include "scrub_audio.h"
#include "track_edit.h"

#include <glib/gstdio.h>
#include <libavutil/intreadwrite.h>
#include <math.h>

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
    if (g_spawn_check_wait_status(status, error))
        return TRUE;
    g_prefix_error(error, "%s: ", diagnostics);
    return FALSE;
}

static const ErAsset *make_tone(ErProject *project, const char *ffmpeg, const char *path,
                                const char *source, GError **error)
{
    const char *const create[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i", source,
                                   "-ac", "2", "-c:a", "pcm_s24le", path, NULL};
    if (!run_ffmpeg(create, error))
        return NULL;
    g_autoptr(ErAsset) asset = er_media_probe(path, error);
    return asset ? er_project_add_asset(project, asset, error) : NULL;
}

static GBytes *read_wav_mix(const ErProject *project, const char *ffmpeg, const char *wav,
                             const char *raw, GError **error)
{
    if (!er_media_export_as(project, wav, ER_EXPORT_WAV, error))
        return NULL;
    const char *const decode[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-i", wav,
        "-map", "0:a:0", "-ac", "2", "-ar", G_STRINGIFY(ER_SCRUB_AUDIO_RATE),
        "-c:a", "pcm_s16le", "-f", "s16le", raw, NULL};
    if (!run_ffmpeg(decode, error))
        return NULL;
    gsize size;
    char *samples = NULL;
    return g_file_get_contents(raw, &samples, &size, error) ? g_bytes_new_take(samples, size) : NULL;
}

static double bed_level(GBytes *pcm, double time)
{
    enum { window = ER_SCRUB_AUDIO_RATE / 50, stride = ER_SCRUB_AUDIO_CHANNELS * ER_SCRUB_AUDIO_SAMPLE_BYTES };
    gsize size;
    const guint8 *data = g_bytes_get_data(pcm, &size);
    const gsize first = (gsize)llround(time * ER_SCRUB_AUDIO_RATE) - window / 2;
    g_assert_cmpuint((first + window) * stride, <=, size);
    double real = 0, imaginary = 0;
    for (int n = 0; n < window; n++) {
        double phase = 2 * G_PI * n * 1000 / ER_SCRUB_AUDIO_RATE;
        double sample = (gint16)AV_RL16(data + (first + n) * stride) / 32768.0;
        real += sample * cos(phase);
        imaginary += sample * sin(phase);
    }
    return 2 * hypot(real, imaginary) / window;
}

static gboolean check_model(const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *voice = project->audio_tracks->pdata[0], *bed = project->audio_tracks->pdata[1];
    CHECK(!bed->duck_under && bed->duck_db == ER_TRACK_DUCK_DEFAULT_DB);
    CHECK(er_project_set_track_duck(project, bed->id, voice->id, -17.25, &error));
    CHECK(bed->duck_under && g_str_equal(bed->duck_under, voice->id) && bed->duck_db == -17.25);
    g_autofree char *path = g_build_filename(directory, "压低音量.room", NULL);
    CHECK(er_project_save(project, path, &error));
    g_autoptr(ErProject) loaded = er_project_load(path, &error);
    CHECK(loaded);
    const ErTrack *restored = er_project_track(loaded, bed->id);
    CHECK(restored && g_str_equal(restored->duck_under, voice->id) && restored->duck_db == -17.25);
    g_autoptr(ErProject) copy = er_project_copy(loaded);
    const ErTrack *copied = er_project_track(copy, bed->id);
    CHECK(copied && copied->duck_under != restored->duck_under && g_str_equal(copied->duck_under, voice->id));
    CHECK(er_project_remove_track(copy, voice->id, &error));
    CHECK(er_project_save(copy, path, &error));
    g_clear_pointer(&loaded, er_project_free);
    loaded = er_project_load(path, &error);
    CHECK(loaded);
    restored = er_project_track(loaded, bed->id);
    CHECK(restored && g_str_equal(restored->duck_under, voice->id) && !er_project_track(loaded, voice->id));
    CHECK(er_project_set_track_duck(loaded, bed->id, NULL, -24, &error));
    CHECK(er_project_save(loaded, path, &error));
    g_clear_pointer(&copy, er_project_free);
    copy = er_project_load(path, &error);
    CHECK(copy);
    copied = er_project_track(copy, bed->id);
    CHECK(copied && !copied->duck_under && copied->duck_db == -24);
    g_unlink(path);
    return TRUE;
}

static gboolean check_mix(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->fps = 60;
    const ErTrack *voice = project->audio_tracks->pdata[0], *bed = project->audio_tracks->pdata[1];
    g_autofree char *voice_file = g_build_filename(directory, "压低测试触发音.wav", NULL);
    g_autofree char *bed_file = g_build_filename(directory, "压低测试背景音.wav", NULL);
    const ErAsset *key = make_tone(project, ffmpeg, voice_file,
        "aevalsrc=0.24*sin(2*PI*500*t):s=48000:d=0.4", &error);
    CHECK(key);
    const ErAsset *music = make_tone(project, ffmpeg, bed_file,
        "aevalsrc=0.20*sin(2*PI*1000*t):s=48000:d=4", &error);
    CHECK(music);
    CHECK(er_project_place(project, music->id, bed->id, NULL, 0, &error));
    const ErClip *first = er_project_place(project, key->id, voice->id, NULL, 1, &error);
    CHECK(first);
    const ErClip *middle = er_project_place(project, key->id, voice->id, NULL, 1.65, &error);
    CHECK(middle && er_project_trim(project, middle->id, 1.65, 1.9, &error));
    const ErClip *last = er_project_place(project, key->id, voice->id, NULL, 2.4, &error);
    CHECK(last && er_project_trim(project, last->id, 2.4, 2.7, &error));
    CHECK(er_project_set_track_gain(project, voice->id, -45, &error));

    g_autoptr(GBytes) baseline = er_scrub_audio_render(project, NULL, &error);
    CHECK(baseline && bed_level(baseline, 1.2) > .10);
    CHECK(er_project_set_track_duck(project, bed->id, voice->id, -18, &error));
    g_autoptr(GBytes) ducked = er_scrub_audio_render(project, NULL, &error);
    CHECK(ducked && g_bytes_get_size(ducked) == g_bytes_get_size(baseline));
    const double low = pow(10, -18.0 / 20);
    const double during_attack = (1 + low) / 2;
    const double during_release = low + (1 - low) * 0.4;
    /* At 2.25 the next attack starts. The preceding release is still rising.
     * Swift places no knot at their crossing, so the ramp follows this chord. */
    const double across_overlap = low + (1 - low) * 0.7 / 2;
    const double times[] = {0.6, 0.925, 1.22, 1.52, 2.10, 2.325, 2.62, 3.35};
    const double levels[] = {1, during_attack, low, low, during_release, across_overlap, low, 1};
    for (guint i = 0; i < G_N_ELEMENTS(times); i++) {
        double ratio = bed_level(ducked, times[i]) / bed_level(baseline, times[i]);
        g_print("Duck at %.3f: %.4f (expected %.4f)\n", times[i], ratio, levels[i]);
        CHECK(fabs(ratio - levels[i]) < .018);
    }
    g_autofree char *wav = g_build_filename(directory, "压低导出.wav", NULL);
    g_autofree char *raw = g_build_filename(directory, "duck-reference.pcm", NULL);
    g_autoptr(GBytes) reference = read_wav_mix(project, ffmpeg, wav, raw, &error);
    CHECK(reference && g_bytes_equal(reference, ducked));

    CHECK(er_project_set_speed(project, first->id, 2, &error));
    g_autoptr(GBytes) retimed = er_scrub_audio_render(project, NULL, &error);
    double retimed_level = low + (1 - low) * 0.46;
    CHECK(retimed && fabs(bed_level(retimed, 1.43) / bed_level(baseline, 1.43) - retimed_level) < .018);
    CHECK(er_project_set_speed(project, first->id, 1, &error));

    /* A cropped export analyzes its own clips, rather than carrying activity
     * across the selected range from voice clips outside it. */
    g_autoptr(ErProject) range = er_project_crop(project, 1.45, 1.55);
    CHECK(range);
    g_autoptr(GBytes) range_pcm = er_scrub_audio_render(range, NULL, &error);
    CHECK(range_pcm && fabs(bed_level(range_pcm, .05) / bed_level(baseline, 1.5) - 1) < .02);
    g_clear_pointer(&reference, g_bytes_unref);
    reference = read_wav_mix(range, ffmpeg, wav, raw, &error);
    CHECK(reference && g_bytes_equal(reference, range_pcm));

    CHECK(er_project_set_track_flag(project, voice->id, ER_TRACK_MUTED, TRUE, &error));
    g_autoptr(GBytes) no_key = er_scrub_audio_render(project, NULL, &error);
    CHECK(no_key && fabs(bed_level(no_key, 1.22) / bed_level(baseline, 1.22) - 1) < .02);
    CHECK(er_project_set_track_flag(project, voice->id, ER_TRACK_MUTED, FALSE, &error));
    CHECK(er_project_set_track_flag(project, bed->id, ER_TRACK_SOLO, TRUE, &error));
    g_clear_pointer(&no_key, g_bytes_unref);
    no_key = er_scrub_audio_render(project, NULL, &error);
    CHECK(no_key && fabs(bed_level(no_key, 1.22) / bed_level(baseline, 1.22) - 1) < .02);

    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_autoptr(GBytes) cancelled = er_scrub_audio_render(project, cancel, &error);
    CHECK(!cancelled && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));

    const char *files[] = {voice_file, bed_file, wav, raw};
    for (guint i = 0; i < G_N_ELEMENTS(files); i++)
        g_unlink(files[i]);
    return TRUE;
}

static gboolean check_linked_transition(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->fps = 60;
    const ErTrack *video = project->video_tracks->pdata[0];
    const ErTrack *key_track = project->audio_tracks->pdata[0], *bed = project->audio_tracks->pdata[1];
    g_autofree char *source = g_build_filename(directory, "联动转场.mov", NULL);
    g_autofree char *key_path = g_build_filename(directory, "转场触发.wav", NULL);
    const char *const make_video[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        "color=c=red:s=160x90:r=60:d=1", "-f", "lavfi", "-i",
        "aevalsrc=0.20*sin(2*PI*1000*t):s=48000:d=1", "-c:v", "mpeg4", "-ac", "2", "-c:a", "pcm_s24le",
        source, NULL};
    CHECK(run_ffmpeg(make_video, &error));
    g_autoptr(ErAsset) imported = er_media_probe(source, &error);
    const ErAsset *picture = imported ? er_project_add_asset(project, imported, &error) : NULL;
    CHECK(picture && picture->has_audio && er_project_place(project, picture->id, video->id, bed->id, 0, &error));
    const ErClip *second = er_project_place(project, picture->id, video->id, bed->id, 1, &error);
    CHECK(second && er_project_set_transition(project, second->id, ER_TRANSITION_DIP_TO_BLACK, .4, &error));
    const ErAsset *key = make_tone(project, ffmpeg, key_path,
        "aevalsrc=0.24*sin(2*PI*500*t):s=48000:d=0.7", &error);
    CHECK(key && er_project_place(project, key->id, key_track->id, NULL, .6, &error));
    CHECK(er_project_set_track_duck(project, bed->id, key_track->id, -18, &error));
    g_autoptr(GBytes) mixed = er_scrub_audio_render(project, NULL, &error);
    CHECK(mixed);
    const double ducked = bed_level(mixed, .75);
    CHECK(ducked > .012 && ducked < .023 && bed_level(mixed, 1.0) < ducked / 4);
    g_autofree char *wav = g_build_filename(directory, "联动转场混音.wav", NULL);
    g_autofree char *raw = g_build_filename(directory, "transition-duck-reference.pcm", NULL);
    g_autoptr(GBytes) reference = read_wav_mix(project, ffmpeg, wav, raw, &error);
    CHECK(reference && g_bytes_equal(reference, mixed));
    const char *files[] = {source, key_path, wav, raw};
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
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-audio-duck-XXXXXX", &error);
    if (!directory) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (!check_model(directory) || !check_mix(argv[1], directory) || !check_linked_transition(argv[1], directory)) {
        g_printerr("Ducking fixtures retained in %s\n", directory);
        return 1;
    }
    g_rmdir(directory);
    return 0;
}

