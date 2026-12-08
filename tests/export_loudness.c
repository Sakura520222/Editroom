#include "media.h"
#include <glib/gstdio.h>
#include <libavutil/intreadwrite.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        g_printerr("%d: %s%s%s\n", __LINE__, #condition, \
                   error ? ": " : "", error ? error->message : ""); \
        return FALSE; \
    } \
} while (0)

static gboolean run(const char *const args[], char **stdout_text, char **stderr_text, GError **error)
{
    g_autofree char *diagnostics = NULL;
    int status;
    if (!g_spawn_sync(NULL, (char **)args, NULL, G_SPAWN_DEFAULT, NULL, NULL,
                      stdout_text, &diagnostics, &status, error))
        return FALSE;
    if (!g_spawn_check_wait_status(status, error)) {
        g_prefix_error(error, "%s: ", diagnostics);
        return FALSE;
    }
    if (stderr_text)
        *stderr_text = g_steal_pointer(&diagnostics);
    return TRUE;
}

static gboolean measure(const char *ffmpeg, const char *file, double *lufs, double *peak, GError **error)
{
    const char *const args[] = {ffmpeg, "-hide_banner", "-nostdin", "-nostats", "-i", file,
        "-map", "0:a:0", "-af", "ebur128=peak=true:framelog=verbose", "-f", "null", "-", NULL};
    g_autofree char *output = NULL;
    if (!run(args, NULL, &output, error))
        return FALSE;
    const char *summary = g_strrstr(output, "Summary:");
    const char *integrated = summary ? strstr(summary, "I:") : NULL;
    const char *true_peak = summary ? strstr(summary, "Peak:") : NULL;
    if (!integrated || !true_peak) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "No EBU R128 summary");
        return FALSE;
    }
    char *end1, *end2;
    const char *first = integrated + 2, *last = true_peak + 5;
    *lufs = g_ascii_strtod(first, &end1);
    *peak = g_ascii_strtod(last, &end2);
    g_print("%s: %.2f LUFS, %.2f dBTP\n", file, *lufs, *peak);
    return end1 != first && end2 != last && isfinite(*lufs) && isfinite(*peak);
}

static gboolean decode_pcm(const char *ffmpeg, const char *file, const char *raw,
                           char **samples, gsize *length, GError **error)
{
    const char *const args[] = {ffmpeg, "-v", "error", "-nostdin", "-y", "-i", file, "-map", "0:a:0",
                               "-c:a", "pcm_f32le", "-f", "f32le", raw, NULL};
    return run(args, NULL, NULL, error) && g_file_get_contents(raw, samples, length, error);
}

