#ifndef EDITROOM_TIMELINE_H
#define EDITROOM_TIMELINE_H

#include <gtk/gtk.h>
#include "project.h"

typedef struct ErTimeline ErTimeline;

typedef struct {
    void (*seek)(gpointer user, double time);
    void (*select)(gpointer user, const char *clip_id, const ErTrack *track);
    void (*trim)(gpointer user, const char *clip_id, double start, double end);
    void (*fade)(gpointer user, const char *clip_id, gboolean fade_in, double seconds);
    void (*place)(gpointer user, const char *asset_id, const ErTrack *track, double time);
    void (*move)(gpointer user, const char *clip_id, guint track_index, double time, gboolean duplicate);
    void (*add_track)(gpointer user, ErTrackKind kind);
    void (*track_menu)(gpointer user, const char *track_id, GtkWidget *canvas, double x, double y);
    void (*edit_marker)(gpointer user, const char *marker_id);
    void (*move_marker)(gpointer user, const char *marker_id, double time);
    void (*range_edge)(gpointer user, gboolean is_in, double time);
} ErTimelineActions;

/* The returned timeline belongs to the widget. */
ErTimeline *er_timeline_new(GtkWidget **widget, const ErTimelineActions *actions, gpointer user);
void er_timeline_update(ErTimeline *timeline, const ErProject *project, double time,
                        const char *selection, const char *video_target, const char *audio_target);
void er_timeline_fit(ErTimeline *timeline);
void er_timeline_zoom(ErTimeline *timeline, double scale);
void er_timeline_follow(ErTimeline *timeline);

#endif
