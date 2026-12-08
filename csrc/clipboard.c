#include "clipboard.h"

#include <gio/gio.h>
#include <math.h>

#include "project_internal.h"
#include "captions_internal.h"
#include "track_edit.h"

typedef struct {
    char *id;
    ErTrackKind kind;
    guint index;
    GPtrArray *clips;
} ClipboardTrack;

struct ErClipboard {
    GPtrArray *tracks;
    GHashTable *assets;
    ErCaptionData *captions;
};

typedef struct {
    const ClipboardTrack *source;
    const ErTrack *track;
} PasteTrack;

static char *id_key(const char *id)
{
    return g_ascii_strdown(id, -1);
}

static GPtrArray *tracks_for(const ErProject *project, ErTrackKind kind)
{
    return kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
}

static void clipboard_track_free(gpointer data)
{
    ClipboardTrack *track = data;
    g_free(track->id);
    g_ptr_array_unref(track->clips);
    g_free(track);
}

void er_clipboard_free(ErClipboard *clipboard)
{
    if (!clipboard)
        return;
    g_ptr_array_unref(clipboard->tracks);
    g_hash_table_unref(clipboard->assets);
    er_caption_data_free(clipboard->captions);
    g_free(clipboard);
}

static gboolean is_native_absolute(const char *path)
{
#ifdef G_OS_WIN32
    if (G_IS_DIR_SEPARATOR(path[0]) && !G_IS_DIR_SEPARATOR(path[1]))
        return FALSE;
#endif
    return g_path_is_absolute(path);
}

static gboolean is_relative(const char *path)
{
    return path && *path && path[0] != '/' && path[0] != '\\' && path[1] != ':';
}

static ErAsset *clipboard_asset(const ErAsset *asset, const char *directory)
{
    ErAsset *copy = er_project_copy_asset(asset);
    if (directory && (!is_native_absolute(copy->path) || !g_file_test(copy->path, G_FILE_TEST_IS_REGULAR))) {
        const char *relative = is_relative(copy->relative_path) ? copy->relative_path : copy->path;
        if (is_relative(relative)) {
            char *absolute = g_canonicalize_filename(relative, directory);
            g_free(copy->path);
            copy->path = absolute;
        }
    }
    /* A relative path belongs to the source document's directory. Save regenerates it. */
    g_clear_pointer(&copy->relative_path, g_free);
    return copy;
}

static gint compare_tracks(gconstpointer first, gconstpointer second)
{
    const ClipboardTrack *left = *(const ClipboardTrack *const *)first;
    const ClipboardTrack *right = *(const ClipboardTrack *const *)second;
    if (left->kind != right->kind)
        return left->kind == ER_VIDEO ? -1 : 1;
    return (left->index > right->index) - (left->index < right->index);
}

ErClipboard *er_clipboard_copy(const ErProject *project, const char *const *selection, gsize count)
{
    g_autoptr(GHashTable) selected = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GHashTable) links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (gsize i = 0; i < count; i++) {
        const ErClip *clip = er_project_clip(project, selection[i]);
        if (!clip)
            continue;
        g_hash_table_add(selected, id_key(clip->id));
        if (clip->linked_id)
            g_hash_table_add(links, id_key(clip->linked_id));
    }
    if (g_hash_table_size(selected) == 0)
        return NULL;

    g_autoptr(ErClipboard) clipboard = g_new0(ErClipboard, 1);
    clipboard->tracks = g_ptr_array_new_with_free_func(clipboard_track_free);
    clipboard->assets = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)er_asset_free);
    g_autoptr(GHashTable) by_track = g_hash_table_new(g_direct_hash, g_direct_equal);
    double first = INFINITY;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (!track || track->locked)
            continue;
        g_autofree char *id = id_key(clip->id);
        g_autofree char *link = clip->linked_id ? id_key(clip->linked_id) : NULL;
        if (!g_hash_table_contains(selected, id) && (!link || !g_hash_table_contains(links, link)))
            continue;

        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        if (!asset && clip->kind == ER_CLIP_MEDIA)
            continue;
        if (asset) {
            g_autofree char *asset_id = id_key(asset->id);
            if (!g_hash_table_contains(clipboard->assets, asset_id))
                g_hash_table_insert(clipboard->assets, g_steal_pointer(&asset_id),
                                    clipboard_asset(asset, project->directory));
            er_caption_transfer(&clipboard->captions, project->captions, asset->id, asset->id, clip->captioned);
        }

        ClipboardTrack *lane = g_hash_table_lookup(by_track, track);
        if (!lane) {
            lane = g_new0(ClipboardTrack, 1);
            lane->id = g_strdup(track->id);
            lane->kind = track->kind;
            g_ptr_array_find(tracks_for(project, track->kind), track, &lane->index);
            lane->clips = g_ptr_array_new_with_free_func(er_project_free_clip);
            g_hash_table_insert(by_track, (gpointer)track, lane);
            g_ptr_array_add(clipboard->tracks, lane);
        }
        g_ptr_array_add(lane->clips, er_project_copy_clip(clip));
        first = MIN(first, clip->start);
    }
    if (clipboard->tracks->len == 0)
        return NULL;
    for (guint i = 0; i < clipboard->tracks->len; i++) {
        const ClipboardTrack *lane = clipboard->tracks->pdata[i];
        for (guint j = 0; j < lane->clips->len; j++) {
            ErClip *clip = lane->clips->pdata[j];
            clip->start -= first;
        }
    }
    g_ptr_array_sort(clipboard->tracks, compare_tracks);
    return g_steal_pointer(&clipboard);
}