static float f32le(const char *data)
{
    const guint32 bits = AV_RL32((const guint8 *)data);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static gboolean same_video(const char *ffmpeg, const char *left, const char *right, GError **error)
{
    const char *const one[] = {ffmpeg, "-v", "error", "-nostdin", "-i", left, "-map", "0:v:0", "-f", "framemd5", "-", NULL};
    const char *const two[] = {ffmpeg, "-v", "error", "-nostdin", "-i", right, "-map", "0:v:0", "-f", "framemd5", "-", NULL};
    g_autofree char *a = NULL;
    g_autofree char *b = NULL;
    return run(one, &a, NULL, error) && run(two, &b, NULL, error) && a && b && g_str_equal(a, b);
}

typedef struct {
    const char *path;
    double previous;
    gboolean monotonic, installed;
} CompetingExport;

static void install_competing_file(double fraction, gpointer data)
{
    CompetingExport *competition = data;
    competition->monotonic &= fraction >= competition->previous && fraction >= 0 && fraction <= 1;
    competition->previous = fraction;
    if (fraction >= .98 && !competition->installed)
        competition->installed = g_file_set_contents(competition->path, "competing file", -1, NULL);
}

static gboolean verify(const char *ffmpeg, const char *dir)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *audio = g_build_filename(dir, "响度素材.wav", NULL);
    g_autofree char *video = g_build_filename(dir, "画面素材.mp4", NULL);
    g_autofree char *mixed_wav = g_build_filename(dir, "原始.wav", NULL);
    g_autofree char *normalized_wav = g_build_filename(dir, "响度.wav", NULL);
    g_autofree char *mixed_mp4 = g_build_filename(dir, "原始.mp4", NULL);
    g_autofree char *normalized_mp4 = g_build_filename(dir, "响度.mp4", NULL);
    g_autofree char *reserved_wav = g_build_filename(dir, "排队保护.wav", NULL);
    g_autofree char *raw = g_build_filename(dir, "audio.f32", NULL);
    const char *const make_audio[] = {ffmpeg, "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
        "aevalsrc=(0.0252383+0.4*between(t\\,2.0\\,2.1))*sin(2*PI*1000*t):s=48000:d=4",
        "-af", "pan=stereo|c0=c0|c1=c0", "-c:a", "pcm_f32le", audio, NULL};
    const char *const make_video[] = {ffmpeg, "-v", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
        "testsrc2=s=160x90:r=30000/1001:d=4", "-c:v", "mpeg4", "-an", video, NULL};
    CHECK(run(make_audio, NULL, NULL, &error) && run(make_video, NULL, NULL, &error));
    g_autoptr(ErProject) project = er_project_new();
    project->width = 160;
    project->height = 90;
    project->fps = 30000.0 / 1001;
    const ErTrack *pictures = project->video_tracks->pdata[0], *sound = project->audio_tracks->pdata[0];
    g_autoptr(ErAsset) picture = er_media_probe(video, &error);
    CHECK(picture);
    g_autoptr(ErAsset) tone = er_media_probe(audio, &error);
    CHECK(tone);
    const ErAsset *imported = er_project_add_asset(project, picture, &error);
    CHECK(imported && er_project_place(project, imported->id, pictures->id, NULL, 0, &error));
    imported = er_project_add_asset(project, tone, &error);
    CHECK(imported && er_project_place(project, imported->id, sound->id, NULL, 0, &error));

    const ErExportOptions wav = {.format = ER_EXPORT_WAV, .normalize_loudness = TRUE, .target_lufs = -14};
    CHECK(er_media_export_as(project, mixed_wav, ER_EXPORT_WAV, &error));
    ErExportReport report = {0};
    CHECK(er_media_export_with_progress(project, normalized_wav, &wav, NULL, NULL, NULL, &report, &error));
    double mixed_lufs, lufs, peak;
    CHECK(measure(ffmpeg, mixed_wav, &mixed_lufs, &peak, &error));
    CHECK(mixed_lufs < -21);
    CHECK(measure(ffmpeg, normalized_wav, &lufs, &peak, &error));
    CHECK(fabs(lufs + 14) <= 0.65 && peak <= -0.95 && peak >= -2.5);
    CHECK(report.loudness_valid && fabs(report.loudness_lufs - lufs) <= .2 &&
          fabs(report.true_peak_dbtp - peak) <= .2);
    g_autofree char *original = NULL;
    g_autofree char *normalized = NULL;
    gsize a, b;
    CHECK(decode_pcm(ffmpeg, mixed_wav, raw, &original, &a, &error));
    CHECK(decode_pcm(ffmpeg, normalized_wav, raw, &normalized, &b, &error));
    CHECK(a == b && a > 3 * 48000 * 2 * sizeof(float));
    guint count = 0, same = 0;
    for (gsize i = 0; i < a; i += sizeof(float)) {
        const float sample = f32le(original + i);
        if (fabsf(sample) > 0.002f) {
            count++;
            same += (sample > 0) == (f32le(normalized + i) > 0);
        }
    }
    CHECK(count > 100000 && same > count * .999);

    const ErExportOptions mp4 = {.format = ER_EXPORT_H264, .include_audio = TRUE,
                                 .normalize_loudness = TRUE, .target_lufs = -16};
    CHECK(er_media_export_as(project, mixed_mp4, ER_EXPORT_H264, &error));
    CHECK(er_media_export_with_progress(project, normalized_mp4, &mp4, NULL, NULL, NULL, &report, &error));
    CHECK(measure(ffmpeg, normalized_mp4, &lufs, &peak, &error));
    CHECK(fabs(lufs + 16) <= .65 && peak <= -.75);
    CHECK(report.loudness_valid && fabs(report.loudness_lufs - lufs) <= .2 &&
          fabs(report.true_peak_dbtp - peak) <= .2);
    CHECK(same_video(ffmpeg, mixed_mp4, normalized_mp4, &error));
    ErExportOptions hevc = mp4;
    hevc.format = ER_EXPORT_HEVC;
    CHECK(er_media_export_with_options(project, normalized_mp4, &hevc, NULL, &error));
    CHECK(measure(ffmpeg, normalized_mp4, &lufs, &peak, &error));
    CHECK(fabs(lufs + 16) <= .65 && peak <= -.75);

    g_autoptr(ErProject) range = er_project_crop(project, .5, 1.5);
    CHECK(range && er_media_export_with_options(range, normalized_wav, &wav, NULL, &error));
    CHECK(measure(ffmpeg, normalized_wav, &lufs, &peak, &error));
    CHECK(fabs(lufs + 14) <= .25);
    g_clear_pointer(&normalized, g_free);
    CHECK(decode_pcm(ffmpeg, normalized_wav, raw, &normalized, &b, &error));
    CHECK(llabs((gint64)b / 8 - 48000) < 100);

    CHECK(g_file_set_contents(normalized_wav, "existing", -1, &error));
    ErExportOptions bad = wav;
    bad.target_lufs = -60;
    CHECK(!er_media_export_with_options(project, normalized_wav, &bad, NULL, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT));
    g_clear_error(&error);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    CHECK(!er_media_export_with_options(project, normalized_wav, &wav, cancel, &error));
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&error);
    g_autofree char *sentinel = NULL;
    CHECK(g_file_get_contents(normalized_wav, &sentinel, NULL, &error) && g_str_equal(sentinel, "existing"));

    ErExportOptions exclusive = wav;
    exclusive.exclusive_destination = TRUE;
    CompetingExport competition = {.path = reserved_wav, .monotonic = TRUE};
    CHECK(!er_media_export_with_progress(range, reserved_wav, &exclusive, NULL, install_competing_file,
                                         &competition, &report, &error));
    CHECK(competition.installed && competition.monotonic && competition.previous < 1 && !report.loudness_valid);
    CHECK(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS));
    g_clear_error(&error);
    g_clear_pointer(&sentinel, g_free);
    CHECK(g_file_get_contents(reserved_wav, &sentinel, NULL, &error) && g_str_equal(sentinel, "competing file"));

    const char *files[] = {audio, video, mixed_wav, normalized_wav, mixed_mp4, normalized_mp4, reserved_wav, raw};
    for (guint i = 0; i < G_N_ELEMENTS(files); i++)
        g_unlink(files[i]);
    return TRUE;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-export-loudness-XXXXXX", &error);
    if (!directory) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (!verify(argv[1], directory)) {
        g_printerr("Loudness fixtures retained in %s\n", directory);
        return 1;
    }
    g_rmdir(directory);
    return 0;
}
