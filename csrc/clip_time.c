#include "clip_time.h"
#include "clip_transform.h"

#include <gio/gio.h>
#include <math.h>

#include "project_internal.h"

gboolean er_speed_ramp_valid(const ErSpeedRamp *ramp)
{
    return isfinite(ramp->in_from) && isfinite(ramp->in_to) &&
           isfinite(ramp->out_from) && isfinite(ramp->out_to) &&
           ramp->in_from <= ramp->in_to && ramp->in_to <= ramp->out_from &&
           ramp->out_from <= ramp->out_to &&
           ramp->start_speed >= ER_CLIP_SPEED_MIN && ramp->start_speed <= ER_CLIP_SPEED_MAX &&
           ramp->end_speed >= ER_CLIP_SPEED_MIN && ramp->end_speed <= ER_CLIP_SPEED_MAX;
}

gboolean er_clip_same_ramp(const ErClip *first, const ErClip *second)
{
    if (first->has_ramp != second->has_ramp)
        return FALSE;
    const ErSpeedRamp *a = &first->ramp, *b = &second->ramp;
    return !first->has_ramp || (a->in_from == b->in_from && a->in_to == b->in_to &&
           a->out_from == b->out_from && a->out_to == b->out_to &&
           a->start_speed == b->start_speed && a->end_speed == b->end_speed);
}

static double interpolate_speed(double a, double b, double fraction)
{
    double easing = fraction * fraction * (3 - 2 * fraction);
    return exp(log(a) + (log(b) - log(a)) * easing);
}

double er_clip_speed_at_source(const ErClip *clip, double source)
{
    if (!clip->has_ramp)
        return clip->speed;
    const ErSpeedRamp *ramp = &clip->ramp;
    if (source < ramp->in_to) {
        if (source <= ramp->in_from)
            return ramp->start_speed;
        return interpolate_speed(ramp->start_speed, clip->speed,
                                 (source - ramp->in_from) / (ramp->in_to - ramp->in_from));
    }
    if (source > ramp->out_from) {
        if (source >= ramp->out_to)
            return ramp->end_speed;
        return interpolate_speed(clip->speed, ramp->end_speed,
                                 (source - ramp->out_from) / (ramp->out_to - ramp->out_from));
    }
    return clip->speed;
}

static double ramp_piece(const ErClip *clip, double a, double b)
{
    double va = er_clip_speed_at_source(clip, a), vb = er_clip_speed_at_source(clip, b);
    if (fabs(va - vb) < 1e-12 && fabs(va - er_clip_speed_at_source(clip, (a + b) / 2)) < 1e-12)
        return (b - a) / va;
    /* Swift integrates 1/speed over each curve section with 24 Simpson subintervals. */
    const int pieces = 24;
    double h = (b - a) / pieces;
    double sum = 1 / va + 1 / vb;
    for (int i = 1; i < pieces; i++)
        sum += (i % 2 ? 4 : 2) / er_clip_speed_at_source(clip, a + i * h);
    return sum * h / 3;
}

double er_clip_timeline_span(const ErClip *clip, double source_start, double source_end)
{
    if (!clip->has_ramp)
        return (source_end - source_start) / clip->speed;
    double a = MIN(source_start, source_end), b = MAX(source_start, source_end);
    const ErSpeedRamp *ramp = &clip->ramp;
    const double stops[] = {ramp->in_from, ramp->in_to, ramp->out_from, ramp->out_to, b};
    double time = 0;
    for (guint i = 0; i < G_N_ELEMENTS(stops) && a < b; i++) {
        if (stops[i] > a) {
            double stop = MIN(stops[i], b);
            time += ramp_piece(clip, a, stop);
            a = stop;
        }
    }
    return source_start <= source_end ? time : -time;
}

static double solve_source(const ErClip *clip, double a, double b, double time)
{
    double speed = er_clip_speed_at_source(clip, a);
    if (fabs(speed - er_clip_speed_at_source(clip, b)) < 1e-12 &&
        fabs(speed - er_clip_speed_at_source(clip, (a + b) / 2)) < 1e-12)
        return a + (b > a ? time : -time) * speed;
    double lo = 0, hi = 1;
    for (int n = 0; n < 40; n++) {
        double middle = (lo + hi) / 2;
        if (fabs(er_clip_timeline_span(clip, a, a + (b - a) * middle)) < time)
            lo = middle;
        else
            hi = middle;
    }
    return a + (b - a) * (lo + hi) / 2;
}

