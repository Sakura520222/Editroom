#include "source_frames.h"

#include <glib/gstdio.h>
#include <libavutil/intreadwrite.h>
#include <math.h>
#include <string.h>

#ifdef G_OS_WIN32
#include "captions.h"
#include "clip_grade.h"
#include "clip_time.h"
#include "media.h"
#include "project_internal.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#endif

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

#ifdef G_OS_WIN32
enum { COLOR_W = 256, COLOR_H = 144, COLOR_FPS = 30 };

static void make_timeline_fixture(const char *ffmpeg, const char *file, const char *pix,
                                  const char *y, const char *u, const char *v,
                                  const char *transfer, const char *encoder)
{
    gboolean gop = g_str_equal(encoder, "mpeg4");
    gboolean log = g_str_equal(encoder, "prores_ks");
    const char *primaries = gop ? "bt709" : "bt2020";
    const char *matrix = gop ? "bt709" : "bt2020nc";
    g_autofree char *pattern = g_strdup_printf("nullsrc=s=%dx%d:r=%d:d=3,format=%s,"
        "geq=lum='%s':cb='%s':cr='%s',setparams=range=tv:color_primaries=%s:color_trc=%s:colorspace=%s",
        COLOR_W, COLOR_H, COLOR_FPS, pix, y, u, v, primaries, transfer, matrix);
    if (g_str_equal(encoder, "hevc_nvenc")) {
        const char *const hevc[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i", pattern,
            "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:d=3", "-c:v", encoder,
            "-pix_fmt", "p010le", "-preset", "p5", "-rc", "constqp", "-qp", "6", "-g", "90", "-bf", "2",
            "-c:a", "pcm_s16le", "-color_range", "tv", "-colorspace", matrix,
            "-color_primaries", primaries, "-color_trc", transfer, file, NULL};
        ffmpeg_run(hevc);
        return;
    }
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i", pattern,
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:d=3",
        "-c:v", encoder, "-pix_fmt", pix, "-c:a", "pcm_s16le", "-color_range", "tv",
        "-colorspace", matrix, "-color_primaries", primaries, "-color_trc", transfer,
        gop ? "-g" : "-qscale:v", gop ? "90" : "1",
        gop ? "-bf" : log ? "-profile:v" : "-threads:v", gop ? "2" : log ? "hq" : "2",
        gop ? "-sc_threshold" : "-threads:v", gop ? "1000000000" : "2",
        "-movflags", "+write_colr", file, NULL};
    ffmpeg_run(command);
}

