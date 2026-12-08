#ifndef EDITROOM_CLIP_TIME_H
#define EDITROOM_CLIP_TIME_H

#include "project.h"

#define ER_CLIP_SPEED_MIN 0.05
#define ER_CLIP_SPEED_MAX 100.0

typedef enum {
    ER_CLIP_FITS_SOURCE, ER_CLIP_TRIMMED_TO_SOURCE, ER_CLIP_PAST_SOURCE
} ErClipSourceFit;

/* Source times are unbounded offsets in the current direction of playback. */
double er_clip_source_time(const ErClip *clip, double timeline_time);
double er_clip_source_length(const ErClip *clip);
double er_clip_timeline_span(const ErClip *clip, double source_start, double source_end);
double er_clip_speed_at_source(const ErClip *clip, double source);
gboolean er_speed_ramp_valid(const ErSpeedRamp *ramp);
gboolean er_clip_same_ramp(const ErClip *first, const ErClip *second);
typedef struct { gint64 frame; double source; } ErRampSample;
/* Owned ordered map on the sequence clock. Curved sections are subdivided when
 * intermediate source-time samples differ from linear interpolation. */
GArray *er_clip_sample_ramp(const ErClip *clip, double fps, gint64 frames, double tolerance);
ErClipSourceFit er_clip_fit_source_limit(ErClip *clip, double source_end);

/* Retimes the clip and its unlocked linked clips. Returns TRUE only for a committed edit. */
gboolean er_project_set_speed(ErProject *project, const char *clip_id, double speed, GError **error);
/* Draws the four points as fractions across the current footage. NULL removes the ramp. */
gboolean er_project_set_ramp(ErProject *project, const char *clip_id, double middle_speed,
                              const double points[4], double start_speed, double end_speed,
                              GError **error);
/* Inserts a silent video hold, moving later clips on the affected tracks and their links.
 * The returned clip ID is owned by the caller. Failure leaves the project unchanged. */
char *er_project_insert_freeze(ErProject *project, const char *clip_id, double time, double hold,
                               GError **error);
/* Plays the same source span in the opposite direction for the clip and unlocked links. */
gboolean er_project_reverse_clip(ErProject *project, const char *clip_id, GError **error);
/* Fits clips after their asset's duration changes. Linked replacement streams may use their own fit limits. */
guint er_project_fit_clips(ErProject *project, const char *asset_id);

#endif
