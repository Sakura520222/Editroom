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

typedef enum {
    ER_LOG_NONE, ER_LOG_APPLE, ER_LOG_APPLE_2, ER_LOG_UNSUPPORTED,
} ErLogProfile;

struct AVFormatContext;
struct AVStream;

/* Uses the same QuickTime sample description as source-frame sampling. */
ErLogProfile er_source_log_profile(const char *path, struct AVFormatContext *format,
                                   struct AVStream *stream, int *matrix, int *range,
                                   GCancellable *cancellable);
void er_apple_log_rgb709(ErLogProfile profile, const double encoded[3], double linear[3]);

/* Read an absolute local filename. Times must be finite, nonnegative and sorted.
 * The owned array has one frame per time. Duplicate selections share pixel storage. */
GPtrArray *er_source_frames_read(const char *local_path, const double *times, guint count,
                                int max_side, GCancellable *cancellable, GError **error);

#endif
