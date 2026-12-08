#include "ripple_edit.h"
#include "project_internal.h"

#include <math.h>

static const double boundary_epsilon = 1e-6;

static gboolean same_id(const char *first, const char *second)
{
    return first && second && g_ascii_strcasecmp(first, second) == 0;
}

static double clip_end(const ErClip *clip)
{
    return clip->start + clip->duration;
}

typedef struct {
    const char *track_id;
    double start, duration;
} RemovedClip;

static gint latest_first(gconstpointer first, gconstpointer second)
{
    const RemovedClip *a = first, *b = second;
    return (b->start > a->start) - (b->start < a->start);
}

gboolean er_project_ripple_delete(ErProject *project, const char *clip_id, GError **error)
{
    const ErClip *selected = er_project_clip(project, clip_id);
    g_autoptr(GArray) removed = g_array_new(FALSE, FALSE, sizeof(RemovedClip));
    if (selected) {
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            const ErTrack *track = er_project_track(project, clip->track_id);
            if (!(clip == selected || same_id(clip->linked_id, selected->linked_id)) || track->locked)
                continue;
            RemovedClip interval = { track->id, clip->start, clip->duration };
            g_array_append_val(removed, interval);
        }
    }
    if (!er_project_remove(project, clip_id, error))
        return FALSE;
    g_array_sort(removed, latest_first);
    for (guint n = 0; n < removed->len; n++) {
        const RemovedClip *interval = &g_array_index(removed, RemovedClip, n);
        double end = interval->start + interval->duration;
        for (guint i = 0; i < project->clips->len; i++) {
            ErClip *clip = project->clips->pdata[i];
            if (same_id(clip->track_id, interval->track_id) && clip->start >= end - boundary_epsilon)
                clip->start = MAX(0, clip->start - interval->duration);
        }
    }
    return TRUE;
}

typedef struct {
    const ErProject *project;
    GHashTable *tracks;
    double start, end;
} RippleRange;

static gboolean on_ripple_track(const ErClip *clip, gpointer data)
{
    const RippleRange *range = data;
    const ErTrack *track = er_project_track(range->project, clip->track_id);
    return !track->locked && (!range->tracks || g_hash_table_contains(range->tracks, track));
}

static gboolean under_playhead(const ErClip *clip, double time)
{
    return clip->start < time && clip_end(clip) > time;
}

static gboolean ripple_range(RippleRange *range, const char *selection, double time, gboolean head)
{
    if (!isfinite(time))
        return FALSE;
    const ErProject *project = range->project;
    const ErClip *selected = er_project_clip(project, selection);
    if (selected && under_playhead(selected, time) && !er_project_track(project, selected->track_id)->locked) {
        range->tracks = g_hash_table_new(g_direct_hash, g_direct_equal);
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            if (clip == selected || same_id(clip->linked_id, selected->linked_id))
                g_hash_table_add(range->tracks, (gpointer)er_project_track(project, clip->track_id));
        }
    }
    range->start = head ? -INFINITY : time;
    range->end = head ? time : INFINITY;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (!under_playhead(clip, time) || !on_ripple_track(clip, range))
            continue;
        if (head)
            range->start = MAX(range->start, clip->start);
        else
            range->end = MIN(range->end, clip_end(clip));
    }
    return isfinite(range->start) && isfinite(range->end) && range->end - range->start >= 0.5 / project->fps;
}

gboolean er_project_can_ripple_trim(const ErProject *project, const char *selection,
                                    double time, gboolean head)
{
    RippleRange range = { .project = project };
    gboolean can_trim = ripple_range(&range, selection, time, head);
    g_clear_pointer(&range.tracks, g_hash_table_unref);
    return can_trim;
}

