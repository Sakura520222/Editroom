#include "relink.h"
#include "clip_time.h"
#include "project_internal.h"

#include <gio/gio.h>
#include <math.h>

static gboolean same_id(const char *left, const char *right)
{
    return left && right && g_ascii_strcasecmp(left, right) == 0;
}

static gboolean valid_replacement(const ErAsset *asset)
{
    if (!asset || !asset->path || !*asset->path || !g_utf8_validate(asset->path, -1, NULL) ||
        !isfinite(asset->duration) || asset->duration < 0 || !isfinite(asset->fps) || asset->fps < 0 ||
        !isfinite(asset->audio_duration) || asset->audio_duration < 0 || asset->width < 0 || asset->height < 0)
        return FALSE;
    switch (asset->kind) {
    case ER_MEDIA_VIDEO:
        return asset->width > 0 && asset->height > 0 && asset->duration > 0;
    case ER_MEDIA_AUDIO:
        return asset->has_audio && asset->duration > 0;
    case ER_MEDIA_IMAGE:
        return !asset->has_audio && asset->width > 0 && asset->height > 0;
    }
    return FALSE;
}

JsonObject *er_relink_preserved_metadata(JsonObject *extra)
{
    if (!extra)
        return NULL;
    JsonObject *keep = json_object_new();
    JsonObjectIter iter;
    const char *key;
    JsonNode *value;
    json_object_iter_init(&iter, extra);
    while (json_object_iter_next(&iter, &key, &value)) {
        if (!g_str_equal(key, "bookmark") && !g_str_equal(key, "playablePath") &&
            !g_str_equal(key, "relativePath"))
            json_object_set_member(keep, key, json_node_copy(value));
    }
    return keep;
}

typedef struct {
    double start, duration, source_start, source_length;
} Span;

static gboolean same_span(const ErClip *clip, const Span *span)
{
    return fabs(clip->start - span->start) < 1e-6 && fabs(clip->duration - span->duration) < 1e-6 &&
           fabs(clip->source_start - span->source_start) < 1e-6 &&
           fabs(er_clip_source_length(clip) - span->source_length) < 1e-6;
}

static gboolean has_matching_audio(GHashTable *audio_by_link, const ErClip *clip)
{
    if (!clip->linked_id)
        return FALSE;
    g_autofree char *key = g_ascii_strdown(clip->linked_id, -1);
    const GArray *spans = g_hash_table_lookup(audio_by_link, key);
    for (guint i = 0; spans && i < spans->len; i++) {
        if (same_span(clip, &g_array_index(spans, Span, i)))
            return TRUE;
    }
    return FALSE;
}

static void remember_audio_span(GHashTable *audio_by_link, const ErClip *clip)
{
    char *key = g_ascii_strdown(clip->linked_id, -1);
    GArray *spans = g_hash_table_lookup(audio_by_link, key);
    if (!spans) {
        spans = g_array_new(FALSE, FALSE, sizeof(Span));
        g_hash_table_insert(audio_by_link, key, spans);
    } else {
        g_free(key);
    }
    Span span = { clip->start, clip->duration, clip->source_start, er_clip_source_length(clip) };
    g_array_append_val(spans, span);
}

gboolean er_project_relink_asset(ErProject *project, const char *asset_id,
                                 const ErAsset *replacement, GError **error)
{
    ErAsset *asset = (ErAsset *)er_project_asset(project, asset_id);
    if (!asset) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "素材已不在当前项目中。");
        return FALSE;
    }
    if (!valid_replacement(replacement) || asset->kind != replacement->kind) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "替换文件的素材类型或元数据不匹配。");
        return FALSE;
    }
    g_autofree char *path = g_canonicalize_filename(replacement->path, NULL);
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "找不到替换文件：%s", path);
        return FALSE;
    }

    double audio_limit = replacement->audio_duration > 0 ? MIN(replacement->audio_duration, replacement->duration)
                                                          : replacement->duration;
    g_autoptr(GHashTable) audio_by_link = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                                               (GDestroyNotify)g_array_unref);
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (!same_id(clip->asset_id, asset_id) || er_project_track(project, clip->track_id)->kind != ER_AUDIO)
            continue;
        if (!replacement->has_audio) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                "项目中的片段需要替换文件包含音轨。");
            return FALSE;
        }
        if (clip->linked_id && audio_limit < replacement->duration)
            remember_audio_span(audio_by_link, clip);
    }

    if (asset->kind != ER_MEDIA_IMAGE) {
        /* Match fitClips' tail-only trim, including on locked tracks. For a linked A/V pair
         * over the same source interval, fit both sides to the earlier stream end. */
        for (guint i = project->clips->len; i > 0;) {
            ErClip *clip = project->clips->pdata[--i];
            if (!same_id(clip->asset_id, asset_id))
                continue;
            gboolean audio = er_project_track(project, clip->track_id)->kind == ER_AUDIO;
            double limit = audio || has_matching_audio(audio_by_link, clip) ? audio_limit : replacement->duration;
            if (er_clip_fit_source_limit(clip, limit) == ER_CLIP_PAST_SOURCE)
                g_ptr_array_remove_index(project->clips, i);
        }
    }

    JsonObject *metadata = er_relink_preserved_metadata(asset->extra);
    g_clear_pointer(&asset->extra, json_object_unref);
    g_clear_pointer(&asset->relative_path, g_free);
    g_free(asset->path);
    asset->path = g_steal_pointer(&path);
    asset->duration = replacement->duration;
    asset->audio_duration = replacement->audio_duration;
    asset->fps = replacement->fps;
    asset->width = replacement->width;
    asset->height = replacement->height;
    asset->has_audio = replacement->has_audio;
    asset->extra = metadata;
    return TRUE;
}
