#include "project_internal.h"
#include "captions_internal.h"
#include "clip_time.h"
#include "clip_grade.h"
#include "clip_transform.h"
#include "clip_effects.h"
#include "media_library.h"
#include "placement.h"
#include "track_edit.h"

#include <gio/gio.h>
#include <math.h>
#include <string.h>

static const double edit_epsilon = 1e-6;
static const char *const asset_kinds[] = { "video", "audio", "image" };
static const char *const marker_tints[] = { "white", "yellow", "green", "blue", "purple", "red" };
static const char *const transition_kinds[] = { NULL, "dissolve", "dipToBlack", "wipe" };
static const char *const transform_modes[] = { NULL, "in", "inOut", "out" };
static const char recovery_key[] = "editroomRecovery";
static const ErColor default_solid_color = { .r = 0.16, .g = 0.16, .b = 0.20, .a = 1 };
static const ErTextStyle default_text = {
    .string = "Text", .font_name = "Helvetica", .bold = TRUE, .size = 110,
    .x = 0.5, .y = 0.5, .color = {1, 1, 1, 1},
    .outline = { .color = {0, 0, 0, 1}, .width = 6 },
    .shadow = { .color = {0, 0, 0, 1}, .opacity = 0.6, .blur = 14, .distance = 5 },
};

const ErTextStyle *er_text_style_default(void)
{
    return &default_text;
}

static gboolean valid_unit(double value)
{
    return value >= 0 && value <= 1;
}

static gboolean valid_color(ErColor color)
{
    return valid_unit(color.r) && valid_unit(color.g) && valid_unit(color.b) && valid_unit(color.a);
}

static gboolean same_color(ErColor a, ErColor b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static gboolean valid_text_style(const ErTextStyle *style)
{
    return style && style->string && style->font_name &&
           g_utf8_validate(style->string, -1, NULL) && g_utf8_validate(style->font_name, -1, NULL) &&
           isfinite(style->size) && style->size > 0 && isfinite(style->x) && isfinite(style->y) &&
           valid_color(style->color) &&
           (!style->outline.present || (valid_color(style->outline.color) &&
            isfinite(style->outline.width) && style->outline.width >= 0)) &&
           (!style->shadow.present || (valid_color(style->shadow.color) &&
            valid_unit(style->shadow.opacity) && isfinite(style->shadow.blur) && style->shadow.blur >= 0 &&
            isfinite(style->shadow.distance) && style->shadow.distance >= 0));
}

static void set_text_style(ErClip *clip, const ErTextStyle *style)
{
    ErTextStyle copy = *style;
    copy.string = g_strdup(style->string);
    copy.font_name = g_strdup(style->font_name);
    g_free(clip->text.string);
    g_free(clip->text.font_name);
    clip->text = copy;
}

static gboolean same_text_style(const ErTextStyle *a, const ErTextStyle *b)
{
    return g_strcmp0(a->string, b->string) == 0 && g_strcmp0(a->font_name, b->font_name) == 0 &&
           a->bold == b->bold && a->size == b->size && a->x == b->x && a->y == b->y &&
           same_color(a->color, b->color) &&
           a->outline.present == b->outline.present &&
           (!a->outline.present || (a->outline.on == b->outline.on &&
            same_color(a->outline.color, b->outline.color) && a->outline.width == b->outline.width)) &&
           a->shadow.present == b->shadow.present &&
           (!a->shadow.present || (a->shadow.on == b->shadow.on &&
            same_color(a->shadow.color, b->shadow.color) && a->shadow.opacity == b->shadow.opacity &&
            a->shadow.blur == b->shadow.blur && a->shadow.distance == b->shadow.distance));
}

static gboolean valid_profile(const ErProject *project)
{
    return project->width >= 2 && project->width <= 8192 &&
           project->height >= 2 && project->height <= 8192 &&
           project->fps >= 1 && project->fps <= 1000;
}

double er_project_time_limit(const ErProject *project)
{
    return (G_MAXINT32 - 2.0) / project->fps;
}

static gboolean edit_error(GError **error, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, message);
    return FALSE;
}

static gboolean same_id(const char *first, const char *second)
{
    return first && second && g_ascii_strcasecmp(first, second) == 0;
}

static gboolean same_native_path(const char *first, const char *second)
{
#ifdef G_OS_WIN32
    const char *suffix = er_media_path_suffix(first, second);
    return suffix && !*suffix;
#else
    return g_str_equal(first, second);
#endif
}

static JsonObject *ref_object(JsonObject *object)
{
    return object ? json_object_ref(object) : NULL;
}

static void track_free(gpointer data)
{
    ErTrack *track = data;
    g_free(track->id);
    g_free(track->duck_under);
    g_clear_pointer(&track->extra, json_object_unref);
    g_free(track);
}

void er_asset_free(ErAsset *asset)
{
    if (!asset)
        return;
    g_free(asset->id);
    g_free(asset->path);
    g_free(asset->relative_path);
    g_free(asset->name);
    g_clear_pointer(&asset->extra, json_object_unref);
    g_free(asset);
}

static void folder_free(gpointer data)
{
    ErMediaFolder *folder = data;
    g_free(folder->id);
    g_free(folder->path);
    g_free(folder->relative_path);
    g_clear_pointer(&folder->extra, json_object_unref);
    g_free(folder);
}

static ErMediaFolder *folder_copy(const ErMediaFolder *source)
{
    ErMediaFolder *folder = g_new0(ErMediaFolder, 1);
    folder->id = g_strdup(source->id);
    folder->path = g_strdup(source->path);
    folder->relative_path = g_strdup(source->relative_path);
    folder->extra = ref_object(source->extra);
    return folder;
}

ErMediaFolder *er_project_copy_folder(const ErMediaFolder *folder)
{
    return folder ? folder_copy(folder) : NULL;
}

void er_project_free_clip(gpointer data)
{
    ErClip *clip = data;
    er_color_grade_free(clip->grade);
    g_free(clip->id);
    g_free(clip->track_id);
    g_free(clip->asset_id);
    g_free(clip->linked_id);
    g_free(clip->text.string);
    g_free(clip->text.font_name);
    g_clear_pointer(&clip->extra, json_object_unref);
    g_free(clip);
}

static void marker_free(gpointer data)
{
    ErMarker *marker = data;
    g_free(marker->id);
    g_free(marker->name);
    g_clear_pointer(&marker->extra, json_object_unref);
    g_free(marker);
}

static ErMarker *marker_copy(const ErMarker *source)
{
    ErMarker *marker = g_memdup2(source, sizeof(*source));
    marker->id = g_strdup(source->id);
    marker->name = g_strdup(source->name);
    marker->extra = ref_object(source->extra);
    return marker;
}

static ErTrack *track_copy(const ErTrack *source)
{
    ErTrack *track = g_memdup2(source, sizeof(*source));
    track->id = g_strdup(source->id);
    track->duck_under = g_strdup(source->duck_under);
    track->extra = ref_object(source->extra);
    return track;
}

ErAsset *er_project_copy_asset(const ErAsset *source)
{
    ErAsset *asset = g_memdup2(source, sizeof(*source));
    asset->id = g_strdup(source->id);
    asset->path = g_strdup(source->path);
    asset->relative_path = g_strdup(source->relative_path);
    asset->name = g_strdup(source->name);
    asset->extra = ref_object(source->extra);
    return asset;
}

ErClip *er_project_copy_clip(const ErClip *source)
{
    ErClip *clip = g_memdup2(source, sizeof(*source));
    clip->grade = er_color_grade_copy(source->grade);
    clip->id = g_strdup(source->id);
    clip->track_id = g_strdup(source->track_id);
    clip->asset_id = g_strdup(source->asset_id);
    clip->linked_id = g_strdup(source->linked_id);
    clip->text.string = g_strdup(source->text.string);
    clip->text.font_name = g_strdup(source->text.font_name);
    clip->extra = ref_object(source->extra);
    return clip;
}

static ErProject *project_empty(void)
{
    ErProject *project = g_new0(ErProject, 1);
    project->width = 1920;
    project->height = 1080;
    project->fps = 30;
    project->video_tracks = g_ptr_array_new_with_free_func(track_free);
    project->audio_tracks = g_ptr_array_new_with_free_func(track_free);
    project->assets = g_ptr_array_new_with_free_func((GDestroyNotify)er_asset_free);
    project->clips = g_ptr_array_new_with_free_func(er_project_free_clip);
    project->markers = g_ptr_array_new_with_free_func(marker_free);
    project->folders = g_ptr_array_new_with_free_func(folder_free);
    project->hidden_media = g_ptr_array_new_with_free_func(g_free);
    er_project_clear_range(project);
    return project;
}

ErProject *er_project_new(void)
{
    ErProject *project = project_empty();
    for (guint n = 0; n < 2; n++) {
        ErTrack video = { .kind = ER_VIDEO, .duck_db = ER_TRACK_DUCK_DEFAULT_DB };
        ErTrack audio = { .kind = ER_AUDIO, .duck_db = ER_TRACK_DUCK_DEFAULT_DB };
        ErTrack *v = track_copy(&video);
        ErTrack *a = track_copy(&audio);
        v->id = g_uuid_string_random();
        a->id = g_uuid_string_random();
        g_ptr_array_add(project->video_tracks, v);
        g_ptr_array_add(project->audio_tracks, a);
    }
    return project;
}

ErProject *er_project_copy(const ErProject *source)
{
    ErProject *project = project_empty();
    project->width = source->width;
    project->height = source->height;
    project->fps = source->fps;
    project->settings_locked = source->settings_locked;
    project->hdr = source->hdr;
    project->in_point = source->in_point;
    project->out_point = source->out_point;
    project->directory = g_strdup(source->directory);
    project->export_name = g_strdup(source->export_name);
    project->export_dir = g_strdup(source->export_dir);
    project->extra = ref_object(source->extra);
    project->document_extra = ref_object(source->document_extra);
    project->captions = er_caption_data_copy(source->captions);
    for (guint i = 0; i < source->video_tracks->len; i++)
        g_ptr_array_add(project->video_tracks, track_copy(source->video_tracks->pdata[i]));
    for (guint i = 0; i < source->audio_tracks->len; i++)
        g_ptr_array_add(project->audio_tracks, track_copy(source->audio_tracks->pdata[i]));
    for (guint i = 0; i < source->assets->len; i++)
        g_ptr_array_add(project->assets, er_project_copy_asset(source->assets->pdata[i]));
    for (guint i = 0; i < source->clips->len; i++)
        g_ptr_array_add(project->clips, er_project_copy_clip(source->clips->pdata[i]));
    for (guint i = 0; i < source->markers->len; i++)
        g_ptr_array_add(project->markers, marker_copy(source->markers->pdata[i]));
    for (guint i = 0; i < source->folders->len; i++)
        g_ptr_array_add(project->folders, folder_copy(source->folders->pdata[i]));
    for (guint i = 0; i < source->hidden_media->len; i++)
        g_ptr_array_add(project->hidden_media, g_strdup(source->hidden_media->pdata[i]));
    return project;
}

void er_project_free(ErProject *project)
{
    if (!project)
        return;
    g_free(project->directory);
    g_free(project->export_name);
    g_free(project->export_dir);
    g_ptr_array_unref(project->video_tracks);
    g_ptr_array_unref(project->audio_tracks);
    g_ptr_array_unref(project->assets);
    g_ptr_array_unref(project->clips);
    g_ptr_array_unref(project->markers);
    g_ptr_array_unref(project->folders);
    g_ptr_array_unref(project->hidden_media);
    er_caption_data_free(project->captions);
    g_clear_pointer(&project->extra, json_object_unref);
    g_clear_pointer(&project->document_extra, json_object_unref);
    g_free(project);
}

const ErAsset *er_project_asset(const ErProject *project, const char *id)
{
    if (!id)
        return NULL;
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = project->assets->pdata[i];
        if (same_id(asset->id, id))
            return asset;
    }
    return NULL;
}

static const ErTrack *find_track(const GPtrArray *tracks, const char *id)
{
    for (guint i = 0; i < tracks->len; i++) {
        const ErTrack *track = tracks->pdata[i];
        if (same_id(track->id, id))
            return track;
    }
    return NULL;
}

const ErTrack *er_project_track(const ErProject *project, const char *id)
{
    const ErTrack *track = find_track(project->video_tracks, id);
    return track ? track : find_track(project->audio_tracks, id);
}

const ErClip *er_project_clip(const ErProject *project, const char *id)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (same_id(clip->id, id))
            return clip;
    }
    return NULL;
}

static double clip_end(const ErClip *clip)
{
    return clip->start + clip->duration;
}

double er_project_duration(const ErProject *project)
{
    double end = 0;
    for (guint i = 0; i < project->clips->len; i++)
        end = MAX(end, clip_end(project->clips->pdata[i]));
    return end;
}