ErClipboard *er_clipboard_cut(ErProject *project, const char *const *selection, gsize count)
{
    ErClipboard *clipboard = er_clipboard_copy(project, selection, count);
    if (!clipboard)
        return NULL;
    g_autoptr(GHashTable) ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < clipboard->tracks->len; i++) {
        const ClipboardTrack *lane = clipboard->tracks->pdata[i];
        for (guint j = 0; j < lane->clips->len; j++) {
            const ErClip *clip = lane->clips->pdata[j];
            g_hash_table_add(ids, id_key(clip->id));
        }
    }
    for (guint i = project->clips->len; i > 0;) {
        const ErClip *clip = project->clips->pdata[--i];
        g_autofree char *id = id_key(clip->id);
        if (g_hash_table_contains(ids, id))
            g_ptr_array_remove_index(project->clips, i);
    }
    return clipboard;
}

static const ErAsset *import_asset(ErProject *project, const ErAsset *asset, GError **error)
{
    const ErAsset *existing = er_project_asset(project, asset->id);
    if (existing)
        return existing;
    if (is_native_absolute(asset->path))
        return er_project_add_asset(project, asset, error);

    /* An unresolved foreign path stays intact so it can still be relinked. */
    for (guint i = 0; i < project->assets->len; i++) {
        existing = project->assets->pdata[i];
        if (g_str_equal(existing->path, asset->path))
            return existing;
    }
    ErAsset *added = er_project_copy_asset(asset);
    g_ptr_array_add(project->assets, added);
    return added;
}

static gboolean tracks_overlap(const ClipboardTrack *left, const ClipboardTrack *right)
{
    const double epsilon = 1e-6;
    for (guint i = 0; i < left->clips->len; i++) {
        const ErClip *a = left->clips->pdata[i];
        for (guint j = 0; j < right->clips->len; j++) {
            const ErClip *b = right->clips->pdata[j];
            if (a->start < b->start + b->duration - epsilon && b->start < a->start + a->duration - epsilon)
                return TRUE;
        }
    }
    return FALSE;
}

static gboolean accepts(const ErTrack *track, const ClipboardTrack *source, const GArray *plan)
{
    if (track->locked)
        return FALSE;
    for (guint i = 0; i < plan->len; i++) {
        const PasteTrack *other = &g_array_index(plan, PasteTrack, i);
        if (other->track == track && tracks_overlap(source, other->source))
            return FALSE;
    }
    return TRUE;
}

static GArray *place_tracks(const ErClipboard *clipboard, ErProject *project, gboolean same_project)
{
    GArray *plan = g_array_sized_new(FALSE, FALSE, sizeof(PasteTrack), clipboard->tracks->len);
    for (guint i = 0; i < clipboard->tracks->len; i++) {
        const ClipboardTrack *source = clipboard->tracks->pdata[i];
        const GPtrArray *tracks = tracks_for(project, source->kind);
        const ErTrack *track = same_project ? er_project_track(project, source->id) :
                               source->index < tracks->len ? tracks->pdata[source->index] : NULL;
        PasteTrack target = { source, track && track->kind == source->kind && !track->locked ? track : NULL };
        g_array_append_val(plan, target);
    }
    const guint first_new[] = { project->video_tracks->len, project->audio_tracks->len };
    for (guint i = 0; i < plan->len; i++) {
        PasteTrack *target = &g_array_index(plan, PasteTrack, i);
        if (target->track)
            continue;
        ErTrackKind kind = target->source->kind;
        const GPtrArray *tracks = tracks_for(project, kind);
        guint start = same_project ? 0 : first_new[kind];
        for (guint j = start; j < tracks->len; j++) {
            if (accepts(tracks->pdata[j], target->source, plan)) {
                target->track = tracks->pdata[j];
                break;
            }
        }
        if (!target->track)
            target->track = er_project_add_track(project, kind, NULL);
    }
    return plan;
}

