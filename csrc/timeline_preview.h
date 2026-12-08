#ifndef EDITROOM_TIMELINE_PREVIEW_H
#define EDITROOM_TIMELINE_PREVIEW_H

#include <gio/gio.h>
#include "project.h"

G_BEGIN_DECLS

#define ER_TIMELINE_PREVIEW_CACHE_VERSION 1

typedef struct {
    const char *path;
    guint64 first_frame;
    guint64 frame_count;
    const char *fingerprint;
} ErTimelinePreviewChunk;

/* Zero for an unsupported/empty sequence. The same frame lattice as ErMedia. */
guint64 er_timeline_preview_frame_count(const ErProject *project);

/* Renders [first_frame, first_frame + frame_count) through the real video
 * graph. A borrowed asset-ID -> proxy path table may accelerate input after
 * validation. Writes a video-only all-intra MP4 with local timestamps starting
 * at zero. The caller supplies a new cache path and a content fingerprint.
 * A failed or cancelled render leaves any existing destination untouched. */
gboolean er_timeline_preview_render(const ErProject *project, GHashTable *proxy_paths,
                                   const ErTimelinePreviewChunk *chunk,
                                   GCancellable *cancellable, GError **error);

/* Verifies chunk identity, geometry, frame clock, and seekable packet index. */
gboolean er_timeline_preview_is_valid(const ErProject *project, const ErTimelinePreviewChunk *chunk,
                                     GCancellable *cancellable, GError **error);

/* Owned playback-only snapshot at the cache raster. Chunks must be sorted,
 * contiguous and from the same sequence. Their positions and all original
 * audio remain on the full timeline clock. Play only the covered interval. */
ErProject *er_timeline_preview_playback_project(const ErProject *project, const ErTimelinePreviewChunk *chunks,
                                                gsize count, GCancellable *cancellable, GError **error);

G_END_DECLS

#endif
