#include "audio_duck.h"

#include "audio_waveform.h"
#include "clip_time.h"
#include "transition.h"

#include <math.h>

typedef struct { double start, end; } DuckSpan;
typedef struct { double time; float gain; } DuckKnot;

static const double activity_step = 0.05;
static const double activity_threshold = 0.03;
static const double merge_gap = 0.35;
static const double attack = 0.15;
static const double release = 0.5;
static const double knot_epsilon = 0.0001;

static double duck_linear_gain(double db)
{
    return db <= -59.5 ? 0 : pow(10, db / 20);
}

static GArray *waveform_for(GHashTable *waveforms, const ErAsset *asset, GCancellable *cancellable)
{
    GArray *waveform = g_hash_table_lookup(waveforms, asset->path);
    if (!waveform) {
        waveform = er_audio_waveform_read(asset->path, cancellable, NULL);
        if (!waveform)
            waveform = g_array_new(FALSE, FALSE, sizeof(ErWaveformBucket));
        g_hash_table_insert(waveforms, asset->path, waveform);
    }
    return waveform;
}

static void append_activity(GArray *spans, const ErClip *clip, const GArray *waveform,
                            GCancellable *cancellable)
{
    const double end = clip->start + clip->duration;
    const double gain = duck_linear_gain(clip->gain_db);
    double open = -1, time = clip->start;
    for (; time < end && !g_cancellable_is_cancelled(cancellable); time += activity_step) {
        double from = trunc(er_clip_source_time(clip, time) * ER_AUDIO_WAVEFORM_RATE);
        double to = trunc(er_clip_source_time(clip, time + activity_step) * ER_AUDIO_WAVEFORM_RATE);
        if (!isfinite(from) || !isfinite(to) || from >= waveform->len)
            break;
        float peak = 0;
        if (to >= 0 && to >= MAX(0, from)) {
            guint first = (guint)MAX(0, from);
            guint last = (guint)MIN(to, waveform->len - 1);
            for (guint i = first; i <= last; i++) {
                guint index = clip->reversed ? waveform->len - 1 - i : i;
                peak = MAX(peak, g_array_index(waveform, ErWaveformBucket, index).peak);
            }
        }
        const gboolean active = peak * gain * er_clip_fade_gain(clip, time) > activity_threshold;
        if (active && open < 0) {
            open = time;
        } else if (!active && open >= 0) {
            DuckSpan span = {open, time};
            g_array_append_val(spans, span);
            open = -1;
        }
    }
    if (open >= 0) {
        DuckSpan span = {open, MIN(time, end)};
        g_array_append_val(spans, span);
    }
}

static int compare_spans(gconstpointer left, gconstpointer right)
{
    const DuckSpan *a = left, *b = right;
    return (a->start > b->start) - (a->start < b->start);
}

static GArray *track_activity(const ErProject *project, const ErTrack *track, GHashTable *waveforms,
                              GCancellable *cancellable)
{
    GArray *spans = g_array_new(FALSE, FALSE, sizeof(DuckSpan));
    for (guint i = 0; i < project->clips->len && !g_cancellable_is_cancelled(cancellable); i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (clip->kind != ER_CLIP_MEDIA || g_ascii_strcasecmp(clip->track_id, track->id) != 0 ||
            clip->gain_db <= -59.5)
            continue;
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        if (!asset || !asset->path || !asset->has_audio)
            continue;
        GArray *waveform = waveform_for(waveforms, asset, cancellable);
        if (waveform->len)
            append_activity(spans, clip, waveform, cancellable);
    }

    g_array_sort(spans, compare_spans);
    guint merged = 0;
    for (guint i = 0; i < spans->len; i++) {
        DuckSpan span = g_array_index(spans, DuckSpan, i);
        if (merged && span.start - g_array_index(spans, DuckSpan, merged - 1).end < merge_gap) {
            DuckSpan *last = &g_array_index(spans, DuckSpan, merged - 1);
            last->end = MAX(last->end, span.end);
        } else {
            g_array_index(spans, DuckSpan, merged++) = span;
        }
    }
    g_array_set_size(spans, merged);
    return spans;
}

static void add_steps(GArray *marks, double start, double end, double step,
                      double clip_start, double clip_end, GCancellable *cancellable)
{
    const double lo = MAX(clip_start, start), hi = MIN(clip_end, end);
    if (hi <= lo + knot_epsilon)
        return;
    for (double time = lo; time < hi - knot_epsilon && !g_cancellable_is_cancelled(cancellable); time += step)
        g_array_append_val(marks, time);
    g_array_append_val(marks, hi);
}

static int compare_times(gconstpointer left, gconstpointer right)
{
    const double a = *(const double *)left, b = *(const double *)right;
    return (a > b) - (a < b);
}

static double duck_gain_at(const GArray *spans, guint first, guint last, double time, double low)
{
    double gain = 1;
    for (guint i = first; i < last; i++) {
        DuckSpan span = g_array_index(spans, DuckSpan, i);
        if (time < span.start - attack)
            break;
        if (time > span.end + release)
            continue;
        double fraction = time < span.start ? (span.start - time) / attack :
                          time > span.end ? (time - span.end) / release : 0;
        gain = MIN(gain, low + (1 - low) * fraction);
    }
    return gain;
}

