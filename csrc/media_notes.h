#ifndef EDITROOM_MEDIA_NOTES_H
#define EDITROOM_MEDIA_NOTES_H

#include <glib.h>

/* What an agent saw in a media file, kept on this computer per file (never in the project).
 * A changed file is a new file, so its old note is never used. */
#define ER_MEDIA_NOTES_MAX 800

/* The saved note text for the media at `path`, or NULL. Transfer full. */
char *er_media_notes_load(const char *path);
/* Saves up to ER_MEDIA_NOTES_MAX characters, attributed to `by` (optional). */
gboolean er_media_notes_save(const char *path, const char *text, const char *by, GError **error);

#endif
