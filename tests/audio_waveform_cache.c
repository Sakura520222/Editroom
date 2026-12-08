#include "audio_waveform_cache.h"

#include <glib/gstdio.h>
#include <libavutil/intreadwrite.h>
#include <string.h>

#define PREFIX "editroom-waveform-v1-"
#define RECORD_COUNT_LIMIT 512u

static void write_wave(const char *path, gint16 sample)
{
    enum { FRAMES = 480, DATA_BYTES = 2 * FRAMES };
    guint8 wave[44 + DATA_BYTES] = {0};
    memcpy(wave, "RIFF", 4);
    AV_WL32(wave + 4, 36 + DATA_BYTES);
    memcpy(wave + 8, "WAVEfmt ", 8);
    AV_WL32(wave + 16, 16);
    AV_WL16(wave + 20, 1);
    AV_WL16(wave + 22, 1);
    AV_WL32(wave + 24, 48000);
    AV_WL32(wave + 28, 96000);
    AV_WL16(wave + 32, 2);
    AV_WL16(wave + 34, 16);
    memcpy(wave + 36, "data", 4);
    AV_WL32(wave + 40, DATA_BYTES);
    for (guint i = 0; i < FRAMES; i++)
        AV_WL16(wave + 44 + i * 2, sample);
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_set_contents(path, (const char *)wave, sizeof(wave), &error));
    g_assert_no_error(error);
}

static void set_modified(const char *path, guint64 time)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_set_attribute_uint64(file, G_FILE_ATTRIBUTE_TIME_MODIFIED,
                                             time, G_FILE_QUERY_INFO_NONE, NULL, &error));
    g_assert_no_error(error);
}

static GFileInfo *stamp(const char *path)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    GFileInfo *info = er_waveform_file_stamp(file, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(info);
    g_assert_nonnull(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE));
    return info;
}

static char *file_identity(const char *path)
{
    g_autoptr(GFileInfo) info = stamp(path);
    return g_strdup(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE));
}

static void run_worker(const char *program, const char *cache, const char *source, const char *expected)
{
    const char *command[] = {program, "--worker", cache, source, expected, NULL};
    g_autoptr(GError) error = NULL;
    g_autofree char *diagnostics = NULL;
    int status = 0;
    g_assert_true(g_spawn_sync(NULL, (char **)command, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL,
                               &diagnostics, &status, &error));
    if (!g_spawn_check_wait_status(status, &error))
        g_error("%s\n%s", error->message, diagnostics);
}

