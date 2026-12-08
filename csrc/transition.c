#include "transition.h"

#include <gio/gio.h>
#include <math.h>

#include "clip_time.h"
#include "clip_transform.h"
#include "project_internal.h"

static const double epsilon = 1e-6;

static gboolean same_id(const char *a, const char *b)
{
    return a && b && g_ascii_strcasecmp(a, b) == 0;
}

static double clip_end(const ErClip *clip)
{
    return clip->start + clip->duration;
}

static gboolean touching(const ErProject *project, const ErClip *before, const ErClip *after)
{
    return before && after && before != after && same_id(before->track_id, after->track_id) &&
           fabs(clip_end(before) - after->start) <= 0.5 / project->fps + epsilon;
}

static const ErClip *neighbour(const ErProject *project, const ErClip *clip, gboolean previous)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *candidate = project->clips->pdata[i];
        if (previous ? touching(project, candidate, clip) : touching(project, clip, candidate))
            return candidate;
    }
    return NULL;
}

static const ErAsset *source_asset(const ErProject *project, const ErClip *clip)
{
    if (clip->kind != ER_CLIP_MEDIA || clip->freeze)
        return NULL;
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    return asset && asset->kind != ER_MEDIA_IMAGE ? asset : NULL;
}

static double head_room(const ErProject *project, const ErClip *clip)
{
    return source_asset(project, clip) ? er_clip_timeline_span(clip, 0, clip->source_start) : INFINITY;
}

static double tail_room(const ErProject *project, const ErClip *clip)
{
    const ErAsset *asset = source_asset(project, clip);
    if (!asset)
        return INFINITY;
    const ErTrack *track = er_project_track(project, clip->track_id);
    double limit = track->kind == ER_AUDIO && asset->audio_duration > 0
        ? MIN(asset->duration, asset->audio_duration) : asset->duration;
    double out = clip->source_start + er_clip_source_length(clip);
    return MAX(0, er_clip_timeline_span(clip, out, limit));
}

static ErTransitionEdge transition_edge(const ErProject *project, const ErClip *before,
                                         const ErClip *after, gboolean *from_head)
{
    *from_head = FALSE;
    ErTransitionEdge none = {0};
    if (!touching(project, before, after) || after->transition_in == ER_TRANSITION_NONE)
        return none;
    ErTransitionKind kind = after->transition_in;
    double frame = 1 / project->fps;
    double cut = after->start;
    if (kind == ER_TRANSITION_DIP_TO_BLACK) {
        double duration = MIN(after->transition_duration, 2 * MIN(before->duration, after->duration));
        return duration + epsilon >= frame
            ? (ErTransitionEdge){kind, cut - duration / 2, cut + duration / 2} : none;
    }
    double want = MIN(after->transition_duration, MIN(before->duration, after->duration));
    double head = head_room(project, after), tail = tail_room(project, before);
    double duration = MIN(want, MAX(head, tail));
    if (duration + epsilon < frame)
        return none;
    *from_head = head + epsilon >= want || (tail + epsilon < want && head >= tail);
    return *from_head ? (ErTransitionEdge){kind, cut - duration, cut}
                      : (ErTransitionEdge){kind, cut, cut + duration};
}

gboolean er_project_transition_span(const ErProject *project, const char *into_id,
                                    double *start, double *end)
{
    const ErClip *clip = er_project_clip(project, into_id);
    if (!clip)
        return FALSE;
    gboolean head;
    ErTransitionEdge edge = transition_edge(project, neighbour(project, clip, TRUE), clip, &head);
    if (!edge.kind)
        return FALSE;
    if (start)
        *start = edge.start;
    if (end)
        *end = edge.end;
    return TRUE;
}

static void make_room(ErProject *project, const ErClip *before, ErClip *after, const ErTrack *track)
{
    if (after->transition_in == ER_TRANSITION_DIP_TO_BLACK ||
        !source_asset(project, after) || after->has_ramp)
        return;
    double frame = 1 / project->fps;
    double want = MIN(after->transition_duration, MIN(before->duration, after->duration - frame));
    double head = head_room(project, after);
    if (want <= MAX(head, tail_room(project, before)) + epsilon)
        return;
    double need = round((want - head) * project->fps) / project->fps;
    if (need <= epsilon || after->duration - need + epsilon < frame)
        return;
    double old_end = clip_end(after);
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        if ((clip == after || same_id(clip->linked_id, after->linked_id)) &&
            !er_project_track(project, clip->track_id)->locked && source_asset(project, clip) &&
            !clip->has_ramp && clip->duration - need + epsilon >= frame) {
            clip->source_start += need * clip->speed;
            clip->duration -= need;
            er_clip_clamp_fades(clip);
            er_clip_fit_transform(clip, 0);
        }
    }
    er_project_pull_left(project, track, old_end, need);
}