double er_clip_source_time(const ErClip *clip, double timeline_time)
{
    double a = clip->source_start;
    double offset = timeline_time - clip->start;
    if (clip->freeze || fabs(offset) < 1e-12)
        return a;
    if (!clip->has_ramp)
        return a + offset * clip->speed;
    const ErSpeedRamp *ramp = &clip->ramp;
    const double stops[] = {ramp->in_from, ramp->in_to, ramp->out_from, ramp->out_to};
    double left = fabs(offset);
    int direction = offset > 0 ? 1 : -1;
    for (guint i = 0; i < G_N_ELEMENTS(stops); i++) {
        double stop = stops[direction > 0 ? i : G_N_ELEMENTS(stops) - 1 - i];
        if ((stop - a) * direction <= 0)
            continue;
        double time = fabs(er_clip_timeline_span(clip, a, stop));
        if (time >= left)
            return solve_source(clip, a, stop, left);
        left -= time;
        a = stop;
    }
    return a + direction * left * er_clip_speed_at_source(clip, a + direction * 1e-9);
}

double er_clip_source_length(const ErClip *clip)
{
    if (clip->freeze)
        return 0;
    return clip->has_ramp ? er_clip_source_time(clip, clip->start + clip->duration) - clip->source_start
                          : clip->duration * clip->speed;
}

static ErRampSample ramp_sample(const ErClip *clip, double fps, gint64 frame)
{
    return (ErRampSample){frame, er_clip_source_time(clip, clip->start + frame / fps)};
}

static void append_samples(GArray *samples, const ErClip *clip, double fps,
                           ErRampSample start, ErRampSample end, double tolerance)
{
    gint64 span = end.frame - start.frame;
    if (span <= 0)
        return;
    for (int quarter = 1; quarter < 4 && span > 1; quarter++) {
        gint64 frame = start.frame + (span * quarter + 2) / 4;
        if (frame == start.frame || frame == end.frame)
            continue;
        ErRampSample point = ramp_sample(clip, fps, frame);
        double linear = start.source + (end.source - start.source) * (frame - start.frame) / span;
        if (fabs(point.source - linear) > tolerance) {
            ErRampSample middle = ramp_sample(clip, fps, start.frame + span / 2);
            append_samples(samples, clip, fps, start, middle, tolerance);
            append_samples(samples, clip, fps, middle, end, tolerance);
            return;
        }
    }
    g_array_append_val(samples, end);
}

GArray *er_clip_sample_ramp(const ErClip *clip, double fps, gint64 frames, double tolerance)
{
    const ErSpeedRamp *ramp = &clip->ramp;
    const double marks[] = {ramp->in_from, ramp->in_to, ramp->out_from, ramp->out_to};
    GArray *samples = g_array_new(FALSE, FALSE, sizeof(ErRampSample));
    ErRampSample previous = ramp_sample(clip, fps, 0);
    ErRampSample last = ramp_sample(clip, fps, frames);
    g_array_append_val(samples, previous);
    for (guint i = 0; i < G_N_ELEMENTS(marks); i++) {
        if (marks[i] <= clip->source_start || marks[i] >= last.source)
            continue;
        double time = er_clip_timeline_span(clip, clip->source_start, marks[i]);
        double frame = CLAMP(time * fps, 0, frames);
        gint64 lower = (gint64)floor(frame), upper = (gint64)ceil(frame);
        if (lower > previous.frame) {
            ErRampSample sample = ramp_sample(clip, fps, lower);
            append_samples(samples, clip, fps, previous, sample, tolerance);
            previous = sample;
        }
        if (upper > previous.frame) {
            previous = ramp_sample(clip, fps, upper);
            g_array_append_val(samples, previous);
        }
    }
    append_samples(samples, clip, fps, previous, last, tolerance);
    return samples;
}

ErClipSourceFit er_clip_fit_source_limit(ErClip *clip, double source_end)
{
    if (clip->freeze)
        return clip->source_start < source_end ? ER_CLIP_FITS_SOURCE : ER_CLIP_PAST_SOURCE;
    if (clip->source_start + er_clip_source_length(clip) <= source_end + 1e-4)
        return ER_CLIP_FITS_SOURCE;
    if (clip->source_start >= source_end - 1e-3 ||
        er_clip_timeline_span(clip, clip->source_start, source_end) <= 1e-6)
        return ER_CLIP_PAST_SOURCE;
    clip->duration = er_clip_timeline_span(clip, clip->source_start, source_end);
    er_clip_clamp_fades(clip);
    er_clip_fit_transform(clip, 0);
    return ER_CLIP_TRIMMED_TO_SOURCE;
}

