#ifndef EDITROOM_ANALYSIS_AUDIO_H
#define EDITROOM_ANALYSIS_AUDIO_H

#include <gio/gio.h>

/* Mono float samples at 22050 Hz, including leading silence on the source clock.
 * The callback borrows the samples and may stop decoding by returning FALSE. */
typedef gboolean (*ErAnalysisAudioVisit)(const float *samples, int count, gpointer user, GError **error);
gboolean er_analysis_audio_read(const char *path, ErAnalysisAudioVisit visit, gpointer user,
                                GCancellable *cancel, GError **error);

#endif
