#include "timeline.h"
#include "track_edit.h"

#include <math.h>
#include <pango/pangocairo.h>
#include <string.h>

enum { LABEL_WIDTH = 92, MARKER_HEIGHT = 22, RULER_HEIGHT = 50, ADD_HEIGHT = 24, ROW_HEIGHT = 42 };

typedef enum { DRAG_NONE, DRAG_SEEK, DRAG_TRIM, DRAG_FADE, DRAG_MOVE, DRAG_MARKER, DRAG_RANGE } DragKind;

typedef struct {
    ErTrackKind kind;
    guint track_index;
    double start, duration;
} ClipGhost;

struct ErTimeline {
    GtkWidget *canvas;
    GtkAdjustment *scroll, *rows;
    ErTimelineActions actions;
    gpointer user;
    const ErProject *project;
    const char *selection, *video_target, *audio_target;
    double time, pixels_per_second;
    DragKind drag;
    double press_x, press_y, drag_start, drag_duration, drag_position;
    char *drag_id, *drag_track_id;
    guint move_target;
    gboolean drag_head, drag_moved, duplicate, fit_on_resize;
    double snap_line;
    GArray *ghosts;
};

static unsigned row_count(const ErTimeline *t)
{
    return t->project->video_tracks->len + t->project->audio_tracks->len;
}

static const ErTrack *track_at(const ErTimeline *t, unsigned row)
{
    unsigned video = t->project->video_tracks->len;
    if (row < video)
        return g_ptr_array_index(t->project->video_tracks, video - row - 1);
    return g_ptr_array_index(t->project->audio_tracks, row - video);
}

static int row_top(unsigned row)
{
    return RULER_HEIGHT + ADD_HEIGHT + (int)row * ROW_HEIGHT;
}

static guint track_index_at(const ErTimeline *t, unsigned row)
{
    unsigned video = t->project->video_tracks->len;
    return row < video ? video - row - 1 : row - video;
}