gboolean er_project_update_sequence(ErProject *project, int width, int height, double fps,
                                    gboolean hdr, gboolean *changed, GError **error)
{
    if (changed)
        *changed = FALSE;
    const ErProject profile = { .width = width, .height = height, .fps = fps };
    if (!valid_profile(&profile) || er_project_duration(project) > er_project_time_limit(&profile))
        return edit_error(error, "序列尺寸或帧率无效。");
    if (hdr && ((width % 2) || (height % 2)))
        return edit_error(error, "HDR 序列的宽度和高度必须是偶数。");
    hdr = !!hdr;
    if (project->width == width && project->height == height && project->fps == fps &&
        project->hdr == hdr && project->settings_locked)
        return TRUE;

    project->width = width;
    project->height = height;
    project->fps = fps;
    project->hdr = hdr;
    project->settings_locked = TRUE;
    if (changed)
        *changed = TRUE;
    return TRUE;
}

double er_sequence_standard_fps(double fps)
{
    static const double rates[] = {23.976, 24, 25, 29.97, 30, 50, 59.94, 60, 100, 119.88, 120};
    if (!isfinite(fps))
        return NAN;
    if (fps <= 1)
        return 30;
    if (fps >= rates[G_N_ELEMENTS(rates) - 1])
        return rates[G_N_ELEMENTS(rates) - 1];
    double closest = rates[0];
    for (guint i = 1; i < G_N_ELEMENTS(rates); i++) {
        if (fabs(rates[i] - fps) < fabs(closest - fps))
            closest = rates[i];
    }
    return closest;
}

const ErMarker *er_project_marker(const ErProject *project, const char *id)
{
    for (guint i = 0; i < project->markers->len; i++) {
        const ErMarker *marker = project->markers->pdata[i];
        if (same_id(marker->id, id))
            return marker;
    }
    return NULL;
}

static double snap_frame(const ErProject *project, double time)
{
    return round(time * project->fps) / project->fps;
}

static gboolean valid_point(const ErProject *project, double time)
{
    return time >= 0 && time <= er_project_time_limit(project);
}

const ErMarker *er_project_marker_at(const ErProject *project, double time)
{
    time = snap_frame(project, time);
    for (guint i = 0; i < project->markers->len; i++) {
        const ErMarker *marker = project->markers->pdata[i];
        if (fabs(marker->time - time) < 0.5 / project->fps)
            return marker;
    }
    return NULL;
}

const ErMarker *er_project_add_marker(ErProject *project, double time)
{
    if (!valid_point(project, time))
        return NULL;
    const ErMarker *existing = er_project_marker_at(project, time);
    if (existing)
        return existing;
    ErMarker *marker = g_new0(ErMarker, 1);
    marker->id = g_uuid_string_random();
    marker->name = g_strdup_printf("Marker %u", project->markers->len + 1);
    marker->time = snap_frame(project, time);
    marker->tint = ER_MARKER_YELLOW;
    g_ptr_array_add(project->markers, marker);
    return marker;
}

gboolean er_project_update_marker(ErProject *project, const char *id, double time,
                                  const char *name, ErMarkerTint tint)
{
    if (!valid_point(project, time) || !name || !g_utf8_validate(name, -1, NULL) ||
        (unsigned)tint >= ER_MARKER_TINT_COUNT)
        return FALSE;
    for (guint i = 0; i < project->markers->len; i++) {
        ErMarker *marker = project->markers->pdata[i];
        if (!same_id(marker->id, id))
            continue;
        double snapped = time == marker->time ? time : snap_frame(project, time);
        if (marker->time == snapped && marker->tint == tint && g_str_equal(marker->name, name))
            return FALSE;
        marker->time = snapped;
        marker->tint = tint;
        char *replacement = g_strdup(name);
        g_free(marker->name);
        marker->name = replacement;
        return TRUE;
    }
    return FALSE;
}

gboolean er_project_remove_marker(ErProject *project, const char *id)
{
    for (guint i = 0; i < project->markers->len; i++) {
        const ErMarker *marker = project->markers->pdata[i];
        if (same_id(marker->id, id)) {
            g_ptr_array_remove_index(project->markers, i);
            return TRUE;
        }
    }
    return FALSE;
}

void er_project_move_range_edge(ErProject *project, gboolean is_in, double time)
{
    if (!valid_point(project, time))
        return;
    time = snap_frame(project, time);
    if (is_in)
        project->in_point = time;
    else
        project->out_point = time;
}

void er_project_set_range_edge(ErProject *project, gboolean is_in, double time)
{
    if (!valid_point(project, time))
        return;
    er_project_move_range_edge(project, is_in, time);
    if (project->in_point >= project->out_point)
        *(is_in ? &project->out_point : &project->in_point) = NAN;
}

void er_project_clear_range(ErProject *project)
{
    project->in_point = NAN;
    project->out_point = NAN;
}

gboolean er_project_range(const ErProject *project, double *start, double *end)
{
    if (isnan(project->in_point) && isnan(project->out_point))
        return FALSE;
    double a = isnan(project->in_point) ? 0 : project->in_point;
    double b = isnan(project->out_point) ? er_project_duration(project) : project->out_point;
    *start = MIN(a, b);
    *end = MAX(a, b);
    return (*end - *start) * project->fps >= 1 - edit_epsilon;
}

static const char *const fade_curve_names[] = {"linear", "easeIn", "easeOut", "smooth"};

/* Swift clampFades: both fades stay inside the clip, and the out fade leaves room for the in fade. */
void er_clip_clamp_fades(ErClip *clip)
{
    clip->fade_in = MIN(MAX(0, clip->fade_in), clip->duration);
    clip->fade_out = MIN(MAX(0, clip->fade_out), clip->duration - clip->fade_in);
}

ErProject *er_project_crop(const ErProject *project, double start, double end)
{
    if (!valid_point(project, start) || !valid_point(project, end) || end <= start)
        return NULL;
    ErProject *crop = er_project_copy(project);
    er_project_clear_range(crop);
    for (guint i = crop->clips->len; i > 0;) {
        ErClip *clip = crop->clips->pdata[--i];
        double first = MAX(start, clip->start);
        double last = MIN(end, clip_end(clip));
        if (last <= first + edit_epsilon) {
            g_ptr_array_remove_index(crop->clips, i);
            continue;
        }
        const ErAsset *asset = er_project_asset(crop, clip->asset_id);
        if (asset && asset->kind != ER_MEDIA_IMAGE)
            clip->source_start = MAX(0, er_clip_source_time(clip, first));
        double shift = first - clip->start;
        clip->start = first - start;
        clip->duration = last - first;
        er_clip_clamp_fades(clip);
        er_clip_fit_transform(clip, shift);
    }
    for (guint i = crop->markers->len; i > 0;) {
        ErMarker *marker = crop->markers->pdata[--i];
        if (marker->time < start || marker->time > end)
            g_ptr_array_remove_index(crop->markers, i);
        else
            marker->time -= start;
    }
    return crop;
}

gboolean er_project_track_audible(const ErProject *project, const ErTrack *track)
{
    if (track->kind != ER_AUDIO || track->muted)
        return FALSE;
    if (track->solo)
        return TRUE;
    for (guint i = 0; i < project->audio_tracks->len; i++) {
        const ErTrack *other = project->audio_tracks->pdata[i];
        if (other->solo)
            return FALSE;
    }
    return TRUE;
}

static gboolean valid_asset(const ErAsset *asset)
{
    if (!asset->path || !*asset->path || !g_utf8_validate(asset->path, -1, NULL) ||
        !asset->name || !*asset->name || !g_utf8_validate(asset->name, -1, NULL) ||
        !isfinite(asset->duration) || asset->duration < 0 ||
        !isfinite(asset->fps) || asset->fps < 0 || asset->width < 0 || asset->height < 0)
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

const ErAsset *er_project_add_asset(ErProject *project, const ErAsset *source, GError **error)
{
    if (!source || !source->path || !*source->path) {
        edit_error(error, "素材路径缺失。");
        return NULL;
    }
    g_autofree char *path = g_canonicalize_filename(source->path, NULL);
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *existing = project->assets->pdata[i];
        if (same_native_path(path, existing->path))
            return existing;
    }

    g_autoptr(ErAsset) asset = er_project_copy_asset(source);
    g_free(asset->path);
    asset->path = g_steal_pointer(&path);
    if (!asset->name || !*asset->name) {
        g_free(asset->name);
        asset->name = g_path_get_basename(asset->path);
    }
    if (!valid_asset(asset)) {
        edit_error(error, "素材元数据无效。");
        return NULL;
    }
    if (!asset->id || !g_uuid_string_is_valid(asset->id) || er_project_asset(project, asset->id)) {
        g_free(asset->id);
        asset->id = g_uuid_string_random();
    }
    ErAsset *added = g_steal_pointer(&asset);
    g_ptr_array_add(project->assets, added);
    return added;
}

static gboolean is_source_clip(const ErProject *project, const ErClip *clip)
{
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    return !clip->freeze && asset && asset->kind != ER_MEDIA_IMAGE;
}

static void trim_head(const ErProject *project, ErClip *clip, double start)
{
    double shift = start - clip->start;
    if (is_source_clip(project, clip))
        clip->source_start = MAX(0, er_clip_source_time(clip, start));
    clip->duration = clip_end(clip) - start;
    clip->start = start;
    er_clip_clamp_fades(clip);
    er_clip_fit_transform(clip, shift);
}

static ErClip *right_piece(const ErProject *project, const ErClip *clip, double start)
{
    ErClip *right = er_project_copy_clip(clip);
    g_free(right->id);
    right->id = g_uuid_string_random();
    right->fade_in = 0;
    trim_head(project, right, start);
    return right;
}

static gint compare_clips(gconstpointer first, gconstpointer second)
{
    const ErClip *a = *(ErClip *const *)first;
    const ErClip *b = *(ErClip *const *)second;
    int tracks = g_ascii_strcasecmp(a->track_id, b->track_id);
    if (tracks)
        return tracks;
    return (a->start > b->start) - (a->start < b->start);
}

void er_project_sort_clips(ErProject *project)
{
    g_ptr_array_sort(project->clips, compare_clips);
}

static ErClip *make_clip(const ErAsset *asset, const ErTrack *track, const char *link,
                         double start, double duration)
{
    ErClip *clip = g_new0(ErClip, 1);
    clip->id = g_uuid_string_random();
    clip->track_id = g_strdup(track->id);
    clip->asset_id = asset ? g_strdup(asset->id) : NULL;
    clip->linked_id = g_strdup(link);
    clip->start = start;
    clip->duration = duration;
    clip->speed = 1;
    clip->transform = er_clip_transform_default();
    clip->color = default_solid_color;
    return clip;
}

static void remember_split_link(GHashTable *groups, ErClip *right, const ErClip *placed)
{
    if (!right->linked_id)
        return;
    g_autofree char *link = g_ascii_strdown(right->linked_id, -1);
    g_autofree char *key = g_strdup_printf("%s|%.0f|%.0f", link,
                                         round(placed->start * 1000), round(clip_end(placed) * 1000));
    GPtrArray *pieces = g_hash_table_lookup(groups, key);
    if (!pieces) {
        pieces = g_ptr_array_new_with_free_func(g_free);
        g_hash_table_insert(groups, g_steal_pointer(&key), pieces);
    }
    g_ptr_array_add(pieces, g_strdup(right->id));
    g_clear_pointer(&right->linked_id, g_free);
}

static void reconnect_overwrite_pieces(ErProject *project, GHashTable *groups)
{
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, groups);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        GPtrArray *pieces = value;
        gboolean video = FALSE, audio = FALSE;
        g_autoptr(GPtrArray) survivors = g_ptr_array_new();
        for (guint i = 0; i < pieces->len; i++) {
            ErClip *piece = (ErClip *)er_project_clip(project, pieces->pdata[i]);
            if (!piece)
                continue;
            g_ptr_array_add(survivors, piece);
            if (er_project_track(project, piece->track_id)->kind == ER_VIDEO)
                video = TRUE;
            else
                audio = TRUE;
        }
        if (video && audio) {
            g_autofree char *link = g_uuid_string_random();
            for (guint i = 0; i < survivors->len; i++) {
                ErClip *piece = survivors->pdata[i];
                piece->linked_id = g_strdup(link);
            }
        }
    }
}