static gboolean validate_paste(const ErClipboard *clipboard, ErProject *project, double time,
                               GHashTable *assets, GError **error)
{
    for (guint i = 0; i < clipboard->tracks->len; i++) {
        const ClipboardTrack *lane = clipboard->tracks->pdata[i];
        for (guint j = 0; j < lane->clips->len; j++) {
            ErClip clip = *(const ErClip *)lane->clips->pdata[j];
            clip.start += time;
            if (clip.kind != ER_CLIP_MEDIA) {
                if (er_project_valid_clip(project, &clip, NULL, lane->kind))
                    continue;
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                    "生成片段与目标时间线范围不兼容。");
                return FALSE;
            }
            g_autofree char *id = id_key(clip.asset_id);
            const ErAsset *source = g_hash_table_lookup(clipboard->assets, id);
            const ErAsset *destination = g_hash_table_lookup(assets, id);
            if (!destination) {
                destination = import_asset(project, source, error);
                if (!destination)
                    return FALSE;
                g_hash_table_insert(assets, g_strdup(id), (gpointer)destination);
            }
            if (destination->kind == source->kind &&
                er_project_valid_clip(project, &clip, destination, lane->kind))
                continue;
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "无法粘贴片段，素材或时间线范围不兼容（%s）。", destination->name);
            return FALSE;
        }
    }
    return TRUE;
}

GPtrArray *er_clipboard_paste(const ErClipboard *clipboard, ErProject *project,
                             gboolean same_project, double time, double *end, GError **error)
{
    if (!clipboard || !isfinite(time) || time < 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "剪贴板为空或粘贴位置无效。");
        return NULL;
    }
    g_autoptr(GHashTable) assets = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    guint old_assets = project->assets->len;
    if (!validate_paste(clipboard, project, time, assets, error)) {
        g_ptr_array_set_size(project->assets, old_assets);
        return NULL;
    }
    g_autoptr(GArray) plan = place_tracks(clipboard, project, same_project);
    g_autoptr(GHashTable) links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr(GPtrArray) pasted = g_ptr_array_new();
    GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
    double last = time;
    for (guint i = 0; i < plan->len; i++) {
        const PasteTrack *lane = &g_array_index(plan, PasteTrack, i);
        for (guint j = 0; j < lane->source->clips->len; j++) {
            ErClip *clip = er_project_copy_clip(lane->source->clips->pdata[j]);
            g_free(clip->id);
            clip->id = g_uuid_string_random();
            g_free(clip->track_id);
            clip->track_id = g_strdup(lane->track->id);
            if (clip->kind == ER_CLIP_MEDIA) {
                g_autofree char *id = id_key(clip->asset_id);
                const ErAsset *asset = g_hash_table_lookup(assets, id);
                if (!same_project)
                    er_caption_transfer(&project->captions, clipboard->captions, clip->asset_id,
                                        asset->id, clip->captioned);
                g_free(clip->asset_id);
                clip->asset_id = g_strdup(asset->id);
            }
            if (clip->linked_id) {
                g_autofree char *link = id_key(clip->linked_id);
                const char *replacement = g_hash_table_lookup(links, link);
                if (!replacement) {
                    char *fresh = g_uuid_string_random();
                    g_hash_table_insert(links, g_steal_pointer(&link), fresh);
                    replacement = fresh;
                }
                g_free(clip->linked_id);
                clip->linked_id = g_strdup(replacement);
            }
            clip->start += time;
            last = MAX(last, clip->start + clip->duration);
            g_ptr_array_add(pasted, clip);
            g_ptr_array_add(ids, g_strdup(clip->id));
        }
    }
    er_project_overwrite_clips(project, pasted);
    if (end)
        *end = last;
    return ids;
}