static gboolean same_id(const char *first, const char *second)
{
    return first && second && g_ascii_strcasecmp(first, second) == 0;
}

guint er_project_fit_clips(ErProject *project, const char *asset_id)
{
    const ErAsset *asset = er_project_asset(project, asset_id);
    if (!asset || asset->kind == ER_MEDIA_IMAGE)
        return 0;

    guint affected = 0;
    for (guint i = project->clips->len; i > 0;) {
        ErClip *clip = project->clips->pdata[--i];
        if (!same_id(clip->asset_id, asset_id))
            continue;
        ErClipSourceFit result = er_clip_fit_source_limit(clip, asset->duration);
        if (result != ER_CLIP_FITS_SOURCE)
            affected++;
        if (result == ER_CLIP_PAST_SOURCE)
            g_ptr_array_remove_index(project->clips, i);
    }
    return affected;
}

static gboolean edit_error(GError **error, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, message);
    return FALSE;
}

static gboolean can_retime(const ErProject *project, const ErClip *clip)
{
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    return asset && asset->kind != ER_MEDIA_IMAGE && !clip->freeze;
}

gboolean er_project_reverse_clip(ErProject *project, const char *clip_id, GError **error)
{
    const ErClip *selected = er_project_clip(project, clip_id);
    const ErTrack *track = selected ? er_project_track(project, selected->track_id) : NULL;
    if (!track || track->locked || !can_retime(project, selected))
        return edit_error(error, "只能反向播放未锁定的音视频片段。");

    gboolean backwards = !selected->reversed;
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        if ((clip != selected && !same_id(clip->linked_id, selected->linked_id)) ||
            clip->reversed == backwards || er_project_track(project, clip->track_id)->locked ||
            !can_retime(project, clip))
            continue;
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        clip->source_start = MAX(0, asset->duration - (clip->source_start + er_clip_source_length(clip)));
        if (clip->has_ramp) {
            ErSpeedRamp ramp = clip->ramp;
            double length = asset->duration;
            clip->ramp = (ErSpeedRamp){length - ramp.out_to, length - ramp.out_from,
                length - ramp.in_to, length - ramp.in_from, ramp.end_speed, ramp.start_speed};
        }
        clip->reversed = backwards;
    }
    return TRUE;
}

typedef struct {
    ErClip *clip;
    double start, duration, speed;
    gboolean has_ramp;
    ErSpeedRamp ramp;
} Retime;

typedef struct {
    double speed, start_speed, end_speed;
    const double *points;
    gboolean edit_ramp;
} RetimeSettings;

static void set_ramp(ErClip *clip, double length, const RetimeSettings *settings)
{
    const double *p = settings->points;
    gboolean in = p && p[1] - p[0] > 0.001;
    gboolean out = p && p[3] - p[2] > 0.001;
    clip->has_ramp = length > 0 && (in || out);
    if (!clip->has_ramp)
        return;
    double s = clip->source_start;
    clip->ramp = (ErSpeedRamp){in ? s + p[0] * length : s, in ? s + p[1] * length : s,
        out ? s + p[2] * length : s + length, out ? s + p[3] * length : s + length,
        in ? settings->start_speed : clip->speed, out ? settings->end_speed : clip->speed};
}

static gint compare_start(gconstpointer left, gconstpointer right)
{
    const ErClip *a = *(const ErClip *const *)left;
    const ErClip *b = *(const ErClip *const *)right;
    return (a->start > b->start) - (a->start < b->start);
}

static gboolean plan_track_retime(const ErProject *project, GPtrArray *clips, const GHashTable *chosen,
                                  const RetimeSettings *settings, GArray *edits, GError **error)
{
    g_ptr_array_sort(clips, compare_start);
    double shift = 0.0, previous_end = 0.0;
    for (guint i = 0; i < clips->len; i++) {
        ErClip *clip = clips->pdata[i];
        ErClip changed = *clip;
        if (g_hash_table_contains((GHashTable *)chosen, clip)) {
            const ErAsset *asset = er_project_asset(project, clip->asset_id);
            double length = MIN(er_clip_source_length(clip), asset->duration - clip->source_start);
            changed.speed = settings->speed;
            if (settings->edit_ramp)
                set_ramp(&changed, length, settings);
            if (changed.speed != clip->speed || !er_clip_same_ramp(clip, &changed)) {
                double duration = er_clip_timeline_span(&changed, clip->source_start,
                                                        clip->source_start + length);
                changed.duration = MAX(1.0, round(duration * project->fps)) / project->fps;
                changed.start += shift;
                shift += changed.duration - clip->duration;
            }
        }
        changed.start = MAX(changed.start, previous_end);
        previous_end = changed.start + changed.duration;
        if (!isfinite(previous_end) || previous_end > er_project_time_limit(project))
            return edit_error(error, "变速后的片段超出时间线范围。");
        if (changed.start != clip->start || changed.duration != clip->duration ||
            changed.speed != clip->speed || !er_clip_same_ramp(clip, &changed)) {
            Retime edit = { clip, changed.start, changed.duration, changed.speed,
                            changed.has_ramp, changed.ramp };
            g_array_append_val(edits, edit);
        }
    }
    return TRUE;
}