static void fill(cairo_t *cr, double x, double y, double w, double h,
                 double red, double green, double blue)
{
    cairo_set_source_rgb(cr, red, green, blue);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

static void label(cairo_t *cr, PangoLayout *layout, const char *text, double x, double y,
                  int width, double brightness)
{
    pango_layout_set_width(layout, width > 0 ? width * PANGO_SCALE : -1);
    pango_layout_set_text(layout, text, -1);
    cairo_set_source_rgb(cr, brightness, brightness, brightness);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
}

static double x_at(const ErTimeline *t, double time)
{
    return LABEL_WIDTH + (time - gtk_adjustment_get_value(t->scroll)) * t->pixels_per_second;
}

static double ruler_top(const ErTimeline *t)
{
    return gtk_adjustment_get_value(t->rows);
}

static gboolean same_id(const char *first, const char *second)
{
    return first && second && g_ascii_strcasecmp(first, second) == 0;
}

static void draw_add_row(cairo_t *cr, PangoLayout *layout, int width, int y, const char *name)
{
    fill(cr, 0, y, width, ADD_HEIGHT, 0.117, 0.121, 0.125);
    fill(cr, 0, y + ADD_HEIGHT - 1, width, 1, 0.17, 0.175, 0.18);
    label(cr, layout, name, 10, y + 4, LABEL_WIDTH - 12, 0.78);
}

static void draw_tracks(ErTimeline *t, cairo_t *cr, PangoLayout *layout, int width)
{
    unsigned video = t->project->video_tracks->len;
    gboolean selected = t->selection != NULL;
    const ErClip *current = selected ? er_project_clip(t->project, t->selection) : NULL;
    for (unsigned row = 0; row < row_count(t); row++) {
        const ErTrack *track = track_at(t, row);
        int y = row_top(row);
        double shade = (row % 2) ? 0.088 : 0.102;
        gboolean is_target = g_strcmp0(track->id, row < video ? t->video_target : t->audio_target) == 0;
        fill(cr, 0, y, width, ROW_HEIGHT, shade, shade + 0.004, shade + 0.008);
        fill(cr, 0, y, LABEL_WIDTH, ROW_HEIGHT, shade + 0.04, shade + 0.044, shade + 0.048);
        fill(cr, 0, y + ROW_HEIGHT - 1, width, 1, 0.17, 0.175, 0.18);
        if (is_target)
            fill(cr, 0, y + 10, 2, ROW_HEIGHT - 20, 0.98, 0.57, 0.37);
        char title[24], flags[6];
        g_snprintf(title, sizeof title, "%c%u", row < video ? 'V' : 'A', track_index_at(t, row) + 1);
        g_snprintf(flags, sizeof flags, "%s%s%s%s", track->locked ? "L" : "", track->muted ? "M" : "",
                   track->hidden ? "H" : "", track->solo ? "S" : "");
        label(cr, layout, title, 10, y + 13, 31, is_target ? 0.96 : 0.74);
        label(cr, layout, flags, 42, y + 13, 30, 0.74);
        for (int dot = 0; dot < 3; dot++)
            fill(cr, LABEL_WIDTH - 16 + dot * 4, y + 20, 2, 2, 0.71, 0.72, 0.73);

        for (unsigned i = 0; i < t->project->clips->len; i++) {
            const ErClip *clip = g_ptr_array_index(t->project->clips, i);
            if (!same_id(clip->track_id, track->id))
                continue;
            gboolean active = current && !track->locked && (clip == current ||
                same_id(current->linked_id, clip->linked_id));
            double start = clip->start, end = start + clip->duration;
            if (active && t->drag == DRAG_TRIM) {
                if (t->drag_head)
                    start = CLAMP(start + t->drag_position - t->drag_start, start, end);
                else
                    end = CLAMP(end + t->drag_position - (t->drag_start + t->drag_duration), start, end);
            }
            double left = x_at(t, start), right = x_at(t, end);
            if (right < LABEL_WIDTH || left > width)
                continue;
            double x = MAX(left, LABEL_WIDTH), w = MIN(right, width) - x;
            if (w <= 0)
                continue;
            gboolean sound = track->kind == ER_AUDIO;
            gboolean dim = track->hidden || (sound && !er_project_track_audible(t->project, track)) ||
                           (active && t->drag == DRAG_MOVE && t->drag_moved && !t->duplicate);
            double brightness = dim ? 0.70 : 1.0;
            fill(cr, x, y + 4, MAX(w - 1, 1), ROW_HEIGHT - 8,
                 (sound ? 0.13 : 0.19) * brightness, (sound ? 0.30 : 0.25) * brightness,
                 (sound ? 0.27 : 0.39) * brightness);
            double fade_in = clip->fade_in, fade_out = clip->fade_out;
            if (t->drag == DRAG_FADE && t->drag_id && same_id(clip->id, t->drag_id)) {
                if (t->drag_head)
                    fade_in = t->drag_position;
                else
                    fade_out = t->drag_position;
            }
            double middle = y + ROW_HEIGHT / 2 - 0.5;
            if (fade_in > 0) {
                double edge = CLAMP(x_at(t, start + fade_in), x, x + w);
                cairo_set_source_rgba(cr, 0.02, 0.03, 0.06, 0.55);
                cairo_move_to(cr, x, y + 4);
                cairo_line_to(cr, edge, y + 4);
                cairo_line_to(cr, x, y + ROW_HEIGHT - 4);
                cairo_close_path(cr);
                cairo_fill(cr);
                if (edge > x + 2 && edge < x + w - 2) {
                    cairo_set_source_rgb(cr, 0.97, 0.85, 0.77);
                    cairo_arc(cr, edge, middle, 2.5, 0, 2 * G_PI);
                    cairo_fill(cr);
                }
            }
            if (fade_out > 0) {
                double edge = CLAMP(x_at(t, end - fade_out), x, x + w);
                cairo_set_source_rgba(cr, 0.02, 0.03, 0.06, 0.55);
                cairo_move_to(cr, x + w, y + 4);
                cairo_line_to(cr, edge, y + 4);
                cairo_line_to(cr, x + w, y + ROW_HEIGHT - 4);
                cairo_close_path(cr);
                cairo_fill(cr);
                if (edge > x + 2 && edge < x + w - 2) {
                    cairo_set_source_rgb(cr, 0.97, 0.85, 0.77);
                    cairo_arc(cr, edge, middle, 2.5, 0, 2 * G_PI);
                    cairo_fill(cr);
                }
            }
            if (active) {
                cairo_set_source_rgb(cr, 0.97, 0.85, 0.77);
                cairo_rectangle(cr, x + 0.5, y + 4.5, MAX(0, w - 2), ROW_HEIGHT - 9);
                cairo_set_line_width(cr, 1);
                cairo_stroke(cr);
                if (w > 18) {
                    fill(cr, x + 2, y + 14, 2, 14, 0.97, 0.85, 0.77);
                    fill(cr, x + w - 5, y + 14, 2, 14, 0.97, 0.85, 0.77);
                }
            }
            if (w > 20) {
                const ErAsset *asset = er_project_asset(t->project, clip->asset_id);
                const char *name = asset ? asset->name : "Clip";
                if (clip->kind == ER_CLIP_SOLID)
                    name = "Solid Color";
                else if (clip->kind == ER_CLIP_TEXT)
                    name = "Title";
                g_autofree char *title = NULL;
                if (clip->kind == ER_CLIP_TEXT && clip->text.string && *clip->text.string) {
                    gsize first_line = strcspn(clip->text.string, "\r\n");
                    if (first_line) {
                        title = g_strndup(clip->text.string, first_line);
                        name = title;
                    }
                }
                const char *effect = clip->freeze ? "Freeze" : (clip->reversed ? "Reverse" : NULL);
                g_autofree char *effect_name = effect ? g_strdup_printf("%s · %s", effect, name) : NULL;
                label(cr, layout, effect_name ? effect_name : name, x + 8, y + 12, (int)w - 16, dim ? 0.68 : 0.96);
            }
        }
    }
}

static void draw_ghosts(ErTimeline *t, cairo_t *cr)
{
    unsigned video = t->project->video_tracks->len;
    unsigned audio = t->project->audio_tracks->len;
    cairo_save(cr);
    cairo_rectangle(cr, LABEL_WIDTH, RULER_HEIGHT, gtk_widget_get_width(t->canvas) - LABEL_WIDTH,
                    gtk_widget_get_height(t->canvas) - RULER_HEIGHT);
    cairo_clip(cr);
    for (guint i = 0; i < t->ghosts->len; i++) {
        const ClipGhost *ghost = &g_array_index(t->ghosts, ClipGhost, i);
        int y, height = ROW_HEIGHT;
        if (ghost->kind == ER_VIDEO) {
            y = ghost->track_index < video ? row_top(video - ghost->track_index - 1) : RULER_HEIGHT;
            if (ghost->track_index >= video)
                height = ADD_HEIGHT;
        } else {
            y = row_top(video + ghost->track_index);
            if (ghost->track_index >= audio)
                height = ADD_HEIGHT;
        }
        double left = x_at(t, ghost->start);
        double clip_width = ghost->duration * t->pixels_per_second;
        cairo_rectangle(cr, left + 0.5, y + 4.5, MAX(0, clip_width - 1), height - 9);
        cairo_set_source_rgba(cr, 0.97, 0.68, 0.47, 0.28);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.97, 0.78, 0.63);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void draw_range(const ErTimeline *t, cairo_t *cr, int width)
{
    double in = t->project->in_point, out = t->project->out_point;
    if (t->drag == DRAG_RANGE) {
        if (t->drag_head)
            in = t->drag_position;
        else
            out = t->drag_position;
    }
    if (!isfinite(in) && !isfinite(out))
        return;
    double first = isfinite(in) ? in : 0;
    double last = isfinite(out) ? out : er_project_duration(t->project);
    double lo = MAX(LABEL_WIDTH, x_at(t, MIN(first, last)));
    double hi = MIN(width, x_at(t, MAX(first, last)));
    if (hi > lo)
        fill(cr, lo, MARKER_HEIGHT, hi - lo, RULER_HEIGHT - MARKER_HEIGHT, 0.28, 0.21, 0.15);
    const double points[] = { in, out };
    for (guint i = 0; i < G_N_ELEMENTS(points); i++) {
        if (!isfinite(points[i]))
            continue;
        double x = x_at(t, points[i]);
        if (x < LABEL_WIDTH || x >= width)
            continue;
        fill(cr, x, MARKER_HEIGHT, 2, RULER_HEIGHT - MARKER_HEIGHT, 0.95, 0.65, 0.38);
        fill(cr, i == 0 ? x : MAX(LABEL_WIDTH, x - 5), MARKER_HEIGHT, 7, 3, 0.95, 0.65, 0.38);
    }
}

static double marker_position(const ErTimeline *t, const ErMarker *marker)
{
    return t->drag == DRAG_MARKER && same_id(t->drag_id, marker->id) ? t->drag_position : marker->time;
}

static void draw_markers(const ErTimeline *t, cairo_t *cr, PangoLayout *layout, int width)
{
    static const guint colors[] = { 0xededea, 0xf2b33d, 0x6cc08b, 0x5b9bf0, 0xb07cf0, 0xf0503c };
    for (guint i = 0; i < t->project->markers->len; i++) {
        const ErMarker *marker = t->project->markers->pdata[i];
        double x = x_at(t, marker_position(t, marker));
        if (x < LABEL_WIDTH || x >= width)
            continue;
        guint color = colors[marker->tint];
        cairo_set_source_rgb(cr, (color >> 16) / 255.0, ((color >> 8) & 255) / 255.0, (color & 255) / 255.0);
        cairo_move_to(cr, x, 5);
        cairo_line_to(cr, x + 8, 5);
        cairo_line_to(cr, x + 8, 13);
        cairo_line_to(cr, x + 4, 17);
        cairo_line_to(cr, x, 13);
        cairo_close_path(cr);
        cairo_fill(cr);
        double limit = MIN(width, x + 150);
        for (guint n = 0; n < t->project->markers->len; n++) {
            const ErMarker *next = t->project->markers->pdata[n];
            double next_x = x_at(t, marker_position(t, next));
            if (next_x > x)
                limit = MIN(limit, next_x);
        }
        if (limit - x >= 24)
            label(cr, layout, marker->name, x + 12, 2, (int)(limit - x) - 14, 0.90);
    }
}

static void draw(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user)
{
    ErTimeline *t = user;
    if (!t->project)
        return;
    PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(area), NULL);
    PangoFontDescription *font = pango_font_description_from_string("Segoe UI 9");
    pango_layout_set_font_description(layout, font);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_font_description_free(font);
    fill(cr, 0, 0, width, height, 0.082, 0.086, 0.09);
    draw_tracks(t, cr, layout, width);
    if (t->actions.add_track) {
        draw_add_row(cr, layout, width, RULER_HEIGHT, "+ Video");
        draw_add_row(cr, layout, width, row_top(row_count(t)), "+ Audio");
    }
    draw_ghosts(t, cr);
    double top = ruler_top(t);
    cairo_save(cr);
    cairo_translate(cr, 0, top);
    fill(cr, 0, 0, width, RULER_HEIGHT, 0.137, 0.14, 0.144);
    fill(cr, 0, MARKER_HEIGHT - 1, width, 1, 0.20, 0.20, 0.21);
    draw_range(t, cr, width);
    const double intervals[] = { 0.1, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1200, 3600 };
    double step = intervals[G_N_ELEMENTS(intervals) - 1];
    for (guint i = 0; i < G_N_ELEMENTS(intervals); i++) {
        if (intervals[i] * t->pixels_per_second >= 68) {
            step = intervals[i];
            break;
        }
    }
    double begin = gtk_adjustment_get_value(t->scroll);
    double end = begin + width / t->pixels_per_second;
    for (double tick = floor(begin / step) * step; tick <= end; tick += step) {
        double x = x_at(t, tick);
        if (x < LABEL_WIDTH)
            continue;
        fill(cr, x, RULER_HEIGHT - 8, 1, 8, 0.43, 0.44, 0.45);
        char time[32];
        double rounded = round(tick * 100) / 100;
        double secs = fmod(rounded, 60);
        int minutes = (int)(rounded / 60);
        if (step < 1)
            g_snprintf(time, sizeof time, "%d:%05.2f", minutes, secs);
        else
            g_snprintf(time, sizeof time, "%d:%02d", minutes, (int)secs);
        label(cr, layout, time, x + 5, MARKER_HEIGHT + 4, 62, 0.77);
    }
    draw_markers(t, cr, layout, width);
    fill(cr, LABEL_WIDTH - 1, 0, 1, height - top, 0.23, 0.235, 0.24);
    double snap = x_at(t, t->snap_line);
    if (snap >= LABEL_WIDTH && snap < width)
        fill(cr, floor(snap), RULER_HEIGHT, 1, height - top - RULER_HEIGHT, 0.96, 0.79, 0.43);
    double cursor = x_at(t, t->time);
    if (cursor >= LABEL_WIDTH - 0.5 && cursor < width) {
        fill(cr, floor(cursor), MARKER_HEIGHT, 1, height - top - MARKER_HEIGHT, 0.99, 0.57, 0.37);
        cairo_set_source_rgb(cr, 0.99, 0.57, 0.37);
        cairo_move_to(cr, cursor, MARKER_HEIGHT);
        cairo_line_to(cr, cursor + 8, MARKER_HEIGHT);
        cairo_line_to(cr, cursor, MARKER_HEIGHT + 8);
        cairo_fill(cr);
    }
    cairo_restore(cr);
    g_object_unref(layout);
}

static double time_at(const ErTimeline *t, double x)
{
    double time = gtk_adjustment_get_value(t->scroll) + (x - LABEL_WIDTH) / t->pixels_per_second;
    return MAX(0, round(time * t->project->fps) / t->project->fps);
}

static const ErTrack *track_at_y(const ErTimeline *t, double y)
{
    if (y < row_top(0) || y >= row_top(row_count(t)))
        return NULL;
    return track_at(t, (unsigned)((y - row_top(0)) / ROW_HEIGHT));
}

static gboolean new_track_at_y(const ErTimeline *t, double y, ErTrackKind *kind)
{
    if (y >= RULER_HEIGHT && y < row_top(0)) {
        *kind = ER_VIDEO;
        return TRUE;
    }
    int end = row_top(row_count(t));
    if (y >= end && y < end + ADD_HEIGHT) {
        *kind = ER_AUDIO;
        return TRUE;
    }
    return FALSE;
}

static const ErClip *clip_at(const ErTimeline *t, const ErTrack *track, double x)
{
    if (!track || x < LABEL_WIDTH)
        return NULL;
    for (unsigned i = 0; i < t->project->clips->len; i++) {
        const ErClip *clip = g_ptr_array_index(t->project->clips, i);
        if (same_id(clip->track_id, track->id) && x >= x_at(t, clip->start) &&
            x < x_at(t, clip->start + clip->duration))
            return clip;
    }
    return NULL;
}

static const ErMarker *marker_hit(const ErTimeline *t, double x)
{
    const ErMarker *hit = NULL;
    double closest = 9;
    for (guint i = 0; i < t->project->markers->len; i++) {
        const ErMarker *marker = t->project->markers->pdata[i];
        double flag = x_at(t, marker->time);
        double distance = fabs(x - flag - 4);
        if (flag >= LABEL_WIDTH && distance < closest) {
            closest = distance;
            hit = marker;
        }
    }
    return hit;
}

static gboolean range_edge_hit(const ErTimeline *t, double x, gboolean *in)
{
    double near_in = fabs(x - x_at(t, t->project->in_point));
    double near_out = fabs(x - x_at(t, t->project->out_point));
    if (near_in < 6 && (!isfinite(near_out) || near_in <= near_out)) {
        *in = TRUE;
        return TRUE;
    }
    if (near_out < 6) {
        *in = FALSE;
        return TRUE;
    }
    return FALSE;
}

static void clear_drag(ErTimeline *t)
{
    t->drag = DRAG_NONE;
    t->drag_moved = FALSE;
    t->duplicate = FALSE;
    t->snap_line = NAN;
    g_clear_pointer(&t->drag_id, g_free);
    g_clear_pointer(&t->drag_track_id, g_free);
    g_array_set_size(t->ghosts, 0);
    gtk_widget_set_cursor_from_name(t->canvas, NULL);
}

static void drag_begin(GtkGestureDrag *drag, double x, double y, gpointer user)
{
    ErTimeline *t = user;
    if (!t->project)
        return;
    clear_drag(t);
    t->press_x = x;
    t->press_y = y;
    gtk_widget_grab_focus(t->canvas);

    double visible_y = y - ruler_top(t);
    const ErTrack *track = visible_y >= RULER_HEIGHT ? track_at_y(t, y) : NULL;
    if (x < LABEL_WIDTH) {
        ErTrackKind kind;
        if (visible_y >= RULER_HEIGHT && t->actions.add_track && new_track_at_y(t, y, &kind))
            t->actions.add_track(t->user, kind);
        else if (track && t->actions.track_menu && x >= LABEL_WIDTH - 22)
            t->actions.track_menu(t->user, track->id, t->canvas, x, y);
        else if (track)
            t->actions.select(t->user, NULL, track);
        return;
    }

    if (visible_y < MARKER_HEIGHT && t->actions.edit_marker) {
        const ErMarker *marker = marker_hit(t, x);
        if (marker) {
            t->drag = DRAG_MARKER;
            t->drag_id = g_strdup(marker->id);
            t->drag_start = t->drag_position = marker->time;
            return;
        }
    }
    if (visible_y >= MARKER_HEIGHT && visible_y < RULER_HEIGHT && t->actions.range_edge &&
        range_edge_hit(t, x, &t->drag_head)) {
        t->drag = DRAG_RANGE;
        t->drag_start = t->drag_position = t->drag_head ? t->project->in_point : t->project->out_point;
        gtk_widget_set_cursor_from_name(t->canvas, "ew-resize");
        return;
    }

    const ErClip *hit = clip_at(t, track, x);
    if (track)
        t->actions.select(t->user, hit ? hit->id : NULL, track);
    if (hit && !track->locked) {
        double left = x_at(t, hit->start), right = x_at(t, hit->start + hit->duration);
        double handle = MIN(8, (right - left) / 3);
        t->drag_id = g_strdup(hit->id);
        t->drag_track_id = g_strdup(track->id);
        t->drag_start = hit->start;
        t->drag_duration = hit->duration;
        /* Fade dots take clicks before the edge handles, as in the Swift timeline. */
        if ((hit->fade_in > 0 || hit->fade_out > 0) && t->actions.fade) {
            double in_x = x_at(t, hit->start + hit->fade_in);
            double out_x = x_at(t, hit->start + hit->duration - hit->fade_out);
            double pick_in = hit->fade_in > 0 ? fabs(x - in_x) : G_MAXDOUBLE;
            double pick_out = hit->fade_out > 0 ? fabs(x - out_x) : G_MAXDOUBLE;
            gboolean take_in;
            if (hit->fade_in > 0 && hit->fade_out > 0 && fabs(in_x - out_x) < 8)
                take_in = hit->fade_in != hit->fade_out ? hit->fade_in > hit->fade_out : x < in_x;
            else
                take_in = pick_in <= pick_out;
            if (MIN(pick_in, pick_out) <= 6) {
                t->drag = DRAG_FADE;
                t->drag_head = take_in;
                t->drag_start = take_in ? hit->fade_in : hit->fade_out;
                t->drag_position = t->drag_start;
                t->actions.seek(t->user, t->time);
                gtk_widget_set_cursor_from_name(t->canvas, "pointer");
                return;
            }
        }
        if (x - left <= handle || right - x <= handle) {
            t->drag = DRAG_TRIM;
            t->drag_head = x - left <= handle;
            t->drag_position = t->drag_head ? t->drag_start : t->drag_start + t->drag_duration;
            t->actions.seek(t->user, t->time);
            gtk_widget_set_cursor_from_name(t->canvas, "ew-resize");
            return;
        }
        if (t->actions.move) {
            t->drag = DRAG_MOVE;
            guint row = (guint)((y - row_top(0)) / ROW_HEIGHT);
            t->move_target = track_index_at(t, row);
            return;
        }
    }
    t->drag = DRAG_SEEK;
    t->actions.seek(t->user, time_at(t, x));
    (void)drag;
}

static gboolean moves_with(const ErTimeline *t, const ErClip *selected, const ErClip *clip)
{
    return clip == selected || (same_id(selected->linked_id, clip->linked_id) &&
           !er_project_track(t->project, clip->track_id)->locked);
}

static void consider_snap(double from, double to, double min_delta, double *delta, double *line)
{
    double distance = to - from;
    if (distance >= min_delta - 1e-9 && fabs(distance) < fabs(*delta)) {
        *delta = distance;
        *line = to;
    }
}

static double move_start(ErTimeline *t, double dx, gboolean duplicate)
{
    const ErClip *selected = er_project_clip(t->project, t->drag_id);
    if (!selected)
        return t->drag_start;
    double earliest = selected->start;
    for (guint i = 0; i < t->project->clips->len; i++) {
        const ErClip *clip = t->project->clips->pdata[i];
        if (moves_with(t, selected, clip))
            earliest = MIN(earliest, clip->start);
    }
    double shift = MAX(dx / t->pixels_per_second, -earliest);
    double delta = 6 / t->pixels_per_second;
    t->snap_line = NAN;
    for (guint i = 0; i < t->project->clips->len; i++) {
        const ErClip *clip = t->project->clips->pdata[i];
        if (!moves_with(t, selected, clip))
            continue;
        const double edges[] = { clip->start + shift, clip->start + clip->duration + shift };
        double minimum = -earliest - shift;
        for (guint e = 0; e < G_N_ELEMENTS(edges); e++) {
            double edge = edges[e];
            const double points[] = { 0, t->time, t->project->in_point, t->project->out_point };
            for (guint n = 0; n < G_N_ELEMENTS(points); n++)
                consider_snap(edge, points[n], minimum, &delta, &t->snap_line);
            for (guint n = 0; n < t->project->markers->len; n++) {
                const ErMarker *marker = t->project->markers->pdata[n];
                consider_snap(edge, marker->time, minimum, &delta, &t->snap_line);
            }
            for (guint n = 0; n < t->project->clips->len; n++) {
                const ErClip *other = t->project->clips->pdata[n];
                if (duplicate || !moves_with(t, selected, other)) {
                    consider_snap(edge, other->start, minimum, &delta, &t->snap_line);
                    consider_snap(edge, other->start + other->duration, minimum, &delta, &t->snap_line);
                }
            }
        }
    }
    if (isfinite(t->snap_line))
        return MAX(0, selected->start + shift + delta);
    double fps = t->project->fps;
    return MAX(selected->start - earliest, round((selected->start + shift) * fps) / fps);
}

static void preview_move(ErTimeline *t, double dx, double dy, gboolean duplicate)
{
    const ErTrack *source = er_project_track(t->project, t->drag_track_id);
    if (!source)
        return;
    double y = t->press_y + dy;
    const ErTrack *target = track_at_y(t, y);
    ErTrackKind kind;
    if (target && target->kind == source->kind) {
        guint row = (guint)((y - row_top(0)) / ROW_HEIGHT);
        t->move_target = track_index_at(t, row);
    } else if (new_track_at_y(t, y, &kind) && kind == source->kind) {
        t->move_target = (kind == ER_VIDEO ? t->project->video_tracks : t->project->audio_tracks)->len;
    }
    t->drag_position = move_start(t, dx, duplicate);
    g_array_set_size(t->ghosts, 0);
    g_autoptr(GArray) plan = er_project_plan_move(t->project, t->drag_id, t->move_target,
                                                t->drag_position, NULL);
    if (plan)
        for (guint i = 0; i < plan->len; i++) {
            const ErClipMove *move = &g_array_index(plan, ErClipMove, i);
            ClipGhost ghost = { move->kind, move->track_index, move->start, move->clip->duration };
            g_array_append_val(t->ghosts, ghost);
        }
    t->duplicate = duplicate;
    gtk_widget_set_cursor_from_name(t->canvas, !plan ? "not-allowed" : duplicate ? "copy" : "grabbing");
}

static void drag_update(GtkGestureDrag *drag, double dx, double dy, gpointer user)
{
    ErTimeline *t = user;
    if (!t->project || t->drag == DRAG_NONE)
        return;
    gboolean started = t->drag_moved;
    t->drag_moved |= fabs(dx) >= 4 || fabs(dy) >= 4;
    if (t->drag == DRAG_TRIM) {
        double frame = 1.0 / t->project->fps;
        double minimum = MIN(t->drag_duration, MAX(frame, 1.0 / 60));
        double end = t->drag_start + t->drag_duration;
        double edge = t->drag_head ? t->drag_start : end;
        t->drag_position = CLAMP(edge + round(dx * t->project->fps / t->pixels_per_second) * frame,
                                 t->drag_head ? t->drag_start : t->drag_start + minimum,
                                 t->drag_head ? end - minimum : end);
    } else if (t->drag == DRAG_FADE) {
        const ErClip *clip = er_project_clip(t->project, t->drag_id);
        double raw = t->drag_start + (t->drag_head ? dx : -dx) / t->pixels_per_second;
        double maximum = clip ? clip->duration - (t->drag_head ? clip->fade_out : clip->fade_in) : 0;
        t->drag_position = clip ? CLAMP(round(raw * t->project->fps) / t->project->fps,
                                        0, MAX(maximum, 0)) : t->drag_start;
    } else if (t->drag == DRAG_SEEK) {
        t->actions.seek(t->user, time_at(t, t->press_x + dx));
    } else if (t->drag_moved) {
        if (!started)
            t->actions.seek(t->user, t->time);
        if (t->drag == DRAG_MOVE) {
            GdkModifierType modifiers = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(drag));
            preview_move(t, dx, dy, (modifiers & GDK_ALT_MASK) != 0);
        } else {
            double fps = t->project->fps;
            t->drag_position = MAX(0, round((t->drag_start + dx / t->pixels_per_second) * fps) / fps);
        }
    }
    gtk_widget_queue_draw(t->canvas);
}

