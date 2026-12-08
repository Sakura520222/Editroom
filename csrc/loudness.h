#ifndef EDITROOM_LOUDNESS_H
#define EDITROOM_LOUDNESS_H

#include <gio/gio.h>
#include <stdio.h>

enum { ER_LOUDNESS_RATE = 48000, ER_LOUDNESS_CHANNELS = 2 };

typedef struct {
    gboolean valid;
    double lufs;
    double peak_db;
    double true_peak_db;
} ErLoudnessResult;

/* Streams contain native Float32 interleaved stereo PCM at 48 kHz. Input is
 * seekable and rewound for every pass. Length is given in stereo frames.
 * Unmeasurable short or silent audio succeeds with result.valid == FALSE. */
gboolean er_loudness_measure(FILE *input, guint64 frames, GCancellable *cancellable,
                              ErLoudnessResult *result, GError **error);
/* Decode the actual 48 kHz stereo audio of a rendered local media file. */
gboolean er_loudness_measure_export(const char *path, GCancellable *cancellable,
                                     ErLoudnessResult *result, GError **error);

/* Output is a distinct empty stream at offset zero. Exactly frames are written
 * and flushed on success, with lookahead latency removed. Both streams remain
 * caller-owned. The optional result measures the processed PCM before encoding. */
gboolean er_loudness_normalize(FILE *input, FILE *output, guint64 frames, double target_lufs,
                                double ceiling_dbtp, GCancellable *cancellable,
                                ErLoudnessResult *result, GError **error);

#endif