static gboolean ripple_remove(ErProject *project, RippleRange *range)
{
    double a = range->start, b = range->end;
    double gap = b - a, epsilon = 0.5 / project->fps;
    gboolean changed = er_project_split_matching(project, a, on_ripple_track, range);
    changed |= er_project_split_matching(project, b, on_ripple_track, range);

    /* The project keeps clips ordered by track and time. For imported subframe cuts, keep
     * the first shifted clip after its preceding survivor if a near-edge split was skipped. */
    const char *track_id = NULL;
    double previous_end = 0;
    for (guint i = 0; i < project->clips->len;) {
        ErClip *clip = project->clips->pdata[i];
        if (!on_ripple_track(clip, range)) {
            i++;
            continue;
        }
        if (!same_id(track_id, clip->track_id)) {
            track_id = er_project_track(project, clip->track_id)->id;
            previous_end = 0;
        }
        if (clip->start >= a - epsilon && clip_end(clip) <= b + epsilon) {
            g_ptr_array_remove_index(project->clips, i);
            changed = TRUE;
            continue;
        }
        if (clip->start >= b - epsilon) {
            double position = MAX(previous_end, clip->start - gap);
            changed |= position != clip->start;
            clip->start = position;
        }
        previous_end = clip_end(clip);
        i++;
    }
    return changed;
}

gboolean er_project_ripple_trim(ErProject *project, const char *selection, double time,
                                gboolean head, double *playhead)
{
    RippleRange range = { .project = project };
    gboolean changed = ripple_range(&range, selection, time, head) && ripple_remove(project, &range);
    g_clear_pointer(&range.tracks, g_hash_table_unref);
    if (changed && playhead)
        *playhead = head ? range.start : time;
    return changed;
}

gboolean er_project_gap_at(const ErProject *project, const char *track_id, double time,
                           double *start, double *end)
{
    if (!isfinite(time) || time < 0 || !er_project_track(project, track_id))
        return FALSE;
    double before = 0, after = INFINITY;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (!same_id(clip->track_id, track_id))
            continue;
        if (time >= clip->start && time < clip_end(clip))
            return FALSE;
        if (clip_end(clip) <= time + 1e-9)
            before = MAX(before, clip_end(clip));
        if (clip->start >= time - 1e-9)
            after = MIN(after, clip->start);
    }
    if (!isfinite(after) || after - before <= boundary_epsilon)
        return FALSE;
    if (start)
        *start = before;
    if (end)
        *end = after;
    return TRUE;
}

typedef struct {
    const ErClip *clip;
    double start, end;
} PlacedClip;

static gint placed_order(gconstpointer first, gconstpointer second)
{
    const PlacedClip *a = first, *b = second;
    int tracks = g_ascii_strcasecmp(a->clip->track_id, b->clip->track_id);
    if (tracks)
        return tracks;
    return (a->start > b->start) - (a->start < b->start);
}

/* Swift Project.fits: the moved set stays at or after zero, and on each track no
 * adjacent pair overlaps once either side of the pair moved. Pairs are judged in the
 * positions the move produces, so movers may slide past stationary clips. */
static gboolean moved_fits(const ErProject *project, GHashTable *movers, double distance)
{
    g_autoptr(GArray) placed = g_array_sized_new(FALSE, FALSE, sizeof(PlacedClip),
                                                 project->clips->len);
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        PlacedClip item = { clip, clip->start, clip_end(clip) };
        if (g_hash_table_contains(movers, clip)) {
            item.start -= distance;
            item.end -= distance;
            if (item.start < -1e-9)
                return FALSE;
        }
        g_array_append_val(placed, item);
    }
    g_array_sort(placed, placed_order);
    const char *track_id = NULL;
    double previous_end = 0;
    gboolean previous_moved = FALSE;
    for (guint i = 0; i < placed->len; i++) {
        const PlacedClip *item = &g_array_index(placed, PlacedClip, i);
        gboolean moved = g_hash_table_contains(movers, item->clip);
        if (same_id(track_id, item->clip->track_id) && (moved || previous_moved) &&
            previous_end > item->start + boundary_epsilon)
            return FALSE;
        track_id = item->clip->track_id;
        previous_moved = moved;
        previous_end = item->end;
    }
    return TRUE;
}