static void overwrite_range(ErProject *project, const ErClip *placed, GHashTable *groups)
{
    double start = placed->start;
    double end = clip_end(placed);
    for (guint i = project->clips->len; i > 0;) {
        ErClip *clip = project->clips->pdata[--i];
        if (!same_id(clip->track_id, placed->track_id) || clip_end(clip) <= start + edit_epsilon ||
            clip->start >= end - edit_epsilon)
            continue;
        gboolean keep_head = clip->start < start - edit_epsilon;
        gboolean keep_tail = clip_end(clip) > end + edit_epsilon;
        if (keep_head && keep_tail) {
            ErClip *right = right_piece(project, clip, end);
            remember_split_link(groups, right, placed);
            g_ptr_array_add(project->clips, right);
        }
        if (keep_head) {
            clip->fade_out = 0;
            clip->duration = start - clip->start;
            er_clip_clamp_fades(clip);
            er_clip_fit_transform(clip, 0);
        } else if (keep_tail) {
            trim_head(project, clip, end);
        } else
            g_ptr_array_remove_index(project->clips, i);
    }
}

void er_project_overwrite_clips(ErProject *project, GPtrArray *placed)
{
    g_autoptr(GHashTable) groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                                        (GDestroyNotify)g_ptr_array_unref);
    for (guint i = 0; i < placed->len; i++)
        overwrite_range(project, placed->pdata[i], groups);
    reconnect_overwrite_pieces(project, groups);
    while (placed->len)
        g_ptr_array_add(project->clips, g_ptr_array_steal_index_fast(placed, placed->len - 1));
    er_project_sort_clips(project);
}

const ErClip *er_project_place_span(ErProject *project, const char *asset_id, const char *track_id,
                                    const char *audio_track_id, double start, double source_start,
                                    double duration, GError **error)
{
    const ErAsset *asset = er_project_asset(project, asset_id);
    const ErTrack *track = er_project_track(project, track_id);
    if (!asset || !track || track->locked ||
        (track->kind == ER_AUDIO ? !asset->has_audio : asset->kind == ER_MEDIA_AUDIO)) {
        edit_error(error, "素材与目标轨道不匹配，或轨道已锁定。");
        return NULL;
    }
    const ErTrack *audio = NULL;
    if (audio_track_id && track->kind == ER_VIDEO && asset->has_audio) {
        audio = er_project_track(project, audio_track_id);
        if (!audio || audio->kind != ER_AUDIO || audio->locked) {
            edit_error(error, "目标音轨不可用。");
            return NULL;
        }
    }
    if (!valid_profile(project)) {
        edit_error(error, "序列尺寸或帧率无效。");
        return NULL;
    }
    if (isnan(duration))
        duration = er_project_placement_duration(project, asset);
    const double limit = er_project_time_limit(project);
    if (!isfinite(start) || start < 0 || !isfinite(duration) || start + duration > limit ||
        start + duration <= start || source_start < 0 || !isfinite(source_start) ||
        (asset->kind != ER_MEDIA_IMAGE &&
         (source_start >= asset->duration || source_start + duration > limit))) {
        edit_error(error, "放置时间无效。");
        return NULL;
    }
    g_autofree char *link = audio ? g_uuid_string_random() : NULL;
    ErClip *placed = make_clip(asset, track, link, start, duration);
    placed->source_start = source_start;
    g_autoptr(GPtrArray) placements = g_ptr_array_new();
    g_ptr_array_add(placements, placed);
    if (audio) {
        ErClip *partner = make_clip(asset, audio, link, start, duration);
        partner->source_start = source_start;
        g_ptr_array_add(placements, partner);
    }
    er_project_overwrite_clips(project, placements);
    return placed;
}

const ErClip *er_project_place(ErProject *project, const char *asset_id, const char *track_id,
                              const char *audio_track_id, double start, GError **error)
{
    return er_project_place_span(project, asset_id, track_id, audio_track_id, start, 0, NAN, error);
}

static ErClip *add_generated_clip(ErProject *project, ErClipKind kind, double at, double duration,
                                  const char *track_id, GError **error)
{
    if (!valid_profile(project) || !isfinite(at) || at < 0 || !isfinite(duration) ||
        duration <= edit_epsilon || at + duration <= at || at + duration > er_project_time_limit(project)) {
        edit_error(error, "生成片段的位置或时长无效。");
        return NULL;
    }
    const ErTrack *track = NULL;
    double first = at;
    if (track_id) {
        track = er_project_track(project, track_id);
        if (!track || track->kind != ER_VIDEO || track->locked) {
            edit_error(error, "目标轨道不存在或已锁定。");
            return NULL;
        }
    } else {
        double earliest = INFINITY;
        double limit = er_project_time_limit(project);
        for (guint i = 0; i < project->video_tracks->len; i++) {
            const ErTrack *candidate = project->video_tracks->pdata[i];
            if (candidate->locked)
                continue;
            double start = at;
            for (guint n = 0; n < project->clips->len; n++) {
                const ErClip *clip = project->clips->pdata[n];
                if (same_id(clip->track_id, candidate->id) &&
                    clip->start < start + duration - edit_epsilon &&
                    clip_end(clip) > start + edit_epsilon)
                    start = clip_end(clip);
            }
            if (start + duration <= limit && start < earliest - 1e-9) {
                track = candidate;
                earliest = start;
            }
        }
        if (!track) {
            track = er_project_add_track(project, ER_VIDEO, error);
            if (!track)
                return NULL;
        } else {
            first = earliest;
        }
    }
    ErClip *clip = make_clip(NULL, track, NULL, first, duration);
    clip->kind = kind;
    g_autoptr(GPtrArray) placements = g_ptr_array_new();
    g_ptr_array_add(placements, clip);
    er_project_overwrite_clips(project, placements);
    return clip;
}

const ErClip *er_project_add_solid(ErProject *project, double at, double duration,
                                  const ErColor *color, const char *track_id, GError **error)
{
    if (color && !valid_color(*color)) {
        edit_error(error, "颜色分量必须在 0 到 1 之间。");
        return NULL;
    }
    ErClip *clip = add_generated_clip(project, ER_CLIP_SOLID, at, duration, track_id, error);
    if (clip && color)
        clip->color = *color;
    return clip;
}

const ErClip *er_project_add_text(ErProject *project, double at, double duration,
                                 const ErTextStyle *style, const char *track_id, GError **error)
{
    if (!style)
        style = &default_text;
    if (!valid_text_style(style)) {
        edit_error(error, "文本样式无效。");
        return NULL;
    }
    ErClip *clip = add_generated_clip(project, ER_CLIP_TEXT, at, duration, track_id, error);
    if (clip)
        set_text_style(clip, style);
    return clip;
}

static gboolean in_edit_group(const ErProject *project, const ErClip *selected, const ErClip *clip)
{
    return (selected == clip || same_id(selected->linked_id, clip->linked_id)) &&
           !er_project_track(project, clip->track_id)->locked;
}

static const ErClip *editable_clip(const ErProject *project, const char *clip_id, GError **error)
{
    const ErClip *clip = er_project_clip(project, clip_id);
    if (!clip || er_project_track(project, clip->track_id)->locked) {
        edit_error(error, "片段不存在，或片段所在轨道已锁定。");
        return NULL;
    }
    return clip;
}

gboolean er_project_set_solid_color(ErProject *project, const char *clip_id,
                                    const ErColor *color, GError **error)
{
    ErClip *clip = (ErClip *)editable_clip(project, clip_id, error);
    if (!clip)
        return FALSE;
    if (clip->kind != ER_CLIP_SOLID || !color || !valid_color(*color))
        return edit_error(error, "颜色无效，或所选片段不是纯色片段。");
    if (same_color(clip->color, *color))
        return FALSE;
    clip->color = *color;
    return TRUE;
}

gboolean er_project_set_text_style(ErProject *project, const char *clip_id,
                                   const ErTextStyle *style, GError **error)
{
    ErClip *clip = (ErClip *)editable_clip(project, clip_id, error);
    if (!clip)
        return FALSE;
    if (clip->kind != ER_CLIP_TEXT || !valid_text_style(style))
        return edit_error(error, "文本样式无效，或所选片段不是文本片段。");
    if (same_text_style(&clip->text, style))
        return FALSE;
    set_text_style(clip, style);
    return TRUE;
}

static gboolean can_split(const ErProject *project, const ErClip *clip, double at)
{
    double minimum = 0.5 / project->fps;
    return at > clip->start + minimum && at < clip_end(clip) - minimum;
}

gboolean er_project_split_matching(ErProject *project, double at, ErClipPredicate matches, gpointer data)
{
    g_autoptr(GHashTable) right_links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    guint original_count = project->clips->len;
    for (guint i = 0; i < original_count; i++) {
        ErClip *clip = project->clips->pdata[i];
        if (!can_split(project, clip, at) || !matches(clip, data))
            continue;
        ErClip *right = right_piece(project, clip, at);
        if (clip->linked_id) {
            g_autofree char *key = g_ascii_strdown(clip->linked_id, -1);
            const char *new_link = g_hash_table_lookup(right_links, key);
            if (!new_link) {
                char *created = g_uuid_string_random();
                new_link = created;
                g_hash_table_insert(right_links, g_steal_pointer(&key), created);
            }
            g_free(right->linked_id);
            right->linked_id = g_strdup(new_link);
        }
        clip->fade_out = 0;
        clip->duration = at - clip->start;
        er_clip_clamp_fades(clip);
        er_clip_fit_transform(clip, 0);
        g_ptr_array_add(project->clips, right);
    }
    if (project->clips->len == original_count)
        return FALSE;
    er_project_sort_clips(project);
    return TRUE;
}

typedef struct {
    const ErProject *project;
    const ErClip *selected;
} ClipGroup;

static gboolean in_split_group(const ErClip *clip, gpointer data)
{
    const ClipGroup *group = data;
    return in_edit_group(group->project, group->selected, clip);
}

gboolean er_project_split(ErProject *project, const char *clip_id, double at, GError **error)
{
    const ErClip *selected = editable_clip(project, clip_id, error);
    if (!selected)
        return FALSE;
    if (!can_split(project, selected, at))
        return edit_error(error, "切点必须位于片段内部。");
    ClipGroup group = { project, selected };
    return er_project_split_matching(project, at, in_split_group, &group);
}

char *er_project_insert_freeze(ErProject *project, const char *clip_id, double time, double hold,
                               GError **error)
{
    const ErClip *selected = editable_clip(project, clip_id, error);
    if (!selected)
        return NULL;
    const ErAsset *asset = er_project_asset(project, selected->asset_id);
    const ErTrack *track = er_project_track(project, selected->track_id);
    time = round(time * project->fps) / project->fps;
    hold = round(hold * project->fps) / project->fps;
    double limit = er_project_time_limit(project);
    if (track->kind != ER_VIDEO || asset->kind != ER_MEDIA_VIDEO || selected->freeze ||
        !isfinite(time) || !isfinite(hold) || hold <= 0 ||
        time < selected->start - edit_epsilon || time >= clip_end(selected) - edit_epsilon ||
        time + hold > limit) {
        edit_error(error, "请在未锁定的视频片段内选择一帧和有效的冻结时长。");
        return NULL;
    }

    double source = er_clip_source_time(selected, time);
    if (selected->reversed)
        source = MAX(0, asset->duration - source - 1e-6);
    if (source >= asset->duration)
        source = MAX(0, asset->duration - 1 / project->fps);
    g_autoptr(GPtrArray) clips = g_ptr_array_new_with_free_func(er_project_free_clip);
    g_autoptr(GHashTable) tracks = g_hash_table_new(g_direct_hash, g_direct_equal);
    ErClip *selected_copy = NULL;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        ErClip *copy = er_project_copy_clip(clip);
        g_ptr_array_add(clips, copy);
        if (clip == selected)
            selected_copy = copy;
        if (in_edit_group(project, selected, clip))
            g_hash_table_add(tracks, (gpointer)er_project_track(project, clip->track_id));
    }

    ErProject draft = *project;
    draft.clips = clips;
    ClipGroup group = { &draft, selected_copy };
    er_project_split_matching(&draft, time, in_split_group, &group);
    g_autoptr(GHashTable) moving = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_autoptr(GHashTable) links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < clips->len; i++) {
        ErClip *clip = clips->pdata[i];
        const ErTrack *lane = er_project_track(project, clip->track_id);
        if (clip->start < time - edit_epsilon || !g_hash_table_contains(tracks, lane))
            continue;
        g_hash_table_add(moving, clip);
        if (clip->linked_id)
            g_hash_table_add(links, g_ascii_strdown(clip->linked_id, -1));
    }

    g_autoptr(GPtrArray) placed = g_ptr_array_new_with_free_func(er_project_free_clip);
    for (guint i = clips->len; i > 0;) {
        ErClip *clip = clips->pdata[--i];
        const ErTrack *lane = er_project_track(project, clip->track_id);
        g_autofree char *link = clip->linked_id ? g_ascii_strdown(clip->linked_id, -1) : NULL;
        if (lane->locked || !(g_hash_table_contains(moving, clip) ||
                             (link && g_hash_table_contains(links, link))))
            continue;
        if (clip_end(clip) + hold > limit) {
            edit_error(error, "冻结帧会将后续片段移出时间线范围。");
            return NULL;
        }
        clip->start += hold;
        g_ptr_array_add(placed, g_ptr_array_steal_index_fast(clips, i));
    }
    ErClip *frozen = make_clip(asset, track, NULL, time, hold);
    frozen->freeze = TRUE;
    frozen->source_start = MAX(0, source);
    frozen->has_transform = selected->has_transform;
    frozen->transform = selected->transform;
    frozen->grade = er_color_grade_copy(selected->grade);
    er_clip_fit_transform(frozen, 0);
    g_ptr_array_add(placed, frozen);
    er_project_overwrite_clips(&draft, placed);
    g_ptr_array_unref(project->clips);
    project->clips = g_steal_pointer(&clips);
    return g_strdup(frozen->id);
}

