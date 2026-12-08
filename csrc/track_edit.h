#ifndef EDITROOM_TRACK_EDIT_H
#define EDITROOM_TRACK_EDIT_H

#include "project.h"

typedef enum { ER_TRACK_HIDDEN, ER_TRACK_MUTED, ER_TRACK_SOLO, ER_TRACK_LOCKED } ErTrackFlag;

typedef enum {
    ER_TRACK_UPDATE_HIDDEN = 1 << 0,
    ER_TRACK_UPDATE_MUTED = 1 << 1,
    ER_TRACK_UPDATE_SOLO = 1 << 2,
    ER_TRACK_UPDATE_LOCKED = 1 << 3,
    ER_TRACK_UPDATE_GAIN = 1 << 4
} ErTrackUpdateField;

typedef struct {
    guint fields;
    gboolean hidden, muted, solo, locked;
    double gain_db;
} ErTrackUpdate;

const ErTrack *er_project_add_track(ErProject *project, ErTrackKind kind, GError **error);
gboolean er_project_remove_track(ErProject *project, const char *id, GError **error);
gboolean er_project_reorder_track(ErProject *project, const char *id, guint index, GError **error);
/* Applies the specified fields together, including on a locked track. Valid no-ops set changed to FALSE. */
gboolean er_project_update_track(ErProject *project, const char *id, const ErTrackUpdate *update,
                                 gboolean *changed, GError **error);
gboolean er_project_set_track_flag(ErProject *project, const char *id, ErTrackFlag flag,
                                  gboolean value, GError **error);
gboolean er_project_set_track_gain(ErProject *project, const char *id, double db, GError **error);
gboolean er_project_set_track_duck(ErProject *project, const char *id, const char *under_id,
                                   double db, GError **error);

typedef struct {
    const ErClip *clip;
    ErTrackKind kind;
    guint track_index;
    double start;
} ErClipMove;

/* Each target index is zero-based within its track kind and can be exactly the current track
 * count to create a track. Preview plans borrow clips and are valid until the next edit. */
GArray *er_project_plan_move(const ErProject *project, const char *clip_id, guint target_index,
                             double start, GError **error);
gboolean er_project_move_clip(ErProject *project, const char *clip_id, guint target_index,
                              double start, gboolean duplicate, GError **error);

#endif
