#include "scrub_audio.h"
#include "clip_time.h"
#include "media.h"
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

static const ErClip *place_tone(ErProject *project, const ErTrack *track, const char *ffmpeg,
                                const char *file, const char *input, double start, GError **error)
{
    const char *const arguments[] = {ffmpeg, "-nostdin", "-v", "error", "-y",
        "-f", "lavfi", "-i", input, "-ac", "2", "-c:a", "pcm_s24le", file, NULL};
    if (!run_ffmpeg(arguments, error))
        return NULL;
    g_autoptr(ErAsset) source = er_media_probe(file, error);
    const ErAsset *asset = source ? er_project_add_asset(project, source, error) : NULL;
    return asset ? er_project_place(project, asset->id, track->id, NULL, start, error) : NULL;
}

static GBytes *reference_pcm(const ErProject *project, const char *ffmpeg, const char *wav,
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
    char *data = NULL;
    if (!g_file_get_contents(raw, &data, &size, error))
        return NULL;
    return g_bytes_new_take(data, size);
}

static double amplitude(GBytes *audio, double time, double frequency)
{
    enum { window = ER_SCRUB_AUDIO_RATE / 20, step = ER_SCRUB_AUDIO_CHANNELS * ER_SCRUB_AUDIO_SAMPLE_BYTES };
    gsize size;
    const guint8 *data = g_bytes_get_data(audio, &size);
    gsize from = (gsize)llround(time * ER_SCRUB_AUDIO_RATE);
    g_assert_cmpuint((from + window) * step, <=, size);
    double real = 0, imaginary = 0;
    for (int sample = 0; sample < window; sample++) {
        double angle = 2 * G_PI * sample * frequency / ER_SCRUB_AUDIO_RATE;
        double value = (gint16)AV_RL16(data + (from + sample) * step) / 32768.0;
        real += value * cos(angle);
        imaginary += value * sin(angle);
    }
    return 2 * hypot(real, imaginary) / window;
}

static gboolean silent_audio(GBytes *bytes, gsize expected)
{
    if (!bytes || g_bytes_get_size(bytes) != expected)
        return FALSE;
    const guint8 *samples = g_bytes_get_data(bytes, NULL);
    for (gsize i = 0; i < expected; i++)
        if (samples[i])
            return FALSE;
    return TRUE;
}

static gpointer cancel_mix(gpointer data)
{
    g_usleep(10000);
    g_cancellable_cancel(data);
    return NULL;
}