typedef struct {
    ErClip *clip;
    double start;
    double end;
    double source_start;
} Trim;

static gboolean time_ranges_overlap(double start_a, double end_a, double start_b, double end_b)
{
    return start_a < end_b - edit_epsilon && start_b < end_a - edit_epsilon;
}

gboolean er_project_trim(ErProject *project, const char *clip_id, double start, double end,
                         GError **error)
{
    const ErClip *selected = editable_clip(project, clip_id, error);
    if (!selected)
        return FALSE;
    if (!isfinite(start) || !isfinite(end))
        return edit_error(error, "修剪时间无效。");

    double head_delta = start - selected->start;
    double tail_delta = end - clip_end(selected);
    double min_duration = MAX(1.0 / 60, 1 / project->fps);
    g_autoptr(GArray) trims = g_array_new(FALSE, FALSE, sizeof(Trim));
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        if (!in_edit_group(project, selected, clip))
            continue;
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        Trim trim = { clip, clip->start + head_delta, clip_end(clip) + tail_delta, clip->source_start };
        gboolean plays_source = is_source_clip(project, clip);
        if (plays_source)
            trim.source_start = er_clip_source_time(clip, trim.start);
        double duration = trim.end - trim.start;
        double source_end = er_clip_source_time(clip, trim.end);
        double old_source_end = clip->source_start + er_clip_source_length(clip);
        if (trim.start < -edit_epsilon || !isfinite(duration) || duration <= edit_epsilon ||
            trim.end > er_project_time_limit(project) ||
            duration < MIN(min_duration, clip->duration) - edit_epsilon ||
            trim.source_start < -edit_epsilon ||
            (plays_source && (trim.source_start >= asset->duration ||
                              source_end > er_project_time_limit(project) ||
                              source_end > MAX(asset->duration, old_source_end) + edit_epsilon)))
            return edit_error(error, "修剪超出素材范围或片段最短时长。");
        g_array_append_val(trims, trim);
    }

    for (guint i = 0; i < trims->len; i++) {
        const Trim *trim = &g_array_index(trims, Trim, i);
        for (guint j = 0; j < project->clips->len; j++) {
            const ErClip *other = project->clips->pdata[j];
            if (other == trim->clip || !same_id(other->track_id, trim->clip->track_id))
                continue;
            gboolean moves = in_edit_group(project, selected, other);
            double other_start = other->start + (moves ? head_delta : 0);
            double other_end = clip_end(other) + (moves ? tail_delta : 0);
            if (time_ranges_overlap(trim->start, trim->end, other_start, other_end))
                return edit_error(error, "修剪会与同一轨道上的其他片段重叠。");
        }
    }

    for (guint i = 0; i < trims->len; i++) {
        const Trim *trim = &g_array_index(trims, Trim, i);
        double old_start = trim->clip->start;
        trim->clip->start = MAX(0, trim->start);
        trim->clip->duration = trim->end - trim->clip->start;
        trim->clip->source_start = MAX(0, trim->source_start);
        er_clip_clamp_fades(trim->clip);
        er_clip_fit_transform(trim->clip, trim->clip->start - old_start);
    }
    er_project_sort_clips(project);
    return TRUE;
}

double er_fade_curve_apply(ErFadeCurve curve, double x)
{
    if (x <= 0)
        return 0;
    if (x >= 1)
        return 1;
    switch (curve) {
    case ER_FADE_EASE_IN:
        return x * x * x;
    case ER_FADE_EASE_OUT:
        return 1 - (1 - x) * (1 - x) * (1 - x);
    case ER_FADE_SMOOTH:
        return x * x * (3 - 2 * x);
    case ER_FADE_LINEAR:
    default:
        return x;
    }
}

double er_clip_fade_gain(const ErClip *clip, double time)
{
    double gain = 1.0;
    if (clip->fade_in > 0)
        gain = MIN(gain, er_fade_curve_apply(clip->fade_in_curve,
                                             (time - clip->start) / clip->fade_in));
    if (clip->fade_out > 0)
        gain = MIN(gain, er_fade_curve_apply(clip->fade_out_curve,
                                             (clip_end(clip) - time) / clip->fade_out));
    return gain;
}

gboolean er_project_set_fade(ErProject *project, const char *clip_id, double fade_in,
                             double fade_out, ErFadeCurve in_curve, ErFadeCurve out_curve,
                             GError **error)
{
    ErClip *clip = (ErClip *)editable_clip(project, clip_id, error);
    if (!clip)
        return FALSE;
    if (!isfinite(fade_in) || !isfinite(fade_out) || fade_in < 0 || fade_out < 0 ||
        in_curve < ER_FADE_LINEAR || in_curve > ER_FADE_SMOOTH ||
        out_curve < ER_FADE_LINEAR || out_curve > ER_FADE_SMOOTH)
        return edit_error(error, "淡变时长或曲线无效。");
    clip->fade_in = fade_in;
    clip->fade_out = fade_out;
    clip->fade_in_curve = in_curve;
    clip->fade_out_curve = out_curve;
    er_clip_clamp_fades(clip);
    return TRUE;
}

gboolean er_project_remove(ErProject *project, const char *clip_id, GError **error)
{
    const ErClip *selected = editable_clip(project, clip_id, error);
    if (!selected)
        return FALSE;
    g_autofree char *id = g_strdup(selected->id);
    g_autofree char *link = g_strdup(selected->linked_id);
    for (guint i = project->clips->len; i > 0;) {
        const ErClip *clip = project->clips->pdata[--i];
        if ((same_id(id, clip->id) || same_id(link, clip->linked_id)) &&
            !er_project_track(project, clip->track_id)->locked)
            g_ptr_array_remove_index(project->clips, i);
    }
    return TRUE;
}

static JsonNode *member(JsonObject *object, const char *key)
{
    JsonNode *node = json_object_get_member(object, key);
    return node && !JSON_NODE_HOLDS_NULL(node) ? node : NULL;
}

static const char *string_member(JsonObject *object, const char *key)
{
    JsonNode *node = member(object, key);
    return node && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : NULL;
}

static double number_member(JsonObject *object, const char *key, double fallback)
{
    JsonNode *node = member(object, key);
    if (!node)
        return fallback;
    GType type = json_node_get_value_type(node);
    return type == G_TYPE_DOUBLE || type == G_TYPE_INT64 ? json_node_get_double(node) : NAN;
}

static int int_member(JsonObject *object, const char *key)
{
    double value = number_member(object, key, NAN);
    return value >= 0 && value <= G_MAXINT && trunc(value) == value ? (int)value : -1;
}

static gboolean read_bool(JsonObject *object, const char *key, gboolean *result)
{
    JsonNode *node = member(object, key);
    if (node && json_node_get_value_type(node) != G_TYPE_BOOLEAN)
        return FALSE;
    *result = node ? json_node_get_boolean(node) : FALSE;
    return TRUE;
}

static JsonObject *object_node(JsonNode *node)
{
    return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

static JsonArray *array_member(JsonObject *object, const char *key)
{
    JsonNode *node = member(object, key);
    return node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
}

static gboolean valid_id(const char *id)
{
    return id && g_uuid_string_is_valid(id);
}

static gboolean file_error(GError **error, const char *field)
{
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "工程字段无效（%s）。", field);
    return FALSE;
}

static gboolean unsupported(GError **error, const char *field)
{
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "此工程使用了当前版本尚未实现的功能（%s）。", field);
    return FALSE;
}

static gboolean read_fade_curve(JsonObject *object, const char *key, ErFadeCurve *curve,
                                GError **error)
{
    JsonNode *node = member(object, key);
    if (!node) {
        *curve = ER_FADE_LINEAR;
        return TRUE;
    }
    const char *name = string_member(object, key);
    for (guint i = 0; name && i < G_N_ELEMENTS(fade_curve_names); i++) {
        if (g_str_equal(name, fade_curve_names[i])) {
            *curve = (ErFadeCurve)i;
            return TRUE;
        }
    }
    return file_error(error, key);
}

static gboolean is_separator(char value)
{
    return value == '/' || value == '\\';
}

static gboolean windows_path(const char *path)
{
    return (g_ascii_isalpha(path[0]) && path[1] == ':') ||
           (is_separator(path[0]) && is_separator(path[1]));
}

static gboolean same_windows_component(const char *left, gsize left_length,
                                       const char *right, gsize right_length)
{
    const char *left_end = left + left_length, *right_end = right + right_length;
    while (left < left_end && right < right_end) {
        gunichar a = g_utf8_get_char_validated(left, left_end - left);
        gunichar b = g_utf8_get_char_validated(right, right_end - right);
        if (a >= (gunichar)-2 || b >= (gunichar)-2 || g_unichar_toupper(a) != g_unichar_toupper(b))
            return FALSE;
        left = g_utf8_next_char(left);
        right = g_utf8_next_char(right);
    }
    return left == left_end && right == right_end;
}

const char *er_media_path_suffix(const char *root, const char *path)
{
    if (!root || !*root || !path || !*path)
        return NULL;
    gboolean windows = windows_path(root);
    if (windows && is_separator(root[0]) && !windows_path(path))
        return NULL;
    const char *separators = windows ? "/\\" : "/";
    while (*root) {
        gsize root_length = strcspn(root, separators);
        gsize path_length = strcspn(path, separators);
        gboolean equal = root_length == path_length && strncmp(root, path, root_length) == 0;
        if (!equal && (!windows || !same_windows_component(root, root_length, path, path_length)))
            return NULL;
        root += root_length;
        path += path_length;
        root += strspn(root, separators);
        path += strspn(path, separators);
    }
    return path;
}

static gboolean native_absolute_path(const char *path)
{
    if (!path || !*path)
        return FALSE;
#ifdef G_OS_WIN32
    return (g_ascii_isalpha(path[0]) && path[1] == ':' && is_separator(path[2])) ||
           (is_separator(path[0]) && is_separator(path[1]));
#else
    return g_path_is_absolute(path);
#endif
}

static char *canonical_recovery_origin(const char *origin)
{
    if (!native_absolute_path(origin))
        return NULL;
#ifdef G_OS_WIN32
    g_autofree char *native = g_strdup(origin);
    g_strdelimit(native, "/", '\\');
    if (g_str_has_prefix(native, "\\\\.\\"))
        return NULL;
    if (g_str_has_prefix(native, "\\\\?\\")) {
        const char *extended = native + 4;
        if (!(g_ascii_isalpha(extended[0]) && extended[1] == ':' && extended[2] == '\\') &&
            g_ascii_strncasecmp(extended, "UNC\\", 4) != 0)
            return NULL;
    }
#endif
    g_autofree char *canonical = g_canonicalize_filename(origin, NULL);
    const char *name = g_path_skip_root(canonical);
    return name && *name ? g_steal_pointer(&canonical) : NULL;
}

static gboolean valid_relative_path(const char *path)
{
    return path && *path && !is_separator(path[0]) && path[1] != ':';
}

static char *relative_to_absolute(const char *path, const char *directory)
{
    if (!directory || !valid_relative_path(path))
        return NULL;
    return g_canonicalize_filename(path, directory);
}

static char *relative_from_absolute(const char *path, const char *directory)
{
    if (!native_absolute_path(path))
        return NULL;
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFile) ancestor = g_file_new_for_path(directory);
    g_autoptr(GString) prefix = g_string_new(NULL);
    while (ancestor) {
        if (g_file_equal(ancestor, file))
            return g_strdup(prefix->len ? prefix->str : ".");
        g_autofree char *relative = g_file_get_relative_path(ancestor, file);
        if (relative) {
#ifdef G_OS_WIN32
            g_strdelimit(relative, "\\", '/');
#endif
            return g_strconcat(prefix->str, relative, NULL);
        }
        GFile *parent = g_file_get_parent(ancestor);
        g_object_unref(ancestor);
        ancestor = parent;
        g_string_append(prefix, "../");
    }
    return NULL;
}

