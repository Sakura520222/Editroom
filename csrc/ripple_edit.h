#ifndef EDITROOM_RIPPLE_EDIT_H
#define EDITROOM_RIPPLE_EDIT_H

#include "project.h"

/* Shifts the remainder of each deleted clip's own track. */
gboolean er_project_ripple_delete(ErProject *project, const char *clip_id, GError **error);

/* If the selected clip is at the playhead, its track and its linked tracks take part.
 * Otherwise the edit takes time out of every unlocked track. */
gboolean er_project_can_ripple_trim(const ErProject *project, const char *selection,
                                    double time, gboolean head);
gboolean er_project_ripple_trim(ErProject *project, const char *selection, double time,
                                gboolean head, double *playhead);

/* Only gaps that lead to a later clip can close. Single-gap closure can also remove a leading gap. */
gboolean er_project_gap_at(const ErProject *project, const char *track_id, double time,
                           double *start, double *end);
gboolean er_project_close_gap(ErProject *project, const char *track_id, double time);
/* A NULL track_id visits all tracks. Leading gaps are kept. */
gboolean er_project_close_all_gaps(ErProject *project, const char *track_id);

gboolean er_project_detach_audio(ErProject *project, const char *clip_id);

#endif