static void validate_tags(const char *path, gboolean hdr, gboolean original)
{
    AVFormatContext *input = NULL;
    g_assert_cmpint(avformat_open_input(&input, path, NULL, NULL), >=, 0);
    g_assert_cmpint(avformat_find_stream_info(input, NULL), >=, 0);
    int index = av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    g_assert_cmpint(index, >=, 0);
    const AVStream *stream = input->streams[index];
    const AVCodecParameters *p = stream->codecpar;
    g_assert_cmpint(p->width, ==, COLOR_W);
    g_assert_cmpint(p->height, ==, COLOR_H);
    g_assert_true(p->color_range == AVCOL_RANGE_MPEG ||
                  (original && p->color_range == AVCOL_RANGE_UNSPECIFIED));
    g_assert_cmpint(p->color_primaries, ==, hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709);
    g_assert_cmpint(p->color_trc, ==, hdr ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_BT709);
    g_assert_cmpint(p->color_space, ==, hdr ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709);
    g_assert_cmpint(p->format, ==, hdr ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P);
    g_assert_cmpint(p->codec_id, ==, original ? AV_CODEC_ID_MPEG4 : hdr ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    if (original) {
        AVPacket *packet = av_packet_alloc();
        unsigned keys = 0;
        while (av_read_frame(input, packet) >= 0) {
            if (packet->stream_index == stream->index && (packet->flags & AV_PKT_FLAG_KEY))
                keys++;
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
        g_assert_cmpuint(keys, <=, 2);
        g_print("Long-GOP fixture: %u keyframes over 90 frames.\n", keys);
    }
    avformat_close_input(&input);
}

static ErProject *color_project(gboolean hdr)
{
    ErProject *p = er_project_new();
    p->hdr = hdr;
    p->width = COLOR_W;
    p->height = COLOR_H;
    p->fps = COLOR_FPS;
    return p;
}

static void validate_nvenc_gop(const char *path, enum AVColorTransferCharacteristic transfer)
{
    AVFormatContext *input = NULL;
    g_assert_cmpint(avformat_open_input(&input, path, NULL, NULL), >=, 0);
    g_assert_cmpint(avformat_find_stream_info(input, NULL), >=, 0);
    int index = av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    g_assert_cmpint(index, >=, 0);
    const AVCodecParameters *p = input->streams[index]->codecpar;
    g_assert_cmpint(p->codec_id, ==, AV_CODEC_ID_HEVC);
    g_assert_cmpint(p->profile, ==, AV_PROFILE_HEVC_MAIN_10);
    g_assert_cmpint(p->color_trc, ==, transfer);
    g_assert_cmpint(p->color_space, ==, AVCOL_SPC_BT2020_NCL);
    AVPacket *packet = av_packet_alloc();
    unsigned frames = 0, keys = 0;
    while (av_read_frame(input, packet) >= 0) {
        if (packet->stream_index == index) {
            frames++;
            keys += (packet->flags & AV_PKT_FLAG_KEY) != 0;
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&input);
    g_assert_cmpuint(frames, ==, 90);
    g_assert_cmpuint(keys, ==, 1);
    g_print("NVENC %s input: HEVC Main10, %u keyframe in %u frames.\n",
            transfer == AVCOL_TRC_ARIB_STD_B67 ? "HLG" : "PQ", keys, frames);
}

static const ErClip *place_color(ErProject *p, const char *file, double at, double offset, double length)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErAsset) probe = er_media_probe(file, &error);
    g_assert_no_error(error);
    g_assert_nonnull(probe);
    const ErAsset *asset = er_project_add_asset(p, probe, &error);
    g_assert_no_error(error);
    g_assert_nonnull(asset);
    const ErTrack *video = p->video_tracks->pdata[0], *audio = p->audio_tracks->pdata[0];
    const ErClip *clip = er_project_place_span(p, asset->id, video->id, asset->has_audio ? audio->id : NULL,
                                              at, offset, length, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    return clip;
}

static GBytes *color_picture(ErMedia *media, int frame)
{
    g_autoptr(GError) error = NULL;
    int w, h;
    GBytes *image = er_media_seek(media, (double)frame / COLOR_FPS, COLOR_W, COLOR_H, &w, &h, &error);
    g_assert_no_error(error);
    g_assert_nonnull(image);
    g_assert_cmpint(w, ==, COLOR_W);
    g_assert_cmpint(h, ==, COLOR_H);
    return image;
}

static int color_sample(GBytes *image, int x, int y, int channel)
{
    const guint8 *bytes = g_bytes_get_data(image, NULL);
    return bytes[((gsize)y * COLOR_W + x) * 4 + channel];
}

static int compare_patches(GBytes *a, GBytes *b)
{
    int worst = 0;
    for (int x = 32; x < COLOR_W; x += 64)
        for (int c = 0; c < 3; ++c)
            worst = MAX(worst, ABS(color_sample(a, x, 50, c) - color_sample(b, x, 50, c)));
    return worst;
}

static void verify_playback_cut(ErMedia *media)
{
    const int first = 24, last = 40;
    g_autoptr(GPtrArray) expected = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    for (int i = first; i < last; ++i)
        g_ptr_array_add(expected, color_picture(media, i));
    g_autoptr(GError) error = NULL;
    g_assert_true(er_media_play_to(media, (double)first / COLOR_FPS, (double)last / COLOR_FPS,
                                  COLOR_W, COLOR_H, &error));
    gboolean before = FALSE, after = FALSE, ended = FALSE;
    unsigned count = 0;
    gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!ended && g_get_monotonic_time() < deadline) {
        int w = 0, h = 0;
        double time = 0;
        g_autoptr(GBytes) image = er_media_playback_frame(media, &time, &w, &h, &ended);
        if (!image) {
            g_usleep(4000);
            continue;
        }
        int frame = (int)lround(time * COLOR_FPS);
        g_assert_cmpint(w, ==, COLOR_W);
        g_assert_cmpint(h, ==, COLOR_H);
        g_assert_cmpint(frame, >=, first);
        g_assert_cmpint(frame, <, last);
        g_assert_cmpint(compare_patches(image, expected->pdata[frame - first]), <=, 3);
        before |= frame < COLOR_FPS;
        after |= frame >= COLOR_FPS;
        count++;
    }
    er_media_stop(media);
    g_assert_true(ended && before && after);
    g_print("Playback/seek agreed on both sides of the cut (%u presented frames).\n", count);
}

static void verify_main10(const char *ffmpeg, const char *output, const char *raw)
{
    const char *const extract[] = {ffmpeg, "-v", "error", "-nostdin", "-y", "-i", output, "-an",
                                  "-pix_fmt", "yuv420p10le", "-f", "rawvideo", raw, NULL};
    ffmpeg_run(extract);
    g_autofree char *data = NULL;
    g_autoptr(GError) error = NULL;
    gsize size = 0;
    g_assert_true(g_file_get_contents(raw, &data, &size, &error));
    g_assert_no_error(error);
    const gsize frame = (gsize)COLOR_W * COLOR_H * 3;
    g_assert_cmpuint(size, ==, frame * 150);
    const int sdr_white = AV_RL16(data + frame * 15 + 2 * (50 * COLOR_W + 32));
    const int pq_white = AV_RL16(data + frame * 69 + 2 * (50 * COLOR_W + 160));
    const int pq_high = AV_RL16(data + frame * 69 + 2 * (50 * COLOR_W + 224));
    const char *colored = data + frame * 15;
    const int red_y = AV_RL16(colored + 2 * (50 * COLOR_W + 224));
    const int red_u = AV_RL16(colored + COLOR_W * COLOR_H * 2 + 2 * (25 * (COLOR_W / 2) + 112));
    const int red_v = AV_RL16(colored + COLOR_W * COLOR_H * 5 / 2 + 2 * (25 * (COLOR_W / 2) + 112));
    unsigned bits = 0;
    for (int x = 20; x < COLOR_W - 20; ++x)
        bits |= 1u << (AV_RL16(data + frame * 45 + 2 * (50 * COLOR_W + x)) & 3);
    g_print("Main10 Y': SDR white %d, PQ 203-nit patch %d, PQ highlight %d, low bits 0x%x.\n",
            sdr_white, pq_white, pq_high, bits);
    g_assert_cmpint(ABS(sdr_white - 721), <=, 12);
    g_assert_cmpint(ABS(pq_white - 721), <=, 12);
    g_assert_cmpint(pq_high, >, pq_white + 80);
    g_assert_cmpint(bits, ==, 15);
    /* Rec.709 limited 119/101/174 through linear RGB into Rec.2020 HLG. */
    g_print("Main10 Y'CbCr for the saturated SDR patch: %d/%d/%d.\n", red_y, red_u, red_v);
    g_assert_cmpint(ABS(red_y - 492), <=, 16);
    g_assert_cmpint(ABS(red_u - 425), <=, 16);
    g_assert_cmpint(ABS(red_v - 601), <=, 16);
}

static void verify_mixed_export(const char *ffmpeg, ErProject *project, ErMedia *preview,
                                 const char *output, const char *raw)
{
    g_autoptr(GError) error = NULL;
    if (!er_media_export_as(project, output, ER_EXPORT_H264, &error)) {
        if (!project->hdr)
            g_assert_no_error(error);
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
        g_assert_false(g_file_test(output, G_FILE_TEST_EXISTS));
        g_print("No tested Main10 encoder. Converted preview passed; encoded HDR check skipped.\n");
        return;
    }
    validate_tags(output, project->hdr, FALSE);
    g_autoptr(ErProject) decoded = color_project(project->hdr);
    place_color(decoded, output, 0, 0, er_project_duration(project));
    g_autoptr(ErMedia) reimport = er_media_new(decoded, &error);
    g_assert_no_error(error);
    g_assert_nonnull(reimport);
    const int indices[] = {24, 8, 29, 30, 53, 60, 69, 74, 75, 91, 111, 128, 142, 60, 15};
    int worst = 0;
    for (unsigned i = 0; i < G_N_ELEMENTS(indices); ++i) {
        g_autoptr(GBytes) before = color_picture(preview, indices[i]);
        g_autoptr(GBytes) after = color_picture(reimport, indices[i]);
        worst = MAX(worst, compare_patches(before, after));
    }
    g_print("%s preview/export worst RGB patch delta %d.\n", project->hdr ? "Main10 HLG" : "Rec.709 SDR", worst);
    g_assert_cmpint(worst, <=, project->hdr ? 8 : 14);
    if (project->hdr)
        verify_main10(ffmpeg, output, raw);
}

static gboolean export_hdr_checked(const ErProject *p, const char *file)
{
    g_autoptr(GError) error = NULL;
    if (er_media_export_as(p, file, ER_EXPORT_HEVC, &error)) {
        validate_tags(file, TRUE, FALSE);
        return TRUE;
    }
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_nonnull(strstr(error->message, "编码器"));
    g_assert_false(g_file_test(file, G_FILE_TEST_EXISTS));
    g_print("No usable Main10 encoder. HDR edit previews were checked.\n");
    return FALSE;
}

static const guint8 *decoded_file(const char *ffmpeg, const char *input, const char *type,
                                  const char *output, gsize *length)
{
    const char *const yuv[] = {ffmpeg, "-v", "error", "-nostdin", "-y", "-i", input, "-an",
                              "-pix_fmt", "yuv420p10le", "-f", "rawvideo", output, NULL};
    const char *const audio[] = {ffmpeg, "-v", "error", "-nostdin", "-y", "-i", input, "-vn",
                                "-ac", "1", "-ar", "48000", "-f", "f32le", output, NULL};
    ffmpeg_run(g_str_equal(type, "10-bit") ? yuv : audio);
    char *bytes = NULL;
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_get_contents(output, &bytes, length, &error));
    g_assert_no_error(error);
    g_unlink(output);
    return (const guint8 *)bytes;
}

