#include "audio_waveform.h"

#include <glib/gstdio.h>
#include <libavutil/intreadwrite.h>
#include <math.h>

static void write_wave(const char *path, int rate, int channels, int frames, const gint16 *samples)
{
    const guint bytes = 2 * channels * frames;
    g_autofree guint8 *wave = g_malloc0(44 + bytes);
    memcpy(wave, "RIFF", 4);
    AV_WL32(wave + 4, 36 + bytes);
    memcpy(wave + 8, "WAVEfmt ", 8);
    AV_WL32(wave + 16, 16);
    AV_WL16(wave + 20, 1);
    AV_WL16(wave + 22, channels);
    AV_WL32(wave + 24, rate);
    AV_WL32(wave + 28, 2 * channels * rate);
    AV_WL16(wave + 32, 2 * channels);
    AV_WL16(wave + 34, 16);
    memcpy(wave + 36, "data", 4);
    AV_WL32(wave + 40, bytes);
    for (int i = 0; i < channels * frames; i++)
        AV_WL16(wave + 44 + i * 2, samples[i]);
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_set_contents(path, (const char *)wave, 44 + bytes, &error));
    g_assert_no_error(error);
}

static GArray *read_wave(const char *path)
{
    g_autoptr(GError) error = NULL;
    GArray *wave = er_audio_waveform_read(path, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(wave);
    return wave;
}

static void expect(const GArray *wave, guint index, float peak, float left, float right, float rms)
{
    g_assert_cmpuint(wave->len, >, index);
    const ErWaveformBucket bucket = g_array_index(wave, ErWaveformBucket, index);
    g_assert_cmpfloat_with_epsilon(bucket.peak, peak, 1e-6);
    g_assert_cmpfloat_with_epsilon(bucket.left, left, 1e-6);
    g_assert_cmpfloat_with_epsilon(bucket.right, right, 1e-6);
    g_assert_cmpfloat_with_epsilon(bucket.rms, rms, 1e-6);
}

static void set_fixed_time(const char *path)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_set_attribute_uint64(file, G_FILE_ATTRIBUTE_TIME_MODIFIED,
                                               1700000000, G_FILE_QUERY_INFO_NONE, NULL, &error));
    g_assert_no_error(error);
}