static void drag_end(GtkGestureDrag *drag, double dx, double dy, gpointer user)
{
    ErTimeline *t = user;
    DragKind kind = t->drag;
    if (kind == DRAG_NONE)
        return;
    drag_update(drag, dx, dy, t);
    g_autofree char *id = g_steal_pointer(&t->drag_id);
    gboolean moved = t->drag_moved;
    gboolean duplicate = t->duplicate;
    gboolean in = t->drag_head;
    guint target = t->move_target;
    gboolean valid = t->ghosts->len > 0;
    double position = t->drag_position, start = t->drag_start, end = start + t->drag_duration;
    if (kind == DRAG_MOVE || kind == DRAG_TRIM) {
        const ErClip *current = er_project_clip(t->project, id);
        if (!current || current->start != start || current->duration != t->drag_duration ||
            !same_id(current->track_id, t->drag_track_id))
            kind = DRAG_NONE;
        else if (kind == DRAG_MOVE && !duplicate && fabs(position - start) < 1e-6) {
            const GPtrArray *tracks = er_project_track(t->project, current->track_id)->kind == ER_VIDEO ?
                                      t->project->video_tracks : t->project->audio_tracks;
            if (target < tracks->len && same_id(current->track_id, ((ErTrack *)tracks->pdata[target])->id))
                valid = FALSE;
        }
    }
    clear_drag(t);
    if (kind == DRAG_TRIM && position != (in ? start : end))
        t->actions.trim(t->user, id, in ? position : start, in ? end : position);
    else if (kind == DRAG_FADE && er_project_clip(t->project, id) && moved && position != start)
        t->actions.fade(t->user, id, in, position);
    else if (kind == DRAG_MOVE && valid)
        t->actions.move(t->user, id, target, position, duplicate);
    else if (kind == DRAG_MARKER && er_project_marker(t->project, id)) {
        if (moved && position != start && t->actions.move_marker)
            t->actions.move_marker(t->user, id, position);
        else if (!moved)
            t->actions.edit_marker(t->user, id);
    } else if (kind == DRAG_RANGE && moved && position != start) {
        t->actions.range_edge(t->user, in, position);
    }
    gtk_widget_queue_draw(t->canvas);
}

