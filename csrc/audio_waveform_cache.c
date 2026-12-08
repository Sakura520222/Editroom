#include "audio_waveform_cache.h"

#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#define RECORD_PREFIX "editroom-waveform-v1-"
#define RECORD_SUFFIX ".erwf"
#define STAGE_SUFFIX ".tmp-"
#define KEY_LENGTH 64
#define DIGEST_LENGTH 32
#define KEY_OFFSET 16
#define DIGEST_OFFSET (KEY_OFFSET + KEY_LENGTH)
#define HEADER_BYTES (DIGEST_OFFSET + DIGEST_LENGTH)
#define BUCKET_BYTES 16
#define VERSION 1
#define MAX_ENTRY_BYTES (64u * 1024u * 1024u)
#define MAX_DISK_BYTES (256u * 1024u * 1024u)
#define MAX_DISK_FILES 512u
#define MAX_ENTRY_AGE (30u * 24u * 60u * 60u)
#define MAX_STAGE_AGE (24u * 60u * 60u)
#define TOUCH_INTERVAL 60u

_Static_assert(sizeof(float) == sizeof(guint32), "Waveform records require 32-bit floats");

static char *configured_directory;
G_LOCK_DEFINE_STATIC(waveform_directory);

void er_audio_waveform_set_cache_directory(const char *directory)
{
    char *path = directory && g_path_is_absolute(directory) ? g_canonicalize_filename(directory, NULL) : NULL;
    G_LOCK(waveform_directory);
    g_free(configured_directory);
    configured_directory = path;
    G_UNLOCK(waveform_directory);
}

GFileInfo *er_waveform_file_stamp(GFile *file, GCancellable *cancellable, GError **error)
{
    return g_file_query_info(file, "id::file,standard::type,standard::size,"
                             "time::modified,time::modified-usec,time::modified-nsec,"
                             "time::changed,time::changed-usec,time::changed-nsec",
                             G_FILE_QUERY_INFO_NONE, cancellable, error);
}

enum { STAMP_FIELDS = 8 };

static void stamp_fields(GFileInfo *info, guint64 fields[STAMP_FIELDS])
{
    fields[0] = GUINT64_TO_LE(g_file_info_get_file_type(info));
    fields[1] = GUINT64_TO_LE(g_file_info_get_size(info));
    fields[2] = GUINT64_TO_LE(g_file_info_get_attribute_uint64(info, "time::modified"));
    fields[3] = GUINT64_TO_LE(g_file_info_get_attribute_uint32(info, "time::modified-usec"));
    fields[4] = GUINT64_TO_LE(g_file_info_get_attribute_uint32(info, "time::modified-nsec"));
    fields[5] = GUINT64_TO_LE(g_file_info_get_attribute_uint64(info, "time::changed"));
    fields[6] = GUINT64_TO_LE(g_file_info_get_attribute_uint32(info, "time::changed-usec"));
    fields[7] = GUINT64_TO_LE(g_file_info_get_attribute_uint32(info, "time::changed-nsec"));
}

gboolean er_waveform_same_stamp(GFileInfo *a, GFileInfo *b)
{
    guint64 first[STAMP_FIELDS], second[STAMP_FIELDS];
    stamp_fields(a, first);
    stamp_fields(b, second);
    return memcmp(first, second, sizeof(first)) == 0 &&
           g_strcmp0(g_file_info_get_attribute_string(a, G_FILE_ATTRIBUTE_ID_FILE),
                     g_file_info_get_attribute_string(b, G_FILE_ATTRIBUTE_ID_FILE)) == 0;
}

char *er_waveform_cache_path(const char *filename, GFileInfo *stamp)
{
    G_LOCK(waveform_directory);
    g_autofree char *directory = g_strdup(configured_directory);
    G_UNLOCK(waveform_directory);
    const char *identity = g_file_info_get_attribute_string(stamp, G_FILE_ATTRIBUTE_ID_FILE);
    if (!directory || !identity || !*identity || !g_file_info_has_attribute(stamp, G_FILE_ATTRIBUTE_TIME_MODIFIED))
        return NULL;
    g_autoptr(GChecksum) fingerprint = g_checksum_new(G_CHECKSUM_SHA256);
    guint64 fields[STAMP_FIELDS];
    stamp_fields(stamp, fields);
    g_checksum_update(fingerprint, (const guchar *)filename, strlen(filename) + 1);
    g_checksum_update(fingerprint, (const guchar *)identity, strlen(identity) + 1);
    g_checksum_update(fingerprint, (const guchar *)fields, sizeof(fields));
    g_autofree char *name = g_strconcat(RECORD_PREFIX, g_checksum_get_string(fingerprint), RECORD_SUFFIX, NULL);
    return g_build_filename(directory, name, NULL);
}