static gboolean test_mix(const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->fps = 30000.0 / 1001;
    const ErTrack *one = project->audio_tracks->pdata[0];
    const ErTrack *two = project->audio_tracks->pdata[1];
    const ErTrack *three = er_project_add_track(project, ER_AUDIO, &error);
    CHECK(three);
    g_autofree char *a = g_build_filename(directory, "第一音轨.wav", NULL);
    g_autofree char *b = g_build_filename(directory, "第二音轨.wav", NULL);
    g_autofree char *c = g_build_filename(directory, "静音轨.wav", NULL);
    const ErClip *one_clip = place_tone(project, one, ffmpeg, a,
        "aevalsrc=0.25*sin(2*PI*440*t):s=48000:d=1.60", 0.25, &error);
    CHECK(one_clip);
    const ErClip *two_clip = place_tone(project, two, ffmpeg, b,
        "aevalsrc=0.20*sin(2*PI*997*t):s=48000:d=1.80", 0.80, &error);
    CHECK(two_clip);
    CHECK(place_tone(project, three, ffmpeg, c,
        "aevalsrc=0.40*sin(2*PI*1760*t):s=48000:d=1.30", 0.70, &error));
    CHECK(er_project_add_solid(project, 0, 3.2, NULL, NULL, &error));
    CHECK(er_project_set_track_gain(project, one->id, -6.0, &error));
    CHECK(er_project_set_fade(project, one_clip->id, 0.24, 0.28, ER_FADE_LINEAR, ER_FADE_SMOOTH, &error));
    CHECK(er_project_set_speed(project, two_clip->id, 1.5, &error));
    CHECK(er_project_set_track_flag(project, three->id, ER_TRACK_MUTED, TRUE, &error));
    g_autofree char *wav = g_build_filename(directory, "导出混音.wav", NULL);
    g_autofree char *raw = g_build_filename(directory, "reference.pcm", NULL);

    g_autoptr(GBytes) mixed = er_scrub_audio_render(project, NULL, &error);
    CHECK(mixed);
    g_autoptr(GBytes) reference = reference_pcm(project, ffmpeg, wav, raw, &error);
    CHECK(reference && g_bytes_equal(mixed, reference));
    const gsize length = g_bytes_get_size(mixed);
    CHECK(length % (ER_SCRUB_AUDIO_SAMPLE_BYTES * ER_SCRUB_AUDIO_CHANNELS) == 0);
    CHECK(amplitude(mixed, 0.08, 440) < 0.001 && amplitude(mixed, 2.8, 997) < 0.001);
    const double early = amplitude(mixed, 0.28, 440), full = amplitude(mixed, 0.60, 440);
    CHECK(full > 0.04 && full < 0.10 && early < full / 2);
    CHECK(amplitude(mixed, 1.02, 440) > 0.04 && amplitude(mixed, 1.02, 997) > 0.04);
    CHECK(amplitude(mixed, 1.02, 1760) < 0.006);

    CHECK(er_project_set_track_flag(project, two->id, ER_TRACK_SOLO, TRUE, &error));
    g_autoptr(GBytes) solo = er_scrub_audio_render(project, NULL, &error);
    CHECK(solo);
    g_autoptr(GBytes) solo_reference = reference_pcm(project, ffmpeg, wav, raw, &error);
    CHECK(solo_reference && g_bytes_equal(solo, solo_reference) && g_bytes_get_size(solo) == length);
    CHECK(amplitude(solo, 0.60, 440) < 0.001 && amplitude(solo, 1.02, 997) > 0.04);

    CHECK(er_project_set_track_flag(project, one->id, ER_TRACK_MUTED, TRUE, &error));
    CHECK(er_project_set_track_flag(project, two->id, ER_TRACK_MUTED, TRUE, &error));
    g_autoptr(GBytes) muted = er_scrub_audio_render(project, NULL, &error);
    CHECK(silent_audio(muted, length));
    g_autoptr(ErProject) video_only = er_project_new();
    video_only->fps = project->fps;
    CHECK(er_project_add_solid(video_only, 0, 3.2, NULL, NULL, &error));
    g_autoptr(GBytes) no_audio = er_scrub_audio_render(video_only, NULL, &error);
    CHECK(silent_audio(no_audio, length));
    g_autoptr(ErProject) empty = er_project_new();
    g_autoptr(GBytes) none = er_scrub_audio_render(empty, NULL, &error);
    CHECK(none && g_bytes_get_size(none) == 0);

    CHECK(er_project_set_track_flag(project, one->id, ER_TRACK_MUTED, FALSE, &error));
    CHECK(er_project_set_track_flag(project, two->id, ER_TRACK_MUTED, FALSE, &error));
    CHECK(er_project_set_track_flag(project, two->id, ER_TRACK_SOLO, FALSE, &error));
    CHECK(er_project_add_solid(project, 0, 120, NULL, NULL, &error));
    g_autoptr(GCancellable) cancelled = g_cancellable_new();
    GThread *thread = g_thread_new("cancel-scrub-audio", cancel_mix, cancelled);
    g_autoptr(GBytes) aborted = er_scrub_audio_render(project, cancelled, &error);
    g_thread_join(thread);
    CHECK(!aborted && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&error);

    g_autoptr(ErProject) too_long = er_project_new();
    CHECK(er_project_add_solid(too_long, 0, ER_SCRUB_AUDIO_MAX_SECONDS + 1, NULL, NULL, &error));
    g_autoptr(GBytes) over_limit = er_scrub_audio_render(too_long, NULL, &error);
    CHECK(!over_limit && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));

    g_print("Scrub PCM matched the WAV mix and solo render bit for bit at 32 kHz stereo.\n");
    const char *files[] = {a, b, c, wav, raw};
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
    g_autofree char *directory = g_dir_make_tmp("editroom-scrub-audio-XXXXXX", &error);
    if (!directory) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (!test_mix(argv[1], directory)) {
        g_printerr("Scrub audio fixtures retained in %s\n", directory);
        return 1;
    }
    g_rmdir(directory);
    return 0;
}

