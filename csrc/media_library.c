#include "media_library.h"
#include "project_internal.h"

#include <string.h>

static gboolean same_id(const char *left, const char *right)
{
    return left && right && g_ascii_strcasecmp(left, right) == 0;
}

guint er_project_asset_clip_count(const ErProject *project, const char *asset_id)
{
    g_autoptr(GHashTable) groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (same_id(clip->asset_id, asset_id))
            g_hash_table_add(groups, g_ascii_strdown(clip->linked_id ? clip->linked_id : clip->id, -1));
    }
    return g_hash_table_size(groups);
}

const ErAsset *er_project_asset_for_clip(const ErProject *project, const char *clip_id)
{
    const ErClip *clip = er_project_clip(project, clip_id);
    return clip ? er_project_asset(project, clip->asset_id) : NULL;
}

const ErMediaFolder *er_project_linked_folder(const ErProject *project, const char *path)
{
    const ErMediaFolder *best = NULL;
    const char *best_tail = path;
    for (guint i = 0; i < project->folders->len; i++) {
        const ErMediaFolder *folder = project->folders->pdata[i];
        const char *tail = er_media_path_suffix(folder->path, path);
        if (tail && (!best || tail > best_tail)) {
            best = folder;
            best_tail = tail;
        }
    }
    return best;
}

gboolean er_project_path_hidden(const ErProject *project, const char *path)
{
    for (guint i = 0; i < project->hidden_media->len; i++)
        if (er_media_path_suffix(project->hidden_media->pdata[i], path))
            return TRUE;
    return FALSE;
}

static gboolean unhide_paths(ErProject *project, const char *path, gboolean descendants)
{
    gboolean changed = FALSE;
    for (guint i = project->hidden_media->len; i > 0;) {
        const char *hidden = project->hidden_media->pdata[--i];
        if (er_media_path_suffix(hidden, path) || (descendants && er_media_path_suffix(path, hidden))) {
            g_ptr_array_remove_index(project->hidden_media, i);
            changed = TRUE;
        }
    }
    return changed;
}

gboolean er_project_unhide_path(ErProject *project, const char *path)
{
    g_autofree char *candidate = g_strdup(path);
    return unhide_paths(project, candidate, FALSE);
}

const ErMediaFolder *er_project_link_folder(ErProject *project, const char *path, GError **error)
{
    g_autofree char *absolute = g_canonicalize_filename(path, NULL);
    if (!g_file_test(absolute, G_FILE_TEST_IS_DIR)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY, "不是可导入的目录：%s", absolute);
        return NULL;
    }
    unhide_paths(project, absolute, TRUE);
    const ErMediaFolder *existing = er_project_linked_folder(project, absolute);
    if (existing)
        return existing;
    for (guint i = project->folders->len; i > 0;) {
        const ErMediaFolder *folder = project->folders->pdata[--i];
        if (er_media_path_suffix(absolute, folder->path))
            g_ptr_array_remove_index(project->folders, i);
    }
    ErMediaFolder *folder = g_new0(ErMediaFolder, 1);
    folder->id = g_uuid_string_random();
    folder->path = g_steal_pointer(&absolute);
    g_ptr_array_add(project->folders, folder);
    return folder;
}

static gboolean media_filename(const char *name)
{
    static const char *const extensions[] = {
        "3g2", "3gp", "aac", "ac3", "aif", "aifc", "aiff", "amr", "ape", "asf", "avi",
        "avif", "bmp", "caf", "dng", "dts", "dv", "eac3", "f4a", "f4v", "flac", "flv",
        "gif", "heic", "heif", "ico", "j2k", "jp2", "jpeg", "jpg", "jxl", "m2t", "m2ts",
        "m4a", "m4v", "mka", "mkv", "mov", "mp2", "mp3", "mp4", "mpeg", "mpg",
        "mts", "mxf", "oga", "ogg", "ogv", "opus", "png", "psd", "rf64", "rm", "rmvb",
        "tga", "tif", "tiff", "ts", "vob", "wav", "webm", "webp", "wma", "wmv", "wv", NULL
    };
    const char *dot = strrchr(name, '.');
    if (!dot)
        return FALSE;
    g_autofree char *extension = g_ascii_strdown(dot + 1, -1);
    return g_strv_contains(extensions, extension);
}

