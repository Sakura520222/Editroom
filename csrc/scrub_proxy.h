#ifndef EDITROOM_SCRUB_PROXY_H
#define EDITROOM_SCRUB_PROXY_H

#include <gio/gio.h>

#define ER_SCRUB_PROXY_CACHE_VERSION 2

/* Generates a video-only, frame-aligned MP4. The caller provides the cache
 * directory. The destination is replaced only after a complete validated write. */
gboolean er_scrub_proxy_generate(const char *source, const char *destination,
                                 GCancellable *cancellable, GError **error);

/* Checks the frame clock, geometry, and file structure of a cache hit. The
 * caller keys the cache by source identity, modification time, and version. */
gboolean er_scrub_proxy_is_compatible(const char *source, const char *proxy,
                                      GCancellable *cancellable, GError **error);

#endif
