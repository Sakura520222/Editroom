#ifndef EDITROOM_MEDIA_LIBRARY_H
#define EDITROOM_MEDIA_LIBRARY_H

#include "project.h"
#include <gio/gio.h>

/* A linked picture/sound group counts as one timeline use. */
guint er_project_asset_clip_count(const ErProject *project, const char *asset_id);
const ErAsset *er_project_asset_for_clip(const ErProject *project, const char *clip_id);

const ErMediaFolder *er_project_linked_folder(const ErProject *project, const char *path);
/* Explicit re-import unhides the folder tree and merges overlapping linked roots. */
const ErMediaFolder *er_project_link_folder(ErProject *project, const char *path, GError **error);
/* Moves the paths for a linked root, its media and its exclusions, without touching disk files. */
gboolean er_project_relink_folder(ErProject *project, const char *old_root, const char *new_root, GError **error);
const char *er_media_path_suffix(const char *root, const char *path);
gboolean er_project_path_hidden(const ErProject *project, const char *path);
gboolean er_project_unhide_path(ErProject *project, const char *path);

/* Recursively finds media candidates. Paths are absolute and owned by the returned array. */
GPtrArray *er_media_folder_files(const char *path, GCancellable *cancellable, GError **error);

/* Takes the asset and its referencing clips out of the project. Disk files are untouched. */
gboolean er_project_remove_asset(ErProject *project, const char *asset_id, GError **error);
gboolean er_project_remove_media_folder(ErProject *project, const char *path, GError **error);

#endif
