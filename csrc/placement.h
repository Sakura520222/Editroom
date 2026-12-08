#ifndef EDITROOM_PLACEMENT_H
#define EDITROOM_PLACEMENT_H

#include "project.h"

double er_project_placement_duration(const ErProject *project, const ErAsset *asset);

/* NULL chooses a free lane; explicit targets retain er_project_place overwrite semantics.
 * A video asset's linked sound is placed on a free audio lane. New lanes roll back on failure. */
const ErClip *er_project_place_at_playhead(ErProject *project, const char *asset_id,
                                           const char *track_id, double time, GError **error);

/* NAN start appends on the target lane. NAN duration uses the rest of the source, or five seconds
 * for images. Video with audio returns the video clip; its audio partner shares its linked ID. */
const ErClip *er_project_place_asset_range(ErProject *project, const char *asset_id,
                                           const char *track_id, double start, double source_start,
                                           double duration, GError **error);

#endif
