#ifndef EDITROOM_CLIP_TRANSFORM_H
#define EDITROOM_CLIP_TRANSFORM_H

#include "project.h"

gboolean er_transform_valid(const ErClipTransform *transform);
gboolean er_transform_animated(const ErClipTransform *transform);
gboolean er_clip_transform_active(const ErClip *clip);
/* Fit the move markers after the clip's start moved by head_delta. */
void er_clip_fit_transform(ErClip *clip, double head_delta);

#endif