static void write_u32(guint8 *output, guint32 n)
{
    n = GUINT32_TO_LE(n);
    memcpy(output, &n, sizeof(n));
}

static guint32 read_u32(const guint8 *input)
{
    guint32 n;
    memcpy(&n, input, sizeof(n));
    return GUINT32_FROM_LE(n);
}

static void write_float(guint8 *output, float value)
{
    guint32 bits;
    memcpy(&bits, &value, sizeof(bits));
    write_u32(output, bits);
}

static float read_float(const guint8 *input)
{
    const guint32 bits = read_u32(input);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static gboolean payload_digest(const guint8 *data, gsize bytes, guint8 output[DIGEST_LENGTH],
                                GCancellable *cancellable)
{
    g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
    for (gsize offset = 0; offset < bytes;) {
        if (g_cancellable_is_cancelled(cancellable))
            return FALSE;
        const gsize chunk = MIN((gsize)1024 * 1024, bytes - offset);
        g_checksum_update(checksum, data + offset, chunk);
        offset += chunk;
    }
    gsize length = DIGEST_LENGTH;
    g_checksum_get_digest(checksum, output, &length);
    return !g_cancellable_is_cancelled(cancellable);
}

static guint64 seconds_now(void)
{
    return (guint64)(g_get_real_time() / G_USEC_PER_SEC);
}

static gboolean older_than(GFileInfo *info, guint64 now, guint64 age)
{
    const guint64 modified = g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    return now > modified && now - modified > age;
}

static gboolean usable_directory(const char *path)
{
    g_autoptr(GFile) directory = g_file_new_for_path(path);
    g_autoptr(GFileInfo) info = g_file_query_info(directory, "standard::type,standard::is-symlink",
                                                G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    return info && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY &&
           !g_file_info_get_is_symlink(info);
}

static gboolean read_all(GInputStream *stream, void *data, gsize bytes, GCancellable *cancellable)
{
    gsize count = 0;
    return g_input_stream_read_all(stream, data, bytes, &count, cancellable, NULL) && count == bytes;
}

GArray *er_waveform_cache_load(const char *record, GCancellable *cancellable)
{
    g_autofree char *directory = g_path_get_dirname(record);
    if (!usable_directory(directory))
        return NULL;
    g_autoptr(GFile) file = g_file_new_for_path(record);
    g_autoptr(GFileInfo) info = g_file_query_info(file, "standard::type,standard::is-symlink,"
                                                "standard::size,time::modified",
                                                G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable, NULL);
    const guint64 now = seconds_now();
    if (!info || g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
        g_file_info_get_is_symlink(info) || older_than(info, now, MAX_ENTRY_AGE))
        return NULL;
    const goffset size = g_file_info_get_size(info);
    if (size < HEADER_BYTES || size > MAX_ENTRY_BYTES)
        return NULL;

    g_autoptr(GFileInputStream) file_stream = g_file_read(file, cancellable, NULL);
    if (!file_stream)
        return NULL;
    GInputStream *input = G_INPUT_STREAM(file_stream);
    guint8 header[HEADER_BYTES];
    g_autofree char *name = g_path_get_basename(record);
    if (!read_all(input, header, sizeof(header), cancellable) ||
        memcmp(header, "ERWF", 4) || read_u32(header + 4) != VERSION ||
        read_u32(header + 8) != ER_AUDIO_WAVEFORM_RATE ||
        memcmp(header + KEY_OFFSET, name + sizeof(RECORD_PREFIX) - 1, KEY_LENGTH))
        return NULL;
    const guint32 count = read_u32(header + 12);
    if (count > (MAX_ENTRY_BYTES - HEADER_BYTES) / BUCKET_BYTES)
        return NULL;
    const gsize bytes = (gsize)count * BUCKET_BYTES;
    if ((goffset)(HEADER_BYTES + bytes) != size)
        return NULL;
    g_autofree guint8 *data = g_try_malloc(MAX((gsize)1, bytes));
    guint8 extra;
    if (!data || !read_all(input, data, bytes, cancellable) ||
        g_input_stream_read(input, &extra, 1, cancellable, NULL) != 0)
        return NULL;
    guint8 digest[DIGEST_LENGTH];
    if (!payload_digest(data, bytes, digest, cancellable) ||
        memcmp(digest, header + DIGEST_OFFSET, DIGEST_LENGTH))
        return NULL;

    g_autoptr(GArray) buckets = g_array_sized_new(FALSE, FALSE, sizeof(ErWaveformBucket), count);
    for (guint32 i = 0; i < count; i++) {
        const guint8 *samples = data + (gsize)i * BUCKET_BYTES;
        const ErWaveformBucket bucket = {read_float(samples), read_float(samples + 4),
                                         read_float(samples + 8), read_float(samples + 12)};
        if (!isfinite(bucket.peak) || bucket.peak < 0.f ||
            !isfinite(bucket.left) || bucket.left < 0.f ||
            !isfinite(bucket.right) || bucket.right < 0.f ||
            !isfinite(bucket.rms) || bucket.rms < 0.f)
            return NULL;
        g_array_append_val(buckets, bucket);
        if (i % 4096 == 0 && g_cancellable_is_cancelled(cancellable))
            return NULL;
    }
    if (older_than(info, now, TOUCH_INTERVAL) && g_input_stream_close(input, cancellable, NULL))
        g_file_set_attribute_uint64(file, G_FILE_ATTRIBUTE_TIME_MODIFIED, now,
                                     G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable, NULL);
    return g_steal_pointer(&buckets);
}

static int newest_first(gconstpointer first, gconstpointer second, gpointer prefer)
{
    GFileInfo *a = *(GFileInfo *const *)first;
    GFileInfo *b = *(GFileInfo *const *)second;
    /* The newest write may share a coarse filesystem timestamp with old files. */
    const gboolean preferred_a = g_str_equal(g_file_info_get_name(a), prefer);
    const gboolean preferred_b = g_str_equal(g_file_info_get_name(b), prefer);
    if (preferred_a != preferred_b)
        return preferred_a ? -1 : 1;
    const guint64 am = g_file_info_get_attribute_uint64(a, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    const guint64 bm = g_file_info_get_attribute_uint64(b, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    if (am != bm)
        return am > bm ? -1 : 1;
    const guint32 ans = g_file_info_get_attribute_uint32(a, G_FILE_ATTRIBUTE_TIME_MODIFIED_NSEC);
    const guint32 bns = g_file_info_get_attribute_uint32(b, G_FILE_ATTRIBUTE_TIME_MODIFIED_NSEC);
    return ans != bns ? (ans > bns ? -1 : 1) : g_strcmp0(g_file_info_get_name(a), g_file_info_get_name(b));
}

static gboolean hex_key(const char *key)
{
    for (guint i = 0; i < KEY_LENGTH; i++) {
        if (!g_ascii_isxdigit(key[i]))
            return FALSE;
    }
    return TRUE;
}

static void prune(const char *directory, const char *latest, GCancellable *cancellable)
{
    g_autoptr(GFile) cache = g_file_new_for_path(directory);
    g_autoptr(GFileEnumerator) children = g_file_enumerate_children(cache,
        "standard::name,standard::type,standard::is-symlink,standard::size,time::modified,time::modified-nsec",
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable, NULL);
    if (!children)
        return;
    const guint64 now = seconds_now();
    g_autoptr(GPtrArray) records = g_ptr_array_new_with_free_func(g_object_unref);
    while (!g_cancellable_is_cancelled(cancellable)) {
        g_autoptr(GFileInfo) info = g_file_enumerator_next_file(children, cancellable, NULL);
        if (!info)
            break;
        if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR || g_file_info_get_is_symlink(info))
            continue;
        const char *name = g_file_info_get_name(info);
        if (!name || !g_str_has_prefix(name, RECORD_PREFIX))
            continue;
        const char *key = name + sizeof(RECORD_PREFIX) - 1;
        if (!hex_key(key) || !g_str_has_prefix(key + KEY_LENGTH, RECORD_SUFFIX))
            continue;
        const char *suffix = key + KEY_LENGTH + sizeof(RECORD_SUFFIX) - 1;
        if (!*suffix)
            g_ptr_array_add(records, g_steal_pointer(&info));
        else if (g_str_has_prefix(suffix, STAGE_SUFFIX) &&
                 g_uuid_string_is_valid(suffix + sizeof(STAGE_SUFFIX) - 1) &&
                 older_than(info, now, MAX_STAGE_AGE)) {
            g_autofree char *path = g_build_filename(directory, name, NULL);
            g_unlink(path);
        }
    }
    g_ptr_array_sort_with_data(records, newest_first, (gpointer)latest);
    guint64 kept_bytes = 0;
    guint kept_files = 0;
    for (guint i = 0; i < records->len && !g_cancellable_is_cancelled(cancellable); i++) {
        GFileInfo *info = g_ptr_array_index(records, i);
        const char *name = g_file_info_get_name(info);
        const guint64 size = (guint64)g_file_info_get_size(info);
        if (size > MAX_ENTRY_BYTES || older_than(info, now, MAX_ENTRY_AGE) ||
            kept_files >= MAX_DISK_FILES || size > MAX_DISK_BYTES - kept_bytes) {
            g_autofree char *path = g_build_filename(directory, name, NULL);
            g_unlink(path);
        } else {
            kept_bytes += size;
            kept_files++;
        }
    }
}

static gboolean source_matches(GFile *source, GFileInfo *expected, GCancellable *cancellable)
{
    g_autoptr(GFileInfo) actual = er_waveform_file_stamp(source, cancellable, NULL);
    return actual && er_waveform_same_stamp(expected, actual) && !g_cancellable_is_cancelled(cancellable);
}

void er_waveform_cache_store(const char *record, const GArray *buckets, GFile *source,
                             GFileInfo *expected, GCancellable *cancellable)
{
    if (buckets->len > (MAX_ENTRY_BYTES - HEADER_BYTES) / BUCKET_BYTES ||
        g_cancellable_is_cancelled(cancellable))
        return;
    g_autofree char *directory = g_path_get_dirname(record);
    if (g_mkdir_with_parents(directory, 0700) != 0 || !usable_directory(directory))
        return;
    const gsize bytes = (gsize)buckets->len * BUCKET_BYTES;
    g_autofree guint8 *data = g_try_malloc(MAX((gsize)1, bytes));
    if (!data)
        return;
    for (guint i = 0; i < buckets->len; i++) {
        const ErWaveformBucket bucket = g_array_index(buckets, ErWaveformBucket, i);
        guint8 *samples = data + (gsize)i * BUCKET_BYTES;
        write_float(samples, bucket.peak);
        write_float(samples + 4, bucket.left);
        write_float(samples + 8, bucket.right);
        write_float(samples + 12, bucket.rms);
        if (i % 4096 == 0 && g_cancellable_is_cancelled(cancellable))
            return;
    }

    g_autofree char *name = g_path_get_basename(record);
    guint8 header[HEADER_BYTES] = {'E', 'R', 'W', 'F'};
    write_u32(header + 4, VERSION);
    write_u32(header + 8, ER_AUDIO_WAVEFORM_RATE);
    write_u32(header + 12, buckets->len);
    memcpy(header + KEY_OFFSET, name + sizeof(RECORD_PREFIX) - 1, KEY_LENGTH);
    if (!payload_digest(data, bytes, header + DIGEST_OFFSET, cancellable))
        return;

    g_autofree char *suffix = g_uuid_string_random();
    g_autofree char *stage = g_strconcat(record, STAGE_SUFFIX, suffix, NULL);
    g_autoptr(GFile) staging_file = g_file_new_for_path(stage);
    g_autoptr(GFileOutputStream) file_stream = g_file_create(staging_file, G_FILE_CREATE_PRIVATE, cancellable, NULL);
    if (!file_stream)
        return;
    GOutputStream *output = G_OUTPUT_STREAM(file_stream);
    gboolean ok = g_output_stream_write_all(output, header, sizeof(header), NULL, cancellable, NULL) &&
                  g_output_stream_write_all(output, data, bytes, NULL, cancellable, NULL);
    const gboolean closed = g_output_stream_close(output, cancellable, NULL);
    if (!ok || !closed || !source_matches(source, expected, cancellable) || g_rename(stage, record) != 0) {
        g_unlink(stage);
        return;
    }
    if (!source_matches(source, expected, cancellable)) {
        g_unlink(record);
        return;
    }
    prune(directory, name, cancellable);
}
