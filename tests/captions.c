#include "captions.h"
#include "clip_time.h"
#include "media.h"

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#define FPS 30
#define WIDTH 320
#define HEIGHT 180

static void run(char **args)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *messages = NULL;
    int status;
    g_assert_true(g_spawn_sync(NULL, args, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                               NULL, &messages, &status, &error));
    g_assert_no_error(error);
    if (!g_spawn_check_wait_status(status, &error))
        g_error("FFmpeg failed: %s\n%s", error->message, messages);
}

static guint bright_pixels(const guint8 *pixels, int width, int height, gboolean highlight)
{
    guint count = 0;
    for (int y = height * 7 / 10; y < height * 9 / 10; y++) {
        for (int x = 0; x < width; x++) {
            const guint8 *p = pixels + ((gsize)y * width + x) * 4;
            if (highlight ? p[0] > 180 && p[1] > 140 && p[2] < 140 :
                            p[0] > 180 && p[1] > 180 && p[2] > 180)
                count++;
        }
    }
    return count;
}

static guint seek_ink(ErMedia *media, double time, gboolean highlight)
{
    int width, height;
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) pixels = er_media_seek(media, time, WIDTH, HEIGHT, &width, &height, &error);
    g_assert_no_error(error);
    g_assert_nonnull(pixels);
    g_assert_cmpint(width, ==, WIDTH);
    g_assert_cmpint(height, ==, HEIGHT);
    return bright_pixels(g_bytes_get_data(pixels, NULL), width, height, highlight);
}

static guint snapshot_ink(const ErProject *project, double time)
{
    int width, height;
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) pixels = er_media_snapshot(project, time, &width, &height, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(pixels);
    g_assert_cmpint(width, ==, WIDTH);
    g_assert_cmpint(height, ==, HEIGHT);
    return bright_pixels(g_bytes_get_data(pixels, NULL), width, height, FALSE);
}

static const ErTimelineCaption *caption(const GPtrArray *layout, guint index)
{
    g_assert_cmpuint(index, <, layout->len);
    return layout->pdata[index];
}