static gboolean retime_clips(ErProject *project, const char *clip_id, const RetimeSettings *settings,
                             GError **error)
{
    const ErClip *selected = er_project_clip(project, clip_id);
    const ErTrack *track = selected ? er_project_track(project, selected->track_id) : NULL;
    if (!track || track->locked || !can_retime(project, selected) || !isfinite(settings->speed))
        return edit_error(error, "只能对未锁定的音视频片段设置播放速度。");

    g_autoptr(GHashTable) chosen = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_autoptr(GHashTable) lanes = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL,
                                                       (GDestroyNotify)g_ptr_array_unref);
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        if (clip != selected && !same_id(clip->linked_id, selected->linked_id))
            continue;
        const ErTrack *clip_track = er_project_track(project, clip->track_id);
        if (clip_track && !clip_track->locked && can_retime(project, clip) &&
            (clip->speed != settings->speed || settings->edit_ramp)) {
            g_hash_table_add(chosen, clip);
            if (!g_hash_table_contains(lanes, clip_track))
                g_hash_table_insert(lanes, (gpointer)clip_track, g_ptr_array_new());
        }
    }
    if (!g_hash_table_size(chosen))
        return FALSE;

    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        GPtrArray *lane = g_hash_table_lookup(lanes, er_project_track(project, clip->track_id));
        if (lane)
            g_ptr_array_add(lane, clip);
    }

    g_autoptr(GArray) edits = g_array_new(FALSE, FALSE, sizeof(Retime));
    GHashTableIter lanes_iter;
    gpointer clips;
    g_hash_table_iter_init(&lanes_iter, lanes);
    while (g_hash_table_iter_next(&lanes_iter, NULL, &clips))
        if (!plan_track_retime(project, clips, chosen, settings, edits, error))
            return FALSE;

    for (guint i = 0; i < edits->len; i++) {
        const Retime *edit = &g_array_index(edits, Retime, i);
        edit->clip->start = edit->start;
        edit->clip->duration = edit->duration;
        edit->clip->speed = edit->speed;
        edit->clip->has_ramp = edit->has_ramp;
        edit->clip->ramp = edit->ramp;
        er_clip_clamp_fades(edit->clip);
        er_clip_fit_transform(edit->clip, 0);
    }
    return edits->len > 0;
}

gboolean er_project_set_speed(ErProject *project, const char *clip_id, double speed, GError **error)
{
    if (!isfinite(speed))
        return edit_error(error, "播放速度无效。");
    RetimeSettings settings = { .speed = CLAMP(speed, ER_CLIP_SPEED_MIN, ER_CLIP_SPEED_MAX) };
    return retime_clips(project, clip_id, &settings, error);
}

gboolean er_project_set_ramp(ErProject *project, const char *clip_id, double middle_speed,
                              const double points[4], double start_speed, double end_speed,
                              GError **error)
{
    if (!isfinite(middle_speed) || (points && (!isfinite(start_speed) || !isfinite(end_speed))))
        return edit_error(error, "播放速度无效。");
    for (guint i = 0; points && i < 4; i++) {
        if (!(points[i] >= 0 && points[i] <= 1) || (i && points[i] < points[i - 1]))
            return edit_error(error, "变速曲线的四个控制点必须在 0 到 1 之间按顺序排列。");
    }
    RetimeSettings settings = { .speed = CLAMP(middle_speed, ER_CLIP_SPEED_MIN, ER_CLIP_SPEED_MAX),
        .start_speed = CLAMP(start_speed, ER_CLIP_SPEED_MIN, ER_CLIP_SPEED_MAX),
        .end_speed = CLAMP(end_speed, ER_CLIP_SPEED_MIN, ER_CLIP_SPEED_MAX),
        .points = points, .edit_ramp = TRUE };
    return retime_clips(project, clip_id, &settings, error);
}
