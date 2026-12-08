#ifndef EDITROOM_RECOVERY_FILES_H
#define EDITROOM_RECOVERY_FILES_H

#include <gio/gio.h>

/* Absolute path for this process's snapshot of the given document UUID. */
char *er_recovery_path(const char *directory, const char *document_id);

/* Owned array of absolute paths, with an empty result for a missing directory.
 * Files belonging to an active or indeterminate process are skipped. */
GPtrArray *er_recovery_unowned(const char *directory, GError **error);

/* Atomically transfers a stale snapshot to the current process under a fresh
 * document UUID. The caller owns the returned UUID. */
char *er_recovery_claim(const char *directory, const char *path, GError **error);

/* Transfers ownership using a known document UUID. An existing destination is preserved. */
char *er_recovery_claim_as(const char *directory, const char *path,
                           const char *document_id, GError **error);

#endif
