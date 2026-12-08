#include "track_edit.h"
#include "project_internal.h"

#include <math.h>

static const double overlap_epsilon = 1e-6;

static gboolean edit_error(GError **error, const char *message)
{
    g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, message);
    return FALSE;
}

static gboolean same_id(const char *a, const char *b)
{
    return a && b && g_ascii_strcasecmp(a, b) == 0;
}

static GPtrArray *tracks_for(const ErProject *project, ErTrackKind kind)
{
    return kind == ER_VIDEO ? project->video_tracks : project->audio_tracks;
}

const ErTrack *er_project_add_track(ErProject *project, ErTrackKind kind, GError **error)
{
    if (kind != ER_VIDEO && kind != ER_AUDIO) {
        edit_error(error, "轨道类型无效。");
        return NULL;
    }
    ErTrack *track = g_new0(ErTrack, 1);
    track->id = g_uuid_string_random();
    track->kind = kind;
    track->duck_db = ER_TRACK_DUCK_DEFAULT_DB;
    g_ptr_array_add(tracks_for(project, kind), track);
    return track;
}

gboolean er_project_remove_track(ErProject *project, const char *id, GError **error)
{
    const ErTrack *track = er_project_track(project, id);
    if (!track)
        return edit_error(error, "轨道不存在。");
    GPtrArray *tracks = tracks_for(project, track->kind);
    if (tracks->len <= 1)
        return edit_error(error, "每种轨道至少保留一条。");
    for (guint i = project->clips->len; i > 0;) {
        ErClip *clip = project->clips->pdata[--i];
        if (same_id(clip->track_id, track->id))
            g_ptr_array_remove_index(project->clips, i);
    }
    g_ptr_array_remove(tracks, (gpointer)track);
    return TRUE;
}

gboolean er_project_reorder_track(ErProject *project, const char *id, guint index, GError **error)
{
    const ErTrack *track = er_project_track(project, id);
    if (!track)
        return edit_error(error, "轨道不存在。");
    GPtrArray *tracks = tracks_for(project, track->kind);
    if (index >= tracks->len)
        return edit_error(error, "目标轨道位置无效。");
    guint old_index;
    g_ptr_array_find(tracks, track, &old_index);
    if (old_index != index)
        g_ptr_array_insert(tracks, (gint)index, g_ptr_array_steal_index(tracks, old_index));
    return TRUE;
}

static gboolean apply_track_update(ErTrack *track, const ErTrackUpdate *update)
{
    ErTrack updated = *track;
    if (update->fields & ER_TRACK_UPDATE_HIDDEN)
        updated.hidden = !!update->hidden;
    if (update->fields & ER_TRACK_UPDATE_MUTED)
        updated.muted = !!update->muted;
    if (update->fields & ER_TRACK_UPDATE_SOLO)
        updated.solo = !!update->solo;
    if (update->fields & ER_TRACK_UPDATE_LOCKED)
        updated.locked = !!update->locked;
    if (update->fields & ER_TRACK_UPDATE_GAIN)
        updated.gain_db = CLAMP(update->gain_db, -60, 12);

    const gboolean changed = track->hidden != updated.hidden || track->muted != updated.muted ||
        track->solo != updated.solo || track->locked != updated.locked ||
        ((update->fields & ER_TRACK_UPDATE_GAIN) && track->gain_db != updated.gain_db);
    if (changed)
        *track = updated;
    return changed;
}

gboolean er_project_update_track(ErProject *project, const char *id, const ErTrackUpdate *update,
                                 gboolean *changed, GError **error)
{
    if (changed)
        *changed = FALSE;
    ErTrack *track = (ErTrack *)er_project_track(project, id);
    if (!track)
        return edit_error(error, "轨道不存在。");
    const guint fields = ER_TRACK_UPDATE_HIDDEN | ER_TRACK_UPDATE_MUTED | ER_TRACK_UPDATE_SOLO |
                         ER_TRACK_UPDATE_LOCKED | ER_TRACK_UPDATE_GAIN;
    if (!update || !update->fields || (update->fields & ~fields))
        return edit_error(error, "轨道设置无效。");
    if ((update->fields & ER_TRACK_UPDATE_GAIN) && !isfinite(update->gain_db))
        return edit_error(error, "轨道音量数值无效。");

    const gboolean applied = apply_track_update(track, update);
    if (changed)
        *changed = applied;
    return TRUE;
}

