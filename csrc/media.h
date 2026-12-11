#ifndef EDITROOM_MEDIA_H
#define EDITROOM_MEDIA_H

#include <gio/gio.h>

#include "project.h"

typedef struct ErMedia ErMedia;

typedef enum {
    ER_EXPORT_H264,
    ER_EXPORT_HEVC,
    ER_EXPORT_WAV,
    ER_EXPORT_FCPXML,
} ErExportFormat;

typedef enum { ER_EXPORT_HIGH, ER_EXPORT_WEB } ErExportQuality;
typedef enum {
    ER_EXPORT_SEQUENCE, ER_EXPORT_VERTICAL, ER_EXPORT_SQUARE, ER_EXPORT_PORTRAIT,
} ErExportShape;

typedef struct {
    ErExportFormat format;
    ErExportQuality quality;
    gboolean include_audio; /* WAV always contains audio. */
    ErExportShape shape;
    int height; /* Zero uses the sequence size; shaped output names its short side. */
    gboolean has_reframe;
    double center_x, center_y; /* Fraction across and down the original picture. */
    gboolean normalize_loudness;
    double target_lufs; /* Used when normalize_loudness is set, in [-40, -5]. */
    gboolean exclusive_destination; /* Publish only when the destination does not exist. */
} ErExportOptions;

typedef void (*ErExportProgress)(double fraction, gpointer user_data);
typedef struct {
    gboolean loudness_valid;
    double loudness_lufs, true_peak_dbtp;
} ErExportReport;

typedef struct {
    int width, height;
    int canvas_width, canvas_height;
    int x, y; /* Output window measured from the top left of the composited canvas. */
} ErExportLayout;

gboolean er_media_export_layout(const ErProject *project, const ErExportOptions *options,
                                ErExportLayout *layout, GError **error);
/* Whether the build exposes a Main10 encoder. The actual export checks the
 * working driver, sequence dimensions, frame rate and source compatibility. */
gboolean er_media_hdr_export_supported(void);

/* The caller owns the returned asset. No project is changed. */
ErAsset *er_media_probe(const char *path, GError **error);

/* A graph is owned by one caller. Use independent graphs for seek, playback and export. */
ErMedia *er_media_new(const ErProject *project, GError **error);
/* Borrows the validated asset UUID-to-path table during construction. This
 * graph supports interactive seeking and playback with original audio. */
ErMedia *er_media_new_preview(const ErProject *project, GHashTable *proxy_paths, GError **error);
ErMedia *er_media_new_scrub(const ErProject *project, GHashTable *proxy_paths, GError **error);
/* True when at least one video producer was opened from a proxy. */
gboolean er_media_uses_proxies(const ErMedia *media);
void er_media_free(ErMedia *media);

/* Returns tightly packed RGBA pixels and keeps the project aspect ratio. */
GBytes *er_media_seek(ErMedia *media, double seconds, int max_width, int max_height,
                      int *width, int *height, GError **error);
/* A standalone original-media picture, with captions, no larger than 640 px. */
GBytes *er_media_snapshot(const ErProject *project, double seconds, int *width, int *height,
                          GCancellable *cancellable, GError **error);

gboolean er_media_play(ErMedia *media, double seconds, int max_width, int max_height,
                       GError **error);
gboolean er_media_play_to(ErMedia *media, double seconds, double end, int max_width, int max_height,
                          GError **error);
/* Called on MLT threads, possibly before start returns. TRUE announces a
 * published frame. FALSE announces a new deadline without a frame. Query the
 * deadline after either event. The callback only schedules owner-thread work.
 * Keep user_data alive until er_media_stop() or er_media_free() returns. */
typedef void (*ErMediaPlaybackNotify)(gpointer user_data, gboolean frame_ready);
gboolean er_media_play_to_notify(ErMedia *media, double seconds, double end, int max_width, int max_height,
                                 ErMediaPlaybackNotify notify, gpointer user_data, GError **error);
gboolean er_media_play_to_monitor(ErMedia *media, double seconds, double end, int max_width, int max_height,
                                  double volume, ErMediaPlaybackNotify notify, gpointer user_data, GError **error);
void er_media_monitor_volume(ErMedia *media, double volume);
/* Takes one frame and its timestamp, if available. With notifications, drain
 * the bounded queue in timestamp order. Without notifications, only the newest
 * frame is retained. Reports the end after all remaining frames are taken. */
GBytes *er_media_playback_frame(ErMedia *media, double *seconds, int *width, int *height,
                                gboolean *finished);
/* Absolute g_get_monotonic_time() units, or zero until the end is scheduled. */
gint64 er_media_playback_deadline(ErMedia *media);
gboolean er_media_color_failed(ErMedia *media);
void er_media_stop(ErMedia *media);

/* Encodes to a sibling temporary file before replacing the destination. */
gboolean er_media_export(const ErProject *project, const char *path, GError **error);
gboolean er_media_export_as(const ErProject *project, const char *path, ErExportFormat format,
                            GError **error);
gboolean er_media_export_with_options(const ErProject *project, const char *path,
                                      const ErExportOptions *options, GCancellable *cancellable,
                                      GError **error);
/* The progress callback runs on the calling thread. Reports are optional and
 * measure the encoded audio before publishing a targeted-loudness export. */
gboolean er_media_export_with_progress(const ErProject *project, const char *path,
                                       const ErExportOptions *options, GCancellable *cancellable,
                                       ErExportProgress progress, gpointer user_data,
                                       ErExportReport *report, GError **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErMedia, er_media_free)

#endif
