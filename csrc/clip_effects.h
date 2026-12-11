#ifndef EDITROOM_CLIP_EFFECTS_H
#define EDITROOM_CLIP_EFFECTS_H

#include "project.h"

#include <framework/mlt_producer.h>

gboolean er_clip_effects_valid(const ErClip *clip, ErTrackKind track_kind);
gboolean er_clip_hue_saturation_valid(const ErHueSaturation *value);
gboolean er_clip_levels_valid(const ErLevelsAdjust *value);
ErTextShadow er_clip_effective_shadow(const ErClip *clip);
gboolean er_clip_attach_key_mask(mlt_producer source, mlt_profile profile, const ErClip *clip, gboolean hlg);
/* Applies Hue/Saturation followed by Levels after the clip's grade. */
gboolean er_clip_attach_adjust(mlt_producer source, const ErClip *clip, gboolean hlg);

typedef struct { double x, y, width, height; } ErFittedPicture;
ErFittedPicture er_clip_fitted_picture(double aspect, double width, double height);

/* Fitted picture is transformed before its shadow; the returned RGBA is owned. */
guint8 *er_clip_render_shadow(const guint8 *pixels, int width, int height, double aspect,
                              int out_width, int out_height, ErTransformPose pose,
                              const ErTextShadow *shadow);

#endif
