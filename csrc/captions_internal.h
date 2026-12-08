#ifndef EDITROOM_CAPTIONS_INTERNAL_H
#define EDITROOM_CAPTIONS_INTERNAL_H

#include "captions.h"

ErCaptionData *er_caption_data_copy(const ErCaptionData *data);
void er_caption_data_free(ErCaptionData *data);
gboolean er_caption_read_project(ErProject *project, JsonObject *object, GError **error);
void er_caption_write_project(const ErProject *project, JsonObject *object);
/* Import an asset's caption data without replacing existing destination cues or fixes. */
void er_caption_transfer(ErCaptionData **destination, const ErCaptionData *source,
                          const char *source_id, const char *destination_id, gboolean activate);

#endif
