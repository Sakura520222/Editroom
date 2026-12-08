#include "media_library.h"
#include "track_edit.h"

#include <gio/gio.h>
#include <glib/gstdio.h>

static const ErAsset *add_video(ErProject *project, char *path)
{
    ErAsset input = {
        .path = path, .kind = ER_MEDIA_VIDEO, .width = 160, .height = 90,
        .duration = 3, .fps = 30, .has_audio = TRUE,
    };
    g_autoptr(GError) error = NULL;
    const ErAsset *asset = er_project_add_asset(project, &input, &error);
    g_assert_no_error(error);
    g_assert_nonnull(asset);
    return asset;
}

static void write_fixture(const char *filename, JsonNode *document)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, document);
    g_assert_true(json_generator_to_file(generator, filename, &error));
    g_assert_no_error(error);
}

static void test_remove_and_reveal(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-library-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "媒体.mp4", NULL);
    g_autofree char *other_path = g_build_filename(dir, "other.mp4", NULL);
    g_assert_true(g_file_set_contents(path, "on disk", -1, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) project = er_project_new();
    const ErAsset *asset = add_video(project, path);
    const ErAsset *other = add_video(project, other_path);
    g_autofree char *asset_id = g_ascii_strup(asset->id, -1);
    const ErTrack *v1 = project->video_tracks->pdata[0], *v2 = project->video_tracks->pdata[1];
    const ErTrack *a1 = project->audio_tracks->pdata[0];

    g_assert_cmpuint(er_project_asset_clip_count(project, asset_id), ==, 0);
    const ErClip *selected = er_project_place(project, asset->id, v1->id, a1->id, 0, &error);
    g_assert_no_error(error);
    g_assert_nonnull(selected);
    g_autofree char *clip_id = g_strdup(selected->id);
    g_assert_true(er_project_split(project, clip_id, 1, &error));
    g_assert_no_error(error);
    const ErClip *stays = er_project_place(project, other->id, v2->id, NULL, 0, &error);
    g_assert_no_error(error);
    g_assert_nonnull(stays);

    g_assert_cmpuint(er_project_asset_clip_count(project, asset_id), ==, 2);
    g_assert_true(er_project_asset_for_clip(project, clip_id) == asset);
    g_assert_true(er_project_asset_for_clip(project, stays->id) == other);
    g_assert_null(er_project_asset_for_clip(project, "missing"));
    g_assert_true(er_project_set_track_flag(project, a1->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) before = er_project_copy(project);
    g_assert_true(er_project_remove_asset(project, asset_id, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(project->assets->len, ==, 1);
    g_assert_cmpuint(project->clips->len, ==, 1);
    g_assert_null(er_project_asset_for_clip(project, clip_id));
    g_assert_true(er_project_asset_for_clip(project, stays->id) == other);
    g_assert_nonnull(er_project_asset_for_clip(before, clip_id));
    g_assert_cmpuint(before->clips->len, ==, 5);
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(contents, ==, "on disk");

    g_assert_false(er_project_remove_asset(project, asset_id, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    g_assert_cmpuint(project->clips->len, ==, 1);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void write_legacy_folder_fields(const char *filename, const char *first_id)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(JsonParser) parser = json_parser_new();
    g_assert_true(json_parser_load_from_file(parser, filename, &error));
    g_assert_no_error(error);
    JsonNode *document = json_parser_get_root(parser);
    JsonObject *project = json_object_get_object_member(json_node_get_object(document), "project");
    JsonArray *assets = json_object_get_array_member(project, "assets");
    JsonObject *first = json_array_get_object_element(assets, 0);
    JsonObject *second = json_array_get_object_element(assets, 1);
    JsonArray *folders = json_array_new();
    JsonObject *folder = json_object_new();
    JsonArray *hidden = json_array_new();
    JsonArray *history = json_array_new();
    JsonObject *entry = json_object_new();
    JsonArray *fixes = json_array_new();
    JsonArray *corrections = json_array_new();
    JsonObject *correction = json_object_new();

    json_object_set_string_member(folder, "id", "89E8089B-C1B6-4BC4-B97B-951F18039658");
    json_object_set_string_member(folder, "path", "/Users/editor/old/素材");
    json_object_set_string_member(folder, "relativePath", "素材");
    json_object_set_string_member(folder, "bookmark", "AQID");
    json_array_add_object_element(folders, folder);
    json_object_set_array_member(project, "folders", folders);
    json_array_add_string_element(hidden, "/Users/editor/old/素材/excluded.mp4");
    json_object_set_array_member(project, "hiddenMedia", hidden);
    json_object_set_string_member(first, "path", "/Users/editor/old/素材/first.mp4");
    json_object_remove_member(first, "relativePath");
    json_object_set_string_member(first, "playablePath", "/Users/editor/cache/first.mov");
    json_object_set_string_member(second, "path", "/Users/editor/old/素材/second.mp4");
    json_object_remove_member(second, "relativePath");

    json_object_set_string_member(entry, "text", "剪去空隙");
    json_object_set_string_member(entry, "tab", "local");
    json_object_set_double_member(entry, "date", 301237.25);
    json_array_add_object_element(history, entry);
    json_object_set_array_member(project, "magicHistory", history);
    json_object_set_double_member(correction, "start", 1.25);
    json_object_set_string_member(correction, "text", "合并");
    json_object_set_boolean_member(correction, "merged", TRUE);
    json_array_add_object_element(corrections, correction);
    json_array_add_string_element(fixes, first_id);
    json_array_add_array_element(fixes, corrections);
    json_object_set_array_member(project, "captionFixes", fixes);
    json_object_set_string_member(project, "exportName", "以前导出的文件");
    json_object_set_string_member(project, "exportDir", "/Users/editor/export");

    write_fixture(filename, document);
}

static void test_folder_removal_round_trip(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-library-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *root = g_build_filename(dir, "素材", NULL);
    g_autofree char *first_path = g_build_filename(root, "first.mp4", NULL);
    g_autofree char *missing_path = g_build_filename(root, "second.mp4", NULL);
    g_autofree char *hidden_path = g_build_filename(root, "excluded.mp4", NULL);
    g_autofree char *neighbor = g_build_filename(dir, "素材-backup", "outside.mp4", NULL);
    g_autofree char *document = g_build_filename(dir, "library.cutplay", NULL);
    g_autofree char *subdir = g_build_filename(dir, "另存工程", NULL);
    g_autofree char *saved = g_build_filename(subdir, "library.room", NULL);
    g_assert_cmpint(g_mkdir(root, 0700), ==, 0);
    g_assert_cmpint(g_mkdir(subdir, 0700), ==, 0);
    g_assert_true(g_file_set_contents(first_path, "original", -1, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) seed = er_project_new();
    const ErAsset *first = add_video(seed, first_path);
    const ErAsset *second = add_video(seed, missing_path);
    const ErAsset *outside = add_video(seed, neighbor);
    g_assert_true(er_project_save(seed, document, &error));
    g_assert_no_error(error);
    write_legacy_folder_fields(document, first->id);

    g_autoptr(ErProject) project = er_project_load(document, &error);
    g_assert_no_error(error);
    g_assert_nonnull(project);
    g_assert_cmpstr(er_project_asset(project, first->id)->path, ==, first_path);
    g_assert_cmpstr(er_project_asset(project, second->id)->path, ==, missing_path);
    const ErMediaFolder *folder = er_project_linked_folder(project, first_path);
    g_assert_nonnull(folder);
    g_assert_cmpstr(folder->path, ==, root);
    g_assert_null(er_project_linked_folder(project, neighbor));
    g_assert_true(er_project_path_hidden(project, hidden_path));
    g_assert_cmpstr(project->export_name, ==, "以前导出的文件");
    g_assert_cmpstr(project->export_dir, ==, "/Users/editor/export");
    g_free(project->export_name);
    project->export_name = g_strdup("下一次导出");

    g_autoptr(ErProject) snapshot = er_project_copy(project);
    g_assert_true(er_project_remove_asset(project, first->id, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_path_hidden(project, first_path));
    g_assert_false(er_project_path_hidden(snapshot, first_path));
    g_assert_cmpuint(snapshot->hidden_media->len, ==, 1);
    g_assert_true(er_project_save(project, saved, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) reopened = er_project_load(saved, &error);
    g_assert_no_error(error);
    g_assert_nonnull(reopened);
    g_assert_null(er_project_asset(reopened, first->id));
    g_assert_true(er_project_path_hidden(reopened, first_path));
    folder = er_project_linked_folder(reopened, missing_path);
    g_assert_nonnull(folder);
    g_assert_cmpstr(folder->relative_path, ==, "../素材");
    g_assert_cmpstr(folder->id, ==, "89E8089B-C1B6-4BC4-B97B-951F18039658");
    g_assert_cmpstr(json_object_get_string_member(folder->extra, "bookmark"), ==, "AQID");
    g_assert_cmpstr(reopened->export_name, ==, "下一次导出");
    g_assert_cmpstr(reopened->export_dir, ==, "/Users/editor/export");
    g_assert_true(json_node_equal(json_object_get_member(snapshot->extra, "captionFixes"),
                                  json_object_get_member(reopened->extra, "captionFixes")));
    g_assert_true(json_node_equal(json_object_get_member(snapshot->extra, "magicHistory"),
                                  json_object_get_member(reopened->extra, "magicHistory")));

    g_assert_true(er_project_remove_asset(reopened, second->id, &error));
    g_assert_no_error(error);
    g_assert_nonnull(er_project_asset(reopened, outside->id));
    g_assert_cmpuint(reopened->folders->len, ==, 0);
    g_assert_cmpuint(reopened->hidden_media->len, ==, 0);

    g_assert_cmpint(g_remove(first_path), ==, 0);
    g_assert_cmpint(g_remove(document), ==, 0);
    g_assert_cmpint(g_remove(saved), ==, 0);
    g_assert_cmpint(g_rmdir(root), ==, 0);
    g_assert_cmpint(g_rmdir(subdir), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_folder_scan_and_explicit_reimport(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-folders-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *nested = g_build_filename(dir, "子目录", NULL);
    g_autofree char *small = g_build_filename(nested, "clip2.MP4", NULL);
    g_autofree char *large = g_build_filename(nested, "clip10.mp4", NULL);
    g_autofree char *root_file = g_build_filename(dir, "intro.mp4", NULL);
    g_autofree char *hidden = g_build_filename(dir, ".hidden.mp4", NULL);
    g_autofree char *text = g_build_filename(nested, "notes.txt", NULL);
    const char *fixtures[] = { small, large, root_file, hidden, text };
    g_assert_cmpint(g_mkdir(nested, 0700), ==, 0);
    for (guint i = 0; i < G_N_ELEMENTS(fixtures); i++) {
        g_assert_true(g_file_set_contents(fixtures[i], "fixture", -1, &error));
        g_assert_no_error(error);
    }

    g_autoptr(GPtrArray) files = er_media_folder_files(dir, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(files->len, ==, 3);
    g_assert_true(g_ptr_array_find_with_equal_func(files, root_file, g_str_equal, NULL));
    g_autoptr(GPtrArray) nested_files = er_media_folder_files(nested, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(nested_files->len, ==, 2);
    g_assert_cmpstr(nested_files->pdata[0], ==, small);
    g_assert_cmpstr(nested_files->pdata[1], ==, large);

    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_assert_null(er_media_folder_files(dir, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&error);

    g_autoptr(ErProject) project = er_project_new();
    g_assert_nonnull(er_project_link_folder(project, nested, &error));
    const ErMediaFolder *root = er_project_link_folder(project, dir, &error);
    g_assert_no_error(error);
    g_assert_nonnull(root);
    g_assert_cmpuint(project->folders->len, ==, 1);
    g_assert_true(er_project_linked_folder(project, large) == root);
    g_assert_true(er_project_link_folder(project, nested, &error) == root);
    g_assert_no_error(error);
    const ErAsset *asset = add_video(project, small);
    add_video(project, large);
    add_video(project, root_file);
    const ErTrack *track = project->video_tracks->pdata[0];
    g_assert_nonnull(er_project_place(project, asset->id, track->id, NULL, 0, &error));
    g_assert_no_error(error);

    g_assert_true(er_project_remove_media_folder(project, nested, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(project->assets->len, ==, 1);
    g_assert_cmpuint(project->clips->len, ==, 0);
    g_assert_true(er_project_path_hidden(project, small));
    g_assert_true(er_project_path_hidden(project, large));
    g_assert_true(g_file_test(small, G_FILE_TEST_IS_REGULAR));
    g_assert_true(er_project_unhide_path(project, small));
    g_assert_false(er_project_path_hidden(project, large));
    g_assert_true(er_project_remove_media_folder(project, nested, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_path_hidden(project, small));
    g_assert_true(er_project_link_folder(project, nested, &error) == root);
    g_assert_no_error(error);
    g_assert_false(er_project_path_hidden(project, small));

    for (guint i = 0; i < G_N_ELEMENTS(fixtures); i++)
        g_assert_cmpint(g_remove(fixtures[i]), ==, 0);
    g_assert_cmpint(g_rmdir(nested), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_same_directory_legacy_folder(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-root-folder-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "legacy.cutplay", NULL);
    g_autoptr(ErProject) seed = er_project_new();
    g_assert_nonnull(er_project_link_folder(seed, dir, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_save(seed, path, &error));
    g_assert_no_error(error);

    g_autoptr(JsonParser) parser = json_parser_new();
    g_assert_true(json_parser_load_from_file(parser, path, &error));
    g_assert_no_error(error);
    JsonNode *document = json_parser_get_root(parser);
    JsonObject *project = json_object_get_object_member(json_node_get_object(document), "project");
    JsonArray *folders = json_object_get_array_member(project, "folders");
    JsonObject *folder = json_array_get_object_element(folders, 0);
    g_assert_cmpstr(json_object_get_string_member(folder, "relativePath"), ==, ".");
    json_object_set_string_member(folder, "path", "/Users/editor/removed-project-directory");
    json_object_set_string_member(folder, "relativePath", "");
    write_fixture(path, document);

    g_autoptr(ErProject) loaded = er_project_load(path, &error);
    g_assert_no_error(error);
    g_assert_nonnull(loaded);
    const ErMediaFolder *root = er_project_linked_folder(loaded, dir);
    g_assert_nonnull(root);
    g_assert_cmpstr(root->path, ==, dir);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_recovery_round_trip(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-recovery-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *project_dir = g_build_filename(dir, "工程", NULL);
    g_autofree char *recovery_dir = g_build_filename(dir, "恢复", NULL);
    g_autofree char *origin_path = g_build_filename(project_dir, "project.room", NULL);
    g_autofree char *save_as = g_build_filename(project_dir, "saved.room", NULL);
    g_autofree char *recovery_path = g_build_filename(recovery_dir, "window.room", NULL);
    g_autofree char *shot = g_build_filename(project_dir, "shot.mp4", NULL);
    g_autofree char *decoy = g_build_filename(recovery_dir, "shot.mp4", NULL);
    g_assert_cmpint(g_mkdir(project_dir, 0700), ==, 0);
    g_assert_cmpint(g_mkdir(recovery_dir, 0700), ==, 0);

    g_autoptr(ErProject) project = er_project_new();
    add_video(project, shot);
    ErAsset *asset = project->assets->pdata[0];
    project->directory = g_strdup(project_dir);
    g_free(asset->path);
    asset->path = g_strdup("/Users/editor/moved/shot.mp4");
    asset->relative_path = g_strdup("shot.mp4");
    g_assert_true(er_project_save(project, origin_path, &error));
    g_assert_no_error(error);

    g_autoptr(ErProject) edited = er_project_load(origin_path, &error);
    g_assert_no_error(error);
    g_assert_nonnull(edited);
    g_assert_cmpstr(er_project_asset(edited, asset->id)->path, ==, "/Users/editor/moved/shot.mp4");
    edited->width = 1280;
    g_assert_true(er_project_save_recovery(edited, recovery_path, origin_path, &error));
    g_assert_no_error(error);
    g_assert_false(er_project_save_recovery(edited, origin_path, origin_path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(er_project_save_recovery(edited, recovery_path, "relative.room", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);

    g_assert_true(g_file_set_contents(shot, "real media", -1, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(decoy, "near the recovery copy", -1, &error));
    g_assert_no_error(error);
    g_autofree char *origin = NULL;
    g_autoptr(ErProject) restored = er_project_load_recovery(recovery_path, &origin, &error);
    g_assert_no_error(error);
    g_assert_nonnull(restored);
    g_assert_cmpstr(origin, ==, origin_path);
    g_assert_cmpstr(restored->directory, ==, project_dir);
    g_assert_cmpint(restored->width, ==, 1280);
    g_assert_cmpstr(er_project_asset(restored, asset->id)->path, ==, shot);
    g_assert_false(json_object_has_member(restored->document_extra, "editroomRecovery"));
    g_assert_null(er_project_load(recovery_path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);
    g_autoptr(ErProject) original = er_project_load(origin_path, &error);
    g_assert_no_error(error);
    g_assert_nonnull(original);
    g_assert_cmpint(original->width, ==, 1920);

    g_assert_true(er_project_save(restored, save_as, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) normal = er_project_load(save_as, &error);
    g_assert_no_error(error);
    g_assert_nonnull(normal);
    g_assert_false(json_object_has_member(normal->document_extra, "editroomRecovery"));
    g_assert_cmpint(normal->width, ==, 1280);
    g_assert_null(er_project_load_recovery(save_as, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);

    g_assert_cmpint(g_remove(shot), ==, 0);
    g_assert_true(er_project_save_recovery(edited, recovery_path, NULL, &error));
    g_assert_no_error(error);
    g_clear_pointer(&origin, g_free);
    g_autoptr(ErProject) untitled = er_project_load_recovery(recovery_path, &origin, &error);
    g_assert_no_error(error);
    g_assert_nonnull(untitled);
    g_assert_null(origin);
    g_assert_cmpstr(untitled->directory, ==, recovery_dir);
    g_assert_cmpint(untitled->width, ==, 1280);
    g_assert_cmpstr(er_project_asset(untitled, asset->id)->path, ==, "/Users/editor/moved/shot.mp4");

    g_assert_cmpint(g_remove(decoy), ==, 0);
    g_assert_cmpint(g_remove(recovery_path), ==, 0);
    g_assert_cmpint(g_remove(origin_path), ==, 0);
    g_assert_cmpint(g_remove(save_as), ==, 0);
    g_assert_cmpint(g_rmdir(project_dir), ==, 0);
    g_assert_cmpint(g_rmdir(recovery_dir), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void test_generated_clips(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("editroom-generated-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "titles.room", NULL);
    g_autofree char *source = g_build_filename(dir, "source.mp4", NULL);
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = project->video_tracks->pdata[0], *v2 = project->video_tracks->pdata[1];
    const ErAsset *asset = add_video(project, source);
    g_assert_nonnull(er_project_place(project, asset->id, v1->id, NULL, 0, &error));
    g_assert_no_error(error);

    const ErColor blue = {.r = 0.15, .g = 0.32, .b = 0.87, .a = 0.42};
    const ErClip *solid = er_project_add_solid(project, 0, 1, &blue, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(solid);
    g_assert_cmpstr(solid->track_id, ==, v2->id);
    g_assert_cmpfloat(solid->start, ==, 0);
    g_assert_null(solid->asset_id);
    g_assert_cmpint(solid->kind, ==, ER_CLIP_SOLID);
    g_assert_false(er_project_set_solid_color(project, solid->id, &blue, &error));
    g_assert_no_error(error);

    ErTextStyle style = *er_text_style_default();
    style.string = "片头\nOpening";
    style.font_name = "";
    style.bold = FALSE;
    style.x = 0.25;
    style.y = 0.75;
    style.size = 135;
    style.color.a = 0.8;
    style.outline.present = TRUE;
    style.outline.on = TRUE;
    style.outline.color = blue;
    style.shadow.present = TRUE;
    style.shadow.on = FALSE;
    style.shadow.blur = 18;
    const ErClip *title = er_project_add_text(project, 0, 2, &style, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(title);
    g_assert_cmpstr(title->track_id, ==, v2->id);
    g_assert_cmpfloat(title->start, ==, 1);
    g_assert_false(er_project_set_text_style(project, title->id, &style, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) snapshot = er_project_copy(project);
    style.string = "新标题";
    g_assert_true(er_project_set_text_style(project, title->id, &style, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(er_project_clip(snapshot, title->id)->text.string, ==, "片头\nOpening");
    g_assert_true(er_project_split(project, title->id, 2, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_trim(project, title->id, 1.25, 2, &error));
    g_assert_no_error(error);
    g_assert_cmpfloat(title->source_start, ==, 0);
    g_autoptr(ErProject) cropped = er_project_crop(project, 1.5, 2.5);
    g_assert_nonnull(cropped);
    g_assert_cmpfloat(er_project_clip(cropped, title->id)->source_start, ==, 0);

    g_assert_true(er_project_set_track_flag(project, v1->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_set_track_flag(project, v2->id, ER_TRACK_LOCKED, TRUE, &error));
    g_assert_no_error(error);
    g_assert_false(er_project_set_text_style(project, title->id, &style, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    const ErClip *added = er_project_add_solid(project, 0.5, 1, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(added);
    g_assert_cmpuint(project->video_tracks->len, ==, 3);
    g_assert_cmpfloat(added->start, ==, 0.5);

    g_assert_true(er_project_save(project, path, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) loaded = er_project_load(path, &error);
    g_assert_no_error(error);
    g_assert_nonnull(loaded);
    const ErClip *restored_solid = er_project_clip(loaded, solid->id);
    const ErClip *restored_title = er_project_clip(loaded, title->id);
    g_assert_nonnull(restored_solid);
    g_assert_nonnull(restored_title);
    g_assert_cmpuint(loaded->assets->len, ==, 1);
    g_assert_false(json_object_has_member(restored_solid->extra, "assetID"));
    g_assert_cmpstr(json_object_get_string_member(restored_solid->extra, "kind"), ==, "solid");
    g_assert_cmpfloat_with_epsilon(restored_solid->color.a, blue.a, 1e-10);
    g_assert_cmpstr(json_object_get_string_member(restored_title->extra, "kind"), ==, "text");
    g_assert_cmpstr(restored_title->text.string, ==, "新标题");
    g_assert_cmpstr(restored_title->text.font_name, ==, "");
    g_assert_cmpfloat(restored_title->text.size, ==, 135);
    g_assert_cmpfloat(restored_title->text.x, ==, 0.25);
    g_assert_cmpfloat(restored_title->text.y, ==, 0.75);
    g_assert_cmpfloat_with_epsilon(restored_title->text.color.a, 0.8, 1e-10);
    g_assert_true(restored_title->text.outline.present && restored_title->text.outline.on);
    g_assert_cmpfloat(restored_title->text.outline.width, ==, 6);
    g_assert_true(restored_title->text.shadow.present && !restored_title->text.shadow.on);
    g_assert_cmpfloat(restored_title->text.shadow.blur, ==, 18);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/library/remove-and-reveal", test_remove_and_reveal);
    g_test_add_func("/library/folder-removal-round-trip", test_folder_removal_round_trip);
    g_test_add_func("/library/folder-scan-reimport", test_folder_scan_and_explicit_reimport);
    g_test_add_func("/library/same-directory-legacy-folder", test_same_directory_legacy_folder);
    g_test_add_func("/project/recovery-round-trip", test_recovery_round_trip);
    g_test_add_func("/project/generated-clips", test_generated_clips);
    return g_test_run();
}