gboolean er_project_set_track_flag(ErProject *project, const char *id, ErTrackFlag flag,
                                  gboolean value, GError **error)
{
    ErTrack *track = (ErTrack *)er_project_track(project, id);
    if (!track)
        return edit_error(error, "轨道不存在。");
    ErTrackUpdate update = {0};
    switch (flag) {
    case ER_TRACK_HIDDEN:
        if (track->kind != ER_VIDEO)
            return edit_error(error, "只有视频轨道可以隐藏画面。");
        update.fields = ER_TRACK_UPDATE_HIDDEN;
        update.hidden = value;
        break;
    case ER_TRACK_MUTED:
    case ER_TRACK_SOLO:
        if (track->kind != ER_AUDIO)
            return edit_error(error, "只有音频轨道可以设置静音或独奏。");
        update.fields = flag == ER_TRACK_MUTED ? ER_TRACK_UPDATE_MUTED : ER_TRACK_UPDATE_SOLO;
        update.muted = update.solo = value;
        break;
    case ER_TRACK_LOCKED:
        update.fields = ER_TRACK_UPDATE_LOCKED;
        update.locked = value;
        break;
    default:
        return edit_error(error, "轨道设置无效。");
    }
    apply_track_update(track, &update);
    return TRUE;
}

gboolean er_project_set_track_gain(ErProject *project, const char *id, double db, GError **error)
{
    ErTrack *track = (ErTrack *)er_project_track(project, id);
    if (!track || track->kind != ER_AUDIO || !isfinite(db))
        return edit_error(error, "音频轨道或音量数值无效。");
    const ErTrackUpdate update = {
        .fields = ER_TRACK_UPDATE_GAIN,
        .gain_db = round(CLAMP(db, -60, 12) * 10) / 10
    };
    apply_track_update(track, &update);
    return TRUE;
}

gboolean er_project_set_track_duck(ErProject *project, const char *id, const char *under_id,
                                   double db, GError **error)
{
    ErTrack *track = (ErTrack *)er_project_track(project, id);
    const ErTrack *under = under_id ? er_project_track(project, under_id) : NULL;
    if (!track || track->kind != ER_AUDIO || !isfinite(db) ||
        (under_id && (!under || under->kind != ER_AUDIO)))
        return edit_error(error, "音频轨道或压低音量设置无效。");
    char *link = under ? g_strdup(under->id) : NULL;
    g_free(track->duck_under);
    track->duck_under = link;
    track->duck_db = db;
    return TRUE;
}

static gboolean overlaps(double start_a, double duration_a, double start_b, double duration_b)
{
    return start_a + duration_a > start_b + overlap_epsilon &&
           start_b + duration_b > start_a + overlap_epsilon;
}

static char *link_key(const ErClip *clip)
{
    return clip->linked_id ? g_ascii_strdown(clip->linked_id, -1) : NULL;
}

static gboolean independent_overlap(const ErProject *project, const ErClipMove *move,
                                    const ErTrack *target, const GHashTable *moving,
                                    GHashTable *overwritten)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *other = project->clips->pdata[i];
        if (g_hash_table_contains((GHashTable *)moving, other) || !same_id(other->track_id, target->id) ||
            !overlaps(move->start, move->clip->duration, other->start, other->duration))
            continue;
        g_autofree char *link = link_key(other);
        if (!link || !g_hash_table_contains(overwritten, link))
            return TRUE;
    }
    return FALSE;
}

