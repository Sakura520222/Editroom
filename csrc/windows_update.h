#ifndef EDITROOM_WINDOWS_UPDATE_H
#define EDITROOM_WINDOWS_UPDATE_H

#include <gio/gio.h>

typedef enum {
    ER_WINDOWS_UPDATE_STABLE,
    ER_WINDOWS_UPDATE_BETA, /* Includes prereleases and stable releases. */
} ErWindowsUpdateChannel;

typedef enum {
    ER_WINDOWS_UPDATE_GTK,
    ER_WINDOWS_UPDATE_QT,
} ErWindowsUpdateEdition;

typedef struct {
    char *tag;
    gboolean prerelease;
    char *download_url;
    guint64 size;
    char *sha256;        /* Optional SHA-256 supplied by the GitHub asset record. */
    char *checksums_url; /* Optional SHA256SUMS.txt from the same release. */
    char *release_notes;
} ErWindowsUpdate;

typedef struct {
    gboolean automatic;
    ErWindowsUpdateChannel channel;
    gint64 last_check;   /* Unix seconds of the last attempt. */
    gint64 remind_after; /* Suppresses automatic checks until this Unix time. */
    char *skip_tag;      /* Owned. An exact tag to suppress. */
} ErWindowsUpdatePreferences;

/* Selects a newer published Windows x64 ZIP from a GitHub Releases JSON array.
 * repository is the trusted owner/name of the release repository.
 * On a successful check with no eligible update, *update is NULL.
 * The caller owns the returned update. Pass length -1 for terminated JSON. */
gboolean er_windows_update_select(const char *json, gssize length, const char *repository,
                                  const char *current_version, ErWindowsUpdateChannel channel,
                                  ErWindowsUpdate **update, GError **error);
gboolean er_windows_update_select_for_edition(const char *json, gssize length, const char *repository,
                                              const char *current_version, ErWindowsUpdateChannel channel,
                                              ErWindowsUpdateEdition edition,
                                              ErWindowsUpdate **update, GError **error);
void er_windows_update_free(ErWindowsUpdate *update);

const char *er_windows_update_current_version(void);
gboolean er_windows_update_available(void);
gboolean er_windows_update_check(ErWindowsUpdateChannel channel, const char *skip_tag,
                                 GCancellable *cancellable, ErWindowsUpdate **update, GError **error);
gboolean er_windows_update_check_for_edition(ErWindowsUpdateChannel channel, ErWindowsUpdateEdition edition,
                                             const char *skip_tag, GCancellable *cancellable,
                                             ErWindowsUpdate **update, GError **error);
void er_windows_update_check_async(GObject *source, ErWindowsUpdateChannel channel, const char *skip_tag,
                                   GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data);
/* Returns TRUE and sets *update to NULL when there is no update to show. */
gboolean er_windows_update_check_finish(GAsyncResult *result, ErWindowsUpdate **update, GError **error);

/* Initialize preferences to zero before the first read. Persistence is owned by the caller. */
void er_windows_update_preferences_read(ErWindowsUpdatePreferences *preferences, GKeyFile *settings);
void er_windows_update_preferences_write(const ErWindowsUpdatePreferences *preferences, GKeyFile *settings);
void er_windows_update_preferences_clear(ErWindowsUpdatePreferences *preferences);
gboolean er_windows_update_automatic_due(const ErWindowsUpdatePreferences *preferences, gint64 now);

/* Arguments following --check-for-updates. */
int er_windows_update_cli(int argc, char *const *argv);
int er_windows_update_cli_for_edition(int argc, char *const *argv, ErWindowsUpdateEdition edition);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErWindowsUpdate, er_windows_update_free)

#endif
