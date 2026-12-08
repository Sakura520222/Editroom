#include "media.h"
#include "relink.h"
#include "track_edit.h"

#include <glib/gstdio.h>
#include <math.h>

static const char *ffmpeg;

static const ErAsset *offline_video(ErProject *project, const char *path)
{
    g_autoptr(JsonObject) extra = json_object_new();
    json_object_set_string_member(extra, "bookmark", "old-bookmark");
    json_object_set_string_member(extra, "playablePath", "/old/converted.mp4");
    json_object_set_string_member(extra, "relativePath", "old/素材.mp4");
    json_object_set_string_member(extra, "customField", "保留");
    ErAsset original = {
        .path = (char *)path, .name = "Original name", .kind = ER_MEDIA_VIDEO,
        .duration = 12, .fps = 30, .width = 1920, .height = 1080, .has_audio = TRUE,
        .relative_path = "old/素材.mp4", .extra = extra,
    };
    g_autoptr(GError) error = NULL;
    const ErAsset *asset = er_project_add_asset(project, &original, &error);
    g_assert_no_error(error);
    g_assert_nonnull(asset);
    return asset;
}

static const ErClip *place(ErProject *project, const ErAsset *asset, guint video_index,
                           gboolean audio, double time)
{
    const ErTrack *video_track = project->video_tracks->pdata[video_index];
    const ErTrack *audio_track = project->audio_tracks->pdata[0];
    g_autoptr(GError) error = NULL;
    const ErClip *clip = er_project_place(project, asset->id, video_track->id,
                                         audio ? audio_track->id : NULL, time, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    return clip;
}

static void test_fit_and_save(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-relink-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *old_path = g_build_filename(directory, "offline.mp4", NULL);
    g_autofree char *path = g_build_filename(directory, "重定位素材.mp4", NULL);
    g_autofree char *document = g_build_filename(directory, "timeline.room", NULL);
    g_assert_true(g_file_set_contents(path, "test", -1, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) project = er_project_new();
    const ErAsset *asset = offline_video(project, old_path);
    g_autofree char *id = g_strdup(asset->id);
    const ErClip *first = place(project, asset, 0, TRUE, 2);
    g_autofree char *first_id = g_strdup(first->id);
    const ErClip *unlinked = place(project, asset, 1, FALSE, 0);
    g_autofree char *unlinked_id = g_strdup(unlinked->id);
    g_assert_true(er_project_split(project, first_id, 7, &error));
    g_assert_true(er_project_split(project, unlinked_id, 3, &error));
    g_assert_true(er_project_set_fade(project, first_id, 3, 2, ER_FADE_EASE_IN, ER_FADE_EASE_OUT, &error));
    const ErTrack *audio = project->audio_tracks->pdata[0];
    g_assert_true(er_project_set_track_flag(project, audio->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) snapshot = er_project_copy(project);
    g_assert_cmpuint(project->clips->len, ==, 6);

    ErAsset replacement = {
        .path = path, .name = "Replacement file", .kind = ER_MEDIA_VIDEO,
        .duration = 7, .fps = 60, .width = 1280, .height = 720,
        .has_audio = TRUE, .audio_duration = 4,
    };
    g_assert_true(er_project_relink_asset(project, id, &replacement, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(asset->id, ==, id);
    g_assert_cmpstr(asset->name, ==, "Original name");
    g_assert_cmpstr(asset->path, ==, path);
    g_assert_cmpfloat(asset->duration, ==, 7);
    g_assert_cmpfloat(asset->fps, ==, 60);
    g_assert_cmpint(asset->width, ==, 1280);
    g_assert_cmpint(asset->height, ==, 720);
    g_assert_null(asset->relative_path);
    g_assert_false(json_object_has_member(asset->extra, "bookmark"));
    g_assert_false(json_object_has_member(asset->extra, "playablePath"));
    g_assert_cmpstr(json_object_get_string_member(asset->extra, "customField"), ==, "保留");
    g_assert_cmpuint(project->clips->len, ==, 4);
    first = er_project_clip(project, first_id);
    unlinked = er_project_clip(project, unlinked_id);
    g_assert_nonnull(first);
    g_assert_nonnull(unlinked);
    g_assert_cmpfloat(first->duration, ==, 4);
    g_assert_cmpfloat(unlinked->duration, ==, 3);
    guint linked_count = 0, independent_tails = 0;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (!clip->linked_id) {
            if (clip != unlinked) {
                g_assert_cmpfloat(clip->start, ==, 3);
                g_assert_cmpfloat(clip->source_start, ==, 3);
                g_assert_cmpfloat(clip->duration, ==, 4);
                independent_tails++;
            }
            continue;
        }
        g_assert_cmpstr(clip->linked_id, ==, first->linked_id);
        g_assert_cmpfloat(clip->start, ==, 2);
        g_assert_cmpfloat(clip->source_start, ==, 0);
        g_assert_cmpfloat(clip->duration, ==, 4);
        g_assert_cmpfloat(clip->fade_in, ==, clip == first ? 3 : 0);
        g_assert_cmpfloat(clip->fade_out, ==, clip == first ? 1 : 0);
        linked_count++;
    }
    g_assert_cmpuint(linked_count, ==, 2);
    g_assert_cmpuint(independent_tails, ==, 1);
    g_assert_cmpuint(snapshot->clips->len, ==, 6);
    const ErAsset *before = er_project_asset(snapshot, id);
    g_assert_cmpstr(before->path, ==, old_path);
    g_assert_true(json_object_has_member(before->extra, "bookmark"));
    g_assert_true(er_project_save(project, document, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) restored = er_project_load(document, &error);
    g_assert_no_error(error);
    g_assert_nonnull(restored);
    const ErAsset *saved = er_project_asset(restored, id);
    g_assert_nonnull(saved);
    g_assert_cmpstr(saved->relative_path, ==, "重定位素材.mp4");
    g_assert_cmpstr(json_object_get_string_member(saved->extra, "customField"), ==, "保留");
    g_assert_false(json_object_has_member(saved->extra, "playablePath"));
    g_assert_cmpuint(restored->clips->len, ==, 4);

    g_assert_cmpint(g_remove(document), ==, 0);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void test_incompatible_replacement(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-relink-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *old_path = g_build_filename(directory, "offline.mp4", NULL);
    g_autofree char *path = g_build_filename(directory, "replacement.mp4", NULL);
    g_assert_true(g_file_set_contents(path, "test", -1, &error));

    g_autoptr(ErProject) project = er_project_new();
    const ErAsset *asset = offline_video(project, old_path);
    const ErClip *clip = place(project, asset, 0, TRUE, 0);
    ErAsset replacement = { .path = path, .kind = ER_MEDIA_IMAGE, .width = 160, .height = 90 };
    g_assert_false(er_project_relink_asset(project, asset->id, &replacement, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);

    replacement.kind = ER_MEDIA_VIDEO;
    replacement.duration = 3;
    replacement.fps = 30;
    g_assert_false(er_project_relink_asset(project, asset->id, &replacement, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);

    replacement.has_audio = TRUE;
    replacement.path = old_path;
    g_assert_false(er_project_relink_asset(project, asset->id, &replacement, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    g_clear_error(&error);
    g_assert_cmpstr(asset->path, ==, old_path);
    g_assert_cmpfloat(asset->duration, ==, 12);
    g_assert_cmpstr(asset->relative_path, ==, "old/素材.mp4");
    g_assert_cmpuint(project->clips->len, ==, 2);
    g_assert_cmpfloat(clip->duration, ==, 12);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void test_probed_replacement(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-relink-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *old_path = g_build_filename(directory, "offline.mp4", NULL);
    g_autofree char *path = g_build_filename(directory, "实际替换.mp4", NULL);
    g_autofree char *output = g_build_filename(directory, "已替换.mp4", NULL);
    const char *const args[] = {
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
        "color=c=blue:s=160x90:r=30:d=2", "-f", "lavfi", "-i", "sine=frequency=880:sample_rate=48000:d=1",
        "-c:v", "mpeg4", "-q:v", "2", "-c:a", "aac", path, NULL,
    };
    int status;
    g_assert_true(g_spawn_sync(NULL, (char **)args, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, &error));
    g_assert_no_error(error);
    g_assert_true(g_spawn_check_wait_status(status, &error));
    g_assert_no_error(error);

    g_autoptr(ErAsset) replacement = er_media_probe(path, &error);
    g_assert_no_error(error);
    g_assert_nonnull(replacement);
    g_assert_cmpfloat_with_epsilon(replacement->duration, 2, 0.01);
    g_assert_cmpfloat_with_epsilon(replacement->audio_duration, 1, 0.01);
    g_autoptr(ErProject) project = er_project_new();
    project->width = 160;
    project->height = 90;
    const ErAsset *asset = offline_video(project, old_path);
    const ErClip *clip = place(project, asset, 0, TRUE, 0);
    g_assert_true(er_project_relink_asset(project, asset->id, replacement, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat_with_epsilon(clip->duration, 1, 0.01);
    g_assert_cmpfloat_with_epsilon(er_project_duration(project), 1, 0.01);

    g_autoptr(ErMedia) graph = er_media_new(project, &error);
    g_assert_no_error(error);
    g_assert_nonnull(graph);
    int width, height;
    g_autoptr(GBytes) frame = er_media_seek(graph, 0.5, 160, 90, &width, &height, &error);
    g_assert_no_error(error);
    g_assert_nonnull(frame);
    const guint8 *rgba = g_bytes_get_data(frame, NULL);
    const guint8 *pixel = rgba + 4 * ((height / 2) * width + width / 2);
    g_assert_cmpuint(pixel[0], <, 15);
    g_assert_cmpuint(pixel[2], >, 240);
    g_clear_pointer(&graph, er_media_free);
    g_assert_true(er_media_export(project, output, &error));
    g_assert_no_error(error);
    g_autoptr(ErAsset) exported = er_media_probe(output, &error);
    g_assert_no_error(error);
    g_assert_nonnull(exported);
    g_assert_true(exported->has_audio);
    g_assert_cmpfloat_with_epsilon(exported->duration, 1, 0.01);
    g_assert_cmpfloat_with_epsilon(exported->audio_duration, 1, 0.025);

    g_assert_cmpint(g_remove(output), ==, 0);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

int main(int argc, char **argv)
{
    if (argc == 3 && g_str_equal(argv[1], "--media")) {
        ffmpeg = argv[2];
        argc = 1;
        argv[1] = NULL;
    }
    g_test_init(&argc, &argv, NULL);
    if (ffmpeg) {
        g_test_add_func("/relink/media", test_probed_replacement);
    } else {
        g_test_add_func("/relink/fit-and-save", test_fit_and_save);
        g_test_add_func("/relink/rollback", test_incompatible_replacement);
    }
    return g_test_run();
}