static gboolean load_tracks(ErProject *project, JsonArray *array, ErTrackKind kind, GError **error)
{
    if (!array)
        return file_error(error, kind == ER_VIDEO ? "videoTracks" : "audioTracks");
    GPtrArray *tracks = kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
    for (guint i = 0; i < json_array_get_length(array); i++) {
        JsonObject *object = object_node(json_array_get_element(array, i));
        if (!object)
            return file_error(error, "track");
        const char *id = string_member(object, "id");
        const char *label = string_member(object, "kind");
        const char *under = string_member(object, "duckUnder");
        ErTrack track = { .kind = kind, .extra = object };
        track.gain_db = number_member(object, "gainDB", 0);
        track.duck_db = number_member(object, "duckDB", ER_TRACK_DUCK_DEFAULT_DB);
        if (!valid_id(id) || er_project_track(project, id) ||
            g_strcmp0(label, kind == ER_VIDEO ? "video" : "audio") != 0 ||
            !isfinite(track.gain_db) || !isfinite(track.duck_db) ||
            (member(object, "duckUnder") && !valid_id(under)) ||
            !read_bool(object, "hidden", &track.hidden) || !read_bool(object, "muted", &track.muted) ||
            !read_bool(object, "solo", &track.solo) || !read_bool(object, "locked", &track.locked))
            return file_error(error, "track");
        ErTrack *loaded = track_copy(&track);
        loaded->id = g_strdup(id);
        loaded->duck_under = g_strdup(under);
        g_ptr_array_add(tracks, loaded);
    }
    return TRUE;
}

static void resolve_asset_path(ErAsset *asset, const char *directory)
{
    if (native_absolute_path(asset->path) && g_file_test(asset->path, G_FILE_TEST_IS_REGULAR)) {
        char *absolute = g_canonicalize_filename(asset->path, NULL);
        g_free(asset->path);
        asset->path = absolute;
        return;
    }
    g_autofree char *candidate = relative_to_absolute(asset->relative_path, directory);
    if (!candidate)
        candidate = relative_to_absolute(asset->path, directory);
    if (candidate && g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
        g_free(asset->path);
        asset->path = g_steal_pointer(&candidate);
    }
}

static gboolean rebase_path(char **path, char **relative, const char *old_root, const char *new_root)
{
    const char *suffix = er_media_path_suffix(old_root, *path);
    if (!suffix)
        return FALSE;
    g_autofree char *tail = g_strdup(suffix);
    if (windows_path(old_root))
        g_strdelimit(tail, "\\", '/');
    g_autofree char *rebased = *tail ? g_canonicalize_filename(tail, new_root) : g_strdup(new_root);
    if (!er_media_path_suffix(new_root, rebased))
        return FALSE;
    g_free(*path);
    *path = g_steal_pointer(&rebased);
    if (relative)
        g_clear_pointer(relative, g_free);
    return TRUE;
}

static void rebase_media_paths(ErProject *project, const char *old_root, const char *new_root,
                               gboolean forget_location)
{
    for (guint i = 0; i < project->folders->len; i++) {
        ErMediaFolder *folder = project->folders->pdata[i];
        if (rebase_path(&folder->path, &folder->relative_path, old_root, new_root) && forget_location) {
            JsonObject *metadata = er_relink_preserved_metadata(folder->extra);
            g_clear_pointer(&folder->extra, json_object_unref);
            folder->extra = metadata;
        }
    }
    for (guint i = 0; i < project->assets->len; i++) {
        ErAsset *asset = project->assets->pdata[i];
        if (rebase_path(&asset->path, &asset->relative_path, old_root, new_root) && forget_location) {
            JsonObject *metadata = er_relink_preserved_metadata(asset->extra);
            g_clear_pointer(&asset->extra, json_object_unref);
            asset->extra = metadata;
        }
    }
    for (guint i = 0; i < project->hidden_media->len; i++) {
        char *path = project->hidden_media->pdata[i];
        rebase_path(&path, NULL, old_root, new_root);
        project->hidden_media->pdata[i] = path;
    }
}

gboolean er_project_relink_folder(ErProject *project, const char *old_root, const char *new_root, GError **error)
{
    ErMediaFolder *selected = NULL;
    for (guint i = 0; old_root && i < project->folders->len; i++) {
        ErMediaFolder *folder = project->folders->pdata[i];
        if (same_native_path(folder->path, old_root)) {
            selected = folder;
            break;
        }
    }
    if (!selected) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "目录已不在当前项目中。");
        return FALSE;
    }
    if (!new_root || !*new_root || !g_file_test(new_root, G_FILE_TEST_IS_DIR)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY, "找不到替换目录。");
        return FALSE;
    }
    g_autofree char *destination = g_canonicalize_filename(new_root, NULL);
    if (g_str_equal(selected->path, destination))
        return FALSE;
    g_autofree char *previous = g_strdup(selected->path);
    rebase_media_paths(project, previous, destination, TRUE);
    for (guint i = project->folders->len; i > 0;) {
        ErMediaFolder *folder = project->folders->pdata[--i];
        if (folder != selected && same_native_path(folder->path, destination))
            g_ptr_array_remove_index(project->folders, i);
    }
    return TRUE;
}

static void resolve_folder_paths(ErProject *project)
{
    for (guint i = 0; i < project->folders->len; i++) {
        ErMediaFolder *folder = project->folders->pdata[i];
        g_autofree char *destination = NULL;
        if (native_absolute_path(folder->path) && g_file_test(folder->path, G_FILE_TEST_IS_DIR))
            destination = g_canonicalize_filename(folder->path, NULL);
        else
            destination = relative_to_absolute(folder->relative_path, project->directory);
        if (!destination || !g_file_test(destination, G_FILE_TEST_IS_DIR) ||
            strcmp(folder->path, destination) == 0)
            continue;

        g_autofree char *previous = g_strdup(folder->path);
        rebase_media_paths(project, previous, destination, FALSE);
    }
}

static gboolean load_folders(ErProject *project, JsonObject *object, GError **error)
{
    JsonArray *folders = array_member(object, "folders");
    JsonArray *hidden = array_member(object, "hiddenMedia");
    if ((member(object, "folders") && !folders) || (member(object, "hiddenMedia") && !hidden))
        return file_error(error, "folders/hiddenMedia");
    for (guint i = 0; folders && i < json_array_get_length(folders); i++) {
        JsonObject *entry = object_node(json_array_get_element(folders, i));
        if (!entry)
            return file_error(error, "folders");
        const char *id = string_member(entry, "id");
        const char *path = string_member(entry, "path");
        const char *relative = string_member(entry, "relativePath");
        if (!valid_id(id) || !path || !*path || (member(entry, "relativePath") && !relative))
            return file_error(error, "folder id/path/relativePath");
        for (guint n = 0; n < project->folders->len; n++) {
            const ErMediaFolder *other = project->folders->pdata[n];
            if (same_id(id, other->id))
                return file_error(error, "duplicate folder id");
        }
        ErMediaFolder *folder = g_new0(ErMediaFolder, 1);
        folder->id = g_strdup(id);
        folder->path = g_strdup(path);
        folder->relative_path = g_strdup(relative && !*relative ? "." : relative);
        folder->extra = json_object_ref(entry);
        g_ptr_array_add(project->folders, folder);
    }
    for (guint i = 0; hidden && i < json_array_get_length(hidden); i++) {
        JsonNode *entry = json_array_get_element(hidden, i);
        if (json_node_get_value_type(entry) != G_TYPE_STRING || !*json_node_get_string(entry))
            return file_error(error, "hiddenMedia path");
        g_ptr_array_add(project->hidden_media, g_strdup(json_node_get_string(entry)));
    }
    return TRUE;
}

static gboolean load_assets(ErProject *project, JsonArray *array, GError **error)
{
    if (!array)
        return file_error(error, "assets");
    for (guint i = 0; i < json_array_get_length(array); i++) {
        JsonObject *object = object_node(json_array_get_element(array, i));
        if (!object)
            return file_error(error, "asset");
        const char *id = string_member(object, "id");
        const char *kind = string_member(object, "kind");
        if (!valid_id(id) || er_project_asset(project, id) || !kind)
            return file_error(error, "asset id/kind");
        g_autoptr(ErAsset) asset = g_new0(ErAsset, 1);
        asset->id = g_strdup(id);
        asset->path = g_strdup(string_member(object, "path"));
        asset->relative_path = g_strdup(string_member(object, "relativePath"));
        asset->name = g_strdup(string_member(object, "name"));
        asset->kind = (ErMediaKind)(g_strcmp0(kind, "video") == 0 ? ER_MEDIA_VIDEO :
            g_strcmp0(kind, "audio") == 0 ? ER_MEDIA_AUDIO :
            g_strcmp0(kind, "image") == 0 ? ER_MEDIA_IMAGE : -1);
        asset->duration = number_member(object, "duration", NAN);
        asset->fps = number_member(object, "fps", NAN);
        asset->width = int_member(object, "width");
        asset->height = int_member(object, "height");
        if (!read_bool(object, "hasAudio", &asset->has_audio) || !valid_asset(asset) ||
            (member(object, "relativePath") && !asset->relative_path))
            return file_error(error, "assets");
        asset->extra = json_object_ref(object);
        g_ptr_array_add(project->assets, g_steal_pointer(&asset));
    }
    return TRUE;
}

static const char *clip_kind(const ErTrack *track, const ErAsset *asset)
{
    return track->kind == ER_AUDIO ? "audio" : asset_kinds[asset->kind];
}

static gboolean read_color(JsonObject *parent, const char *key, ErColor *color)
{
    JsonNode *node = member(parent, key);
    if (!node)
        return TRUE;
    JsonObject *value = object_node(node);
    if (!value)
        return FALSE;
    color->r = number_member(value, "r", NAN);
    color->g = number_member(value, "g", NAN);
    color->b = number_member(value, "b", NAN);
    color->a = number_member(value, "a", NAN);
    return valid_color(*color);
}

static gboolean read_text_style(JsonObject *clip, ErTextStyle *style)
{
    *style = default_text;
    JsonNode *node = member(clip, "text");
    if (!node)
        return TRUE;
    JsonObject *text = object_node(node);
    if (!text)
        return FALSE;
    const char *string = string_member(text, "string");
    const char *font_name = string_member(text, "fontName");
    if ((member(text, "string") && !string) || (member(text, "fontName") && !font_name))
        return FALSE;
    if (string)
        style->string = (char *)string;
    if (font_name)
        style->font_name = (char *)font_name;
    style->size = number_member(text, "size", style->size);
    style->x = number_member(text, "x", style->x);
    style->y = number_member(text, "y", style->y);
    if ((member(text, "bold") && !read_bool(text, "bold", &style->bold)) ||
        !read_color(text, "color", &style->color))
        return FALSE;

    JsonNode *outline_node = member(text, "outline");
    if (outline_node) {
        JsonObject *outline = object_node(outline_node);
        style->outline.present = TRUE;
        style->outline.on = TRUE;
        if (!outline ||
            (member(outline, "on") && !read_bool(outline, "on", &style->outline.on)) ||
            !read_color(outline, "color", &style->outline.color))
            return FALSE;
        style->outline.width = number_member(outline, "width", style->outline.width);
    }
    JsonNode *shadow_node = member(text, "shadow");
    if (shadow_node) {
        JsonObject *shadow = object_node(shadow_node);
        style->shadow.present = TRUE;
        style->shadow.on = TRUE;
        if (!shadow ||
            (member(shadow, "on") && !read_bool(shadow, "on", &style->shadow.on)) ||
            !read_color(shadow, "color", &style->shadow.color))
            return FALSE;
        style->shadow.opacity = number_member(shadow, "opacity", style->shadow.opacity);
        style->shadow.blur = number_member(shadow, "blur", style->shadow.blur);
        style->shadow.distance = number_member(shadow, "distance", style->shadow.distance);
    }
    return valid_text_style(style);
}

static gboolean unsupported_clip_fields(JsonObject *object, GError **error)
{
    static const char *const features[] = { "reversedFrom",
        "voiceIsolation" };
    for (guint i = 0; i < G_N_ELEMENTS(features); i++) {
        if (member(object, features[i]))
            return unsupported(error, features[i]);
    }
    return TRUE;
}

static gboolean read_speed_ramp(JsonNode *node, ErSpeedRamp *ramp)
{
    JsonObject *object = object_node(node);
    if (!object)
        return FALSE;
    *ramp = (ErSpeedRamp) {
        .in_from = number_member(object, "inFrom", NAN), .in_to = number_member(object, "inTo", NAN),
        .out_from = number_member(object, "outFrom", NAN), .out_to = number_member(object, "outTo", NAN),
        .start_speed = number_member(object, "startSpeed", NAN), .end_speed = number_member(object, "endSpeed", NAN),
    };
    return er_speed_ramp_valid(ramp);
}