static void drag_cancel(GtkGesture *gesture, GdkEventSequence *sequence, gpointer user)
{
    ErTimeline *t = user;
    clear_drag(t);
    gtk_widget_queue_draw(t->canvas);
    (void)gesture;
    (void)sequence;
}

static void open_track_menu(GtkGestureClick *gesture, int count, double x, double y, gpointer user)
{
    ErTimeline *t = user;
    if (t->project && t->actions.track_menu && x < LABEL_WIDTH && y - ruler_top(t) >= RULER_HEIGHT) {
        const ErTrack *track = track_at_y(t, y);
        if (track)
            t->actions.track_menu(t->user, track->id, t->canvas, x, y);
    }
    (void)gesture;
    (void)count;
}

static gboolean query_tooltip(GtkWidget *canvas, int x, int y, gboolean keyboard,
                              GtkTooltip *tooltip, gpointer user)
{
    ErTimeline *t = user;
    if (!t->project || keyboard)
        return FALSE;
    double visible_y = y - ruler_top(t);
    if (x < LABEL_WIDTH && visible_y >= RULER_HEIGHT && t->actions.track_menu && track_at_y(t, y)) {
        gtk_tooltip_set_text(tooltip, "Click the dots or right-click for track options");
        return TRUE;
    }
    if (x >= LABEL_WIDTH && visible_y < MARKER_HEIGHT) {
        const ErMarker *marker = marker_hit(t, x);
        if (marker) {
            gtk_tooltip_set_text(tooltip, marker->name);
            return TRUE;
        }
    }
    (void)canvas;
    return FALSE;
}