static void check_wave(const char *cache, const char *source, const char *expected)
{
    er_audio_waveform_set_cache_directory(g_str_equal(cache, "-") ? NULL : cache);
    g_autoptr(GError) error = NULL;
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    if (g_str_equal(expected, "cancelled")) {
        g_cancellable_cancel(cancel);
        g_assert_null(er_audio_waveform_read(source, cancel, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
        return;
    }
    g_autoptr(GArray) buckets = er_audio_waveform_read(source, cancel, &error);
    g_assert_no_error(error);
    g_assert_nonnull(buckets);
    g_assert_cmpuint(buckets->len, ==, 2);
    const float peak = g_ascii_strtod(expected, NULL);
    for (guint i = 0; i < buckets->len; i++) {
        const ErWaveformBucket b = g_array_index(buckets, ErWaveformBucket, i);
        g_assert_cmpfloat_with_epsilon(b.peak, peak, 1e-6);
        g_assert_cmpfloat_with_epsilon(b.left, peak, 1e-6);
        g_assert_cmpfloat_with_epsilon(b.right, peak, 1e-6);
        g_assert_cmpfloat_with_epsilon(b.rms, peak, 1e-6);
    }
}

static void corrupt(const char *record)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *bytes = NULL;
    gsize length = 0;
    g_assert_true(g_file_get_contents(record, &bytes, &length, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(length, >, 32);
    bytes[length - 1] ^= 1;
    g_assert_true(g_file_set_contents(record, bytes, length, &error));
    g_assert_no_error(error);
}

static void stale_write(const char *record, const char *source, GFileInfo *old)
{
    g_autoptr(GFile) file = g_file_new_for_path(source);
    g_autoptr(GArray) buckets = g_array_new(FALSE, FALSE, sizeof(ErWaveformBucket));
    ErWaveformBucket obsolete = {0.5f, 0.5f, 0.5f, 0.5f};
    g_array_append_val(buckets, obsolete);
    er_waveform_cache_store(record, buckets, file, old, NULL);
    g_assert_false(g_file_test(record, G_FILE_TEST_EXISTS));
}

static void seed_and_check_prune(const char *program, const char *cache, const char *source)
{
    const guint64 now = g_get_real_time() / G_USEC_PER_SEC;
    g_autofree char *unrelated = g_build_filename(cache, "notes.erwf", NULL);
    g_assert_true(g_file_set_contents(unrelated, "keep", -1, NULL));
    set_modified(unrelated, now - 40u * 86400u);
    g_autofree char *stale = g_build_filename(cache,
        PREFIX "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.erwf", NULL);
    g_assert_true(g_file_set_contents(stale, "expired", -1, NULL));
    set_modified(stale, now - 40u * 86400u);
    g_autofree char *interrupted = g_strconcat(stale, ".tmp-c830e3df-04ee-4e84-b014-94500e340e9a", NULL);
    g_assert_true(g_file_set_contents(interrupted, "partial", -1, NULL));
    set_modified(interrupted, now - 3u * 86400u);
    for (guint i = 0; i < RECORD_COUNT_LIMIT + 3; i++) {
        g_autofree char *name = g_strdup_printf(PREFIX "%064x.erwf", i);
        g_autofree char *path = g_build_filename(cache, name, NULL);
        g_assert_true(g_file_set_contents(path, "reserved cache name", -1, NULL));
    }
    write_wave(source, 3270);
    run_worker(program, cache, source, "0.09979248046875");
    g_assert_true(g_file_test(unrelated, G_FILE_TEST_IS_REGULAR));
    g_assert_false(g_file_test(stale, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(interrupted, G_FILE_TEST_EXISTS));
    g_autoptr(GDir) entries = g_dir_open(cache, 0, NULL);
    g_assert_nonnull(entries);
    guint records = 0;
    const char *name;
    while ((name = g_dir_read_name(entries))) {
        if (g_str_has_prefix(name, PREFIX)) {
            g_assert_true(g_str_has_suffix(name, ".erwf"));
            records++;
        }
        g_autofree char *path = g_build_filename(cache, name, NULL);
        g_assert_cmpint(g_remove(path), ==, 0);
    }
    g_assert_cmpuint(records, ==, RECORD_COUNT_LIMIT);
}

int main(int argc, char **argv)
{
    if (argc == 5 && g_str_equal(argv[1], "--worker")) {
        check_wave(argv[2], argv[3], argv[4]);
        return 0;
    }
    g_assert_cmpint(argc, ==, 1);
    g_autofree char *program = g_canonicalize_filename(argv[0], NULL);
    g_autoptr(GError) error = NULL;
    g_autofree char *temp = g_dir_make_tmp("editroom-waveform-cache-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(temp);
    g_autofree char *cache = g_build_filename(temp, "波形 缓存", NULL);
    g_autofree char *source = g_build_filename(temp, "声音 素材.wav", NULL);
    g_autofree char *backup = g_build_filename(temp, "old.wav", NULL);
    g_autofree char *other = g_build_filename(temp, "other.wav", NULL);
    write_wave(source, 8192);
    set_modified(source, 1700000000);
    run_worker(program, cache, source, "cancelled");
    g_assert_false(g_file_test(cache, G_FILE_TEST_EXISTS));
    run_worker(program, "-", source, "0.25");
    g_assert_false(g_file_test(cache, G_FILE_TEST_EXISTS));

    run_worker(program, cache, source, "0.25");
    er_audio_waveform_set_cache_directory(cache);
    g_autoptr(GFileInfo) old = stamp(source);
    g_autofree char *record = er_waveform_cache_path(source, old);
    g_assert_nonnull(record);
    g_autofree char *first_identity = file_identity(record);
    const guint64 old_use = g_get_real_time() / G_USEC_PER_SEC - 3600;
    set_modified(record, old_use);
    run_worker(program, cache, source, "0.25");
    g_autofree char *hit_identity = file_identity(record);
    g_assert_cmpstr(hit_identity, ==, first_identity);
    g_autoptr(GFileInfo) used = stamp(record);
    g_assert_cmpuint(g_file_info_get_attribute_uint64(used, G_FILE_ATTRIBUTE_TIME_MODIFIED), >, old_use);

    corrupt(record);
    g_autofree char *corrupt_identity = file_identity(record);
    run_worker(program, cache, source, "0.25");
    g_autofree char *rebuilt_identity = file_identity(record);
    g_assert_cmpstr(rebuilt_identity, !=, corrupt_identity);

    g_assert_cmpint(g_rename(source, backup), ==, 0);
    write_wave(source, 16384);
    set_modified(source, 1700000000);
    g_autoptr(GFileInfo) current = stamp(source);
    g_assert_cmpint(g_file_info_get_size(old), ==, g_file_info_get_size(current));
    g_assert_cmpuint(g_file_info_get_attribute_uint64(old, G_FILE_ATTRIBUTE_TIME_MODIFIED), ==,
                     g_file_info_get_attribute_uint64(current, G_FILE_ATTRIBUTE_TIME_MODIFIED));
    run_worker(program, cache, source, "0.5");
    g_autofree char *new_record = er_waveform_cache_path(source, current);
    g_assert_cmpstr(new_record, !=, record);
    g_assert_true(g_file_test(new_record, G_FILE_TEST_IS_REGULAR));
    g_assert_cmpint(g_remove(record), ==, 0);
    stale_write(record, source, old);

    seed_and_check_prune(program, cache, other);
    const char *paths[] = {source, backup, other, cache, temp};
    for (guint i = 0; i < G_N_ELEMENTS(paths); i++)
        g_assert_cmpint(g_remove(paths[i]), ==, 0);
    g_print("Waveform disk entry reused after restart and rebuilt on corruption/replacement. Age and LRU pruning kept unrelated files.\n");
    return 0;
}