static gboolean read_transition(JsonNode *node, ErClip *clip)
{
    JsonObject *object = object_node(node);
    if (!object)
        return FALSE;
    const char *kind = string_member(object, "kind");
    double duration = number_member(object, "duration", NAN);
    if (!isfinite(duration) || duration <= 0)
        return FALSE;
    for (guint i = 1; i < G_N_ELEMENTS(transition_kinds); i++) {
        if (g_strcmp0(kind, transition_kinds[i]) == 0) {
            clip->transition_in = (ErTransitionKind)i;
            clip->transition_duration = duration;
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean read_transform_motion(JsonObject *object, const char *name,
                                       ErTransformMotion *motion, double default_from)
{
    JsonNode *node = member(object, name);
    if (!node)
        return TRUE;
    JsonObject *value = object_node(node);
    if (!value)
        return FALSE;
    const char *mode = string_member(value, "mode");
    for (guint i = 1; i < G_N_ELEMENTS(transform_modes); i++) {
        if (g_strcmp0(mode, transform_modes[i]) == 0) {
            *motion = (ErTransformMotion){.mode = (ErTransformMode)i,
                .from = number_member(value, "from", member(value, "from") ? NAN : default_from),
                .p1 = number_member(value, "p1", NAN), .p2 = number_member(value, "p2", NAN),
                .p3 = number_member(value, "p3", NAN), .p4 = number_member(value, "p4", NAN),
                .smooth = TRUE};
            return !member(value, "smooth") || read_bool(value, "smooth", &motion->smooth);
        }
    }
    return FALSE;
}

static gboolean read_transform(JsonNode *node, ErClipTransform *transform)
{
    JsonObject *object = object_node(node);
    if (!object)
        return FALSE;
    transform->scale = number_member(object, "scale", member(object, "scale") ? NAN : 1);
    transform->x = number_member(object, "x", member(object, "x") ? NAN : 0);
    transform->y = number_member(object, "y", member(object, "y") ? NAN : 0);
    return read_transform_motion(object, "zoom", &transform->zoom, 1) &&
           read_transform_motion(object, "xMove", &transform->x_move, NAN) &&
           read_transform_motion(object, "yMove", &transform->y_move, NAN) &&
           er_transform_valid(transform);
}

static gboolean read_effect_flag(JsonObject *object, const char *name, gboolean *value)
{
    return !member(object, name) || read_bool(object, name, value);
}

static double read_effect_number(JsonObject *object, const char *name, double fallback)
{
    return number_member(object, name, member(object, name) ? NAN : fallback);
}

static gboolean read_clip_effects(JsonObject *object, ErClip *clip)
{
    JsonNode *node = member(object, "mask");
    if (node) {
        JsonObject *value = object_node(node);
        if (!value)
            return FALSE;
        ErClipMask mask = er_clip_mask_default();
        if (!read_effect_flag(value, "on", &mask.on) ||
            !read_effect_flag(value, "keepOutside", &mask.keep_outside))
            return FALSE;
        mask.x = read_effect_number(value, "x", mask.x);
        mask.y = read_effect_number(value, "y", mask.y);
        mask.width = read_effect_number(value, "width", mask.width);
        mask.height = read_effect_number(value, "height", mask.height);
        mask.rotation = read_effect_number(value, "rotation", mask.rotation);
        mask.feather = read_effect_number(value, "feather", mask.feather);
        mask.corners = read_effect_number(value, "corners", mask.corners);
        mask.shadow = read_effect_number(value, "shadow", mask.shadow);
        clip->mask = mask;
    }
    node = member(object, "greenScreen");
    if (node) {
        JsonObject *value = object_node(node);
        if (!value)
            return FALSE;
        ErChromaKey key = er_chroma_key_default();
        if (!read_effect_flag(value, "on", &key.on) || !read_effect_flag(value, "blue", &key.blue))
            return FALSE;
        key.threshold = read_effect_number(value, "threshold", key.threshold);
        key.feather = read_effect_number(value, "feather", key.feather);
        clip->chroma_key = key;
    }
    node = member(object, "dropShadow");
    if (node) {
        JsonObject *value = object_node(node);
        if (!value)
            return FALSE;
        ErTextShadow shadow = er_clip_shadow_default();
        if (!read_effect_flag(value, "on", &shadow.on) ||
            (member(value, "color") && !read_color(value, "color", &shadow.color)))
            return FALSE;
        shadow.opacity = read_effect_number(value, "opacity", shadow.opacity);
        shadow.blur = read_effect_number(value, "blur", shadow.blur);
        shadow.distance = read_effect_number(value, "distance", shadow.distance);
        clip->drop_shadow = shadow;
    }
    node = member(object, "hueSaturation");
    if (node) {
        JsonObject *value = object_node(node);
        if (!value)
            return FALSE;
        ErHueSaturation hue = {.present = TRUE, .on = TRUE};
        if (!read_effect_flag(value, "on", &hue.on))
            return FALSE;
        JsonObject *shifts = object_node(member(value, "shifts"));
        if (shifts) {
            JsonObjectIter iter;
            const char *name;
            JsonNode *shift_node;
            json_object_iter_init(&iter, shifts);
            while (json_object_iter_next(&iter, &name, &shift_node)) {
                guint range = 0;
                const char *const names[] = {"master", "reds", "yellows", "greens", "cyans", "blues", "magentas"};
                while (range < G_N_ELEMENTS(names) && !g_str_equal(name, names[range]))
                    range++;
                JsonObject *shift = object_node(shift_node);
                if (range == G_N_ELEMENTS(names) || !shift)
                    return FALSE;
                ErHueShift *result = &hue.shifts[range];
                result->present = TRUE;
                result->hue = read_effect_number(shift, "hue", 0);
                result->saturation = read_effect_number(shift, "saturation", 0);
                result->lightness = read_effect_number(shift, "lightness", 0);
            }
        } else if (member(value, "shifts")) {
            return FALSE;
        }
        if (!er_clip_hue_saturation_valid(&hue))
            return FALSE;
        clip->hue_saturation = hue;
    }
    node = member(object, "levels");
    if (node) {
        JsonObject *value = object_node(node);
        if (!value)
            return FALSE;
        ErLevelsAdjust levels = {.present = TRUE, .on = TRUE, .white = 255, .gamma = 1};
        if (!read_effect_flag(value, "on", &levels.on))
            return FALSE;
        levels.black = read_effect_number(value, "black", levels.black);
        levels.white = read_effect_number(value, "white", levels.white);
        /* Swift stores gamma here; only MCP's midtones input is a 0–255 position. */
        levels.gamma = read_effect_number(value, "midtones", levels.gamma);
        if (!er_clip_levels_valid(&levels))
            return FALSE;
        clip->levels = levels;
    }
    return TRUE;
}

gboolean er_project_valid_clip(const ErProject *project, const ErClip *clip,
                               const ErAsset *asset, ErTrackKind track_kind)
{
    double limit = er_project_time_limit(project);
    if (!(clip->start >= 0 && clip->duration > edit_epsilon && clip_end(clip) > clip->start &&
          clip_end(clip) <= limit && isfinite(clip->gain_db) && clip->source_start >= 0 &&
          isfinite(clip->speed) && clip->speed >= 0.05 && clip->speed <= 100.0))
        return FALSE;
    if (clip->transition_in != ER_TRANSITION_NONE &&
        (track_kind != ER_VIDEO || clip->transition_in < ER_TRANSITION_DISSOLVE ||
         clip->transition_in > ER_TRANSITION_WIPE || !isfinite(clip->transition_duration) ||
         clip->transition_duration <= 0))
        return FALSE;
    if (clip->has_transform && (track_kind != ER_VIDEO || clip->kind == ER_CLIP_TEXT ||
        !er_transform_valid(&clip->transform)))
        return FALSE;
    if (!er_clip_effects_valid(clip, track_kind))
        return FALSE;
    if (clip->kind != ER_CLIP_MEDIA) {
        return track_kind == ER_VIDEO && !clip->asset_id && !clip->freeze && !clip->reversed &&
               !clip->has_ramp &&
               isfinite(clip->source_start) &&
               ((clip->kind == ER_CLIP_SOLID && valid_color(clip->color)) ||
                (clip->kind == ER_CLIP_TEXT && valid_text_style(&clip->text)));
    }
    if (!asset || (track_kind == ER_AUDIO ? !asset->has_audio : asset->kind == ER_MEDIA_AUDIO))
        return FALSE;
    if (asset->kind == ER_MEDIA_IMAGE)
        return !clip->freeze && !clip->reversed && !clip->has_ramp && isfinite(clip->source_start);
    if (clip->freeze) {
        return !clip->reversed && !clip->has_ramp && track_kind == ER_VIDEO && asset->kind == ER_MEDIA_VIDEO &&
               clip->source_start < asset->duration && clip->source_start <= limit;
    }
    if (clip->has_ramp && !er_speed_ramp_valid(&clip->ramp))
        return FALSE;
    double source_length = er_clip_source_length(clip);
    return clip->source_start < asset->duration && clip->source_start + source_length <= limit &&
           clip->duration <= er_clip_timeline_span(clip, clip->source_start, asset->duration) +
                             1 / project->fps + edit_epsilon;
}

static gboolean load_clips(ErProject *project, JsonArray *array, GError **error)
{
    if (!array)
        return file_error(error, "clips");
    for (guint i = 0; i < json_array_get_length(array); i++) {
        JsonObject *object = object_node(json_array_get_element(array, i));
        if (!object)
            return file_error(error, "clip");
        const char *id = string_member(object, "id");
        const char *kind = string_member(object, "kind");
        const char *link = string_member(object, "linkID");
        const ErTrack *track = er_project_track(project, string_member(object, "trackID"));
        const ErAsset *asset = er_project_asset(project, string_member(object, "assetID"));
        ErClipKind type = g_strcmp0(kind, "solid") == 0 ? ER_CLIP_SOLID :
                          g_strcmp0(kind, "text") == 0 ? ER_CLIP_TEXT : ER_CLIP_MEDIA;
        if (!valid_id(id) || er_project_clip(project, id) || !track ||
            (member(object, "linkID") && !valid_id(link)) ||
            (type == ER_CLIP_MEDIA ? !asset || g_strcmp0(kind, clip_kind(track, asset)) != 0 :
             member(object, "assetID") || track->kind != ER_VIDEO))
            return file_error(error, "clip id/kind/trackID/assetID/linkID");
        if (!unsupported_clip_fields(object, error))
            return FALSE;
        ErClip *clip = make_clip(asset, track, link, number_member(object, "start", NAN),
                                 number_member(object, "duration", NAN));
        clip->kind = type;
        if (type == ER_CLIP_SOLID && !read_color(object, "color", &clip->color)) {
            er_project_free_clip(clip);
            return file_error(error, "clip color");
        }
        if (type == ER_CLIP_TEXT) {
            ErTextStyle style;
            if (!read_text_style(object, &style)) {
                er_project_free_clip(clip);
                return file_error(error, "clip text");
            }
            set_text_style(clip, &style);
        }
        if (!read_clip_effects(object, clip) || !er_clip_effects_valid(clip, track->kind)) {
            er_project_free_clip(clip);
            return file_error(error, "clip effects");
        }
        g_free(clip->id);
        clip->id = g_strdup(id);
        clip->source_start = number_member(object, "sourceStart", 0);
        clip->gain_db = number_member(object, "gainDB", 0);
        clip->speed = number_member(object, "speed", 1);
        clip->fade_in = number_member(object, "fadeIn", 0);
        clip->fade_out = number_member(object, "fadeOut", 0);
        if (!er_color_grade_read(member(object, "grade"), &clip->grade, error)) {
            er_project_free_clip(clip);
            return FALSE;
        }
        if (!read_bool(object, "freeze", &clip->freeze)) {
            er_project_free_clip(clip);
            return file_error(error, "freeze");
        }
        if (!read_bool(object, "captioned", &clip->captioned)) {
            er_project_free_clip(clip);
            return file_error(error, "captioned");
        }
        if (!read_bool(object, "reversed", &clip->reversed)) {
            er_project_free_clip(clip);
            return file_error(error, "reversed");
        }
        JsonNode *ramp = member(object, "ramp");
        clip->has_ramp = ramp != NULL;
        if (ramp && !read_speed_ramp(ramp, &clip->ramp)) {
            er_project_free_clip(clip);
            return file_error(error, "clip ramp");
        }
        JsonNode *transition = member(object, "transitionIn");
        if (transition && !read_transition(transition, clip)) {
            er_project_free_clip(clip);
            return file_error(error, "clip transitionIn");
        }
        JsonNode *transform = member(object, "transform");
        clip->has_transform = transform != NULL;
        if (transform && !read_transform(transform, &clip->transform)) {
            er_project_free_clip(clip);
            return file_error(error, "clip transform");
        }
        if (!isfinite(clip->fade_in) || !isfinite(clip->fade_out)) {
            er_project_free_clip(clip);
            return file_error(error, "fadeIn/fadeOut");
        }
        if (!read_fade_curve(object, "fadeInCurve", &clip->fade_in_curve, error) ||
            !read_fade_curve(object, "fadeOutCurve", &clip->fade_out_curve, error)) {
            er_project_free_clip(clip);
            return FALSE;
        }
        /* Swift clamps at edit time; a hand-edited file still lands inside the range. */
        clip->speed = CLAMP(clip->speed, 0.05, 100.0);
        er_clip_clamp_fades(clip);
        er_clip_fit_transform(clip, 0);
        clip->extra = json_object_ref(object);
        g_ptr_array_add(project->clips, clip);
        if (!er_project_valid_clip(project, clip, asset, track->kind))
            return file_error(error, "clip sourceStart/duration");
    }
    er_project_sort_clips(project);
    for (guint i = 1; i < project->clips->len; i++) {
        const ErClip *previous = project->clips->pdata[i - 1];
        const ErClip *clip = project->clips->pdata[i];
        if (same_id(previous->track_id, clip->track_id) && clip_end(previous) > clip->start + edit_epsilon)
            return file_error(error, "overlapping clips");
    }
    return TRUE;
}

static gboolean load_markers(ErProject *project, JsonObject *object, GError **error)
{
    JsonArray *array = array_member(object, "markers");
    if (!array)
        return !member(object, "markers") || file_error(error, "markers");
    for (guint i = 0; i < json_array_get_length(array); i++) {
        JsonObject *item = object_node(json_array_get_element(array, i));
        if (!item)
            return file_error(error, "markers");
        const char *id = string_member(item, "id");
        const char *name = string_member(item, "name");
        const char *color = string_member(item, "tint");
        double time = number_member(item, "time", NAN);
        ErMarkerTint tint = ER_MARKER_YELLOW;
        if (member(item, "tint")) {
            for (tint = ER_MARKER_WHITE; tint < ER_MARKER_TINT_COUNT; tint++)
                if (g_strcmp0(color, marker_tints[tint]) == 0)
                    break;
        }
        if (!valid_id(id) || !name || !valid_point(project, time) ||
            tint == ER_MARKER_TINT_COUNT || er_project_marker(project, id))
            return file_error(error, "markers.id/name/time/tint");
        const ErMarker marker = { .id = (char *)id, .name = (char *)name, .time = time,
                                  .tint = tint, .extra = item };
        g_ptr_array_add(project->markers, marker_copy(&marker));
    }
    return TRUE;
}

static ErProject *load_document(const char *filename, gboolean recovery, char **origin,
                                GError **error)
{
    if (origin)
        *origin = NULL;
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_file(parser, filename, error))
        return NULL;
    JsonObject *document = object_node(json_parser_get_root(parser));
    JsonObject *object = document ? object_node(member(document, "project")) : NULL;
    if (!object) {
        file_error(error, "project");
        return NULL;
    }
    if (number_member(document, "version", NAN) != 1) {
        unsupported(error, "version");
        return NULL;
    }
    g_autofree char *saved_origin = NULL;
    if (recovery) {
        JsonObject *metadata = object_node(member(document, recovery_key));
        if (!metadata || number_member(metadata, "version", NAN) != 1 ||
            !json_object_has_member(metadata, "origin")) {
            file_error(error, recovery_key);
            return NULL;
        }
        if (member(metadata, "origin")) {
            saved_origin = canonical_recovery_origin(string_member(metadata, "origin"));
            if (!saved_origin) {
                file_error(error, "editroomRecovery.origin");
                return NULL;
            }
        }
        json_object_remove_member(document, recovery_key);
    } else if (member(document, recovery_key)) {
        file_error(error, recovery_key);
        return NULL;
    }

    g_autoptr(ErProject) project = project_empty();
    project->width = int_member(object, "width");
    project->height = int_member(object, "height");
    project->fps = number_member(object, "fps", NAN);
    if (!valid_profile(project) || !read_bool(object, "settingsLocked", &project->settings_locked) ||
        !read_bool(object, "hdr", &project->hdr)) {
        file_error(error, "width/height/fps/settingsLocked/hdr");
        return NULL;
    }
    project->in_point = number_member(object, "inPoint", NAN);
    project->out_point = number_member(object, "outPoint", NAN);
    if ((member(object, "inPoint") && !valid_point(project, project->in_point)) ||
        (member(object, "outPoint") && !valid_point(project, project->out_point))) {
        file_error(error, "inPoint/outPoint");
        return NULL;
    }
    project->export_name = g_strdup(string_member(object, "exportName"));
    project->export_dir = g_strdup(string_member(object, "exportDir"));
    if ((member(object, "exportName") && !project->export_name) ||
        (member(object, "exportDir") && !project->export_dir)) {
        file_error(error, "exportName/exportDir");
        return NULL;
    }

    g_autofree char *absolute = g_canonicalize_filename(saved_origin ? saved_origin : filename, NULL);
    project->directory = g_path_get_dirname(absolute);
    if (!load_tracks(project, array_member(object, "videoTracks"), ER_VIDEO, error) ||
        !load_tracks(project, array_member(object, "audioTracks"), ER_AUDIO, error) ||
        !load_assets(project, array_member(object, "assets"), error) ||
        !load_clips(project, array_member(object, "clips"), error) ||
        !load_markers(project, object, error) || !load_folders(project, object, error) ||
        !er_caption_read_project(project, object, error))
        return NULL;
    resolve_folder_paths(project);
    for (guint i = 0; i < project->assets->len; i++)
        resolve_asset_path(project->assets->pdata[i], project->directory);
    project->extra = json_object_ref(object);
    project->document_extra = json_object_ref(document);
    if (origin)
        *origin = g_steal_pointer(&saved_origin);
    return g_steal_pointer(&project);
}

ErProject *er_project_load(const char *filename, GError **error)
{
    return load_document(filename, FALSE, NULL, error);
}

ErProject *er_project_load_recovery(const char *recovery_path, char **origin, GError **error)
{
    return load_document(recovery_path, TRUE, origin, error);
}

static JsonObject *copy_object(JsonObject *original)
{
    JsonObject *object = json_object_new();
    if (original) {
        JsonObjectIter iter;
        const char *key;
        JsonNode *node;
        json_object_iter_init(&iter, original);
        while (json_object_iter_next(&iter, &key, &node))
            json_object_set_member(object, key, json_node_copy(node));
    }
    return object;
}

JsonArray *er_project_magic_history(const ErProject *project)
{
    JsonNode *node = project->extra ? member(project->extra, "magicHistory") : NULL;
    return node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
}

void er_project_set_magic_history(ErProject *project, JsonArray *entries)
{
    if (entries == er_project_magic_history(project))
        return;
    JsonObject *copy = copy_object(project->extra);
    if (entries)
        json_object_set_array_member(copy, "magicHistory", json_array_ref(entries));
    else
        json_object_remove_member(copy, "magicHistory");
    g_clear_pointer(&project->extra, json_object_unref);
    project->extra = copy;
}

static void set_optional_string(JsonObject *object, const char *key, const char *value)
{
    if (value)
        json_object_set_string_member(object, key, value);
    else
        json_object_remove_member(object, key);
}

static void set_point(JsonObject *object, const char *key, double value)
{
    if (isnan(value))
        json_object_remove_member(object, key);
    else
        json_object_set_double_member(object, key, value);
}

static JsonArray *save_markers(const GPtrArray *markers)
{
    JsonArray *array = json_array_new();
    for (guint i = 0; i < markers->len; i++) {
        const ErMarker *marker = markers->pdata[i];
        JsonObject *object = copy_object(marker->extra);
        json_object_set_string_member(object, "id", marker->id);
        json_object_set_string_member(object, "name", marker->name);
        json_object_set_double_member(object, "time", marker->time);
        json_object_set_string_member(object, "tint", marker_tints[marker->tint]);
        json_array_add_object_element(array, object);
    }
    return array;
}

static JsonArray *save_tracks(const GPtrArray *tracks)
{
    JsonArray *array = json_array_new();
    for (guint i = 0; i < tracks->len; i++) {
        const ErTrack *track = tracks->pdata[i];
        JsonObject *object = copy_object(track->extra);
        json_object_set_string_member(object, "id", track->id);
        json_object_set_string_member(object, "kind", track->kind == ER_VIDEO ? "video" : "audio");
        json_object_set_boolean_member(object, "hidden", track->hidden);
        json_object_set_boolean_member(object, "muted", track->muted);
        json_object_set_boolean_member(object, "solo", track->solo);
        json_object_set_boolean_member(object, "locked", track->locked);
        json_object_set_double_member(object, "gainDB", track->gain_db);
        if (track->duck_under)
            json_object_set_string_member(object, "duckUnder", track->duck_under);
        else
            json_object_remove_member(object, "duckUnder");
        json_object_set_double_member(object, "duckDB", track->duck_db);
        json_array_add_object_element(array, object);
    }
    return array;
}

static char *relative_on_save(const char *path, const char *relative, const char *old_directory,
                              const char *directory, GFileTest type)
{
    g_autofree char *fallback = NULL;
    if (!native_absolute_path(path) || !g_file_test(path, type)) {
        fallback = relative_to_absolute(relative, old_directory);
        if (!fallback)
            fallback = relative_to_absolute(path, old_directory);
    }
    return relative_from_absolute(fallback ? fallback : path, directory);
}

static JsonArray *save_assets(const ErProject *project, const char *directory)
{
    JsonArray *array = json_array_new();
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = project->assets->pdata[i];
        JsonObject *object = copy_object(asset->extra);
        g_autofree char *relative = relative_on_save(asset->path, asset->relative_path, project->directory,
                                                     directory, G_FILE_TEST_IS_REGULAR);
        json_object_set_string_member(object, "id", asset->id);
        json_object_set_string_member(object, "path", asset->path);
        set_optional_string(object, "relativePath", relative);
        json_object_set_string_member(object, "name", asset->name);
        json_object_set_string_member(object, "kind", asset_kinds[asset->kind]);
        json_object_set_double_member(object, "duration", asset->duration);
        json_object_set_double_member(object, "fps", asset->fps);
        json_object_set_int_member(object, "width", asset->width);
        json_object_set_int_member(object, "height", asset->height);
        json_object_set_boolean_member(object, "hasAudio", asset->has_audio);
        json_array_add_object_element(array, object);
    }
    return array;
}

static void save_folders(JsonObject *object, const ErProject *project, const char *directory)
{
    json_object_remove_member(object, "folders");
    if (project->folders->len) {
        JsonArray *folders = json_array_new();
        for (guint i = 0; i < project->folders->len; i++) {
            const ErMediaFolder *folder = project->folders->pdata[i];
            JsonObject *entry = copy_object(folder->extra);
            g_autofree char *relative = relative_on_save(folder->path, folder->relative_path,
                                                         project->directory, directory, G_FILE_TEST_IS_DIR);
            json_object_set_string_member(entry, "id", folder->id);
            json_object_set_string_member(entry, "path", folder->path);
            set_optional_string(entry, "relativePath", relative);
            json_array_add_object_element(folders, entry);
        }
        json_object_set_array_member(object, "folders", folders);
    }
    json_object_remove_member(object, "hiddenMedia");
    if (project->hidden_media->len) {
        JsonArray *hidden = json_array_new();
        for (guint i = 0; i < project->hidden_media->len; i++)
            json_array_add_string_element(hidden, project->hidden_media->pdata[i]);
        json_object_set_array_member(object, "hiddenMedia", hidden);
    }
}

static void write_color(JsonObject *parent, const char *key, ErColor value)
{
    JsonObject *color = copy_object(object_node(member(parent, key)));
    json_object_set_double_member(color, "r", value.r);
    json_object_set_double_member(color, "g", value.g);
    json_object_set_double_member(color, "b", value.b);
    json_object_set_double_member(color, "a", value.a);
    json_object_set_object_member(parent, key, color);
}

static void write_text_style(JsonObject *clip, const ErTextStyle *style)
{
    JsonObject *text = copy_object(object_node(member(clip, "text")));
    json_object_set_string_member(text, "string", style->string);
    json_object_set_string_member(text, "fontName", style->font_name);
    json_object_set_boolean_member(text, "bold", style->bold);
    json_object_set_double_member(text, "size", style->size);
    write_color(text, "color", style->color);
    json_object_set_double_member(text, "x", style->x);
    json_object_set_double_member(text, "y", style->y);
    if (style->outline.present) {
        JsonObject *outline = copy_object(object_node(member(text, "outline")));
        json_object_set_boolean_member(outline, "on", style->outline.on);
        write_color(outline, "color", style->outline.color);
        json_object_set_double_member(outline, "width", style->outline.width);
        json_object_set_object_member(text, "outline", outline);
    } else {
        json_object_remove_member(text, "outline");
    }
    if (style->shadow.present) {
        JsonObject *shadow = copy_object(object_node(member(text, "shadow")));
        json_object_set_boolean_member(shadow, "on", style->shadow.on);
        write_color(shadow, "color", style->shadow.color);
        json_object_set_double_member(shadow, "opacity", style->shadow.opacity);
        json_object_set_double_member(shadow, "blur", style->shadow.blur);
        json_object_set_double_member(shadow, "distance", style->shadow.distance);
        json_object_set_object_member(text, "shadow", shadow);
    } else {
        json_object_remove_member(text, "shadow");
    }
    json_object_set_object_member(clip, "text", text);
}

static void write_transform_motion(JsonObject *object, const char *name,
                                    const ErTransformMotion *motion, gboolean zoom)
{
    if (!motion->mode) {
        json_object_remove_member(object, name);
        return;
    }
    JsonObject *value = copy_object(object_node(member(object, name)));
    json_object_set_string_member(value, "mode", transform_modes[motion->mode]);
    if (zoom && motion->from == 1)
        json_object_remove_member(value, "from");
    else
        json_object_set_double_member(value, "from", motion->from);
    json_object_set_double_member(value, "p1", motion->p1);
    json_object_set_double_member(value, "p2", motion->p2);
    json_object_set_double_member(value, "p3", motion->p3);
    json_object_set_double_member(value, "p4", motion->p4);
    json_object_set_boolean_member(value, "smooth", motion->smooth);
    json_object_set_object_member(object, name, value);
}

static void write_transform(JsonObject *object, const ErClipTransform *transform)
{
    JsonObject *value = copy_object(object_node(member(object, "transform")));
    json_object_set_double_member(value, "scale", transform->scale);
    json_object_set_double_member(value, "x", transform->x);
    json_object_set_double_member(value, "y", transform->y);
    write_transform_motion(value, "zoom", &transform->zoom, TRUE);
    write_transform_motion(value, "xMove", &transform->x_move, FALSE);
    write_transform_motion(value, "yMove", &transform->y_move, FALSE);
    json_object_set_object_member(object, "transform", value);
}

static void write_clip_effects(JsonObject *object, const ErClip *clip)
{
    const ErClipMask *mask = &clip->mask;
    if (mask->present) {
        JsonObject *value = copy_object(object_node(member(object, "mask")));
        json_object_set_boolean_member(value, "on", mask->on);
        json_object_set_boolean_member(value, "keepOutside", mask->keep_outside);
        json_object_set_double_member(value, "x", mask->x);
        json_object_set_double_member(value, "y", mask->y);
        json_object_set_double_member(value, "width", mask->width);
        json_object_set_double_member(value, "height", mask->height);
        json_object_set_double_member(value, "rotation", mask->rotation);
        json_object_set_double_member(value, "feather", mask->feather);
        json_object_set_double_member(value, "corners", mask->corners);
        if (mask->shadow > 0)
            json_object_set_double_member(value, "shadow", mask->shadow);
        else
            json_object_remove_member(value, "shadow");
        json_object_set_object_member(object, "mask", value);
    } else {
        json_object_remove_member(object, "mask");
    }

    if (clip->chroma_key.present) {
        JsonObject *value = copy_object(object_node(member(object, "greenScreen")));
        json_object_set_boolean_member(value, "on", clip->chroma_key.on);
        json_object_set_boolean_member(value, "blue", clip->chroma_key.blue);
        json_object_set_double_member(value, "threshold", clip->chroma_key.threshold);
        json_object_set_double_member(value, "feather", clip->chroma_key.feather);
        json_object_set_object_member(object, "greenScreen", value);
    } else {
        json_object_remove_member(object, "greenScreen");
    }

    const ErTextShadow *shadow = &clip->drop_shadow;
    if (shadow->present) {
        JsonObject *value = copy_object(object_node(member(object, "dropShadow")));
        json_object_set_boolean_member(value, "on", shadow->on);
        write_color(value, "color", shadow->color);
        json_object_set_double_member(value, "opacity", shadow->opacity);
        json_object_set_double_member(value, "blur", shadow->blur);
        json_object_set_double_member(value, "distance", shadow->distance);
        json_object_set_object_member(object, "dropShadow", value);
    } else {
        json_object_remove_member(object, "dropShadow");
    }

    if (clip->hue_saturation.present) {
        static const char *const names[] = {"master", "reds", "yellows", "greens", "cyans", "blues", "magentas"};
        JsonObject *value = copy_object(object_node(member(object, "hueSaturation")));
        JsonObject *shifts = json_object_new();
        json_object_set_boolean_member(value, "on", clip->hue_saturation.on);
        for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
            const ErHueShift *shift = &clip->hue_saturation.shifts[i];
            if (!shift->present)
                continue;
            JsonObject *item = json_object_new();
            json_object_set_double_member(item, "hue", shift->hue);
            json_object_set_double_member(item, "saturation", shift->saturation);
            json_object_set_double_member(item, "lightness", shift->lightness);
            json_object_set_object_member(shifts, names[i], item);
        }
        json_object_set_object_member(value, "shifts", shifts);
        json_object_set_object_member(object, "hueSaturation", value);
    } else {
        json_object_remove_member(object, "hueSaturation");
    }

    if (clip->levels.present) {
        JsonObject *value = copy_object(object_node(member(object, "levels")));
        json_object_set_boolean_member(value, "on", clip->levels.on);
        json_object_set_double_member(value, "black", clip->levels.black);
        json_object_set_double_member(value, "white", clip->levels.white);
        if (clip->levels.gamma == 1)
            json_object_remove_member(value, "midtones");
        else
            json_object_set_double_member(value, "midtones", clip->levels.gamma);
        json_object_set_object_member(object, "levels", value);
    } else {
        json_object_remove_member(object, "levels");
    }
}