static gint compare_paths(gconstpointer left, gconstpointer right)
{
    const char *const *a = left, *const *b = right;
    if (g_utf8_validate(*a, -1, NULL) && g_utf8_validate(*b, -1, NULL)) {
        g_autofree char *key_a = g_utf8_collate_key_for_filename(*a, -1);
        g_autofree char *key_b = g_utf8_collate_key_for_filename(*b, -1);
        return strcmp(key_a, key_b);
    }
    return strcmp(*a, *b);
}

GPtrArray *er_media_folder_files(const char *path, GCancellable *cancellable, GError **error)
{
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) pending = g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GFile) root = g_file_new_for_path(path);
    g_ptr_array_add(pending, g_object_ref(root));
    while (pending->len) {
        g_autoptr(GFile) directory = g_ptr_array_steal_index(pending, pending->len - 1);
        g_autoptr(GError) local = NULL;
        g_autoptr(GFileEnumerator) entries = g_file_enumerate_children(
            directory, "standard::name,standard::type,standard::is-hidden,standard::is-symlink",
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancellable, &local);
        while (entries) {
            g_autoptr(GFileInfo) entry = g_file_enumerator_next_file(entries, cancellable, &local);
            if (!entry)
                break;
            const char *name = g_file_info_get_name(entry);
            if (name[0] == '.' || g_file_info_get_is_hidden(entry) || g_file_info_get_is_symlink(entry))
                continue;
            GFileType type = g_file_info_get_file_type(entry);
            if (type == G_FILE_TYPE_DIRECTORY) {
                g_ptr_array_add(pending, g_file_enumerator_get_child(entries, entry));
            } else if (type == G_FILE_TYPE_REGULAR && media_filename(name)) {
                g_autoptr(GFile) file = g_file_enumerator_get_child(entries, entry);
                g_ptr_array_add(files, g_file_get_path(file));
            }
        }
        if (local && (g_file_equal(root, directory) || g_error_matches(local, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
            g_propagate_error(error, g_steal_pointer(&local));
            return NULL;
        }
    }
    g_ptr_array_sort(files, compare_paths);
    return g_steal_pointer(&files);
}

static gboolean folder_has_assets(const ErProject *project, const char *path)
{
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = project->assets->pdata[i];
        if (er_media_path_suffix(path, asset->path))
            return TRUE;
    }
    return FALSE;
}

static void prune_folders(ErProject *project, const char *path)
{
    for (guint i = project->folders->len; i > 0;) {
        const ErMediaFolder *folder = project->folders->pdata[--i];
        if ((er_media_path_suffix(folder->path, path) || er_media_path_suffix(path, folder->path)) &&
            !folder_has_assets(project, folder->path))
            g_ptr_array_remove_index(project->folders, i);
    }
    for (guint i = project->hidden_media->len; i > 0;) {
        const char *hidden = project->hidden_media->pdata[--i];
        if (!er_project_linked_folder(project, hidden))
            g_ptr_array_remove_index(project->hidden_media, i);
    }
}

static void remove_asset(ErProject *project, const ErAsset *asset)
{
    for (guint i = project->clips->len; i > 0;) {
        const ErClip *clip = project->clips->pdata[--i];
        if (same_id(clip->asset_id, asset->id))
            g_ptr_array_remove_index(project->clips, i);
    }
    g_ptr_array_remove(project->assets, (gpointer)asset);
}

gboolean er_project_remove_asset(ErProject *project, const char *asset_id, GError **error)
{
    const ErAsset *asset = er_project_asset(project, asset_id);
    if (!asset) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "素材已不在当前项目中。");
        return FALSE;
    }
    g_autofree char *path = g_strdup(asset->path);
    gboolean linked = er_project_linked_folder(project, path) != NULL;
    if (linked && !er_project_path_hidden(project, path))
        g_ptr_array_add(project->hidden_media, g_strdup(path));
    remove_asset(project, asset);
    if (linked)
        prune_folders(project, path);
    return TRUE;
}

gboolean er_project_remove_media_folder(ErProject *project, const char *path, GError **error)
{
    g_autofree char *directory = g_strdup(path);
    if (!er_project_linked_folder(project, directory)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "目录已不在当前项目中。");
        return FALSE;
    }
    if (!er_project_path_hidden(project, directory))
        g_ptr_array_add(project->hidden_media, g_strdup(directory));
    for (guint i = project->assets->len; i > 0;) {
        const ErAsset *asset = project->assets->pdata[--i];
        if (er_media_path_suffix(directory, asset->path))
            remove_asset(project, asset);
    }
    prune_folders(project, directory);
    return TRUE;
}
