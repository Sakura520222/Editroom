#ifndef EDITROOM_AUDIO_DUCK_H
#define EDITROOM_AUDIO_DUCK_H

#include <gio/gio.h>
#include "project.h"

/* Clip pointer → owned immutable gain knots. NULL when no plans are needed.
 * The caller checks cancellation before installing plans on its graph. */
GHashTable *er_audio_duck_prepare(const ErProject *project, GCancellable *cancellable);
void er_audio_duck_apply(const GArray *knots, double start, double duration,
                         float *pcm, int samples, int channels);

#endif