static void verify_hlg_layers(const char *ffmpeg, const char *const files[5],
                               const char *srt, const char *dir)
{
    g_autoptr(ErProject) p = color_project(TRUE);
    g_autofree char *hlg_id = NULL, *pq_id = NULL;
    for (int i = 0; i < 5; ++i) {
        const ErClip *clip = place_color(p, files[i], i, i == 0 ? 1.2 : 0.2, 1);
        if (i == 1) hlg_id = g_strdup(clip->id);
        if (i == 2) pq_id = g_strdup(clip->id);
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(ErMedia) base = er_media_new(p, &error);
    g_assert_no_error(error);
    g_assert_nonnull(base);
    const ErTrack *upper = p->video_tracks->pdata[1];
    ErColor fill = {.r = 1, .g = 0.1, .b = 0, .a = 0.85};
    const ErClip *solid = er_project_add_solid(p, 0.2, 0.55, &fill, upper->id, &error);
    g_assert_nonnull(solid);
    g_autofree char *solid_id = g_strdup(solid->id);
    ErClipMask mask = er_clip_mask_default();
    mask.width = mask.height = 0.5;
    g_assert_true(er_project_set_mask(p, solid_id, &mask, &error));
    g_assert_true(er_project_set_fade(p, solid_id, 0.15, 0.15, ER_FADE_LINEAR, ER_FADE_LINEAR, &error));
    const ErColor green = {.g = 1, .a = 1};
    const ErClip *screen = er_project_add_solid(p, 3.1, 0.6, &green, upper->id, &error);
    g_assert_nonnull(screen);
    ErChromaKey key = er_chroma_key_default();
    g_assert_true(er_project_set_chroma_key(p, screen->id, &key, &error));
    ErTextStyle title = *er_text_style_default();
    title.string = "HLG";
    title.x = 0.21;
    title.y = 0.30;
    title.size = 240;
    g_assert_nonnull(er_project_add_text(p, 2.1, 0.6, &title, upper->id, &error));
    g_assert_true(er_project_import_srt(p, pq_id, srt, &error));
    ErColorGrade grade = er_color_grade_default();
    grade.exposure = 0.3;
    g_assert_true(er_project_set_grade(p, hlg_id, &grade, &error));
    ErLevelsAdjust levels = {.present = TRUE, .on = TRUE, .black = 10, .white = 255, .gamma = 0.9};
    g_assert_true(er_project_set_levels(p, hlg_id, &levels, &error));
    g_assert_true(er_project_set_transition(p, hlg_id, ER_TRANSITION_DISSOLVE, 0.2, &error));
    g_assert_no_error(error);
    g_autoptr(ErMedia) edited = er_media_new(p, &error);
    g_assert_no_error(error);
    g_assert_nonnull(edited);
    verify_playback_cut(edited);

    g_autoptr(GBytes) plain_solid = color_picture(base, 14), masked_solid = color_picture(edited, 14);
    g_assert_cmpint(color_sample(masked_solid, 128, 72, 0), >, color_sample(plain_solid, 128, 72, 0) + 15);
    g_assert_cmpint(ABS(color_sample(masked_solid, 16, 72, 0) - color_sample(plain_solid, 16, 72, 0)), <=, 3);
    g_autoptr(GBytes) before_fade = color_picture(base, 8), during_fade = color_picture(edited, 8);
    g_assert_cmpint(color_sample(during_fade, 128, 72, 0), >, color_sample(before_fade, 128, 72, 0));
    g_assert_cmpint(color_sample(during_fade, 128, 72, 0), <, color_sample(masked_solid, 128, 72, 0));
    g_autoptr(GBytes) plain_grade = color_picture(base, 51), graded = color_picture(edited, 51);
    g_assert_cmpint(compare_patches(plain_grade, graded), >, 8);
    double reveal_start, reveal_end;
    g_assert_true(er_project_transition_span(p, hlg_id, &reveal_start, &reveal_end));
    int dissolve_mid = (int)lround((reveal_start + reveal_end) * COLOR_FPS / 2);
    g_autoptr(GBytes) near_cut = color_picture(edited, dissolve_mid);
    g_assert_cmpint(color_sample(near_cut, 110, 50, 0), >, color_sample(plain_solid, 110, 50, 0));
    g_assert_cmpint(color_sample(near_cut, 110, 50, 0), <, color_sample(graded, 110, 50, 0));

    g_autoptr(GBytes) no_text = color_picture(base, 72), both_texts = color_picture(edited, 72);
    guint title_pixels = 0, caption_pixels = 0;
    for (int y = 23; y < 65; ++y)
        for (int x = 5; x < 95; ++x)
            title_pixels += color_sample(both_texts, x, y, 0) > color_sample(no_text, x, y, 0) + 35;
    for (int y = 88; y < 136; ++y)
        for (int x = 48; x < 208; ++x)
            caption_pixels += ABS(color_sample(both_texts, x, y, 0) - color_sample(no_text, x, y, 0)) > 20;
    g_assert_cmpuint(title_pixels, >, 40);
    g_assert_cmpuint(caption_pixels, >, 40);
    g_autoptr(GBytes) plain_log = color_picture(base, 102), keyed = color_picture(edited, 102);
    int key_delta = compare_patches(plain_log, keyed);
    g_assert_cmpint(key_delta, <=, 3);
    g_print("HDR layers: title %u pixels, subtitles %u pixels, masked fill R %d, grade delta %d, green key delta %d.\n",
            title_pixels, caption_pixels, color_sample(masked_solid, 128, 72, 0),
            compare_patches(plain_grade, graded), key_delta);

    g_autofree char *output = g_build_filename(dir, "HDR layers.mp4", NULL);
    g_autofree char *raw = g_build_filename(dir, "HDR layers.raw", NULL);
    if (export_hdr_checked(p, output)) {
        g_autoptr(ErProject) reimport = color_project(TRUE);
        place_color(reimport, output, 0, 0, 5);
        g_autoptr(ErMedia) decoded = er_media_new(reimport, &error);
        g_assert_no_error(error);
        const int frames[] = {8, 14, dissolve_mid, 51, 72, 102};
        int delta = 0;
        for (unsigned i = 0; i < G_N_ELEMENTS(frames); ++i) {
            g_autoptr(GBytes) before = color_picture(edited, frames[i]);
            g_autoptr(GBytes) after = color_picture(decoded, frames[i]);
            delta = MAX(delta, compare_patches(before, after));
        }
        g_autoptr(GBytes) burned = color_picture(decoded, 72);
        double difference = 0;
        for (int y = 23; y < 136; ++y)
            for (int x = 5; x < 208; ++x)
                difference += ABS(color_sample(both_texts, x, y, 0) - color_sample(burned, x, y, 0));
        double glyph_mae = difference / ((136 - 23) * (208 - 5));
        g_assert_cmpint(delta, <=, 8);
        g_assert_cmpfloat(glyph_mae, <, 5);
        gsize length;
        g_autofree const guint8 *yuv = decoded_file(ffmpeg, output, "10-bit", raw, &length);
        const gsize frame = (gsize)COLOR_W * COLOR_H * 3;
        g_assert_cmpuint(length, ==, frame * 150);
        int white = 0;
        for (int y = 23; y < 65; ++y)
            for (int x = 5; x < 64; ++x)
                white = MAX(white, AV_RL16(yuv + frame * 72 + 2 * (y * COLOR_W + x)));
        unsigned bits = 0;
        for (int x = 20; x < COLOR_W - 20; ++x)
            bits |= 1u << (AV_RL16(yuv + frame * 51 + 2 * (50 * COLOR_W + x)) & 3);
        g_print("HDR layers exported: title white Y' %d, graded low bits 0x%x, preview/export patch delta %d, glyph MAE %.2f.\n",
                white, bits, delta, glyph_mae);
        g_assert_cmpint(ABS(white - 721), <=, 18);
        g_assert_cmpuint(bits, ==, 0xf);
        g_unlink(output);
    }
}

static void verify_hlg_geometry_limits(const char *ffmpeg, const char *input, const char *dir)
{
    g_autofree char *rotated = g_build_filename(dir, "HDR rotated.mov", NULL);
    const char *const command[] = {ffmpeg, "-nostdin", "-v", "error", "-y", "-display_rotation:v:0", "90",
        "-i", input, "-map", "0", "-c", "copy", "-movflags", "+write_colr", rotated, NULL};
    ffmpeg_run(command);
    g_autoptr(ErProject) p = color_project(TRUE);
    place_color(p, rotated, 0, 0, 1);
    g_autoptr(GError) error = NULL;
    g_assert_null(er_media_new(p, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_nonnull(strstr(error->message, "旋转"));
    g_clear_error(&error);
    g_unlink(rotated);

    g_autoptr(ErProject) resized = color_project(TRUE);
    place_color(resized, input, 0, 0, 1);
    resized->width = COLOR_W + 16;
    g_assert_null(er_media_new(resized, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
    resized->width = COLOR_W;
    const ErExportOptions crop = {.format = ER_EXPORT_HEVC, .shape = ER_EXPORT_SQUARE};
    g_autofree char *target = g_build_filename(dir, "unexpected crop.mp4", NULL);
    g_assert_false(er_media_export_with_options(resized, target, &crop, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_assert_nonnull(strstr(error->message, "取景"));
    g_assert_false(g_file_test(target, G_FILE_TEST_EXISTS));
    g_print("HDR limits confirmed: rotation, canvas mismatch and square reframe returned explicit errors.\n");
}

static int frame_stamp(GBytes *image)
{
    int value = 0;
    for (int bit = 0; bit < 7; ++bit)
        value |= (color_sample(image, 8 + bit * 16, 8, 0) >= 110) << bit;
    return value;
}

static void verify_hlg_ramps(const char *ffmpeg, const char *hlg, const char *dir)
{
    g_autoptr(ErProject) p = color_project(TRUE);
    g_autoptr(GError) error = NULL;
    g_auto(GStrv) ids = g_new0(char *, 4);
    for (int i = 0; i < 3; ++i)
        ids[i] = g_strdup(place_color(p, hlg, i * 1.5, 0.4, 1.4)->id);
    const double curve[] = {0.05, 0.32, 0.62, 0.92};
    g_assert_true(er_project_reverse_clip(p, ids[0], &error));
    g_assert_true(er_project_set_ramp(p, ids[1], 2, curve, 0.5, 1, &error));
    g_assert_true(er_project_set_ramp(p, ids[2], 2, curve, 0.5, 1, &error));
    g_assert_true(er_project_reverse_clip(p, ids[2], &error));
    g_assert_no_error(error);
    g_autoptr(ErMedia) media = er_media_new(p, &error);
    g_assert_no_error(error);
    g_assert_nonnull(media);
    int sampled[3][5], expected[3][5];
    int maximum = 0;
    for (int i = 0; i < 3; ++i) {
        const ErClip *clip = er_project_clip(p, ids[i]);
        const ErAsset *asset = er_project_asset(p, clip->asset_id);
        int start = (int)lround(clip->start * COLOR_FPS);
        int length = (int)lround((clip->start + clip->duration) * COLOR_FPS) - start;
        const int fractions[] = {7, 26, 78, 44, 61};
        for (unsigned j = 0; j < G_N_ELEMENTS(fractions); ++j) {
            int frame = start + length * fractions[j] / 100;
            double source = er_clip_source_time(clip, (double)frame / COLOR_FPS);
            if (clip->reversed)
                source = asset->duration - source - 1e-8;
            g_autoptr(GBytes) picture = color_picture(media, frame);
            const int actual = frame_stamp(picture);
            const int aim = (int)floor(source * COLOR_FPS + 1e-7);
            g_print("HLG retime %d: timeline %d -> source %d (clock %d).\n", i, frame, actual, aim);
            maximum = MAX(maximum, ABS(actual - aim));
            sampled[i][j] = frame;
            expected[i][j] = actual;
        }
    }
    g_assert_cmpint(maximum, <=, 1);
    g_autofree char *output = g_build_filename(dir, "HDR ramps reverse.mp4", NULL);
    g_autofree char *pcm = g_build_filename(dir, "HDR ramps.f32", NULL);
    if (export_hdr_checked(p, output)) {
        g_autoptr(ErProject) reimport = color_project(TRUE);
        place_color(reimport, output, 0, 0, er_project_duration(p));
        g_autoptr(ErMedia) decoded = er_media_new(reimport, &error);
        g_assert_no_error(error);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 5; ++j) {
                g_autoptr(GBytes) picture = color_picture(decoded, sampled[i][j]);
                g_assert_cmpint(frame_stamp(picture), ==, expected[i][j]);
            }
        gsize length;
        g_autofree const guint8 *samples = decoded_file(ffmpeg, output, "audio", pcm, &length);
        for (int clip = 0; clip < 3; ++clip) {
            double a = 0, b = 0;
            const ErClip *retimed = er_project_clip(p, ids[clip]);
            int start = (int)lround((retimed->start + 0.10) * 48000);
            g_assert_cmpuint(length, >=, 4 * (start + 9600));
            for (int i = start; i < start + 9600; ++i) {
                union { guint32 bits; float sample; } value = {.bits = AV_RL32(samples + 4 * i)};
                a += sin(2 * G_PI * 440 * i / 48000) * value.sample;
                b += cos(2 * G_PI * 440 * i / 48000) * value.sample;
            }
            double amplitude = hypot(a, b) * 2 / 9600;
            g_assert_cmpfloat(amplitude, >, 0.025);
            g_print("HLG retime %d decoded 440 Hz audio at amplitude %.4f.\n", clip, amplitude);
        }
        g_print("HLG retime exported all 15 frame IDs.\n");
        g_unlink(output);
    }
}

static void verify_color_timeline(const char *ffmpeg, const char *dir, gboolean nvenc)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *sdr = g_build_filename(dir, "长 GOP SDR.mov", NULL);
    g_autofree char *hlg = g_build_filename(dir, "HLG.mkv", NULL);
    g_autofree char *pq = g_build_filename(dir, "PQ.mkv", NULL);
    g_autofree char *prores = g_build_filename(dir, "ProRes.mov", NULL);
    g_autofree char *log = g_build_filename(dir, "Apple Log.mov", NULL);
    g_autofree char *log2 = g_build_filename(dir, "Apple Log 2.mov", NULL);
    g_autofree char *invalid = g_build_filename(dir, "invalid.mov", NULL);
    g_autofree char *srt = g_build_filename(dir, "captions.srt", NULL);
    g_autofree char *sdr_out = g_build_filename(dir, "Rec709.mp4", NULL);
    g_autofree char *caption_out = g_build_filename(dir, "Rec709-subtitle.mp4", NULL);
    g_autofree char *hlg_out = g_build_filename(dir, "Main10.mp4", NULL);
    g_autofree char *raw = g_build_filename(dir, "main10.raw", NULL);
    const char *hdr_encoder = nvenc ? "hevc_nvenc" : "ffv1";
    make_timeline_fixture(ffmpeg, sdr, "yuv420p", "if(lt(X,64),235,68+N)",
                          "if(lt(X,96),128,101)", "if(lt(X,96),128,174)", "bt709", "mpeg4");
    make_timeline_fixture(ffmpeg, hlg, "yuv420p10le",
        "if(lt(Y,20),if(mod(floor(N/pow(2,floor(X/16))),2),850,200),665+floor(X/2)+mod(N,12))",
        "512", "512", "arib-std-b67", hdr_encoder);
    make_timeline_fixture(ffmpeg, pq, "yuv420p10le", "if(lt(X,64),65,if(lt(X,128),380,if(lt(X,192),572,753)))",
                          "512", "512", "smpte2084", hdr_encoder);
    if (nvenc) {
        validate_nvenc_gop(hlg, AVCOL_TRC_ARIB_STD_B67);
        validate_nvenc_gop(pq, AVCOL_TRC_SMPTE2084);
    }
    make_timeline_fixture(ffmpeg, prores, "yuv422p10le", "if(lt(X,64),196,if(lt(X,128),492,if(lt(X,192),672,469)))",
                          "if(lt(X,96),512,444)", "if(lt(X,96),512,566)", "unknown", "prores_ks");
    const char marker[] = "com.apple.rec2020.apple-log", marker2[] = "com.apple.apple-wide-gamut.apple-log";
    write_log_movie(prores, log, "apch", marker, sizeof marker - 1, FALSE, FALSE);
    write_log_movie(prores, log2, "apch", marker2, sizeof marker2 - 1, FALSE, FALSE);
    write_log_movie(prores, invalid, "apch", marker, sizeof marker - 1, TRUE, FALSE);
    validate_tags(sdr, FALSE, TRUE);
    const char *files[] = {sdr, hlg, pq, log, log2};
    for (int hdr = 0; hdr <= 1; ++hdr) {
        g_autoptr(ErProject) project = color_project(hdr);
        g_autofree char *pq_id = NULL;
        for (unsigned i = 0; i < G_N_ELEMENTS(files); ++i) {
            const ErClip *clip = place_color(project, files[i], i, i == 0 ? 1.2 : 0.2, 1);
            if (i == 2)
                pq_id = g_strdup(clip->id);
        }
        g_assert_true(er_project_set_speed(project, pq_id, 2, &error));
        g_autoptr(ErMedia) media = er_media_new(project, &error);
        g_assert_no_error(error);
        g_assert_nonnull(media);
        g_autoptr(GBytes) before_gap = color_picture(media, 74), gap = color_picture(media, 75);
        g_assert_cmpint(color_sample(before_gap, 224, 50, 0), >, 80);
        g_assert_cmpint(color_sample(gap, 224, 50, 0), <, 5);
        verify_playback_cut(media);
        verify_mixed_export(ffmpeg, project, media, hdr ? hlg_out : sdr_out, raw);
        if (hdr)
            continue;
        g_autoptr(GBytes) apple1 = color_picture(media, 103), apple2 = color_picture(media, 133);
        g_assert_cmpint(ABS(color_sample(apple1, 224, 50, 0) - 167), <=, 4);
        g_assert_cmpint(ABS(color_sample(apple2, 224, 50, 2) - 14), <=, 4);
        ErLevelsAdjust levels = {.present = TRUE, .on = TRUE, .black = 12, .white = 240, .gamma = 0.7};
        g_assert_true(er_project_set_levels(project, pq_id, &levels, &error));
        g_autoptr(ErMedia) graded = er_media_new(project, &error);
        g_assert_no_error(error);
        g_autoptr(GBytes) plain = color_picture(media, 69), grade = color_picture(graded, 69);
        g_assert_cmpint(compare_patches(plain, grade), >, 8);
        g_assert_true(g_file_set_contents(srt, "1\n00:00:00,200 --> 00:00:01,200\nHDR subtitle\n", -1, &error));
        g_assert_true(er_project_import_srt(project, pq_id, srt, &error));
        g_autoptr(ErMedia) captioned = er_media_new(project, &error);
        g_assert_no_error(error);
        g_autoptr(GBytes) caption = color_picture(captioned, 69);
        unsigned changed = 0, preview_x = 0, preview_y = 0;
        for (int y = 80; y < COLOR_H; ++y)
            for (int x = 48; x < 208; ++x)
                if (ABS(color_sample(caption, x, y, 0) - color_sample(grade, x, y, 0)) > 24) {
                    changed++;
                    preview_x += x;
                    preview_y += y;
                }
        g_assert_cmpuint(changed, >, 30);
        g_assert_true(er_media_export_as(project, caption_out, ER_EXPORT_H264, &error));
        g_assert_no_error(error);
        validate_tags(caption_out, FALSE, FALSE);
        g_autoptr(ErProject) caption_output = color_project(FALSE);
        place_color(caption_output, caption_out, 0, 0, er_project_duration(project));
        g_autoptr(ErMedia) caption_decode = er_media_new(caption_output, &error);
        g_assert_no_error(error);
        g_autoptr(GBytes) encoded = color_picture(caption_decode, 69);
        unsigned encoded_count = 0, encoded_x = 0, encoded_y = 0, total_difference = 0;
        for (int y = 80; y < COLOR_H; ++y)
            for (int x = 48; x < 208; ++x) {
                int value = color_sample(encoded, x, y, 0);
                total_difference += ABS(value - color_sample(caption, x, y, 0));
                if (ABS(value - color_sample(grade, x, y, 0)) > 24) {
                    encoded_count++;
                    encoded_x += x;
                    encoded_y += y;
                }
            }
        g_assert_cmpuint(encoded_count, >, 30);
        double x_difference = fabs((double)encoded_x / encoded_count - (double)preview_x / changed);
        double y_difference = fabs((double)encoded_y / encoded_count - (double)preview_y / changed);
        double mean_error = (double)total_difference / ((COLOR_H - 80) * 160);
        g_print("SDR caption pixels: preview %u, export %u, centroid delta %.2f/%.2f px, region MAE %.2f.\n",
                changed, encoded_count, x_difference, y_difference, mean_error);
        g_assert_cmpint(ABS((int)encoded_count - (int)changed), <=, (int)changed / 4);
        g_assert_cmpfloat(x_difference, <, 3.5);
        g_assert_cmpfloat(y_difference, <, 2.0);
        g_assert_cmpfloat(mean_error, <, 4.0);
    }
    verify_hlg_layers(ffmpeg, files, srt, dir);
    verify_hlg_ramps(ffmpeg, hlg, dir);
    verify_hlg_geometry_limits(ffmpeg, sdr, dir);
    g_autoptr(ErProject) project = color_project(FALSE);
    place_color(project, invalid, 0, 0, 1);
    g_assert_null(er_media_new(project, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
    g_assert_true(g_file_set_contents(caption_out, "keep this output", -1, &error));
    g_assert_false(er_media_export_as(project, caption_out, ER_EXPORT_H264, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
    g_autofree char *protected = NULL;
    g_assert_true(g_file_get_contents(caption_out, &protected, NULL, &error));
    g_assert_cmpstr(protected, ==, "keep this output");
    const char *cleanup[] = {sdr, hlg, pq, prores, log, log2, invalid, srt, sdr_out, caption_out, hlg_out, raw};
    for (unsigned i = 0; i < G_N_ELEMENTS(cleanup); ++i)
        g_unlink(cleanup[i]);
}
#endif

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
    if ((argc == 3 || argc == 4) && g_str_equal(argv[2], "--timeline")) {
        const gboolean nvenc = argc == 4 && g_str_equal(argv[3], "--nvenc");
        g_assert_true(argc == 3 || nvenc);
        g_autoptr(GError) error = NULL;
        g_autofree char *directory = g_dir_make_tmp("editroom-timeline-color-XXXXXX", &error);
        g_assert_no_error(error);
        g_print("Color timeline fixtures: %s\n", directory);
        verify_color_timeline(argv[1], directory, nvenc);
        g_rmdir(directory);
        return 0;
    }
#endif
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