static gboolean drop_asset(GtkDropTarget *target, const GValue *value, double x, double y, gpointer user)
{
    ErTimeline *t = user;
    if (!t->project || x < LABEL_WIDTH || y - ruler_top(t) < RULER_HEIGHT)
        return FALSE;
    const ErTrack *track = track_at_y(t, y);
    const char *id = g_value_get_string(value);
    if (!track || !id || !er_project_asset(t->project, id))
        return FALSE;
    t->actions.place(t->user, id, track, time_at(t, x));
    (void)target;
    return TRUE;
}

static double timeline_extent(const ErTimeline *t)
{
    double extent = er_project_duration(t->project);
    if (isfinite(t->project->in_point))
        extent = MAX(extent, t->project->in_point);
    if (isfinite(t->project->out_point))
        extent = MAX(extent, t->project->out_point);
    for (guint i = 0; i < t->project->markers->len; i++) {
        const ErMarker *marker = t->project->markers->pdata[i];
        extent = MAX(extent, marker->time);
    }
    return extent;
}

static void set_scroll(ErTimeline *t, double value)
{
    if (!t->project)
        return;
    double width = MAX(1, gtk_widget_get_width(t->canvas) - LABEL_WIDTH);
    double visible = width / t->pixels_per_second;
    double extent = timeline_extent(t) + MAX(2, visible * 0.2);
    gtk_adjustment_configure(t->scroll, value, 0, MAX(extent, visible), 1, visible * 0.8, visible);
}

