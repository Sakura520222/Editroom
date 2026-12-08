#include "clipboard.h"
#include "captions.h"
#include "track_edit.h"

#include <gio/gio.h>
#include <glib/gstdio.h>

static const ErAsset *add_asset(ErProject *project, const char *path, const char *id, double duration)
{
    ErAsset metadata = { .path = (char *)path, .id = (char *)id, .kind = ER_MEDIA_VIDEO,
                         .width = 160, .height = 90, .fps = 30, .duration = duration, .has_audio = TRUE };
    g_autoptr(GError) error = NULL;
    const ErAsset *asset = er_project_add_asset(project, &metadata, &error);
    g_assert_no_error(error);
    g_assert_nonnull(asset);
    return asset;
}

static const ErClip *place(ErProject *project, const ErAsset *asset, guint video_index,
                            gboolean link_audio, double time)
{
    const ErTrack *video = project->video_tracks->pdata[video_index];
    const ErTrack *audio = link_audio ? project->audio_tracks->pdata[0] : NULL;
    g_autoptr(GError) error = NULL;
    const ErClip *clip = er_project_place(project, asset->id, video->id, audio ? audio->id : NULL, time, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    return clip;
}

static void test_copy_overwrite(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErAsset *short_source = add_asset(project, "short.mp4", NULL, 1);
    const ErAsset *long_source = add_asset(project, "long.mp4", NULL, 5);
    const ErClip *picked = place(project, short_source, 0, TRUE, 0.5);
    g_assert_true(er_project_set_fade(project, picked->id, 0.2, 0.3, ER_FADE_EASE_IN, ER_FADE_SMOOTH, &error));
    const char *ids[] = { picked->id };
    g_autoptr(ErClipboard) clipboard = er_clipboard_copy(project, ids, G_N_ELEMENTS(ids));
    g_assert_nonnull(clipboard);
    const ErClip *covered = place(project, long_source, 0, TRUE, 2);
    g_autofree char *covered_id = g_strdup(covered->id);
    g_assert_true(er_project_reorder_track(project, picked->track_id, 1, &error));
    double end = 0;
    g_autoptr(GPtrArray) pasted = er_clipboard_paste(clipboard, project, TRUE, 3.25, &end, &error);
    g_assert_no_error(error);
    g_assert_nonnull(pasted);
    g_assert_cmpuint(pasted->len, ==, 2);
    g_assert_cmpuint(project->clips->len, ==, 8);
    g_assert_cmpuint(project->video_tracks->len, ==, 2);
    g_assert_cmpfloat(end, ==, 4.25);
    const ErClip *copy = er_project_clip(project, pasted->pdata[0]);
    const ErClip *sound = er_project_clip(project, pasted->pdata[1]);
    g_assert_cmpstr(copy->id, !=, picked->id);
    g_assert_cmpstr(copy->track_id, ==, picked->track_id);
    g_assert_cmpstr(copy->asset_id, ==, picked->asset_id);
    g_assert_cmpstr(copy->linked_id, ==, sound->linked_id);
    g_assert_cmpstr(copy->linked_id, !=, picked->linked_id);
    g_assert_cmpfloat(copy->start, ==, sound->start);
    g_assert_cmpfloat(copy->start, ==, 3.25);
    g_assert_cmpfloat(copy->fade_in, ==, picked->fade_in);
    g_assert_cmpint(copy->fade_out_curve, ==, ER_FADE_SMOOTH);
    const ErClip *left = er_project_clip(project, covered_id);
    g_assert_cmpfloat(left->duration, ==, 1.25);
    const ErClip *right = NULL;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (g_str_equal(clip->track_id, picked->track_id) && clip->start == 4.25)
            right = clip;
    }
    g_assert_nonnull(right);
    g_assert_cmpfloat(right->source_start, ==, 2.25);
}