double er_project_pull_left(ErProject *project, const ErTrack *track, double from, double amount)
{
    if (track->locked)
        return 0;
    g_autoptr(GHashTable) movers = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_autoptr(GHashTable) links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        if (!same_id(clip->track_id, track->id) || clip->start < from - boundary_epsilon)
            continue;
        g_hash_table_add(movers, clip);
        if (clip->linked_id)
            g_hash_table_add(links, g_ascii_strdown(clip->linked_id, -1));
    }
    if (g_hash_table_size(links)) {
        for (guint i = 0; i < project->clips->len; i++) {
            ErClip *clip = project->clips->pdata[i];
            if (clip->linked_id && !er_project_track(project, clip->track_id)->locked) {
                g_autofree char *link = g_ascii_strdown(clip->linked_id, -1);
                if (g_hash_table_contains(links, link))
                    g_hash_table_add(movers, clip);
            }
        }
    }
    if (!g_hash_table_size(movers))
        return 0;

    /* Swift pullLeft: take the whole shift when it fits, otherwise binary-search the
     * largest displacement that does and snap it to a frame when that still fits. */
    double safe = amount;
    if (!moved_fits(project, movers, safe)) {
        double ok = 0, bad = safe;
        for (int i = 0; i < 30; i++) {
            double mid = (ok + bad) / 2;
            if (moved_fits(project, movers, mid))
                ok = mid;
            else
                bad = mid;
        }
        double snap = round(ok * project->fps) / project->fps;
        safe = snap <= ok + 1e-9 ? snap : ok;
        if (!moved_fits(project, movers, safe))
            safe = ok;
    }
    if (safe <= 1e-9)
        return 0;

    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, movers);
    while (g_hash_table_iter_next(&iter, &value, NULL)) {
        ErClip *clip = value;
        clip->start = MAX(0, clip->start - safe);
    }
    er_project_sort_clips(project);
    return safe;
}

gboolean er_project_close_gap(ErProject *project, const char *track_id, double time)
{
    double start, end;
    return er_project_gap_at(project, track_id, time, &start, &end) &&
           er_project_pull_left(project, er_project_track(project, track_id), end, end - start) > 0;
}

static gboolean close_track_gaps(ErProject *project, const ErTrack *track)
{
    if (track->locked)
        return FALSE;
    gboolean changed = FALSE;
    for (;;) {
        double previous_end = NAN;
        gboolean pulled = FALSE;
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            if (!same_id(clip->track_id, track->id))
                continue;
            double gap = clip->start - previous_end;
            if (gap > boundary_epsilon) {
                pulled = er_project_pull_left(project, track, clip->start, gap) > 0;
                break;
            }
            previous_end = clip_end(clip);
        }
        if (!pulled)
            return changed;
        changed = TRUE;
    }
}

gboolean er_project_close_all_gaps(ErProject *project, const char *track_id)
{
    if (track_id) {
        const ErTrack *track = er_project_track(project, track_id);
        return track && close_track_gaps(project, track);
    }
    gboolean changed = FALSE;
    GPtrArray *tracks[] = { project->video_tracks, project->audio_tracks };
    for (guint kind = 0; kind < G_N_ELEMENTS(tracks); kind++)
        for (guint i = 0; i < tracks[kind]->len; i++)
            changed |= close_track_gaps(project, tracks[kind]->pdata[i]);
    return changed;
}

gboolean er_project_detach_audio(ErProject *project, const char *clip_id)
{
    const ErClip *clip = er_project_clip(project, clip_id);
    if (!clip || !clip->linked_id)
        return FALSE;
    g_autofree char *link = g_strdup(clip->linked_id);
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *current = project->clips->pdata[i];
        if (same_id(current->linked_id, link))
            g_clear_pointer(&current->linked_id, g_free);
    }
    return TRUE;
}
