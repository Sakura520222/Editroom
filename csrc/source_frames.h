#ifndef EDITROOM_SOURCE_FRAMES_H
#define EDITROOM_SOURCE_FRAMES_H

#include <gio/gio.h>

#define ER_SOURCE_FRAMES_MAX 12
#define ER_SOURCE_PHOTO_MAX_SIDE 768
#define ER_SOURCE_VIDEO_MAX_SIDE 360

typedef struct {
    double time; /* Actual presentation time relative to the source start. */
    int width, height;
    GBytes *rgba; /* Tightly packed straight RGBA, top row first. */
} ErSourceFrame;

/* Read an absolute local filename. Times must be finite, nonnegative and sorted.
 * The owned array has one frame per time. Duplicate selections share pixel storage. */
GPtrArray *er_source_frames_read(const char *local_path, const double *times, guint count,
                                int max_side, GCancellable *cancellable, GError **error);

#endif