static void resized(GtkDrawingArea *area, int width, int height, gpointer user)
{
    ErTimeline *t = user;
    if (t->fit_on_resize)
        er_timeline_fit(t);
    else
        set_scroll(t, gtk_adjustment_get_value(t->scroll));
    (void)area;
    (void)width;
    (void)height;
}

static void timeline_free(gpointer user)
{
    ErTimeline *t = user;
    g_free(t->drag_id);
    g_free(t->drag_track_id);
    g_array_unref(t->ghosts);
    g_free(t);
}

ErTimeline *er_timeline_new(GtkWidget **widget, const ErTimelineActions *actions, gpointer user)
{
    ErTimeline *t = g_new0(ErTimeline, 1);
    t->actions = *actions;
    t->user = user;
    t->pixels_per_second = 96;
    t->snap_line = NAN;
    t->ghosts = g_array_new(FALSE, FALSE, sizeof(ClipGhost));
    t->canvas = gtk_drawing_area_new();
    gtk_widget_set_focusable(t->canvas, TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(t->canvas), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Timeline", -1);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(t->canvas), draw, t, NULL);
    g_signal_connect(t->canvas, "resize", G_CALLBACK(resized), t);
    gtk_widget_set_has_tooltip(t->canvas, TRUE);
    g_signal_connect(t->canvas, "query-tooltip", G_CALLBACK(query_tooltip), t);

    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(drag_begin), t);
    g_signal_connect(drag, "drag-update", G_CALLBACK(drag_update), t);
    g_signal_connect(drag, "drag-end", G_CALLBACK(drag_end), t);
    g_signal_connect(drag, "cancel", G_CALLBACK(drag_cancel), t);
    gtk_widget_add_controller(t->canvas, GTK_EVENT_CONTROLLER(drag));
    GtkGesture *track_menu = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(track_menu), GDK_BUTTON_SECONDARY);
    g_signal_connect(track_menu, "pressed", G_CALLBACK(open_track_menu), t);
    gtk_widget_add_controller(t->canvas, GTK_EVENT_CONTROLLER(track_menu));
    GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(drop_asset), t);
    gtk_widget_add_controller(t->canvas, GTK_EVENT_CONTROLLER(drop));

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), row_top(4) + ADD_HEIGHT);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), t->canvas);
    t->rows = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    g_signal_connect_object(t->rows, "value-changed", G_CALLBACK(gtk_widget_queue_draw), t->canvas, G_CONNECT_SWAPPED);
    t->scroll = gtk_adjustment_new(0, 0, 1, 1, 1, 1);
    GtkWidget *bar = gtk_scrollbar_new(GTK_ORIENTATION_HORIZONTAL, t->scroll);
    g_signal_connect_object(t->scroll, "value-changed", G_CALLBACK(gtk_widget_queue_draw), t->canvas, G_CONNECT_SWAPPED);
    *widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(*widget), scroll);
    gtk_box_append(GTK_BOX(*widget), bar);
    g_object_set_data_full(G_OBJECT(*widget), "editroom-timeline", t, timeline_free);
    return t;
}