static JsonArray *save_clips(const ErProject *project, GError **error)
{
    g_autoptr(JsonArray) array = json_array_new();
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        if (!track || !er_project_valid_clip(project, clip, asset, track->kind)) {
            file_error(error, "clips");
            return NULL;
        }
        JsonObject *object = copy_object(clip->extra);
        json_object_set_string_member(object, "id", clip->id);
        json_object_set_string_member(object, "trackID", track->id);
        set_optional_string(object, "assetID", asset ? asset->id : NULL);
        const char *kind = clip->kind == ER_CLIP_SOLID ? "solid" :
                           clip->kind == ER_CLIP_TEXT ? "text" : clip_kind(track, asset);
        json_object_set_string_member(object, "kind", kind);
        set_optional_string(object, "linkID", clip->linked_id);
        json_object_set_double_member(object, "start", clip->start);
        json_object_set_double_member(object, "duration", clip->duration);
        json_object_set_double_member(object, "sourceStart", clip->source_start);
        json_object_set_double_member(object, "gainDB", clip->gain_db);
        json_object_set_double_member(object, "speed", clip->speed);
        json_object_remove_member(object, "freeze");
        if (clip->freeze)
            json_object_set_boolean_member(object, "freeze", TRUE);
        json_object_remove_member(object, "reversed");
        if (clip->reversed)
            json_object_set_boolean_member(object, "reversed", TRUE);
        json_object_remove_member(object, "captioned");
        if (clip->captioned)
            json_object_set_boolean_member(object, "captioned", TRUE);
        if (clip->has_ramp) {
            JsonObject *ramp = copy_object(object_node(member(object, "ramp")));
            json_object_set_double_member(ramp, "inFrom", clip->ramp.in_from);
            json_object_set_double_member(ramp, "inTo", clip->ramp.in_to);
            json_object_set_double_member(ramp, "outFrom", clip->ramp.out_from);
            json_object_set_double_member(ramp, "outTo", clip->ramp.out_to);
            json_object_set_double_member(ramp, "startSpeed", clip->ramp.start_speed);
            json_object_set_double_member(ramp, "endSpeed", clip->ramp.end_speed);
            json_object_set_object_member(object, "ramp", ramp);
        } else {
            json_object_remove_member(object, "ramp");
        }
        if (clip->transition_in != ER_TRANSITION_NONE) {
            JsonObject *transition = copy_object(object_node(member(object, "transitionIn")));
            json_object_set_string_member(transition, "kind", transition_kinds[clip->transition_in]);
            json_object_set_double_member(transition, "duration", clip->transition_duration);
            json_object_set_object_member(object, "transitionIn", transition);
        } else {
            json_object_remove_member(object, "transitionIn");
        }
        if (clip->has_transform)
            write_transform(object, &clip->transform);
        else
            json_object_remove_member(object, "transform");
        write_clip_effects(object, clip);
        json_object_set_double_member(object, "fadeIn", clip->fade_in);
        er_color_grade_write(clip->grade, object);
        json_object_set_double_member(object, "fadeOut", clip->fade_out);
        json_object_remove_member(object, "fadeInCurve");
        if (clip->fade_in_curve != ER_FADE_LINEAR)
            json_object_set_string_member(object, "fadeInCurve", fade_curve_names[clip->fade_in_curve]);
        json_object_remove_member(object, "fadeOutCurve");
        if (clip->fade_out_curve != ER_FADE_LINEAR)
            json_object_set_string_member(object, "fadeOutCurve", fade_curve_names[clip->fade_out_curve]);
        if (clip->kind == ER_CLIP_SOLID || !object_node(member(object, "color")))
            write_color(object, "color", clip->kind == ER_CLIP_SOLID ? clip->color : default_solid_color);
        if (clip->kind == ER_CLIP_TEXT || !object_node(member(object, "text")))
            write_text_style(object, clip->kind == ER_CLIP_TEXT ? &clip->text : &default_text);
        json_array_add_object_element(array, object);
    }
    return g_steal_pointer(&array);
}

