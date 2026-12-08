#include "clip_transform.h"

#include <gio/gio.h>
#include <math.h>

ErClipTransform er_clip_transform_default(void)
{
    return (ErClipTransform){.scale = 1, .zoom.from = 1};
}

ErTransformMotion er_transform_starter(ErTransformMode mode, double from, double duration)
{
    if (!isfinite(duration) || duration <= 0 || mode < ER_MOTION_IN || mode > ER_MOTION_OUT)
        return (ErTransformMotion){0};
    double move = MIN(CLAMP(duration / 4, 0.5, 2), duration / 2);
    return (ErTransformMotion){.mode = mode, .from = from, .smooth = TRUE,
        .p2 = mode == ER_MOTION_OUT ? 0 : move,
        .p3 = mode == ER_MOTION_IN ? duration : duration - move, .p4 = duration};
}

static gboolean scale_valid(double scale)
{
    return scale >= 0.05 && scale <= 10;
}

static gboolean motion_valid(ErTransformMotion motion, gboolean zoom)
{
    if (motion.mode == ER_MOTION_NONE)
        return TRUE;
    return motion.mode >= ER_MOTION_IN && motion.mode <= ER_MOTION_OUT &&
           (zoom ? scale_valid(motion.from) : isfinite(motion.from)) &&
           isfinite(motion.p1) && isfinite(motion.p2) && isfinite(motion.p3) && isfinite(motion.p4);
}

gboolean er_transform_valid(const ErClipTransform *transform)
{
    return scale_valid(transform->scale) && isfinite(transform->x) && isfinite(transform->y) &&
           motion_valid(transform->zoom, TRUE) && motion_valid(transform->x_move, FALSE) &&
           motion_valid(transform->y_move, FALSE);
}

gboolean er_transform_animated(const ErClipTransform *transform)
{
    return transform->zoom.mode || transform->x_move.mode || transform->y_move.mode;
}

gboolean er_clip_transform_active(const ErClip *clip)
{
    const ErClipTransform *transform = &clip->transform;
    return clip->has_transform && (transform->scale != 1 || transform->x != 0 ||
           transform->y != 0 || er_transform_animated(transform));
}

static void fit_motion(ErTransformMotion *motion, double shift, double length)
{
    if (!motion->mode)
        return;
    motion->p1 = CLAMP(motion->p1 - shift, 0, length);
    motion->p2 = CLAMP(motion->p2 - shift, motion->p1, length);
    motion->p3 = CLAMP(motion->p3 - shift, motion->p2, length);
    motion->p4 = CLAMP(motion->p4 - shift, motion->p3, length);
}

void er_clip_fit_transform(ErClip *clip, double head_delta)
{
    if (!clip->has_transform)
        return;
    fit_motion(&clip->transform.zoom, head_delta, clip->duration);
    fit_motion(&clip->transform.x_move, head_delta, clip->duration);
    fit_motion(&clip->transform.y_move, head_delta, clip->duration);
}

static double motion_ramp(double time, double first, double last, gboolean smooth)
{
    if (last - first <= 1e-6)
        return time >= first ? 1 : 0;
    double progress = CLAMP((time - first) / (last - first), 0, 1);
    return smooth ? progress * progress * (3 - 2 * progress) : progress;
}

static double motion_progress(ErTransformMotion motion, double time)
{
    if (motion.mode == ER_MOTION_OUT || (motion.mode == ER_MOTION_IN_OUT && time >= motion.p3))
        return 1 - motion_ramp(time, motion.p3, motion.p4, motion.smooth);
    return motion_ramp(time, motion.p1, motion.p2, motion.smooth);
}

static double clamp_axis(double offset, double scale)
{
    double margin = (scale - 1) / 2;
    return scale > 1.001 ? CLAMP(offset, -margin, margin) : offset;
}

static double blend(double from, double to, double progress)
{
    return (1 - progress) * from + progress * to;
}

ErTransformPose er_clip_transform_at(const ErClip *clip, double time)
{
    if (!clip->has_transform)
        return (ErTransformPose){.scale = 1};
    const ErClipTransform *transform = &clip->transform;
    double x = clamp_axis(transform->x, transform->scale);
    double y = clamp_axis(transform->y, transform->scale);
    double scale = transform->scale, offset_factor = 1;
    if (transform->zoom.mode) {
        double from = transform->zoom.from;
        double progress = motion_progress(transform->zoom, time);
        scale = blend(from, scale, progress);
        offset_factor = from > 1.001 && transform->scale > 1.001
            ? (scale - 1) / (transform->scale - 1) : progress;
    }
    x = transform->x_move.mode ? blend(transform->x_move.from, x, motion_progress(transform->x_move, time))
                               : x * offset_factor;
    y = transform->y_move.mode ? blend(transform->y_move.from, y, motion_progress(transform->y_move, time))
                               : y * offset_factor;
    return (ErTransformPose){scale, clamp_axis(x, scale), clamp_axis(y, scale)};
}

static gboolean same_motion(ErTransformMotion a, ErTransformMotion b)
{
    return a.mode == b.mode && (!a.mode || (a.from == b.from && a.p1 == b.p1 && a.p2 == b.p2 &&
           a.p3 == b.p3 && a.p4 == b.p4 && !!a.smooth == !!b.smooth));
}

static gboolean same_transform(const ErClipTransform *a, const ErClipTransform *b)
{
    return a->scale == b->scale && a->x == b->x && a->y == b->y &&
           same_motion(a->zoom, b->zoom) && same_motion(a->x_move, b->x_move) &&
           same_motion(a->y_move, b->y_move);
}

gboolean er_project_set_transform(ErProject *project, const char *clip_id,
                                  const ErClipTransform *transform, GError **error)
{
    ErClip *clip = (ErClip *)er_project_clip(project, clip_id);
    const ErTrack *track = clip ? er_project_track(project, clip->track_id) : NULL;
    if (!track || track->kind != ER_VIDEO || track->locked || clip->kind == ER_CLIP_TEXT ||
        (transform && !er_transform_valid(transform))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "只能在未锁定的画面片段上设置有效的缩放和位置。");
        return FALSE;
    }
    ErClip result = *clip;
    result.has_transform = transform != NULL;
    result.transform = transform ? *transform : er_clip_transform_default();
    er_clip_fit_transform(&result, 0);
    if (clip->has_transform == result.has_transform &&
        (!result.has_transform || same_transform(&clip->transform, &result.transform)))
        return FALSE;
    clip->has_transform = result.has_transform;
    clip->transform = result.transform;
    return TRUE;
}