static void check_export(ErProject *project, const char *ffmpeg, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *mp4 = g_build_filename(directory, "captioned.mp4", NULL);
    g_autofree char *rgba = g_build_filename(directory, "frames.rgba", NULL);
    g_autofree char *pcm = g_build_filename(directory, "audio.f32le", NULL);
    ErExportOptions options = {
        .format = ER_EXPORT_H264, .quality = ER_EXPORT_WEB, .include_audio = TRUE,
        .shape = ER_EXPORT_VERTICAL, .height = HEIGHT
    };
    g_assert_true(er_media_export_with_options(project, mp4, &options, NULL, &error));
    g_assert_no_error(error);
    g_autoptr(ErAsset) actual = er_media_probe(mp4, &error);
    g_assert_no_error(error);
    g_assert_nonnull(actual);
    g_assert_cmpint(actual->width, ==, HEIGHT);
    g_assert_cmpint(actual->height, ==, WIDTH);
    g_assert_true(actual->has_audio);
    g_assert_cmpfloat_with_epsilon(actual->duration, 3, 0.04);

    char *frames[] = {(char *)ffmpeg, "-v", "error", "-y", "-i", mp4, "-map", "0:v:0",
                      "-pix_fmt", "rgba", "-frames:v", "40", "-threads", "1", "-f", "rawvideo", rgba, NULL};
    run(frames);
    char *audio[] = {(char *)ffmpeg, "-v", "error", "-y", "-i", mp4, "-map", "0:a:0",
                     "-ac", "1", "-ar", "48000", "-f", "f32le", pcm, NULL};
    run(audio);
    g_autofree char *pixels = NULL;
    gsize length;
    g_assert_true(g_file_get_contents(rgba, &pixels, &length, &error));
    g_assert_no_error(error);
    const gsize frame_bytes = (gsize)WIDTH * HEIGHT * 4;
    const guint8 *video = (const guint8 *)pixels;
    g_assert_cmpuint(length, >=, frame_bytes * 40);
    g_assert_cmpuint(bright_pixels(video + frame_bytes * 8, HEIGHT, WIDTH, FALSE), ==, 0);
    g_assert_cmpuint(bright_pixels(video + frame_bytes * 21, HEIGHT, WIDTH, FALSE), >, 20);
    g_assert_cmpuint(bright_pixels(video + frame_bytes * 39, HEIGHT, WIDTH, FALSE), ==, 0);

    g_autofree char *samples = NULL;
    g_assert_true(g_file_get_contents(pcm, &samples, &length, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat_with_epsilon((double)length / sizeof(float) / 48000, 3, 0.06);
    for (guint window = 0; window < 2; window++) {
        double power = 0;
        for (guint i = 0; i < 4800; i++) {
            float sample;
            memcpy(&sample, samples + (window * 36000 + i) * sizeof(sample), sizeof(sample));
            power += sample * sample;
        }
        g_assert_cmpfloat(power / 4800, >, 0.0001);
    }
    g_assert_cmpint(g_remove(mp4), ==, 0);
    g_assert_cmpint(g_remove(rgba), ==, 0);
    g_assert_cmpint(g_remove(pcm), ==, 0);
}

static void check_block_edits(const ErProject *original, const char *room)
{
    g_autoptr(ErProject) project = er_project_copy(original);
    g_autoptr(GError) error = NULL;
    g_autoptr(GPtrArray) before = er_project_caption_edit_layout(project);
    const ErTimelineCaption *block = caption(before, 0);
    g_assert_cmpuint(block->source_starts->len, ==, 2);
    g_assert_true(er_project_set_caption_block_text(project, block, "Hello\xe3\x80\x80world", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) replaced = er_project_caption_layout(project);
    g_assert_cmpstr(caption(replaced, 0)->text, ==, "Hello world");
    g_assert_cmpfloat_with_epsilon(caption(replaced, 0)->start, block->start, 1e-6);
    g_assert_cmpfloat_with_epsilon(caption(replaced, 0)->end, block->end, 1e-6);
    g_assert_true(er_project_set_caption_block_text(project, caption(replaced, 0), "Greetings", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) merged = er_project_caption_layout(project);
    const ErTimelineCaption *joined = caption(merged, 0);
    g_assert_cmpstr(joined->text, ==, "Greetings");
    g_assert_cmpuint(joined->source_starts->len, ==, 2);
    g_assert_cmpuint(joined->word_spans->len, ==, 1);
    g_assert_cmpfloat_with_epsilon(joined->start, block->start, 1e-6);
    g_assert_cmpfloat_with_epsilon(joined->end, block->end, 1e-6);
    g_assert_true(er_project_save(project, room, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    g_assert_no_error(error);
    g_autoptr(GPtrArray) saved = er_project_caption_edit_layout(reopened);
    g_assert_cmpstr(caption(saved, 0)->text, ==, "Greetings");
    g_assert_cmpuint(caption(saved, 0)->source_starts->len, ==, 2);
    g_assert_true(er_project_set_caption_block_text(reopened, caption(saved, 0), "Back again", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) restored = er_project_caption_layout(reopened);
    g_assert_cmpstr(caption(restored, 0)->text, ==, "Back again");
    g_assert_cmpuint(caption(restored, 0)->word_spans->len, ==, 2);
    for (guint i = 0; i < 2; i++) {
        ErCaptionWordSpan a = g_array_index(block->word_spans, ErCaptionWordSpan, i);
        ErCaptionWordSpan b = g_array_index(caption(restored, 0)->word_spans, ErCaptionWordSpan, i);
        g_assert_cmpfloat_with_epsilon(a.start, b.start, 1e-6);
        g_assert_cmpfloat_with_epsilon(a.end, b.end, 1e-6);
    }
    // Invalid captured sources must fail before any word is changed.
    g_autoptr(GArray) invalid = g_array_new(FALSE, FALSE, sizeof(double));
    double first = g_array_index(block->source_starts, double, 0), missing = 99;
    g_array_append_val(invalid, first);
    g_array_append_val(invalid, missing);
    ErTimelineCaption bad = *block;
    bad.source_starts = invalid;
    g_assert_false(er_project_set_caption_block_text(reopened, &bad, "Wrong words", &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_autoptr(GPtrArray) unchanged = er_project_caption_layout(reopened);
    g_assert_cmpstr(caption(unchanged, 0)->text, ==, "Back again");
    ErCaptionStyle style;
    er_project_get_caption_style(reopened, &style);
    style.hidden = TRUE;
    g_assert_true(er_project_set_caption_style(reopened, &style, &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) hidden = er_project_caption_layout(reopened);
    g_assert_cmpuint(hidden->len, ==, 0);
    g_autoptr(GPtrArray) editable = er_project_caption_edit_layout(reopened);
    g_assert_cmpuint(editable->len, ==, 1);
    g_assert_true(er_project_set_caption_block_text(reopened, caption(editable, 0), " \t\xe3\x80\x80\n", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) deleted = er_project_caption_edit_layout(reopened);
    g_assert_cmpuint(deleted->len, ==, 0);
    // Captured layouts own their data and remain valid for a whole batch.
    g_assert_true(er_project_set_caption_block_text(reopened, caption(editable, 0), "One two three", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) expanded = er_project_caption_edit_layout(reopened);
    g_assert_cmpstr(caption(expanded, 0)->text, ==, "One two three");
    g_assert_cmpuint(caption(expanded, 0)->source_starts->len, ==, 2);
    g_assert_cmpuint(caption(expanded, 0)->word_spans->len, ==, 3);
    g_assert_true(er_project_set_caption_block_text(reopened, caption(expanded, 0), "One. Two three", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) regrouped = er_project_caption_edit_layout(reopened);
    g_assert_cmpuint(regrouped->len, ==, 2);
    // Even if punctuation splits one replacement into multiple phrases, each
    // phrase retains the entire original coverage, just like Swift's covers.
    for (guint i = 0; i < regrouped->len; i++)
        g_assert_cmpuint(caption(regrouped, i)->source_starts->len, ==, 2);
    g_assert_true(er_project_set_caption_block_text(reopened, caption(regrouped, 1), "Back again", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) recovered = er_project_caption_edit_layout(reopened);
    g_assert_cmpuint(recovered->len, ==, 1);
    g_assert_cmpstr(caption(recovered, 0)->text, ==, "Back again");
}

int main(int argc, char **argv)
{
    g_assert_cmpint(argc, ==, 2);
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-caption-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(directory);

    g_autofree char *movie = g_build_filename(directory, "tone.mp4", NULL);
    g_autofree char *srt = g_build_filename(directory, "脚本.srt", NULL);
    g_autofree char *words = g_build_filename(directory, "词.json", NULL);
    g_autofree char *room = g_build_filename(directory, "带字幕.room", NULL);
    char *generate[] = {argv[1], "-v", "error", "-y", "-f", "lavfi", "-i",
                        "color=black:s=320x180:r=30:d=3", "-f", "lavfi", "-i", "sine=frequency=440:duration=3",
                        "-shortest", "-threads", "1", "-c:v", "mpeg4", "-c:a", "aac", movie, NULL};
    run(generate);
    g_assert_true(g_file_set_contents(srt, "\xef\xbb\xbf" "1\r\n00:00:00,500 --> 00:00:01,200\r\n"
                                          "Hello 世界\r\n\r\n2\r\n00:00:01,650 --> 00:00:02,350\r\n"
                                          "Another line\r\n", -1, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(words, "{\"language\":\"en\",\"words\":["
                                           "{\"start\":0.5,\"end\":0.67,\"text\":\"Good\"},"
                                           "{\"start\":0.67,\"end\":0.9,\"text\":\"morning\"}]}",
                                      -1, &error));
    g_assert_no_error(error);
    g_autoptr(ErAsset) source = er_media_probe(movie, &error);
    g_assert_no_error(error);
    g_assert_nonnull(source);
    g_autoptr(ErProject) project = er_project_new();
    project->width = WIDTH;
    project->height = HEIGHT;
    const ErAsset *asset = er_project_add_asset(project, source, &error);
    g_assert_no_error(error);
    g_assert_nonnull(asset);
    const ErTrack *picture = project->video_tracks->pdata[0];
    const ErTrack *sound = project->audio_tracks->pdata[0];
    const ErClip *clip = er_project_place(project, asset->id, picture->id, sound->id, 0, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    g_autofree char *clip_id = g_strdup(clip->id);
    g_assert_true(er_project_import_srt(project, clip_id, srt, &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) layout = er_project_caption_layout(project);
    g_assert_cmpuint(layout->len, ==, 2);
    g_assert_cmpstr(caption(layout, 0)->text, ==, "Hello 世界");
    g_assert_cmpuint(caption(layout, 0)->word_spans->len, ==, 0);
    g_assert_true(er_project_save(project, room, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) loaded = er_project_load(room, &error);
    g_assert_no_error(error);
    g_assert_nonnull(loaded);
    g_autoptr(ErMedia) preview = er_media_new(loaded, &error);
    g_assert_no_error(error);
    g_assert_nonnull(preview);
    g_assert_cmpuint(seek_ink(preview, 0.3, FALSE), ==, 0);
    g_assert_cmpuint(seek_ink(preview, 0.7, FALSE), >, 20);
    g_assert_cmpuint(seek_ink(preview, 1.3, FALSE), ==, 0);
    g_assert_cmpuint(seek_ink(preview, 1.85, FALSE), >, 20);
    g_assert_cmpuint(snapshot_ink(loaded, 0.7), >, 20);
    g_assert_cmpuint(snapshot_ink(loaded, 1.3), ==, 0);
    check_export(loaded, argv[1], directory);
    g_autoptr(ErProject) srt_edited = er_project_copy(loaded);
    g_assert_false(er_project_set_caption_block_text(srt_edited, caption(layout, 0), "Hello 世界", &error));
    g_assert_no_error(error);
    g_assert_true(er_project_set_caption_block_text(srt_edited, caption(layout, 0), "SRT changed", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) srt_layout = er_project_caption_layout(srt_edited);
    g_assert_cmpstr(caption(srt_layout, 0)->text, ==, "SRT changed");
    g_assert_cmpstr(caption(layout, 0)->text, ==, "Hello 世界");

    g_autoptr(ErProject) split = er_project_copy(loaded);
    g_assert_true(er_project_split(split, clip_id, 0.8, &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) split_layout = er_project_caption_layout(split);
    g_assert_cmpuint(split_layout->len, ==, 3);
    g_assert_cmpfloat_with_epsilon(caption(split_layout, 0)->end, 0.8, 1e-6);
    g_assert_cmpfloat_with_epsilon(caption(split_layout, 1)->start, 0.8, 1e-6);
    g_assert_cmpfloat_with_epsilon(caption(split_layout, 1)->end, 1.2, 1e-6);

    g_autoptr(ErProject) faster = er_project_copy(loaded);
    g_assert_true(er_project_set_speed(faster, clip_id, 2, &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) faster_layout = er_project_caption_layout(faster);
    g_assert_cmpfloat_with_epsilon(caption(faster_layout, 0)->start, 0.25, 1e-6);
    g_assert_cmpfloat_with_epsilon(caption(faster_layout, 0)->end, 0.6, 1e-6);
    g_autoptr(ErMedia) retimed_preview = er_media_new(faster, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(seek_ink(retimed_preview, 0.15, FALSE), ==, 0);
    g_assert_cmpuint(seek_ink(retimed_preview, 0.4, FALSE), >, 20);
    g_assert_cmpuint(snapshot_ink(faster, 0.4), >, 20);

    g_assert_true(er_project_import_caption_words(project, clip_id, words, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_set_caption_cue_text(project, asset->id, 0.67, "day", &error));
    g_assert_no_error(error);
    g_autoptr(GPtrArray) speech = er_project_caption_layout(project);
    g_assert_cmpstr(caption(speech, 0)->text, ==, "Good day");
    g_assert_cmpuint(caption(speech, 0)->word_spans->len, ==, 2);
    g_autoptr(ErMedia) highlighted = er_media_new(project, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(seek_ink(highlighted, 0.57, TRUE), >, 2);
    g_assert_true(er_project_save(project, room, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) fixed = er_project_load(room, &error);
    g_assert_no_error(error);
    g_assert_nonnull(fixed);
    g_autoptr(GPtrArray) fixed_layout = er_project_caption_layout(fixed);
    g_assert_cmpstr(caption(fixed_layout, 0)->text, ==, "Good day");
    check_block_edits(fixed, room);

    g_clear_pointer(&preview, er_media_free);
    g_clear_pointer(&retimed_preview, er_media_free);
    g_clear_pointer(&highlighted, er_media_free);
    g_assert_cmpint(g_remove(movie), ==, 0);
    g_assert_cmpint(g_remove(srt), ==, 0);
    g_assert_cmpint(g_remove(words), ==, 0);
    g_assert_cmpint(g_remove(room), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
    g_print("Source subtitle timing, edits, portrait export and audio passed.\n");
    return 0;
}
