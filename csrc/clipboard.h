#ifndef EDITROOM_CLIPBOARD_H
#define EDITROOM_CLIPBOARD_H

#include "project.h"

typedef struct ErClipboard ErClipboard;

/* Both commands include unlocked linked clips. An empty selection returns NULL. */
ErClipboard *er_clipboard_copy(const ErProject *project, const char *const *selection, gsize count);
ErClipboard *er_clipboard_cut(ErProject *project, const char *const *selection, gsize count);
void er_clipboard_free(ErClipboard *clipboard);

/* Returns owned new clip IDs, with video before audio. The project is unchanged on error.
 * same_project means the same open document, including across undo and redo. */
GPtrArray *er_clipboard_paste(const ErClipboard *clipboard, ErProject *project,
                             gboolean same_project, double time, double *end, GError **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErClipboard, er_clipboard_free)

#endif
