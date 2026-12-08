#ifndef ER_AUDIO_WAVEFORM_CACHE_H
#define ER_AUDIO_WAVEFORM_CACHE_H

#include "audio_waveform.h"

GFileInfo *er_waveform_file_stamp(GFile *file, GCancellable *cancellable, GError **error);
gboolean er_waveform_same_stamp(GFileInfo *a, GFileInfo *b);
char *er_waveform_cache_path(const char *filename, GFileInfo *stamp);
GArray *er_waveform_cache_load(const char *record, GCancellable *cancellable);
void er_waveform_cache_store(const char *record, const GArray *buckets, GFile *source,
                             GFileInfo *expected, GCancellable *cancellable);

#endif
