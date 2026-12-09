#ifndef EDITROOM_PROJECT_INTERNAL_H
#define EDITROOM_PROJECT_INTERNAL_H

#include "project.h"

double er_project_time_limit(const ErProject *project);
const ErClip *er_project_place_span(ErProject *project, const char *asset_id, const char *track_id,
                                    const char *audio_track_id, double start, double source_start,
                                    double duration, GError **error);
ErAsset *er_project_copy_asset(const ErAsset *asset);
ErMediaFolder *er_project_copy_folder(const ErMediaFolder *folder);
JsonObject *er_relink_preserved_metadata(JsonObject *extra);
/* Returns the part of path under root, or NULL when path is outside root. */
const char *er_media_path_suffix(const char *root, const char *path);
ErClip *er_project_copy_clip(const ErClip *clip);
void er_project_free_clip(gpointer clip);
/* Swift clampFades: both fades stay inside the clip, the out fade after the in fade. */
void er_clip_clamp_fades(ErClip *clip);
gboolean er_project_valid_clip(const ErProject *project, const ErClip *clip,
                               const ErAsset *asset, ErTrackKind track_kind);
void er_project_sort_clips(ErProject *project);
typedef gboolean (*ErClipPredicate)(const ErClip *clip, gpointer data);
gboolean er_project_split_matching(ErProject *project, double at, ErClipPredicate matches, gpointer data);
/* Takes ownership of the clips. Movers must first be detached from the project. */
void er_project_overwrite_clips(ErProject *project, GPtrArray *placed);
double er_project_pull_left(ErProject *project, const ErTrack *track, double from, double amount);

#endif