static gboolean save_document(const ErProject *project, const char *filename, gboolean recovery,
                              const char *origin, GError **error)
{
    if (!valid_profile(project))
        return file_error(error, "width/height/fps");
    g_autoptr(JsonArray) clips = save_clips(project, error);
    if (!clips)
        return FALSE;

    g_autofree char *absolute = g_canonicalize_filename(filename, NULL);
    g_autofree char *saved_origin = origin ? canonical_recovery_origin(origin) : NULL;
    if (origin && (!saved_origin || same_native_path(saved_origin, absolute)))
        return edit_error(error, "恢复文件必须和原工程使用不同的绝对路径。");
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = project->assets->pdata[i];
        if (same_native_path(absolute, asset->path))
            return edit_error(error, "工程保存路径与素材路径相同。");
    }
    g_autofree char *directory = g_path_get_dirname(saved_origin ? saved_origin : absolute);
    JsonObject *object = copy_object(project->extra);
    json_object_set_int_member(object, "width", project->width);
    json_object_set_int_member(object, "height", project->height);
    json_object_set_double_member(object, "fps", project->fps);
    json_object_set_boolean_member(object, "settingsLocked", project->settings_locked);
    if (project->hdr)
        json_object_set_boolean_member(object, "hdr", TRUE);
    else
        json_object_remove_member(object, "hdr");
    set_optional_string(object, "exportName", project->export_name);
    set_optional_string(object, "exportDir", project->export_dir);
    set_point(object, "inPoint", project->in_point);
    set_point(object, "outPoint", project->out_point);
    if (project->markers->len)
        json_object_set_array_member(object, "markers", save_markers(project->markers));
    else
        json_object_remove_member(object, "markers");
    json_object_set_array_member(object, "videoTracks", save_tracks(project->video_tracks));
    json_object_set_array_member(object, "audioTracks", save_tracks(project->audio_tracks));
    json_object_set_array_member(object, "assets", save_assets(project, directory));
    json_object_set_array_member(object, "clips", g_steal_pointer(&clips));
    save_folders(object, project, directory);
    er_caption_write_project(project, object);

    JsonObject *document = copy_object(project->document_extra);
    json_object_remove_member(document, recovery_key);
    if (recovery) {
        JsonObject *metadata = json_object_new();
        json_object_set_int_member(metadata, "version", 1);
        if (saved_origin)
            json_object_set_string_member(metadata, "origin", saved_origin);
        else
            json_object_set_null_member(metadata, "origin");
        json_object_set_object_member(document, recovery_key, metadata);
    }
    json_object_set_int_member(document, "version", 1);
    json_object_set_object_member(document, "project", object);
    g_autoptr(JsonNode) root = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(root, document);
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_pretty(generator, TRUE);
    json_generator_set_root(generator, root);
    gsize length;
    g_autofree char *data = json_generator_to_data(generator, &length);
    return g_file_set_contents_full(absolute, data, length,
                                    G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE,
                                    0666, error);
}

gboolean er_project_save(const ErProject *project, const char *filename, GError **error)
{
    return save_document(project, filename, FALSE, NULL, error);
}

gboolean er_project_save_recovery(const ErProject *project, const char *recovery_path,
                                  const char *origin, GError **error)
{
    return save_document(project, recovery_path, TRUE, origin, error);
}
