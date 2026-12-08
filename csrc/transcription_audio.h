#ifndef EDITROOM_TRANSCRIPTION_AUDIO_H
#define EDITROOM_TRANSCRIPTION_AUDIO_H

#include <gio/gio.h>

/* Extracts audio as a new mono, 16 kHz, 16-bit PCM WAV. Gaps are retained.
 * Passing source_offset drops pre-stream padding and returns its exact duration;
 * add that duration to every recognizer timestamp to recover source time. */
gboolean er_transcription_extract_audio(const char *source, const char *wav,
                                         double *source_offset, GCancellable *cancel, GError **error);

#endif
