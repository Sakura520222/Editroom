#ifndef EDITROOM_SCRUB_AUDIO_H
#define EDITROOM_SCRUB_AUDIO_H

#include <gio/gio.h>
#include "project.h"

#define ER_SCRUB_AUDIO_RATE 32000
#define ER_SCRUB_AUDIO_CHANNELS 2
#define ER_SCRUB_AUDIO_SAMPLE_BYTES 2
#define ER_SCRUB_AUDIO_MAX_SECONDS (45 * 60)

/* Returns owned interleaved stereo S16LE beginning at sequence time zero.
 * The sequence clock includes silent gaps and disabled tracks. The cache
 * limit is ER_SCRUB_AUDIO_MAX_SECONDS. */
GBytes *er_scrub_audio_render(const ErProject *project, GCancellable *cancellable, GError **error);

#endif
