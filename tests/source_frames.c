#include "source_frames.h"

#include <glib/gstdio.h>
#include <libavutil/intreadwrite.h>
#include <math.h>
#include <string.h>

static void ffmpeg_run(const char *const *argv)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) process = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDERR_PIPE, &error);
    g_assert_no_error(error);
    g_autofree char *diagnostics = NULL;
    g_assert_true(g_subprocess_communicate_utf8(process, NULL, NULL, NULL, &diagnostics, &error));
    g_assert_no_error(error);
    if (!g_subprocess_get_successful(process))
        g_error("Creating source-frame fixture failed: %s", diagnostics);
}

static GPtrArray *read_frames(const char *path, const double *times, guint count, int cap)
{
    g_autoptr(GError) error = NULL;
    GPtrArray *frames = er_source_frames_read(path, times, count, cap, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(frames);
    g_assert_cmpuint(frames->len, ==, count);
    return frames;
}

static const guint8 *pixel(const ErSourceFrame *frame, int x, int y)
{
    gsize bytes;
    const guint8 *data = g_bytes_get_data(frame->rgba, &bytes);
    g_assert_cmpuint(bytes, ==, (gsize)frame->width * frame->height * 4);
    return data + ((gsize)y * frame->width + x) * 4;
}

static void channel(const ErSourceFrame *frame, int x, int y, int channel_index)
{
    const guint8 *sample = pixel(frame, x, y);
    g_assert_cmpint(sample[channel_index], >, 220);
    g_assert_cmpint(sample[(channel_index + 1) % 3], <, 28);
    g_assert_cmpint(sample[(channel_index + 2) % 3], <, 28);
    g_assert_cmpint(sample[3], ==, 255);
}

static void verify_vfr(const char *ffmpeg, const char *path)
{
    const char *const command[] = {ffmpeg, "-hide_banner", "-nostdin", "-v", "error", "-y",
        "-f", "lavfi", "-i",
        "color=c=red:s=640x320:r=25:d=4,drawbox=c=blue:t=fill:enable=gte(n\\,9),"
        "drawbox=c=yellow:t=fill:enable=gte(n\\,99)",
        "-f", "lavfi", "-i", "color=green:s=640x320:r=25:d=4",
        "-map", "0:v", "-map", "1:v",
        "-filter:v:0", "select=eq(n\\,0)+eq(n\\,9)+eq(n\\,29)+eq(n\\,75)+eq(n\\,99)",
        "-fps_mode:v:0", "vfr", "-disposition:v:0", "0", "-disposition:v:1", "default",
        "-c:v", "mpeg4", "-g", "3", "-bf", "2", path, NULL};
    ffmpeg_run(command);
    const double wanted[] = {0, .15, .36, 1.18, 4.7, 30};
    const double expected[] = {0, .36, .36, 1.16, 3.96, 3.96};
    g_autoptr(GPtrArray) frames = read_frames(path, wanted, G_N_ELEMENTS(wanted), ER_SOURCE_VIDEO_MAX_SIDE);
    for (guint i = 0; i < frames->len; i++) {
        const ErSourceFrame *frame = frames->pdata[i];
        g_assert_cmpfloat(fabs(frame->time - expected[i]), <, 1e-6);
        g_assert_cmpint(frame->width, ==, 360);
        g_assert_cmpint(frame->height, ==, 180);
    }
    channel(frames->pdata[0], 20, 20, 0);
    channel(frames->pdata[1], 20, 20, 2);
    const ErSourceFrame *last = frames->pdata[5];
    const guint8 *yellow = pixel(last, 20, 20);
    g_assert_cmpint(yellow[0], >, 220);
    g_assert_cmpint(yellow[1], >, 220);
    g_assert_cmpint(yellow[2], <, 28);
    const ErSourceFrame *duplicate = frames->pdata[4];
    g_assert_true(last->rgba == duplicate->rgba);
}

static void verify_orientation(const char *ffmpeg, const char *raw, const char *rotated,
                               const char *jpeg, const char *exif)
{
    const char *pattern = "color=c=red:s=128x64:r=1,drawbox=x=64:y=0:w=64:h=64:c=blue:t=fill";
    const char *const movie[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        pattern, "-vf", "setsar=2/1", "-frames:v", "1", "-c:v", "mpeg4", raw, NULL};
    const char *const rotation[] = {ffmpeg, "-nostdin", "-v", "error", "-y",
        "-display_rotation", "90", "-i", raw, "-c", "copy", rotated, NULL};
    ffmpeg_run(movie);
    ffmpeg_run(rotation);
    const double at = 0;
    g_autoptr(GPtrArray) movie_frames = read_frames(rotated, &at, 1, 360);
    const ErSourceFrame *frame = movie_frames->pdata[0];
    g_assert_cmpint(frame->width, ==, 32);
    g_assert_cmpint(frame->height, ==, 128);
    channel(frame, 15, 20, 2);  /* Counterclockwise display matrix. */
    channel(frame, 15, 110, 0);

    const char *const still[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        pattern, "-frames:v", "1", "-c:v", "mjpeg", jpeg, NULL};
    ffmpeg_run(still);
    static const guint8 tag[] = {
        0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
        'M', 'M', 0, 42, 0, 0, 0, 8,
        0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0, 0, 0, 0
    };
    g_autoptr(GError) error = NULL;
    g_autofree gchar *data = NULL;
    gsize size;
    g_assert_true(g_file_get_contents(jpeg, &data, &size, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(size, >, 2);
    g_autoptr(GByteArray) output = g_byte_array_new();
    g_byte_array_append(output, (const guint8 *)data, 2);
    g_byte_array_append(output, tag, sizeof tag);
    g_byte_array_append(output, (const guint8 *)data + 2, size - 2);
    g_assert_true(g_file_set_contents(exif, (const char *)output->data, output->len, &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) photos = read_frames(exif, &at, 1, ER_SOURCE_PHOTO_MAX_SIDE);
    const ErSourceFrame *photo = photos->pdata[0];
    g_assert_cmpint(photo->width, ==, 64);
    g_assert_cmpint(photo->height, ==, 128);
    channel(photo, 30, 20, 0); /* EXIF orientation 6 is clockwise. */
    channel(photo, 30, 110, 2);
}

static void make_hdr(const char *ffmpeg, const char *path, const char *transfer)
{
    g_autofree char *pattern = g_strdup_printf(
        "color=black:s=160x80:r=1,format=yuv422p10le,"
        "geq=lum='if(lt(X,40),64,if(lt(X,80),470,if(lt(X,120),725,940)))':cb=512:cr=512,"
        "setparams=range=limited:color_primaries=bt2020:color_trc=%s:colorspace=bt2020nc", transfer);
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        pattern, "-frames:v", "1", "-c:v", "v210", "-movflags", "+write_colr", path, NULL};
    ffmpeg_run(command);
}

static void verify_hdr(const char *ffmpeg, const char *hlg, const char *pq)
{
    make_hdr(ffmpeg, hlg, "arib-std-b67");
    make_hdr(ffmpeg, pq, "smpte2084");
    const double at = 0;
    g_autoptr(GPtrArray) a = read_frames(hlg, &at, 1, 360);
    g_autoptr(GPtrArray) b = read_frames(pq, &at, 1, 360);
    const ErSourceFrame *hlg_frame = a->pdata[0], *pq_frame = b->pdata[0];
    g_assert_cmpint(pixel(hlg_frame, 20, 40)[0], <, 8);
    g_assert_cmpint(pixel(pq_frame, 20, 40)[0], <, 8);
    g_assert_cmpint(pixel(hlg_frame, 60, 40)[0], <, 110);
    g_assert_cmpint(pixel(pq_frame, 60, 40)[0], <, 125);
    g_assert_cmpint(pixel(hlg_frame, 100, 40)[0], >, 140);
    g_assert_cmpint(pixel(pq_frame, 100, 40)[0] - pixel(hlg_frame, 100, 40)[0], >, 20);
    g_assert_cmpint(pixel(hlg_frame, 140, 40)[0], >, 230);
    g_assert_cmpint(pixel(pq_frame, 140, 40)[0] - pixel(pq_frame, 100, 40)[0], >, 8);
}

static guint find_box(const guint8 *data, guint at, guint end, const char *name)
{
    while (at + 8 <= end) {
        guint size = AV_RB32(data + at);
        g_assert_cmpuint(size, >=, 8);
        g_assert_cmpuint(size, <=, end - at);
        if (memcmp(data + at + 4, name, 4) == 0)
            return at;
        at += size;
    }
    g_error("Missing fixture atom %s.", name);
}

static void write_log_movie(const char *source, const char *destination, const char *entry_name,
                            const void *marker, guint length, gboolean duplicate, gboolean raw_codec)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *data = NULL;
    gsize size;
    g_assert_true(g_file_get_contents(source, &data, &size, &error));
    g_assert_no_error(error);
    guint atoms[7], at = 0, end = (guint)size;
    const char *const names[] = {"moov", "trak", "mdia", "minf", "stbl", "stsd", entry_name};
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        guint box = find_box((const guint8 *)data, at, end, names[i]);
        atoms[i] = box;
        end = box + AV_RB32(data + box);
        at = box + (i == 5 ? 16 : 8);
    }
    guint8 header[8] = {0, 0, 0, 0, 'l', 'o', 'g', 's'};
    AV_WB32(header, sizeof header + length);
    g_autoptr(GByteArray) output = g_byte_array_new();
    g_byte_array_append(output, (const guint8 *)data, end);
    unsigned tags = duplicate ? 2 : 1;
    for (unsigned i = 0; i < tags; i++) {
        g_byte_array_append(output, header, sizeof header);
        g_byte_array_append(output, marker, length);
    }
    g_byte_array_append(output, (const guint8 *)data + end, size - end);
    for (guint i = 0; i < G_N_ELEMENTS(atoms); i++) {
        guint8 *box = output->data + atoms[i];
        AV_WB32(box, AV_RB32(box) + tags * (sizeof header + length));
    }
    if (raw_codec)
        memcpy(output->data + atoms[6] + 4, "aprn", 4);
    g_assert_true(g_file_set_contents(destination, (const char *)output->data, output->len, &error));
    g_assert_no_error(error);
}

static void rejected_log(const char *path)
{
    const double at = 0;
    g_autoptr(GError) error = NULL;
    g_assert_null(er_source_frames_read(path, &at, 1, 360, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_nonnull(strstr(error->message, "Apple Log"));
}

static void verify_log(const char *ffmpeg, const char *source, const char *tagged,
                       const char *hlg)
{
    /* Four video-range 10-bit Y'CbCr patches. The fourth represents encoded
     * RGB (.55, .44, .32), rounded to the 10-bit sample lattice. */
    const char *pattern = "color=black:s=160x80:r=1,format=yuv422p10le,"
        "geq=lum='if(lt(X,40),196,if(lt(X,80),492,if(lt(X,120),672,469)))':"
        "cb='if(lt(X,60),512,444)':cr='if(lt(X,60),512,566)',"
        "setparams=range=limited:color_primaries=bt2020:color_trc=unknown:colorspace=bt2020nc";
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
        pattern, "-frames:v", "1", "-c:v", "prores_ks", "-profile:v", "hq", "-qscale:v", "1",
        "-movflags", "+write_colr", source, NULL};
    ffmpeg_run(command);
    const char *const markers[] = {
        "com.apple.rec2020.apple-log", "com.apple.apple-wide-gamut.apple-log",
    };
    /* Independent scalar evaluation of the Swift curve, primary matrices,
     * highlight knee and Rec.709 encoding before 10-bit quantization. */
    const int expected[][3] = {{167, 73, 29}, {170, 79, 14}};
    for (unsigned i = 0; i < G_N_ELEMENTS(markers); i++) {
        write_log_movie(source, tagged, "apch", markers[i], (guint)strlen(markers[i]), FALSE, FALSE);
        const double at = 0;
        g_autoptr(GPtrArray) frames = read_frames(tagged, &at, 1, 360);
        const ErSourceFrame *frame = frames->pdata[0];
        const int neutral[] = {0, 104, 250};
        for (unsigned patch = 0; patch < G_N_ELEMENTS(neutral); patch++) {
            const guint8 *rgb = pixel(frame, 20 + (int)patch * 40, 40);
            for (unsigned c = 0; c < 3; c++)
                g_assert_cmpint(ABS(rgb[c] - neutral[patch]), <=, 2);
        }
        const guint8 *color = pixel(frame, 140, 40);
        for (unsigned c = 0; c < 3; c++)
            g_assert_cmpint(ABS(color[c] - expected[i][c]), <=, 3);
        g_assert_cmpint(color[3], ==, 255);
    }
    const char unknown[] = "com.apple.rec2020.apple-log2";
    write_log_movie(source, tagged, "apch", unknown, sizeof unknown - 1, FALSE, FALSE);
    rejected_log(tagged);
    write_log_movie(source, tagged, "apch", markers[0], (guint)strlen(markers[0]) + 1, FALSE, FALSE);
    rejected_log(tagged);
    write_log_movie(source, tagged, "apch", markers[0], (guint)strlen(markers[0]), TRUE, FALSE);
    rejected_log(tagged);
    write_log_movie(hlg, tagged, "v210", markers[0], (guint)strlen(markers[0]), FALSE, FALSE);
    rejected_log(tagged);
    write_log_movie(source, tagged, "apch", markers[0], (guint)strlen(markers[0]), FALSE, TRUE);
    const double at = 0;
    g_autoptr(GError) error = NULL;
    g_assert_null(er_source_frames_read(tagged, &at, 1, 360, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_nonnull(strstr(error->message, "ProRes RAW"));
}

int main(int argc, char **argv)
{
    g_assert_cmpint(argc, ==, 2);
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-source-frames-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *vfr = g_build_filename(directory, "多流变速.mp4", NULL);
    g_autofree char *raw = g_build_filename(directory, "raw.mov", NULL);
    g_autofree char *rotated = g_build_filename(directory, "rotated.mov", NULL);
    g_autofree char *jpeg = g_build_filename(directory, "plain.jpg", NULL);
    g_autofree char *exif = g_build_filename(directory, "exif.jpg", NULL);
    g_autofree char *hlg = g_build_filename(directory, "hlg.mov", NULL);
    g_autofree char *pq = g_build_filename(directory, "pq.mov", NULL);
    g_autofree char *apple_log = g_build_filename(directory, "log.mov", NULL);
    g_autofree char *log_source = g_build_filename(directory, "log-patches.mov", NULL);
    verify_vfr(argv[1], vfr);
    verify_orientation(argv[1], raw, rotated, jpeg, exif);
    verify_hdr(argv[1], hlg, pq);
    verify_log(argv[1], log_source, apple_log, hlg);

    const double times[] = {1, 0};
    g_assert_null(er_source_frames_read(vfr, times, 2, 360, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_null(er_source_frames_read("https://example.invalid/clip", times, 1, 360, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_assert_null(er_source_frames_read(vfr, times, 1, 360, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);

    const char *const fixtures[] = {vfr, raw, rotated, jpeg, exif, hlg, pq, apple_log, log_source};
    for (guint i = 0; i < G_N_ELEMENTS(fixtures); i++)
        g_unlink(fixtures[i]);
    g_rmdir(directory);
    g_print("Verified source VFR timestamps, EXIF/rotation/SAR, HLG/PQ and Apple Log/Log 2 including invalid tags.\n");
    return 0;
}
