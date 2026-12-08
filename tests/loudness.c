#include "loudness.h"

#include <math.h>
#include <string.h>

static FILE *pcm_file(const float *pcm, guint frames)
{
    FILE *file = tmpfile();
    g_assert_nonnull(file);
    g_assert_cmpuint(fwrite(pcm, sizeof(float) * ER_LOUDNESS_CHANNELS, frames, file), ==, frames);
    return file;
}

static float *read_pcm(FILE *file, guint frames)
{
    float *pcm = g_new(float, frames * ER_LOUDNESS_CHANNELS);
    g_assert_cmpint(fseek(file, 0, SEEK_SET), ==, 0);
    g_assert_cmpuint(fread(pcm, sizeof(float) * ER_LOUDNESS_CHANNELS, frames, file), ==, frames);
    g_assert_cmpint(fgetc(file), ==, EOF);
    g_assert_false(ferror(file));
    return pcm;
}

static void check_unmeasurable(const float *pcm, guint frames)
{
    FILE *input = pcm_file(pcm, frames);
    FILE *output = tmpfile();
    g_assert_nonnull(output);
    g_autoptr(GError) error = NULL;
    ErLoudnessResult result;
    g_assert_true(er_loudness_normalize(input, output, frames, -14, -1.1, NULL, &result, &error));
    g_assert_no_error(error);
    g_assert_false(result.valid);
    g_autofree float *readback = read_pcm(output, frames);
    g_assert_true(!memcmp(readback, pcm, frames * ER_LOUDNESS_CHANNELS * sizeof(float)));
    fclose(output);
    fclose(input);
}

static void test_unmeasurable(void)
{
    const guint silence_frames = ER_LOUDNESS_RATE / 2;
    g_autofree float *silence = g_new0(float, silence_frames * ER_LOUDNESS_CHANNELS);
    check_unmeasurable(silence, silence_frames);

    float short_audio[240 * ER_LOUDNESS_CHANNELS];
    for (guint i = 0; i < G_N_ELEMENTS(short_audio); i++)
        short_audio[i] = i % 2 ? 0.1f : -0.6f;
    check_unmeasurable(short_audio, 240);
}

static void test_intersample(void)
{
    const guint frames = ER_LOUDNESS_RATE, ramp = ER_LOUDNESS_RATE / 40;
    g_autofree float *pcm = g_new(float, frames * ER_LOUDNESS_CHANNELS);
    for (guint i = 0; i < frames; i++) {
        double gain = (double)MIN(ramp, MIN(i, frames - 1 - i)) / ramp;
        double sample = sin(G_PI * (i % 4) / 2 + G_PI / 4) * gain;
        pcm[2 * i] = (float)(0.8 * sample);
        pcm[2 * i + 1] = (float)(0.4 * sample);
    }
    FILE *input = pcm_file(pcm, frames);
    g_autoptr(GError) error = NULL;
    ErLoudnessResult result;
    g_assert_true(er_loudness_measure(input, frames, NULL, &result, &error));
    g_assert_no_error(error);
    g_assert_true(result.valid);
    g_assert_cmpfloat_with_epsilon(result.peak_db, 20 * log10(0.8 / sqrt(2)), .002);
    g_assert_cmpfloat_with_epsilon(result.true_peak_db, 20 * log10(0.8), .12);
    g_assert_cmpfloat(result.true_peak_db - result.peak_db, >, 2.8);
    fclose(input);
}

static void test_gain(void)
{
    /* Incommensurate lengths exercise the last partial I/O block. */
    const guint frames = 2 * ER_LOUDNESS_RATE + 79;
    const double amplitudes[] = {.05, .0006};
    const double targets[] = {-16, -5};
    g_autofree float *pcm = g_new(float, frames * ER_LOUDNESS_CHANNELS);
    for (guint test = 0; test < G_N_ELEMENTS(amplitudes); test++) {
        for (guint i = 0; i < frames; i++)
            pcm[2 * i] = pcm[2 * i + 1] =
                (float)(amplitudes[test] * sin(2 * G_PI * 1000 * i / ER_LOUDNESS_RATE));
        FILE *input = pcm_file(pcm, frames), *output = tmpfile();
        g_assert_nonnull(output);
        g_autoptr(GError) error = NULL;
        ErLoudnessResult before, after;
        g_assert_true(er_loudness_measure(input, frames, NULL, &before, &error));
        g_assert_no_error(error);
        g_assert_true(before.valid);
        g_assert_true(er_loudness_normalize(input, output, frames, targets[test], -1.1, NULL, &after, &error));
        g_assert_no_error(error);
        g_assert_true(after.valid);
        double gain_db = MIN(targets[test] - before.lufs, 40);
        g_assert_cmpfloat_with_epsilon(after.lufs, before.lufs + gain_db, .005);
        g_assert_cmpfloat(after.true_peak_db, <, -1.1);
        g_autofree float *readback = read_pcm(output, frames);
        const float gain = (float)pow(10, gain_db / 20);
        for (guint i = 0; i < frames * ER_LOUDNESS_CHANNELS; i++)
            g_assert_cmpfloat_with_epsilon(readback[i], pcm[i] * gain, .000001);
        fclose(output);
        fclose(input);
    }
}

