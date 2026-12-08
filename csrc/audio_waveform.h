#ifndef ER_AUDIO_WAVEFORM_H
#define ER_AUDIO_WAVEFORM_H

#include <gio/gio.h>

G_BEGIN_DECLS

#define ER_AUDIO_WAVEFORM_RATE 200

typedef struct {
    float peak, left, right, rms;
} ErWaveformBucket;

/* Opt in to persistent caching in a dedicated absolute directory. Pass NULL
 * to disable it. The directory is copied and only created on a cache write. */
void er_audio_waveform_set_cache_directory(const char *directory);

/* Returns an owned reference to an immutable GArray of source-time buckets
 * in decode order. A stream shorter than a bucket returns an empty array.
 * The final incomplete bucket is discarded. Release with g_array_unref(). */
GArray *er_audio_waveform_read(const char *path, GCancellable *cancellable, GError **error);

G_END_DECLS

#endif
