#ifndef EDITROOM_CAPTION_RENDER_H
#define EDITROOM_CAPTION_RENDER_H

#include "project.h"

#include <gio/gio.h>
#include <framework/mlt.h>

/* Zero visible dimensions use the requested image size; encoders may pad explicit output. */
gboolean er_caption_attach(mlt_service output, const ErProject *project, int visible_width,
                            int visible_height, gboolean hlg, gint *failed, GError **error);

#endif