static void test_limited_burst(void)
{
    const guint frames = 4 * ER_LOUDNESS_RATE;
    const double bed = 0.4 * pow(10, -24.0 / 20);
    g_autofree float *pcm = g_new(float, frames * ER_LOUDNESS_CHANNELS);
    for (guint i = 0; i < frames; i++) {
        double amplitude = bed + (i >= 2 * ER_LOUDNESS_RATE && i <= 21 * ER_LOUDNESS_RATE / 10 ? 0.4 : 0);
        pcm[2 * i] = pcm[2 * i + 1] = (float)(amplitude * sin(2 * G_PI * 1000 * i / ER_LOUDNESS_RATE));
    }
    FILE *input = pcm_file(pcm, frames);
    FILE *output = tmpfile();
    g_assert_nonnull(output);
    ErLoudnessResult before, after, reread;
    g_autoptr(GError) error = NULL;
    g_assert_true(er_loudness_measure(input, frames, NULL, &before, &error));
    g_assert_no_error(error);
    g_assert_true(before.valid);
    g_assert_cmpfloat_with_epsilon(before.lufs, -22.58436, .01);
    g_assert_cmpfloat_with_epsilon(before.true_peak_db, -7.42735, .01);
    g_assert_cmpfloat(before.true_peak_db - 14 - before.lufs, >, 1);
    g_assert_true(er_loudness_normalize(input, output, frames, -14, -1.1, NULL, &after, &error));
    g_assert_no_error(error);
    g_assert_true(after.valid);
    g_assert_cmpfloat_with_epsilon(after.lufs, -14.44344, .025);
    g_assert_cmpfloat_with_epsilon(after.true_peak_db, -1.1, .02);
    g_assert_true(er_loudness_measure(output, frames, NULL, &reread, &error));
    g_assert_no_error(error);
    g_assert_true(reread.valid);
    g_assert_cmpfloat_with_epsilon(after.lufs, reread.lufs, .00001);
    g_assert_cmpfloat_with_epsilon(after.true_peak_db, reread.true_peak_db, .00001);
    g_autofree float *readback = read_pcm(output, frames);
    /* The limiter preserves the leading sample position and emits its delayed tail. */
    g_assert_cmpfloat(readback[2], >, .01f);
    g_assert_cmpfloat(readback[(frames - 1) * 2], <, -.01f);
    g_test_message("4-second burst %.3f LUFS, %.3f dBTP, %u frames", after.lufs, after.true_peak_db, frames);
    fclose(output);
    fclose(input);
}

static void test_stream_errors(void)
{
    const float pcm[] = {.1f, .2f, .3f, .4f};
    FILE *input = pcm_file(pcm, 2), *output = tmpfile();
    g_assert_nonnull(output);
    g_autoptr(GError) error = NULL;
    ErLoudnessResult result;
    g_assert_false(er_loudness_normalize(input, output, 3, -14, -1.1, NULL, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PARTIAL_INPUT);
    g_clear_error(&error);
    g_autoptr(GCancellable) cancelled = g_cancellable_new();
    g_cancellable_cancel(cancelled);
    g_assert_false(er_loudness_normalize(input, output, 2, -14, -1.1, cancelled, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_assert_cmpint(fgetc(output), ==, EOF);
    fclose(output);
    fclose(input);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/loudness/unmeasurable", test_unmeasurable);
    g_test_add_func("/loudness/intersample", test_intersample);
    g_test_add_func("/loudness/gain", test_gain);
    g_test_add_func("/loudness/limited-burst", test_limited_burst);
    g_test_add_func("/loudness/stream-errors", test_stream_errors);
    return g_test_run();
}