gboolean er_project_set_transition(ErProject *project, const char *into_id, ErTransitionKind kind,
                                   double duration, GError **error)
{
    ErClip *clip = (ErClip *)er_project_clip(project, into_id);
    const ErTrack *track = clip ? er_project_track(project, clip->track_id) : NULL;
    const ErClip *before = clip ? neighbour(project, clip, TRUE) : NULL;
    if (!track || track->kind != ER_VIDEO || track->locked ||
        kind < ER_TRANSITION_NONE || kind > ER_TRANSITION_WIPE ||
        (kind && (!before || !isfinite(duration) || duration <= 0))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "转场需要相邻且未锁定的视频片段和有效的时长。");
        return FALSE;
    }
    if (!kind)
        duration = 0;
    if (clip->transition_in == kind && clip->transition_duration == duration)
        return FALSE;
    clip->transition_in = kind;
    clip->transition_duration = duration;
    if (kind)
        make_room(project, before, clip, track);
    return TRUE;
}

ErTransitionPlan er_picture_transition(const ErProject *project, const ErClip *clip,
                                        const ErClip *previous, const ErClip *next)
{
    ErTransitionPlan plan = {0};
    gboolean head;
    ErTransitionEdge in = transition_edge(project, previous, clip, &head);
    if (in.kind) {
        if (in.kind == ER_TRANSITION_DIP_TO_BLACK)
            in.start = clip->start;
        else if (head)
            plan.lead_in = clip->start - in.start;
        plan.reveal = in;
    }
    ErTransitionEdge out = transition_edge(project, clip, next, &head);
    if (out.kind == ER_TRANSITION_DIP_TO_BLACK) {
        out.end = clip_end(clip);
        plan.conceal = out;
    } else if (out.kind && !head) {
        plan.tail_out = out.end - clip_end(clip);
    }
    return plan;
}

static const ErClip *linked_picture(const ErProject *project, const ErClip *audio)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (same_id(clip->linked_id, audio->linked_id) && source_asset(project, clip) &&
            er_project_track(project, clip->track_id)->kind == ER_VIDEO)
            return clip;
    }
    return NULL;
}

static const ErClip *linked_sound(const ErProject *project, const ErClip *picture, const char *track)
{
    if (picture && picture->linked_id) {
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            if (same_id(clip->linked_id, picture->linked_id) && same_id(clip->track_id, track) &&
                !clip->has_ramp && !clip->reversed && source_asset(project, clip))
                return clip;
        }
    }
    return NULL;
}

ErTransitionPlan er_audio_transition(const ErProject *project, const ErClip *clip)
{
    ErTransitionPlan plan = {0};
    if (!clip->linked_id || clip->has_ramp || clip->reversed || !source_asset(project, clip))
        return plan;
    const ErClip *picture = linked_picture(project, clip);
    if (!picture)
        return plan;
    double tolerance = 0.5 / project->fps + epsilon;
    gboolean head;
    const ErClip *previous = neighbour(project, picture, TRUE);
    const ErClip *audio_before = linked_sound(project, previous, clip->track_id);
    ErTransitionEdge in = transition_edge(project, previous, picture, &head);
    if (in.kind && audio_before && fabs(clip_end(audio_before) - clip->start) <= tolerance &&
        fabs(picture->start - clip->start) <= tolerance) {
        if (head)
            plan.lead_in = MAX(0, MIN(picture->start - in.start, head_room(project, clip)));
        plan.reveal = (ErTransitionEdge){in.kind, clip->start - plan.lead_in,
                                       MIN(in.end, clip_end(clip))};
    }
    const ErClip *next = neighbour(project, picture, FALSE);
    const ErClip *audio_after = linked_sound(project, next, clip->track_id);
    ErTransitionEdge out = transition_edge(project, picture, next, &head);
    if (out.kind && audio_after && fabs(audio_after->start - clip_end(clip)) <= tolerance &&
        fabs(clip_end(picture) - clip_end(clip)) <= tolerance) {
        if (out.kind != ER_TRANSITION_DIP_TO_BLACK && !head)
            plan.tail_out = MAX(0, MIN(out.end - clip_end(picture), tail_room(project, clip)));
        plan.conceal = (ErTransitionEdge){out.kind, MAX(out.start, clip->start),
                                        clip_end(clip) + plan.tail_out};
    }
    return plan;
}

double er_transition_progress(const ErTransitionEdge *edge, double time)
{
    return CLAMP((time - edge->start) / MAX(epsilon, edge->end - edge->start), 0, 1);
}

double er_transition_audio_gain(const ErTransitionPlan *plan, double time)
{
    double gain = 1;
    if (plan->reveal.kind && plan->reveal.end - plan->reveal.start > epsilon) {
        double progress = er_transition_progress(&plan->reveal, time);
        gain = plan->reveal.kind == ER_TRANSITION_DIP_TO_BLACK ? progress : sin(progress * G_PI / 2);
    }
    if (plan->conceal.kind && plan->conceal.end - plan->conceal.start > epsilon) {
        double progress = 1 - er_transition_progress(&plan->conceal, time);
        gain = MIN(gain, plan->conceal.kind == ER_TRANSITION_DIP_TO_BLACK
                            ? progress : sin(progress * G_PI / 2));
    }
    return gain;
}