static GArray *clip_knots(const ErClip *clip, const ErTrack *track, const GArray *spans,
                          ErTransitionPlan transition, GCancellable *cancellable)
{
    const double own_end = clip->start + clip->duration;
    const double start = clip->start - transition.lead_in, end = own_end + transition.tail_out;
    g_autoptr(GArray) marks = g_array_new(FALSE, FALSE, sizeof(double));
    g_array_append_val(marks, start);
    g_array_append_val(marks, end);
    if (clip->fade_in > 0)
        add_steps(marks, clip->start, clip->start + clip->fade_in,
                  clip->fade_in_curve == ER_FADE_LINEAR ? clip->fade_in : 0.05,
                  start, end, cancellable);
    if (clip->fade_out > 0)
        add_steps(marks, own_end - clip->fade_out, own_end,
                  clip->fade_out_curve == ER_FADE_LINEAR ? clip->fade_out : 0.05,
                  start, end, cancellable);
    if (transition.reveal.kind)
        add_steps(marks, transition.reveal.start, transition.reveal.end, 1.0 / 60, start, end, cancellable);
    if (transition.conceal.kind)
        add_steps(marks, transition.conceal.start, transition.conceal.end, 1.0 / 60, start, end, cancellable);

    guint first = 0;
    while (first < spans->len && g_array_index(spans, DuckSpan, first).end + release <= start)
        first++;
    guint last = first;
    for (; last < spans->len && !g_cancellable_is_cancelled(cancellable); last++) {
        DuckSpan span = g_array_index(spans, DuckSpan, last);
        if (span.start - attack >= end)
            break;
        const double edges[] = {span.start - attack, span.start, span.end, span.end + release};
        for (guint i = 0; i < G_N_ELEMENTS(edges); i++)
            if (edges[i] > start && edges[i] < end)
                g_array_append_val(marks, edges[i]);
    }
    if (g_cancellable_is_cancelled(cancellable))
        return NULL;

    g_array_sort(marks, compare_times);
    guint count = 0;
    for (guint i = 0; i < marks->len; i++) {
        double time = g_array_index(marks, double, i);
        if (!count || time - g_array_index(marks, double, count - 1) >= knot_epsilon)
            g_array_index(marks, double, count++) = time;
    }
    if (end - g_array_index(marks, double, count - 1) < knot_epsilon)
        g_array_index(marks, double, count - 1) = end;

    const double low = duck_linear_gain(track->duck_db);
    const float gain = (float)(duck_linear_gain(track->gain_db) * duck_linear_gain(clip->gain_db));
    g_autoptr(GArray) knots = g_array_sized_new(FALSE, FALSE, sizeof(DuckKnot), count);
    for (guint i = 0; i < count; i++) {
        double time = g_array_index(marks, double, i);
        while (first < last && g_array_index(spans, DuckSpan, first).end + release < time)
            first++;
        double own = er_clip_fade_gain(clip, CLAMP(time, clip->start, own_end));
        double duck = duck_gain_at(spans, first, last, time, low);
        DuckKnot knot = {time, gain * (float)(own * er_transition_audio_gain(&transition, time) * duck)};
        g_array_append_val(knots, knot);
    }
    return g_steal_pointer(&knots);
}

GHashTable *er_audio_duck_prepare(const ErProject *project, GCancellable *cancellable)
{
    g_autoptr(GHashTable) waveforms = NULL;
    g_autoptr(GHashTable) key_tracks = NULL;
    g_autoptr(GHashTable) plans = NULL;
    for (guint i = 0; i < project->audio_tracks->len && !g_cancellable_is_cancelled(cancellable); i++) {
        const ErTrack *track = project->audio_tracks->pdata[i];
        if (!track->duck_under || track->duck_db >= 0 || !er_project_track_audible(project, track))
            continue;
        const ErTrack *key = er_project_track(project, track->duck_under);
        if (!key || !er_project_track_audible(project, key))
            continue;

        if (!key_tracks) {
            key_tracks = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)g_array_unref);
            waveforms = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)g_array_unref);
        }
        GArray *spans = g_hash_table_lookup(key_tracks, key);
        if (!spans) {
            spans = track_activity(project, key, waveforms, cancellable);
            g_hash_table_insert(key_tracks, (gpointer)key, spans);
        }
        if (!spans->len)
            continue;

        for (guint j = 0; j < project->clips->len && !g_cancellable_is_cancelled(cancellable); j++) {
            const ErClip *clip = project->clips->pdata[j];
            if (clip->kind != ER_CLIP_MEDIA || g_ascii_strcasecmp(clip->track_id, track->id) != 0)
                continue;
            ErTransitionPlan transition = er_audio_transition(project, clip);
            GArray *knots = clip_knots(clip, track, spans, transition, cancellable);
            if (!knots)
                continue;
            if (!plans)
                plans = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)g_array_unref);
            g_hash_table_insert(plans, (gpointer)clip, knots);
        }
    }
    return g_cancellable_is_cancelled(cancellable) ? NULL : g_steal_pointer(&plans);
}

void er_audio_duck_apply(const GArray *knots, double start, double duration,
                         float *pcm, int samples, int channels)
{
    const DuckKnot *points = (const DuckKnot *)knots->data;
    guint left = 0, right = knots->len - 1;
    while (left < right) {
        guint middle = left + (right - left + 1) / 2;
        if (points[middle].time > start)
            right = middle - 1;
        else
            left = middle;
    }

    const double step = duration / samples;
    guint segment = left;
    for (int sample = 0; sample < samples; sample++) {
        double time = start + sample * step;
        while (segment + 1 < knots->len && time >= points[segment + 1].time)
            segment++;
        DuckKnot a = points[segment];
        float gain = a.gain;
        if (segment + 1 < knots->len && time > a.time) {
            DuckKnot b = points[segment + 1];
            double fraction = (time - a.time) / (b.time - a.time);
            gain = (float)(a.gain + fraction * (b.gain - a.gain));
        }
        for (int channel = 0; channel < channels; channel++)
            pcm[(gsize)sample * channels + channel] *= gain;
    }
}

