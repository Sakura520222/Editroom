#ifndef EDITROOM_SCRUB_AUDIO_INTERNAL_H
#define EDITROOM_SCRUB_AUDIO_INTERNAL_H

#include "scrub_audio.h"

enum { ER_AUDIO_MIX_RATE = 48000, ER_AUDIO_MIX_CHANNELS = 2 };

typedef gboolean (*ErAudioMixSink)(const guint8 *pcm, int samples, gint64 total_samples,
                                    gpointer data, GError **error);

gboolean er_media_read_audio_mix(const ErProject *project, ErAudioMixSink sink, gpointer data,
                                 GCancellable *cancellable, GError **error);
gboolean er_media_read_audio_mix_float(const ErProject *project, ErAudioMixSink sink, gpointer data,
                                       GCancellable *cancellable, GError **error);

#endif