static void test_cut_locked(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErAsset *source = add_asset(project, "paired.mp4", NULL, 4);
    const ErClip *picked = place(project, source, 0, TRUE, 1);
    const ErTrack *audio = project->audio_tracks->pdata[0];
    const ErTrack *video = project->video_tracks->pdata[1];
    g_autofree char *id = g_ascii_strup(picked->id, -1);
    g_assert_true(er_project_set_track_flag(project, audio->id, ER_TRACK_LOCKED, TRUE, &error));
    const char *ids[] = { id, id, "missing-id" };
    g_autoptr(ErClipboard) clipboard = er_clipboard_cut(project, ids, G_N_ELEMENTS(ids));
    g_assert_nonnull(clipboard);
    g_assert_cmpuint(project->clips->len, ==, 1);
    const ErClip *locked_clip = project->clips->pdata[0];
    g_assert_null(er_clipboard_copy(project, (const char *const *)&locked_clip->id, 1));
    const ErTrack *original = project->video_tracks->pdata[0];
    g_assert_true(er_project_set_track_flag(project, original->id, ER_TRACK_LOCKED, TRUE, &error));
    g_autoptr(GPtrArray) pasted = er_clipboard_paste(clipboard, project, TRUE, 0, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(pasted->len, ==, 1);
    const ErClip *copy = er_project_clip(project, pasted->pdata[0]);
    g_assert_cmpstr(copy->track_id, ==, video->id);
    g_assert_cmpuint(project->clips->len, ==, 2);
    g_assert_cmpstr(locked_clip->track_id, ==, audio->id);
    g_assert_cmpfloat(locked_clip->start, ==, 1);
}

static void test_cross_project(void)
{
    g_autoptr(ErProject) origin = er_project_new();
    g_autoptr(ErProject) destination = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErAsset *red = add_asset(origin, "red.mp4", NULL, 2);
    const ErAsset *blue = add_asset(origin, "blue.mp4", NULL, 3);
    const ErAsset *imported = add_asset(destination, "red.mp4", NULL, 2);
    g_assert_cmpstr(imported->id, !=, red->id);
    const ErClip *one = place(origin, red, 0, TRUE, 3);
    const ErClip *two = place(origin, blue, 1, FALSE, 3.5);
    g_assert_true(er_project_trim(origin, two->id, 4, 5.5, &error));
    const char *selection[] = { one->id, two->id };
    g_autoptr(ErClipboard) clipboard = er_clipboard_copy(origin, selection, G_N_ELEMENTS(selection));
    g_clear_pointer(&origin, er_project_free);
    g_assert_nonnull(clipboard);

    const ErTrack *v1 = destination->video_tracks->pdata[0];
    const ErTrack *v2 = destination->video_tracks->pdata[1];
    g_assert_true(er_project_set_track_flag(destination, v1->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_true(er_project_set_track_flag(destination, v2->id, ER_TRACK_LOCKED, TRUE, &error));
    double end;
    g_autoptr(GPtrArray) pasted = er_clipboard_paste(clipboard, destination, FALSE, 0.5, &end, &error);
    g_assert_no_error(error);
    g_assert_nonnull(pasted);
    g_assert_cmpuint(pasted->len, ==, 3);
    g_assert_cmpuint(destination->video_tracks->len, ==, 4);
    g_assert_cmpuint(destination->audio_tracks->len, ==, 2);
    g_assert_cmpuint(destination->assets->len, ==, 2);
    g_assert_cmpfloat(end, ==, 3.0);
    const ErClip *first = er_project_clip(destination, pasted->pdata[0]);
    const ErClip *second = er_project_clip(destination, pasted->pdata[1]);
    const ErClip *sound = er_project_clip(destination, pasted->pdata[2]);
    const ErTrack *new_v1 = destination->video_tracks->pdata[2];
    const ErTrack *new_v2 = destination->video_tracks->pdata[3];
    const ErTrack *same_audio_index = destination->audio_tracks->pdata[0];
    g_assert_cmpstr(first->track_id, ==, new_v1->id);
    g_assert_cmpstr(second->track_id, ==, new_v2->id);
    g_assert_cmpstr(first->asset_id, ==, imported->id);
    g_assert_cmpstr(first->linked_id, ==, sound->linked_id);
    g_assert_cmpstr(sound->track_id, ==, same_audio_index->id);
    g_assert_cmpfloat(first->start, ==, 0.5);
    g_assert_cmpfloat(second->start, ==, 1.5);
    g_assert_cmpfloat(second->source_start, ==, 0.5);
}

static void test_paste_rolls_back(void)
{
    g_autoptr(ErProject) origin = er_project_new();
    g_autoptr(ErProject) destination = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErAsset *one = add_asset(origin, "collected.mp4", NULL, 2);
    const ErAsset *two = add_asset(origin, "alias-long.mp4", NULL, 3);
    const ErAsset *changed = add_asset(destination, "alias-short.mp4", two->id, 0.75);
    const ErClip *first = place(origin, one, 0, FALSE, 0);
    const ErClip *second = place(origin, two, 0, FALSE, 2);
    const ErClip *existing = place(destination, changed, 0, FALSE, 0);
    const char *selection[] = { first->id, second->id };
    g_autoptr(ErClipboard) clipboard = er_clipboard_copy(origin, selection, G_N_ELEMENTS(selection));
    g_assert_nonnull(clipboard);
    g_assert_null(er_clipboard_paste(clipboard, destination, FALSE, 0, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_assert_cmpuint(destination->assets->len, ==, 1);
    g_assert_cmpuint(destination->clips->len, ==, 1);
    g_assert_true(destination->clips->pdata[0] == existing);
    g_assert_cmpuint(destination->video_tracks->len, ==, 2);
}

static void test_generated_cut_and_paste(void)
{
    g_autoptr(ErProject) source = er_project_new();
    g_autoptr(ErProject) destination = er_project_new();
    g_autoptr(GError) error = NULL;
    ErTextStyle style = *er_text_style_default();
    style.string = "素材无关的标题";
    style.outline.present = TRUE;
    style.outline.on = TRUE;
    style.outline.width = 8;
    const ErClip *title = er_project_add_text(source, 0, 2, &style, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(title);
    const ErClip *solid = er_project_add_solid(source, 2, 1, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(solid);
    const char *selection[] = { title->id, solid->id };
    g_autoptr(ErClipboard) clipboard = er_clipboard_cut(source, selection, G_N_ELEMENTS(selection));
    g_assert_nonnull(clipboard);
    g_assert_cmpuint(source->clips->len, ==, 0);
    double end = 0;
    g_autoptr(GPtrArray) ids = er_clipboard_paste(clipboard, destination, FALSE, 4, &end, &error);
    g_assert_no_error(error);
    g_assert_nonnull(ids);
    g_assert_cmpuint(ids->len, ==, 2);
    g_assert_cmpuint(destination->assets->len, ==, 0);
    g_assert_cmpfloat(end, ==, 7);
    const ErClip *pasted_title = destination->clips->pdata[0];
    g_assert_cmpint(pasted_title->kind, ==, ER_CLIP_TEXT);
    g_assert_cmpstr(pasted_title->text.string, ==, style.string);
    g_assert_cmpfloat(pasted_title->text.outline.width, ==, 8);
    g_assert_cmpfloat(pasted_title->start, ==, 4);
    const ErClip *pasted_solid = destination->clips->pdata[1];
    g_assert_cmpint(pasted_solid->kind, ==, ER_CLIP_SOLID);
    g_assert_cmpfloat(pasted_solid->start, ==, 6);
}

static void test_caption_remap(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-clip-caption-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *words = g_build_filename(directory, "words.json", NULL);
    g_autofree char *path = g_build_filename(directory, "source.mp4", NULL);
    g_assert_true(g_file_set_contents(words, "{\"words\":[{\"start\":0.4,\"end\":0.8,\"text\":\"Original\"}]}",
                                      -1, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) origin = er_project_new();
    const ErAsset *source = add_asset(origin, path, "e0ca760e-ae26-4067-b7aa-e261c2eb4519", 3);
    const ErClip *clip = place(origin, source, 0, TRUE, 0);
    g_assert_true(er_project_import_caption_words(origin, clip->id, words, &error));
    g_assert_no_error(error);
    ErCaptionStyle style;
    g_assert_true(er_project_get_caption_style(origin, &style));
    style.size = 84;
    g_assert_true(er_project_set_caption_style(origin, &style, &error));
    g_assert_true(er_project_set_caption_cue_text(origin, source->id, 0.4, "Copied correction", &error));
    const char *selection[] = {clip->id};
    g_autoptr(ErClipboard) clipboard = er_clipboard_copy(origin, selection, 1);
    g_assert_nonnull(clipboard);
    g_assert_true(er_project_set_caption_cue_text(origin, source->id, 0.4, "Later change", &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) target = er_project_new();
    const ErAsset *same_path = add_asset(target, path, "743a4a84-4dee-4ee5-ba73-83b7e50e3730", 3);
    g_autoptr(GPtrArray) pasted = er_clipboard_paste(clipboard, target, FALSE, 1, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(pasted);
    g_assert_cmpuint(target->assets->len, ==, 1);
    const GPtrArray *cues = er_project_caption_cues(target, same_path->id);
    g_assert_nonnull(cues);
    g_assert_null(er_project_caption_cues(target, source->id));
    g_assert_cmpstr(er_project_caption_cue_text(target, same_path->id, cues->pdata[0]), ==, "Copied correction");
    g_assert_true(er_project_get_caption_style(target, &style));
    g_assert_cmpfloat(style.size, ==, 84);
    g_autoptr(GPtrArray) layout = er_project_caption_layout(target);
    g_assert_cmpuint(layout->len, ==, 1);
    const ErTimelineCaption *caption = layout->pdata[0];
    g_assert_cmpfloat_with_epsilon(caption->start, 1.4, 1e-6);

    g_autoptr(ErProject) occupied = er_project_new();
    const ErAsset *existing = add_asset(occupied, path, "94b87dbd-03b6-47b2-9499-5fb1dfc80cf5", 3);
    const ErClip *existing_clip = place(occupied, existing, 0, TRUE, 0);
    g_assert_true(er_project_import_caption_words(occupied, existing_clip->id, words, &error));
    g_autoptr(GPtrArray) overlapping = er_clipboard_paste(clipboard, occupied, FALSE, 3, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(overlapping);
    cues = er_project_caption_cues(occupied, existing->id);
    g_assert_nonnull(cues);
    g_assert_cmpstr(er_project_caption_cue_text(occupied, existing->id, cues->pdata[0]), ==, "Original");
    g_assert_true(er_project_get_caption_style(occupied, &style));
    g_assert_cmpfloat(style.size, ==, 64);
    g_assert_cmpint(g_remove(words), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/clipboard/generated-cut-and-paste", test_generated_cut_and_paste);
    g_test_add_func("/clipboard/caption-asset-remap", test_caption_remap);
    g_test_add_func("/clipboard/copy-overwrite", test_copy_overwrite);
    g_test_add_func("/clipboard/cut-locked", test_cut_locked);
    g_test_add_func("/clipboard/cross-project", test_cross_project);
    g_test_add_func("/clipboard/rollback", test_paste_rolls_back);
    return g_test_run();
}