void er_timeline_update(ErTimeline *t, const ErProject *project, double time,
                        const char *selection, const char *video_target, const char *audio_target)
{
    if (t->project != project && t->drag != DRAG_NONE)
        clear_drag(t);
    t->project = project;
    t->time = time;
    t->selection = selection;
    t->video_target = video_target;
    t->audio_target = audio_target;
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(t->canvas), row_top(row_count(t)) + ADD_HEIGHT);
    set_scroll(t, gtk_adjustment_get_value(t->scroll));
    gtk_widget_queue_draw(t->canvas);
}

void er_timeline_zoom(ErTimeline *t, double scale)
{
    double pivot = x_at(t, t->time) - LABEL_WIDTH;
    t->pixels_per_second = CLAMP(t->pixels_per_second * scale, 1, 1200);
    set_scroll(t, t->time - pivot / t->pixels_per_second);
    gtk_widget_queue_draw(t->canvas);
}

void er_timeline_fit(ErTimeline *t)
{
    double duration = MAX(1, timeline_extent(t));
    double width = gtk_widget_get_width(t->canvas) - LABEL_WIDTH;
    t->fit_on_resize = width <= 0;
    if (t->fit_on_resize)
        return;
    t->pixels_per_second = CLAMP(width / (duration * 1.08), 0.01, 320);
    set_scroll(t, 0);
    gtk_widget_queue_draw(t->canvas);
}

void er_timeline_follow(ErTimeline *t)
{
    double position = gtk_adjustment_get_value(t->scroll);
    double visible = gtk_adjustment_get_page_size(t->scroll);
    if (t->time < position || t->time > position + visible * 0.94)
        gtk_adjustment_set_value(t->scroll, MAX(0, t->time - visible * 0.10));
}