static void stereo_and_replacement(const char *source, const char *backup)
{
    gint16 samples[481 * 2];
    for (int i = 0; i < 481; i++) {
        samples[i * 2] = i < 120 ? 16384 : 4096;
        samples[i * 2 + 1] = i < 120 || i >= 240 ? -8192 : -24576;
    }
    samples[480 * 2] = 32767;
    write_wave(source, 48000, 2, 481, samples);
    set_fixed_time(source);
    g_autoptr(GArray) first = read_wave(source);
    g_assert_cmpuint(first->len, ==, 2);
    expect(first, 0, 0.75f, 0.5f, 0.75f, sqrtf((0.25f + 0.5625f) / 2));
    expect(first, 1, 0.25f, 0.125f, 0.25f, 0.25f);
    g_autoptr(GArray) cached = read_wave(source);
    g_assert_true(cached == first);

    g_autoptr(GCancellable) cancelled = g_cancellable_new();
    g_cancellable_cancel(cancelled);
    g_autoptr(GError) error = NULL;
    g_assert_null(er_audio_waveform_read(source, cancelled, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);

    /* Keep the old file alive so a same-size, same-mtime replacement has
     * a distinct file identity even on a filesystem reusing deleted IDs. */
    g_assert_cmpint(g_rename(source, backup), ==, 0);
    for (guint i = 0; i < G_N_ELEMENTS(samples); i++)
        samples[i] = 2048;
    write_wave(source, 48000, 2, 481, samples);
    set_fixed_time(source);
    g_autoptr(GArray) changed = read_wave(source);
    g_assert_true(changed != first);
    expect(changed, 0, 0.0625f, 0.0625f, 0.0625f, 0.0625f);
    expect(first, 0, 0.75f, 0.5f, 0.75f, sqrtf((0.25f + 0.5625f) / 2));
}

static void fractional_and_short(const char *mono, const char *short_wave)
{
    gint16 samples[661];
    for (int i = 0; i < 661; i++)
        samples[i] = i < 221 ? -8192 : (i < 441 ? 16384 : 32767);
    write_wave(mono, 44100, 1, 661, samples);
    g_autoptr(GArray) wave = read_wave(mono);
    g_assert_cmpuint(wave->len, ==, 2);
    expect(wave, 0, 0.25f, 0.25f, 0.25f, 0.25f);
    expect(wave, 1, 0.5f, 0.5f, 0.5f, 0.5f * sqrtf(220.0f / 220.5f));
    write_wave(short_wave, 44100, 1, 220, samples);
    g_autoptr(GArray) dropped = read_wave(short_wave);
    g_assert_cmpuint(dropped->len, ==, 0);
}

static void packet_boundary(const char *source)
{
    gint16 samples[4630];
    for (guint i = 0; i < G_N_ELEMENTS(samples); i++)
        samples[i] = -8192;
    samples[2000] = 16384;
    samples[2200] = -24576;
    samples[4629] = 32767;
    write_wave(source, 44100, 1, G_N_ELEMENTS(samples), samples);
    g_autoptr(GArray) wave = read_wave(source);
    g_assert_cmpuint(wave->len, ==, 20);
    expect(wave, 9, 0.75f, 0.75f, 0.75f, sqrtf((218 * 0.0625f + 0.25f + 0.5625f) / 220.5f));
    expect(wave, 19, 0.25f, 0.25f, 0.25f, 0.25f * sqrtf(220.0f / 220.5f));
}

static void multichannel(const char *source)
{
    gint16 samples[240 * 3];
    for (int i = 0; i < 240; i++) {
        samples[i * 3] = 8192;
        samples[i * 3 + 1] = -4096;
        samples[i * 3 + 2] = 24576;
    }
    write_wave(source, 48000, 3, 240, samples);
    g_autoptr(GArray) wave = read_wave(source);
    g_assert_cmpuint(wave->len, ==, 1);
    expect(wave, 0, 0.75f, 0.25f, 0.125f, 0.75f);
}

static void run_ffmpeg(const char *const args[])
{
    g_autoptr(GError) error = NULL;
    g_autofree char *stderr_text = NULL;
    int status = 0;
    g_assert_true(g_spawn_sync(NULL, (char **)args, NULL, G_SPAWN_DEFAULT, NULL, NULL,
                               NULL, &stderr_text, &status, &error));
    if (!g_spawn_check_wait_status(status, &error))
        g_error("Could not encode a waveform fixture: %s\n%s", error->message, stderr_text);
}

static void best_stream(const char *ffmpeg, const char *stereo, const char *mono, const char *output)
{
    const char *args[] = {ffmpeg, "-v", "error", "-i", stereo, "-i", mono, "-map", "0:a", "-map", "1:a",
                          "-disposition:a:0", "0", "-disposition:a:1", "default", "-c:a", "pcm_s16le",
                          output, NULL};
    run_ffmpeg(args);
    g_autoptr(GArray) chosen = read_wave(output);
    g_assert_cmpuint(chosen->len, ==, 2);
    expect(chosen, 0, 0.25f, 0.25f, 0.25f, 0.25f);
}

static void compressed_and_silent(const char *ffmpeg, const char *compressed, const char *video)
{
    const char *tone[] = {ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                          "sine=frequency=1000:sample_rate=48000:duration=0.25", "-c:a", "aac", compressed, NULL};
    run_ffmpeg(tone);
    g_autoptr(GArray) wave = read_wave(compressed);
    g_assert_cmpuint(wave->len, >=, 48);
    const ErWaveformBucket tone_bucket = g_array_index(wave, ErWaveformBucket, 20);
    g_assert_cmpfloat(tone_bucket.peak, >, 0.11f);
    g_assert_cmpfloat(tone_bucket.peak, <, 0.15f);
    g_assert_cmpfloat(tone_bucket.rms, >, 0.07f);
    g_assert_cmpfloat(tone_bucket.rms, <, 0.10f);
    g_assert_cmpfloat(tone_bucket.left, ==, tone_bucket.right);

    const char *silent[] = {ffmpeg, "-v", "error", "-f", "lavfi", "-i",
                            "color=black:s=160x90:r=30:d=0.25", "-c:v", "mpeg4", video, NULL};
    run_ffmpeg(silent);
    g_autoptr(GError) error = NULL;
    g_assert_null(er_audio_waveform_read(video, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
}

int main(int argc, char **argv)
{
    g_assert_cmpint(argc, ==, 2);
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-waveform-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autofree char *stereo = g_build_filename(dir, "双声道 素材.wav", NULL);
    g_autofree char *backup = g_build_filename(dir, "previous.wav", NULL);
    g_autofree char *mono = g_build_filename(dir, "mono.wav", NULL);
    g_autofree char *short_wave = g_build_filename(dir, "short.wav", NULL);
    g_autofree char *surround = g_build_filename(dir, "surround.wav", NULL);
    g_autofree char *container = g_build_filename(dir, "多音轨.mkv", NULL);
    g_autofree char *long_wave = g_build_filename(dir, "packets.wav", NULL);
    g_autofree char *compressed = g_build_filename(dir, "tone.m4a", NULL);
    g_autofree char *video = g_build_filename(dir, "video.mp4", NULL);
    stereo_and_replacement(stereo, backup);
    fractional_and_short(mono, short_wave);
    packet_boundary(long_wave);
    multichannel(surround);
    best_stream(argv[1], stereo, mono, container);
    compressed_and_silent(argv[1], compressed, video);
    const char *paths[] = {stereo, backup, mono, short_wave, surround, container, long_wave, compressed, video};
    for (guint i = 0; i < G_N_ELEMENTS(paths); i++)
        g_assert_cmpint(g_remove(paths[i]), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_print("Verified waveform buckets across packets, native rates, AAC, channel peaks, default stream and cache replacement.\n");
    return 0;
}