GArray *er_project_plan_move(const ErProject *project, const char *clip_id, guint target_index,
                             double start, GError **error)
{
    const ErClip *selected = er_project_clip(project, clip_id);
    const ErTrack *source = selected ? er_project_track(project, selected->track_id) : NULL;
    if (!source || source->locked || !isfinite(start)) {
        edit_error(error, "片段位置无效，或片段所在轨道已锁定。");
        return NULL;
    }
    GPtrArray *primary = tracks_for(project, source->kind);
    guint origin;
    if (target_index > primary->len || !g_ptr_array_find(primary, source, &origin) ||
        (target_index < primary->len && ((ErTrack *)primary->pdata[target_index])->locked)) {
        edit_error(error, "目标轨道不存在或已锁定。");
        return NULL;
    }

    g_autoptr(GArray) moves = g_array_new(FALSE, FALSE, sizeof(ErClipMove));
    g_autoptr(GHashTable) moving = g_hash_table_new(g_direct_hash, g_direct_equal);
    double earliest = selected->start;
    guint first_lane = origin, last_lane = origin;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (clip != selected && !same_id(clip->linked_id, selected->linked_id))
            continue;
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (!track || track->locked)
            continue;
        guint index;
        g_ptr_array_find(tracks_for(project, track->kind), track, &index);
        if (track->kind == source->kind) {
            first_lane = MIN(first_lane, index);
            last_lane = MAX(last_lane, index);
        }
        earliest = MIN(earliest, clip->start);
        ErClipMove move = { clip, track->kind, index, clip->start };
        g_array_append_val(moves, move);
        g_hash_table_add(moving, (gpointer)clip);
    }

    gint64 lanes = CLAMP((gint64)target_index - origin, -(gint64)first_lane,
                         (gint64)primary->len - last_lane);
    double shift = MAX(start - selected->start, -earliest);
    double limit = er_project_time_limit(project);
    g_autoptr(GHashTable) primary_lanes = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_autoptr(GHashTable) overwritten = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < moves->len; i++) {
        ErClipMove *move = &g_array_index(moves, ErClipMove, i);
        move->start = MAX(0, move->start + shift);
        if (move->start + move->clip->duration > limit) {
            edit_error(error, "片段超出时间线可用范围。");
            return NULL;
        }
        if (move->kind != source->kind)
            continue;
        g_hash_table_add(primary_lanes, GUINT_TO_POINTER(move->track_index));
        move->track_index = (guint)((gint64)move->track_index + lanes);
        if (move->track_index >= primary->len)
            continue;
        const ErTrack *target = primary->pdata[move->track_index];
        if (target->locked) {
            edit_error(error, "目标轨道已锁定。");
            return NULL;
        }
        for (guint n = 0; n < project->clips->len; n++) {
            const ErClip *other = project->clips->pdata[n];
            if (other->linked_id && !g_hash_table_contains(moving, other) && same_id(other->track_id, target->id) &&
                overlaps(move->start, move->clip->duration, other->start, other->duration))
                g_hash_table_add(overwritten, link_key(other));
        }
    }

    for (guint i = 0; i < moves->len; i++) {
        ErClipMove *move = &g_array_index(moves, ErClipMove, i);
        if (move->kind == source->kind || !lanes ||
            !g_hash_table_contains(primary_lanes, GUINT_TO_POINTER(move->track_index)))
            continue;
        GPtrArray *tracks = tracks_for(project, move->kind);
        guint destination = (guint)CLAMP((gint64)move->track_index + lanes, 0, (gint64)tracks->len);
        const ErTrack *target = destination < tracks->len ? tracks->pdata[destination] : NULL;
        if (!target || (!target->locked && !independent_overlap(project, move, target, moving, overwritten)))
            move->track_index = destination;
    }
    for (guint i = 0; i < moves->len; i++) {
        const ErClipMove *a = &g_array_index(moves, ErClipMove, i);
        for (guint n = i + 1; n < moves->len; n++) {
            const ErClipMove *b = &g_array_index(moves, ErClipMove, n);
            if (a->kind == b->kind && a->track_index == b->track_index &&
                overlaps(a->start, a->clip->duration, b->start, b->clip->duration)) {
                edit_error(error, "联动片段在目标轨道上重叠。");
                return NULL;
            }
        }
    }
    return g_steal_pointer(&moves);
}

gboolean er_project_move_clip(ErProject *project, const char *clip_id, guint target_index,
                              double start, gboolean duplicate, GError **error)
{
    g_autoptr(GArray) moves = er_project_plan_move(project, clip_id, target_index, start, error);
    if (!moves)
        return FALSE;

    g_autoptr(GPtrArray) placed = g_ptr_array_new();
    g_autofree char *copy_link = NULL;
    for (guint i = 0; i < moves->len; i++) {
        const ErClipMove *move = &g_array_index(moves, ErClipMove, i);
        GPtrArray *tracks = tracks_for(project, move->kind);
        const ErTrack *target = move->track_index < tracks->len ? tracks->pdata[move->track_index] :
            er_project_add_track(project, move->kind, NULL);
        ErClip *clip;
        if (duplicate) {
            clip = er_project_copy_clip(move->clip);
            g_free(clip->id);
            clip->id = g_uuid_string_random();
            if (clip->linked_id) {
                if (!copy_link)
                    copy_link = g_uuid_string_random();
                g_free(clip->linked_id);
                clip->linked_id = g_strdup(copy_link);
            }
        } else {
            guint index;
            g_ptr_array_find(project->clips, move->clip, &index);
            clip = g_ptr_array_steal_index_fast(project->clips, index);
        }
        g_free(clip->track_id);
        clip->track_id = g_strdup(target->id);
        clip->start = move->start;
        g_ptr_array_add(placed, clip);
    }
    er_project_overwrite_clips(project, placed);
    return TRUE;
}
