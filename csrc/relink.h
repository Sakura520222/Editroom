#ifndef EDITROOM_RELINK_H
#define EDITROOM_RELINK_H

#include "project.h"

/* Uses successfully probed media metadata. The project owns the replacement path and preserves
 * the existing asset ID and name. On error the asset and all clips remain unchanged. */
gboolean er_project_relink_asset(ErProject *project, const char *asset_id,
                                 const ErAsset *replacement, GError **error);

#endif
