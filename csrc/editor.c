#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <math.h>
#include <string.h>

#include "media.h"
#include "media_library.h"
#include "clip_time.h"
#include "clipboard.h"
#include "format_check.h"
#include "mcp_server.h"
#include "recovery_files.h"
#include "relink.h"
#include "ripple_edit.h"
#include "timeline.h"
#include "track_edit.h"
#include "update_ui.h"
#include "windows_update.h"

typedef enum { CONTINUE_NONE, CONTINUE_CLOSE_PROJECT, CONTINUE_CLOSE } Continuation;

typedef struct {
    ErProject *project;
    guint64 revision;
} Snapshot;

typedef struct {
    GtkApplicationWindow *window;
    GtkWidget *media_list, *media_stack, *picture, *viewer_stack, *timecode;
    GtkSearchEntry *media_search;
    GtkWidget *status, *project_name, *project_profile, *play_button;
    GtkWidget *cancel_export_button;
    GtkMenuButton *timeline_menu, *project_windows;
    ErTimeline *timeline;
    ErProject *project;
    char *path, *selection, *video_target, *audio_target;
    char *document_id;
    char *media_filter;
    ErTrackKind target_kind;
    GPtrArray *undo, *redo;
    guint64 revision, saved_revision, next_revision;
    double time, playback_end;
    gboolean closing, exporting, importing, dialog_open, export_target_dirty;
    gboolean loop;
    gboolean has_recovery;
    guint autosave_timer;
    GCancellable *export_cancel;

    ErMedia *preview;
    guint64 preview_revision, preview_request;
    gboolean preview_busy, preview_pending, play_requested;
    guint playback;
} Editor;

typedef struct {
    ErMedia *graph;
    ErProject *project;
    guint64 revision, request;
    double time;
    GBytes *pixels;
    int width, height;
} PreviewJob;

typedef struct {
    ErProject *project;
    char *path;
    ErExportOptions options;
} ExportJob;

typedef struct {
    GListModel *files;
    ErProject *folder_snapshot;
} ImportJob;

typedef struct {
    GPtrArray *assets, *folders;
    GString *errors;
} ImportResult;

typedef struct {
    ErClipboard *contents;
    char *source;
} AppClipboard;

typedef struct {
    GMenu *menu;
    GPtrArray *paths;
} RecentProjects;

enum { MAX_RECENT_PROJECTS = 10 };

static void update(Editor *editor);
static void pump_preview(Editor *editor);
static void start_save(Editor *editor, gboolean save_as, Continuation next);
static void continue_action(Editor *editor, Continuation next);
static void refresh_timeline_menu(Editor *editor);
static const ErAsset *matchable_video(Editor *editor);
static Editor *editor_new(GtkApplication *app);
static void menu_target(GMenu *menu, const char *name, const char *action, const char *target);
static void schedule_autosave(Editor *editor);
static void forget_recovery(Editor *editor);
static void refresh_project_windows(GtkApplication *app, GtkWindow *removed);
static void add_field(GtkGrid *grid, int row, const char *caption, GtkWidget *field);

static void status(Editor *editor, const char *message)
{
    gtk_label_set_text(GTK_LABEL(editor->status), message);
}

static void show_error(Editor *editor, const char *message, const GError *error)
{
    GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", message);
    if (error)
        gtk_alert_dialog_set_detail(dialog, error->message);
    gtk_alert_dialog_show(dialog, GTK_WINDOW(editor->window));
    g_object_unref(dialog);
}

static void snapshot_free(gpointer data)
{
    Snapshot *snapshot = data;
    er_project_free(snapshot->project);
    g_free(snapshot);
}

static void editor_free(gpointer data)
{
    Editor *editor = data;
    if (editor->playback)
        g_source_remove(editor->playback);
    if (editor->autosave_timer)
        g_source_remove(editor->autosave_timer);
    er_media_free(editor->preview);
    g_clear_object(&editor->export_cancel);
    er_project_free(editor->project);
    g_ptr_array_unref(editor->undo);
    g_ptr_array_unref(editor->redo);
    g_free(editor->path);
    g_free(editor->selection);
    g_free(editor->video_target);
    g_free(editor->audio_target);
    g_free(editor->document_id);
    g_free(editor->media_filter);
    g_free(editor);
}

static Editor *get_editor(gpointer window)
{
    return g_object_get_data(G_OBJECT(window), "editroom-editor");
}

static gboolean dirty(const Editor *editor)
{
    return editor->export_target_dirty || editor->revision != editor->saved_revision;
}

static void set_action(Editor *editor, const char *name, gboolean enabled)
{
    GAction *action = g_action_map_lookup_action(G_ACTION_MAP(editor->window), name);
    g_simple_action_set_enabled(G_SIMPLE_ACTION(action), enabled);
}

static const ErAsset *selected_asset(Editor *editor)
{
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(editor->media_list));
    const char *id = row && gtk_widget_get_child_visible(GTK_WIDGET(row)) ?
                     g_object_get_data(G_OBJECT(row), "editroom-asset") : NULL;
    return id ? er_project_asset(editor->project, id) : NULL;
}

static const ErClip *selected_clip(Editor *editor)
{
    return editor->selection ? er_project_clip(editor->project, editor->selection) : NULL;
}

static AppClipboard *app_clipboard(Editor *editor)
{
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    return app ? g_object_get_data(G_OBJECT(app), "editroom-clipboard") : NULL;
}

static RecentProjects *recent_projects(Editor *editor)
{
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    return g_object_get_data(G_OBJECT(app), "editroom-recents");
}

static void recent_projects_free(gpointer data)
{
    RecentProjects *recents = data;
    g_object_unref(recents->menu);
    g_ptr_array_unref(recents->paths);
    g_free(recents);
}

static void refresh_recents(RecentProjects *recents)
{
    g_menu_remove_all(recents->menu);
    if (!recents->paths->len) {
        g_menu_append(recents->menu, "No recent projects", NULL);
        return;
    }
    for (guint i = 0; i < recents->paths->len; i++) {
        const char *path = recents->paths->pdata[i];
        g_autofree char *label = g_filename_display_name(path);
        menu_target(recents->menu, label, "win.open-recent", path);
    }
    g_autoptr(GMenu) clear = g_menu_new();
    g_menu_append(clear, "Clear Recent Projects", "win.clear-recents");
    g_menu_append_section(recents->menu, NULL, G_MENU_MODEL(clear));
}

static char *config_path(const char *name)
{
    return g_build_filename(g_get_user_config_dir(), "Editroom", name, NULL);
}

static void save_recents(RecentProjects *recents)
{
    g_autofree char *path = config_path("recent-projects.ini");
    g_autofree char *directory = g_path_get_dirname(path);
    if (g_mkdir_with_parents(directory, 0700) != 0) {
        g_warning("Could not create the recent projects directory");
        return;
    }
    g_autoptr(GKeyFile) settings = g_key_file_new();
    const char *empty[] = { NULL };
    const char *const *paths = recents->paths->len ? (const char *const *)recents->paths->pdata : empty;
    g_key_file_set_string_list(settings, "Projects", "Recent", paths, recents->paths->len);
    g_autoptr(GError) error = NULL;
    if (!g_key_file_save_to_file(settings, path, &error))
        g_warning("Could not save recent projects: %s", error->message);
}

static void note_recent(Editor *editor, const char *path)
{
    RecentProjects *recents = recent_projects(editor);
    g_autofree char *canonical = g_canonicalize_filename(path, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(canonical);
    for (guint i = 0; i < recents->paths->len; i++) {
        g_autoptr(GFile) other = g_file_new_for_path(recents->paths->pdata[i]);
        if (g_file_equal(file, other)) {
            if (i == 0)
                return;
            g_ptr_array_remove_index(recents->paths, i);
            break;
        }
    }
    g_ptr_array_insert(recents->paths, 0, g_steal_pointer(&canonical));
    if (recents->paths->len > MAX_RECENT_PROJECTS)
        g_ptr_array_set_size(recents->paths, MAX_RECENT_PROJECTS);
    refresh_recents(recents);
    save_recents(recents);
}

static void load_recents(GtkApplication *app)
{
    RecentProjects *recents = g_new(RecentProjects, 1);
    recents->menu = g_menu_new();
    recents->paths = g_ptr_array_new_with_free_func(g_free);
    g_autofree char *path = config_path("recent-projects.ini");
    g_autoptr(GKeyFile) settings = g_key_file_new();
    if (g_key_file_load_from_file(settings, path, G_KEY_FILE_NONE, NULL)) {
        gsize count = 0;
        g_auto(GStrv) paths = g_key_file_get_string_list(settings, "Projects", "Recent", &count, NULL);
        for (gsize i = 0; i < count && recents->paths->len < MAX_RECENT_PROJECTS; i++)
            if (g_path_is_absolute(paths[i]) && g_utf8_validate(paths[i], -1, NULL))
                g_ptr_array_add(recents->paths, g_strdup(paths[i]));
    }
    refresh_recents(recents);
    g_object_set_data_full(G_OBJECT(app), "editroom-recents", recents, recent_projects_free);
}

static const char *focused_track(Editor *editor)
{
    const ErClip *clip = selected_clip(editor);
    if (clip)
        return clip->track_id;
    return editor->target_kind == ER_VIDEO ? editor->video_target : editor->audio_target;
}

static void update_actions(Editor *editor)
{
    const ErClip *clip = selected_clip(editor);
    const ErTrack *track = clip ? er_project_track(editor->project, clip->track_id) : NULL;
    gboolean can_edit = clip && track && !track->locked;
    double duration = er_project_duration(editor->project);
    gboolean inside = can_edit && editor->time > clip->start + 1e-7 &&
                      editor->time < clip->start + clip->duration - 1e-7;
    gboolean playing = editor->playback || editor->play_requested;
    gboolean dialog = editor->dialog_open || editor->importing;
    set_action(editor, "new", !dialog);
    set_action(editor, "open", !dialog);
    set_action(editor, "open-recent", !dialog);
    set_action(editor, "close-project", !dialog && !editor->exporting && (editor->path || dirty(editor)));
    set_action(editor, "clear-recents", !dialog);
    set_action(editor, "save", !dialog);
    set_action(editor, "save-as", !dialog);
    set_action(editor, "autosave", !dialog);
    set_action(editor, "import", !dialog);
    set_action(editor, "import-folder", !dialog);
    set_action(editor, "refresh-folders", editor->project->folders->len && !dialog);
    gboolean asset_selected = selected_asset(editor) != NULL;
    set_action(editor, "add", asset_selected && !dialog);
    set_action(editor, "relink", asset_selected && !dialog);
    set_action(editor, "remove-media", asset_selected && !dialog);
    set_action(editor, "reveal-media", clip && !dialog);
    set_action(editor, "play", duration > 0);
    set_action(editor, "split", inside);
    set_action(editor, "trim-head", inside);
    set_action(editor, "trim-tail", inside);
    const ErAsset *clip_asset = clip ? er_project_asset(editor->project, clip->asset_id) : NULL;
    gboolean can_retime = can_edit && !dialog && !clip->freeze && clip_asset && clip_asset->kind != ER_MEDIA_IMAGE;
    double snapped = round(editor->time * editor->project->fps) / editor->project->fps;
    set_action(editor, "reverse-clip", can_retime);
    set_action(editor, "freeze-frame", can_retime && track->kind == ER_VIDEO && clip_asset->kind == ER_MEDIA_VIDEO &&
                                      snapped >= clip->start - 1e-6 && snapped < clip->start + clip->duration - 1e-6);
    set_action(editor, "delete", can_edit);
    set_action(editor, "ripple-delete", can_edit && !dialog);
    gboolean can_ripple = duration > 0 && !playing && !dialog;
    set_action(editor, "ripple-head", can_ripple && er_project_can_ripple_trim(editor->project, editor->selection,
                                                                            editor->time, TRUE));
    set_action(editor, "ripple-tail", can_ripple && er_project_can_ripple_trim(editor->project, editor->selection,
                                                                            editor->time, FALSE));
    const char *gap_track = focused_track(editor);
    set_action(editor, "close-gap", can_ripple && gap_track && er_project_gap_at(editor->project, gap_track,
                                                                               editor->time, NULL, NULL));
    set_action(editor, "close-all-gaps", can_ripple);
    set_action(editor, "detach-audio", can_edit && clip->linked_id != NULL && !dialog);
    set_action(editor, "undo", editor->undo->len != 0 && !dialog);
    set_action(editor, "redo", editor->redo->len != 0 && !dialog);
    gboolean can_export = duration > 0 && !editor->exporting && !dialog;
    set_action(editor, "export", can_export);
    set_action(editor, "cancel-export", editor->export_cancel && !g_cancellable_is_cancelled(editor->export_cancel));
    gtk_widget_set_visible(editor->cancel_export_button, editor->exporting);
    double range_start, range_end;
    gboolean range = er_project_range(editor->project, &range_start, &range_end);
    set_action(editor, "export-range", range && range_start < duration && !editor->exporting && !dialog);
    set_action(editor, "clear-range", isfinite(editor->project->in_point) || isfinite(editor->project->out_point));
    set_action(editor, "clear-markers", editor->project->markers->len > 0);
    set_action(editor, "mark", !dialog);
    set_action(editor, "add-track", !dialog);
    set_action(editor, "sequence", !dialog);
    set_action(editor, "match-sequence", !dialog && matchable_video(editor) != NULL);
    set_action(editor, "clip-properties", can_edit && !dialog);
    set_action(editor, "generated-style", can_edit && !dialog && clip->kind != ER_CLIP_MEDIA);
    set_action(editor, "add-title", !dialog);
    set_action(editor, "add-solid", !dialog);
    AppClipboard *clipboard = app_clipboard(editor);
    set_action(editor, "copy", can_edit && !dialog);
    set_action(editor, "cut", can_edit && !dialog);
    set_action(editor, "paste", clipboard && clipboard->contents && !dialog);
    gtk_button_set_label(GTK_BUTTON(editor->play_button), playing ? "Pause" : "Play");
}

static void format_time(char *buffer, gsize length, double time, double fps)
{
    gint64 total = (gint64)llround(time * fps);
    int nominal = (int)lround(fps);
    gint64 seconds = total / nominal;
    g_snprintf(buffer, length, "%02" G_GINT64_FORMAT ":%02d:%02d:%02d", seconds / 3600,
               (int)(seconds / 60 % 60), (int)(seconds % 60), (int)(total % nominal));
}

static void update_time(Editor *editor)
{
    char now[48], end[48];
    double fps = editor->project->fps;
    format_time(now, sizeof now, editor->time, fps);
    format_time(end, sizeof end, er_project_duration(editor->project), fps);
    g_autofree char *caption = g_strdup_printf("%s  /  %s", now, end);
    gtk_label_set_text(GTK_LABEL(editor->timecode), caption);
    er_timeline_update(editor->timeline, editor->project, editor->time, editor->selection,
                       editor->video_target, editor->audio_target);
    update_actions(editor);
}

static void update(Editor *editor)
{
    g_autofree char *basename = editor->path ? g_path_get_basename(editor->path) : g_strdup("Untitled");
    g_autofree char *name = g_strdup_printf("%s%s", basename, dirty(editor) ? " *" : "");
    g_autofree char *title = g_strdup_printf("%s — Editroom", name);
    g_autofree char *profile = g_strdup_printf("%d × %d   ·   %.6g fps", editor->project->width,
                                               editor->project->height, editor->project->fps);
    gtk_window_set_title(GTK_WINDOW(editor->window), title);
    gtk_label_set_text(GTK_LABEL(editor->project_name), name);
    gtk_label_set_text(GTK_LABEL(editor->project_profile), profile);
    if (!selected_clip(editor))
        g_clear_pointer(&editor->selection, g_free);
    editor->time = CLAMP(editor->time, 0, er_project_duration(editor->project));
    update_time(editor);
    refresh_timeline_menu(editor);
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    if (app)
        refresh_project_windows(app, NULL);
}

static GdkContentProvider *drag_media(GtkDragSource *source, double x, double y, gpointer row)
{
    const char *id = g_object_get_data(G_OBJECT(row), "editroom-asset");
    (void)source;
    (void)x;
    (void)y;
    return gdk_content_provider_new_typed(G_TYPE_STRING, id);
}

static void refresh_media(Editor *editor, const char *restore_id)
{
    GtkListBox *list = GTK_LIST_BOX(editor->media_list);
    gtk_list_box_remove_all(list);
    for (guint i = 0; i < editor->project->assets->len; i++) {
        const ErAsset *asset = g_ptr_array_index(editor->project->assets, i);
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        GtkWidget *name = gtk_label_new(asset->name);
        gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_xalign(GTK_LABEL(name), 0);
        const char *kind = asset->kind == ER_MEDIA_IMAGE ? "Image" : asset->kind == ER_MEDIA_AUDIO ? "Audio" : "Video";
        g_autofree char *meta = asset->kind == ER_MEDIA_IMAGE ? g_strdup_printf("%s  ·  %d × %d", kind, asset->width, asset->height) :
                                g_strdup_printf("%s  ·  %.2f s", kind, asset->duration);
        GtkWidget *details = gtk_label_new(meta);
        if (!g_file_test(asset->path, G_FILE_TEST_IS_REGULAR)) {
            g_autofree char *offline = g_strdup_printf("Offline  ·  %s", meta);
            gtk_label_set_text(GTK_LABEL(details), offline);
        }
        gtk_label_set_xalign(GTK_LABEL(details), 0);
        gtk_widget_add_css_class(details, "muted");
        gtk_box_append(GTK_BOX(body), name);
        gtk_box_append(GTK_BOX(body), details);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), body);
        gtk_widget_set_tooltip_text(row, asset->path);
        g_object_set_data_full(G_OBJECT(row), "editroom-asset", g_strdup(asset->id), g_free);
        g_object_set_data_full(G_OBJECT(row), "editroom-asset-search", g_utf8_casefold(asset->name, -1), g_free);
        GtkDragSource *drag = gtk_drag_source_new();
        gtk_drag_source_set_actions(drag, GDK_ACTION_COPY);
        g_signal_connect(drag, "prepare", G_CALLBACK(drag_media), row);
        gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(drag));
        gtk_list_box_append(list, row);
        if (g_strcmp0(asset->id, restore_id) == 0)
            gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(row));
    }
    gtk_stack_set_visible_child_name(GTK_STACK(editor->media_stack),
                                     editor->project->assets->len ? "media" : "empty");
}

static void set_picture(Editor *editor, GBytes *pixels, int width, int height)
{
    if (!pixels) {
        gtk_picture_set_paintable(GTK_PICTURE(editor->picture), NULL);
        gtk_stack_set_visible_child_name(GTK_STACK(editor->viewer_stack), "empty");
        return;
    }
    GdkTexture *texture = gdk_memory_texture_new(width, height, GDK_MEMORY_R8G8B8A8, pixels,
                                                 (gsize)width * 4);
    gtk_picture_set_paintable(GTK_PICTURE(editor->picture), GDK_PAINTABLE(texture));
    gtk_stack_set_visible_child_name(GTK_STACK(editor->viewer_stack), "picture");
    g_object_unref(texture);
}

static void stop_playback(Editor *editor)
{
    editor->play_requested = FALSE;
    if (editor->playback) {
        g_clear_handle_id(&editor->playback, g_source_remove);
        er_media_stop(editor->preview);
    }
}

static void playback_span(Editor *editor, double *start, double *end)
{
    double duration = er_project_duration(editor->project);
    *start = 0;
    *end = duration;
    if (editor->loop) {
        double first, last;
        if (er_project_range(editor->project, &first, &last) && first < duration) {
            *start = first;
            *end = MIN(last, duration);
        }
    }
}

static gboolean playback_tick(gpointer data)
{
    Editor *editor = data;
    double time = editor->time;
    int width = 0, height = 0;
    gboolean finished = FALSE;
    g_autoptr(GBytes) pixels = er_media_playback_frame(editor->preview, &time, &width, &height, &finished);
    if (pixels) {
        editor->time = time;
        set_picture(editor, pixels, width, height);
        update_time(editor);
        er_timeline_follow(editor->timeline);
    }
    if (!finished)
        return G_SOURCE_CONTINUE;
    editor->playback = 0;
    er_media_stop(editor->preview);
    editor->time = editor->playback_end;
    if (editor->loop) {
        playback_span(editor, &editor->time, &editor->playback_end);
        editor->play_requested = TRUE;
        pump_preview(editor);
    }
    update_time(editor);
    return G_SOURCE_REMOVE;
}

static void preview_job_free(gpointer data)
{
    PreviewJob *job = data;
    er_media_free(job->graph);
    er_project_free(job->project);
    g_clear_pointer(&job->pixels, g_bytes_unref);
    g_free(job);
}

static void decode_preview(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
    PreviewJob *job = data;
    GError *error = NULL;
    if (job->project)
        job->graph = er_media_new(job->project, &error);
    if (job->graph)
        job->pixels = er_media_seek(job->graph, job->time, 960, 540, &job->width, &job->height, &error);
    if (error)
        g_task_return_error(task, error);
    else
        g_task_return_boolean(task, job->pixels != NULL);
    (void)source;
    (void)cancellable;
}

static void preview_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = get_editor(source);
    PreviewJob *job = g_task_get_task_data(G_TASK(result));
    g_autoptr(GError) error = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(result), &error);
    editor->preview_busy = FALSE;
    if (editor->closing)
        return;
    if (job->revision == editor->revision) {
        editor->preview = g_steal_pointer(&job->graph);
        editor->preview_revision = job->revision;
        if (job->request == editor->preview_request) {
            set_picture(editor, ok ? job->pixels : NULL, job->width, job->height);
            if (!ok) {
                editor->play_requested = FALSE;
                status(editor, error ? error->message : "Preview could not decode this frame.");
                update_actions(editor);
            }
        }
    }
    pump_preview(editor);
    (void)data;
}

static void pump_preview(Editor *editor)
{
    if (editor->preview_busy || editor->playback)
        return;
    if (!editor->project->clips->len) {
        g_clear_pointer(&editor->preview, er_media_free);
        editor->preview_pending = FALSE;
        set_picture(editor, NULL, 0, 0);
        return;
    }
    if (editor->preview && editor->preview_revision != editor->revision)
        g_clear_pointer(&editor->preview, er_media_free);
    if (editor->play_requested && editor->preview) {
        editor->play_requested = FALSE;
        editor->preview_pending = FALSE;
        g_autoptr(GError) error = NULL;
        double start;
        playback_span(editor, &start, &editor->playback_end);
        if (editor->time < start || editor->time >= editor->playback_end - 1 / editor->project->fps)
            editor->time = start;
        if (er_media_play_to(editor->preview, editor->time, editor->playback_end, 960, 540, &error))
            editor->playback = g_timeout_add(16, playback_tick, editor);
        else
            show_error(editor, "Playback could not start.", error);
        update_actions(editor);
        return;
    }
    if (!editor->preview_pending && !editor->play_requested)
        return;

    PreviewJob *job = g_new0(PreviewJob, 1);
    job->graph = g_steal_pointer(&editor->preview);
    if (!job->graph)
        job->project = er_project_copy(editor->project);
    job->time = editor->time;
    job->revision = editor->revision;
    job->request = editor->preview_request;
    editor->preview_pending = FALSE;
    editor->preview_busy = TRUE;
    GTask *task = g_task_new(editor->window, NULL, preview_done, NULL);
    g_task_set_task_data(task, job, preview_job_free);
    g_task_run_in_thread(task, decode_preview);
    g_object_unref(task);
}

static void request_preview(Editor *editor)
{
    editor->preview_pending = TRUE;
    editor->preview_request++;
    pump_preview(editor);
}

static void seek(gpointer data, double time)
{
    Editor *editor = data;
    stop_playback(editor);
    time = CLAMP(time, 0, er_project_duration(editor->project));
    if (fabs(editor->time - time) < 1e-7 && editor->preview) {
        update_actions(editor);
        return;
    }
    editor->time = time;
    update_time(editor);
    request_preview(editor);
}

static void choose_track(Editor *editor, const ErTrack *track)
{
    editor->target_kind = track->kind;
    char **slot = track->kind == ER_VIDEO ? &editor->video_target : &editor->audio_target;
    if (g_strcmp0(*slot, track->id) != 0) {
        g_free(*slot);
        *slot = g_strdup(track->id);
    }
}

static void select_clip(gpointer data, const char *id, const ErTrack *track)
{
    Editor *editor = data;
    g_free(editor->selection);
    editor->selection = track->locked ? NULL : g_strdup(id);
    choose_track(editor, track);
    update_time(editor);
}

static void add_history(GPtrArray *history, ErProject *project, guint64 revision)
{
    Snapshot *snapshot = g_new(Snapshot, 1);
    *snapshot = (Snapshot){ project, revision };
    if (history->len == 30)
        g_ptr_array_remove_index(history, 0);
    g_ptr_array_add(history, snapshot);
}

static void edited(Editor *editor, ErProject *before, const char *message)
{
    stop_playback(editor);
    add_history(editor->undo, before, editor->revision);
    g_ptr_array_set_size(editor->redo, 0);
    editor->revision = ++editor->next_revision;
    update(editor);
    status(editor, message);
    schedule_autosave(editor);
    request_preview(editor);
}

static void move_marker(gpointer data, const char *id, double time)
{
    Editor *editor = data;
    const ErMarker *marker = er_project_marker(editor->project, id);
    if (!marker)
        return;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    if (er_project_update_marker(editor->project, id, time, marker->name, marker->tint))
        edited(editor, g_steal_pointer(&before), "Marker moved");
}

static void update_range_edge(Editor *editor, gboolean is_in, double time, gboolean drag)
{
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    if (drag)
        er_project_move_range_edge(editor->project, is_in, time);
    else
        er_project_set_range_edge(editor->project, is_in, time);
    double old[] = { before->in_point, before->out_point };
    double current[] = { editor->project->in_point, editor->project->out_point };
    if ((old[0] != current[0] && !(isnan(old[0]) && isnan(current[0]))) ||
        (old[1] != current[1] && !(isnan(old[1]) && isnan(current[1]))))
        edited(editor, g_steal_pointer(&before), is_in ? "In point set" : "Out point set");
}

static void range_edge(gpointer data, gboolean is_in, double time)
{
    update_range_edge(data, is_in, time, TRUE);
}

typedef struct {
    Editor *editor;
    GtkWindow *window;
    GtkEntry *name;
    GtkDropDown *tint;
    char *id;
} MarkerForm;

static void marker_form_free(gpointer data)
{
    MarkerForm *form = data;
    g_free(form->id);
    g_free(form);
}

static gboolean marker_form_close(GtkWindow *window, gpointer data)
{
    MarkerForm *form = data;
    form->editor->dialog_open = FALSE;
    update_actions(form->editor);
    (void)window;
    return FALSE;
}

static void marker_form_apply(GtkButton *button, gpointer data)
{
    MarkerForm *form = data;
    Editor *editor = form->editor;
    const ErMarker *marker = er_project_marker(editor->project, form->id);
    gboolean remove = g_object_get_data(G_OBJECT(button), "remove-marker") != NULL;
    if (marker) {
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        gboolean changed = remove ? er_project_remove_marker(editor->project, form->id) :
            er_project_update_marker(editor->project, form->id, marker->time,
                                     gtk_editable_get_text(GTK_EDITABLE(form->name)),
                                     gtk_drop_down_get_selected(form->tint));
        if (changed)
            edited(editor, g_steal_pointer(&before), remove ? "Marker deleted" : "Marker updated");
    }
    gtk_window_close(form->window);
}

static void edit_marker(gpointer data, const char *id)
{
    Editor *editor = data;
    const ErMarker *marker = er_project_marker(editor->project, id);
    if (!marker || editor->dialog_open)
        return;
    seek(editor, marker->time);
    er_timeline_follow(editor->timeline);

    MarkerForm *form = g_new0(MarkerForm, 1);
    form->editor = editor;
    form->id = g_strdup(id);
    form->window = GTK_WINDOW(gtk_window_new());
    g_object_set_data_full(G_OBJECT(form->window), "editroom-marker-form", form, marker_form_free);
    g_signal_connect(form->window, "close-request", G_CALLBACK(marker_form_close), form);
    gtk_window_set_title(form->window, "Edit Marker");
    gtk_window_set_modal(form->window, TRUE);
    gtk_window_set_transient_for(form->window, GTK_WINDOW(editor->window));
    gtk_window_set_destroy_with_parent(form->window, TRUE);
    gtk_window_set_default_size(form->window, 310, -1);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 14);
    gtk_widget_set_margin_end(box, 14);
    gtk_widget_set_margin_top(box, 14);
    gtk_widget_set_margin_bottom(box, 14);
    gtk_window_set_child(form->window, box);
    form->name = GTK_ENTRY(gtk_entry_new());
    gtk_entry_set_activates_default(form->name, TRUE);
    gtk_editable_set_text(GTK_EDITABLE(form->name), marker->name);
    gtk_accessible_update_property(GTK_ACCESSIBLE(form->name), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Marker name", -1);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(form->name));
    const char *tints[] = { "White", "Yellow", "Green", "Blue", "Purple", "Red", NULL };
    form->tint = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(tints));
    gtk_drop_down_set_selected(form->tint, marker->tint);
    gtk_accessible_update_property(GTK_ACCESSIBLE(form->tint), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Marker color", -1);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(form->tint));
    GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *remove = gtk_button_new_with_label("Delete Marker");
    GtkWidget *apply = gtk_button_new_with_label("Apply");
    g_object_set_data(G_OBJECT(remove), "remove-marker", GINT_TO_POINTER(1));
    g_signal_connect(remove, "clicked", G_CALLBACK(marker_form_apply), form);
    g_signal_connect(apply, "clicked", G_CALLBACK(marker_form_apply), form);
    gtk_widget_set_hexpand(apply, TRUE);
    gtk_widget_set_halign(apply, GTK_ALIGN_END);
    gtk_widget_add_css_class(apply, "suggested-action");
    gtk_box_append(GTK_BOX(tools), remove);
    gtk_box_append(GTK_BOX(tools), apply);
    gtk_box_append(GTK_BOX(box), tools);
    gtk_window_set_default_widget(form->window, apply);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_window_present(form->window);
}

static void timeline_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "mark")) {
        const ErMarker *here = er_project_marker_at(editor->project, editor->time);
        if (here) {
            edit_marker(editor, here->id);
            return;
        }
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        if (er_project_add_marker(editor->project, editor->time))
            edited(editor, g_steal_pointer(&before), "Marker added");
    } else if (g_str_equal(name, "marker-go")) {
        const ErMarker *marker = er_project_marker(editor->project, g_variant_get_string(value, NULL));
        if (marker) {
            seek(editor, marker->time);
            er_timeline_follow(editor->timeline);
        }
    } else if (g_str_equal(name, "in-point") || g_str_equal(name, "out-point")) {
        update_range_edge(editor, g_str_equal(name, "in-point"), editor->time, FALSE);
    } else if (g_str_equal(name, "loop")) {
        gboolean was_playing = editor->playback || editor->play_requested;
        editor->loop = !editor->loop;
        g_simple_action_set_state(action, g_variant_new_boolean(editor->loop));
        if (was_playing) {
            stop_playback(editor);
            editor->play_requested = TRUE;
            pump_preview(editor);
        }
        update_actions(editor);
    } else {
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        if (g_str_equal(name, "clear-range")) {
            er_project_clear_range(editor->project);
            edited(editor, g_steal_pointer(&before), "In/out range cleared");
        } else {
            g_ptr_array_set_size(editor->project->markers, 0);
            edited(editor, g_steal_pointer(&before), "Timeline markers cleared");
        }
    }
}

static void place_asset(gpointer data, const char *id, const ErTrack *track, double time)
{
    Editor *editor = data;
    const ErAsset *asset = er_project_asset(editor->project, id);
    if (!track || !asset)
        return;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    const char *audio = track->kind == ER_VIDEO && asset->has_audio ? editor->audio_target : NULL;
    const ErClip *clip = er_project_place(editor->project, id, track->id, audio, time, &error);
    if (!clip) {
        show_error(editor, "Could not place the clip.", error);
        return;
    }
    select_clip(editor, clip->id, track);
    editor->time = clip->start;
    edited(editor, g_steal_pointer(&before), "Clip added to timeline");
    er_timeline_follow(editor->timeline);
}

static void trim_clip(gpointer data, const char *id, double start, double end)
{
    Editor *editor = data;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    if (er_project_trim(editor->project, id, start, end, &error))
        edited(editor, g_steal_pointer(&before), "Clip trimmed");
    else
        show_error(editor, "Could not trim the clip.", error);
}

static void fade_clip(gpointer data, const char *id, gboolean fade_in, double seconds)
{
    Editor *editor = data;
    const ErClip *clip = er_project_clip(editor->project, id);
    if (!clip)
        return;
    ErFadeCurve in_curve = fade_in && clip->fade_in <= 0 ? ER_FADE_LINEAR : clip->fade_in_curve;
    ErFadeCurve out_curve = !fade_in && clip->fade_out <= 0 ? ER_FADE_LINEAR : clip->fade_out_curve;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    double in = fade_in ? seconds : clip->fade_in;
    double out = fade_in ? clip->fade_out : seconds;
    if (er_project_set_fade(editor->project, id, in, out, in_curve, out_curve, NULL))
        edited(editor, g_steal_pointer(&before), fade_in ? "Fade in set" : "Fade out set");
}

static void reset_target(Editor *editor)
{
    g_clear_pointer(&editor->video_target, g_free);
    g_clear_pointer(&editor->audio_target, g_free);
    if (editor->project->video_tracks->len)
        choose_track(editor, g_ptr_array_index(editor->project->video_tracks, 0));
    if (editor->project->audio_tracks->len)
        choose_track(editor, g_ptr_array_index(editor->project->audio_tracks, 0));
    editor->target_kind = ER_VIDEO;
}

static void add_track(gpointer data, ErTrackKind kind)
{
    Editor *editor = data;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    const ErTrack *track = er_project_add_track(editor->project, kind, &error);
    if (!track) {
        show_error(editor, "Could not add a track.", error);
        return;
    }
    choose_track(editor, track);
    edited(editor, g_steal_pointer(&before), kind == ER_VIDEO ? "Video track added" : "Audio track added");
}

static void add_track_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    add_track(data, g_str_equal(g_variant_get_string(value, NULL), "video") ? ER_VIDEO : ER_AUDIO);
    (void)action;
}

static void move_clip(gpointer data, const char *id, guint index, double time, gboolean duplicate)
{
    Editor *editor = data;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    if (!er_project_move_clip(editor->project, id, index, time, duplicate, &error)) {
        show_error(editor, duplicate ? "Could not duplicate the clip." : "Could not move the clip.", error);
        return;
    }
    const ErClip *clip = er_project_clip(editor->project, id);
    const ErTrack *track = clip ? er_project_track(editor->project, clip->track_id) : NULL;
    if (track && !duplicate)
        choose_track(editor, track);
    edited(editor, g_steal_pointer(&before), duplicate ? "Clip duplicated" : "Clip moved");
}

typedef enum {
    TRACK_HIDE, TRACK_MUTE, TRACK_SOLO, TRACK_LOCK,
    TRACK_GAIN, TRACK_MOVE_UP, TRACK_MOVE_DOWN, TRACK_CLOSE_GAPS, TRACK_DELETE
} TrackCommand;

typedef struct {
    Editor *editor;
    GtkPopover *popup;
    GtkSpinButton *gain;
    char *id;
} TrackMenu;

static void track_menu_free(gpointer data)
{
    TrackMenu *menu = data;
    g_free(menu->id);
    g_free(menu);
}

static void track_menu_closed(GtkPopover *popover, gpointer data)
{
    gtk_widget_unparent(GTK_WIDGET(popover));
    (void)data;
}

static void track_menu_run(GtkButton *button, gpointer data)
{
    TrackMenu *menu = data;
    Editor *editor = menu->editor;
    g_autofree char *id = g_strdup(menu->id);
    TrackCommand command = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "track-command"));
    double gain = 0;
    if (command == TRACK_GAIN) {
        gtk_spin_button_update(menu->gain);
        gain = gtk_spin_button_get_value(menu->gain);
    }
    gtk_popover_popdown(menu->popup);
    const ErTrack *track = er_project_track(editor->project, id);
    if (!track)
        return;

    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    gboolean changed = FALSE;
    switch (command) {
    case TRACK_HIDE:
        changed = er_project_set_track_flag(editor->project, id, ER_TRACK_HIDDEN, !track->hidden, &error);
        break;
    case TRACK_MUTE:
        changed = er_project_set_track_flag(editor->project, id, ER_TRACK_MUTED, !track->muted, &error);
        break;
    case TRACK_SOLO:
        changed = er_project_set_track_flag(editor->project, id, ER_TRACK_SOLO, !track->solo, &error);
        break;
    case TRACK_LOCK:
        changed = er_project_set_track_flag(editor->project, id, ER_TRACK_LOCKED, !track->locked, &error);
        break;
    case TRACK_GAIN:
        if (fabs(track->gain_db - gain) >= 0.05)
            changed = er_project_set_track_gain(editor->project, id, gain, &error);
        break;
    case TRACK_MOVE_UP:
    case TRACK_MOVE_DOWN: {
        GPtrArray *tracks = track->kind == ER_VIDEO ? editor->project->video_tracks : editor->project->audio_tracks;
        guint index;
        if (g_ptr_array_find(tracks, track, &index)) {
            gboolean ahead = (command == TRACK_MOVE_UP) == (track->kind == ER_VIDEO);
            if ((ahead && index + 1 < tracks->len) || (!ahead && index > 0))
                changed = er_project_reorder_track(editor->project, id, ahead ? index + 1 : index - 1, &error);
        }
        break;
    }
    case TRACK_DELETE:
        changed = er_project_remove_track(editor->project, id, &error);
        if (changed && (!er_project_track(editor->project, editor->video_target) ||
                        !er_project_track(editor->project, editor->audio_target)))
            reset_target(editor);
        break;
    case TRACK_CLOSE_GAPS:
        changed = er_project_close_all_gaps(editor->project, id);
        break;
    }
    if (changed)
        edited(editor, g_steal_pointer(&before), command == TRACK_DELETE ? "Track removed" : "Track updated");
    else if (error)
        show_error(editor, "Could not change the track.", error);
}

static GtkWidget *track_menu_button(const char *label, TrackMenu *menu, TrackCommand command)
{
    GtkWidget *button = gtk_button_new_with_label(label);
    g_object_set_data(G_OBJECT(button), "track-command", GINT_TO_POINTER(command));
    g_signal_connect(button, "clicked", G_CALLBACK(track_menu_run), menu);
    return button;
}

static void track_menu(gpointer data, const char *id, GtkWidget *canvas, double x, double y)
{
    Editor *editor = data;
    const ErTrack *track = er_project_track(editor->project, id);
    if (!track || editor->dialog_open)
        return;
    TrackMenu *menu = g_new0(TrackMenu, 1);
    menu->editor = editor;
    menu->id = g_strdup(id);
    menu->popup = GTK_POPOVER(gtk_popover_new());
    g_object_set_data_full(G_OBJECT(menu->popup), "editroom-track-menu", menu, track_menu_free);
    g_signal_connect(menu->popup, "closed", G_CALLBACK(track_menu_closed), NULL);
    gtk_widget_set_parent(GTK_WIDGET(menu->popup), canvas);
    GdkRectangle point = { (int)x, (int)y, 1, 1 };
    gtk_popover_set_pointing_to(menu->popup, &point);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_popover_set_child(menu->popup, box);
    if (track->kind == ER_VIDEO) {
        gtk_box_append(GTK_BOX(box), track_menu_button(track->hidden ? "Show Video" : "Hide Video", menu, TRACK_HIDE));
    } else {
        gtk_box_append(GTK_BOX(box), track_menu_button(track->muted ? "Unmute" : "Mute", menu, TRACK_MUTE));
        gtk_box_append(GTK_BOX(box), track_menu_button(track->solo ? "Unsolo" : "Solo", menu, TRACK_SOLO));
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        menu->gain = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(-60, 12, 0.1));
        gtk_spin_button_set_value(menu->gain, track->gain_db);
        gtk_accessible_update_property(GTK_ACCESSIBLE(menu->gain), GTK_ACCESSIBLE_PROPERTY_LABEL, "Gain in dB", -1);
        gtk_box_append(GTK_BOX(row), GTK_WIDGET(menu->gain));
        gtk_box_append(GTK_BOX(row), track_menu_button("Set dB", menu, TRACK_GAIN));
        gtk_box_append(GTK_BOX(box), row);
    }
    gtk_box_append(GTK_BOX(box), track_menu_button(track->locked ? "Unlock" : "Lock", menu, TRACK_LOCK));
    GPtrArray *tracks = track->kind == ER_VIDEO ? editor->project->video_tracks : editor->project->audio_tracks;
    guint index;
    g_ptr_array_find(tracks, track, &index);
    gboolean can_raise = track->kind == ER_VIDEO ? index + 1 < tracks->len : index > 0;
    gboolean can_lower = track->kind == ER_VIDEO ? index > 0 : index + 1 < tracks->len;
    GtkWidget *up = track_menu_button("Move Track Up", menu, TRACK_MOVE_UP);
    GtkWidget *down = track_menu_button("Move Track Down", menu, TRACK_MOVE_DOWN);
    GtkWidget *remove = track_menu_button("Delete Track", menu, TRACK_DELETE);
    gtk_widget_set_sensitive(up, can_raise);
    gtk_widget_set_sensitive(down, can_lower);
    gtk_widget_set_sensitive(remove, tracks->len > 1);
    gtk_box_append(GTK_BOX(box), up);
    gtk_box_append(GTK_BOX(box), down);
    if (!track->locked)
        gtk_box_append(GTK_BOX(box), track_menu_button("Close Gaps on Track", menu, TRACK_CLOSE_GAPS));
    gtk_box_append(GTK_BOX(box), remove);
    gtk_popover_popup(menu->popup);
}

static void replace_project(Editor *editor, ErProject *project, const char *path)
{
    stop_playback(editor);
    forget_recovery(editor);
    er_project_free(editor->project);
    editor->project = project;
    g_free(editor->document_id);
    editor->document_id = g_uuid_string_random();
    editor->has_recovery = FALSE;
    gtk_editable_set_text(GTK_EDITABLE(editor->media_search), "");
    g_clear_pointer(&editor->media_filter, g_free);
    editor->time = 0;
    g_free(editor->path);
    editor->path = g_strdup(path);
    g_clear_pointer(&editor->selection, g_free);
    g_ptr_array_set_size(editor->undo, 0);
    g_ptr_array_set_size(editor->redo, 0);
    editor->saved_revision = editor->revision = ++editor->next_revision;
    editor->export_target_dirty = FALSE;
    reset_target(editor);
    refresh_media(editor, NULL);
    set_picture(editor, NULL, 0, 0);
    update(editor);
    if (project->clips->len)
        er_timeline_fit(editor->timeline);
    request_preview(editor);
}

static GtkFileDialog *file_dialog(const char *title, const char *filter_name,
                                  const char *const *patterns)
{
    GtkFileDialog *dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, title);
    if (patterns) {
        GtkFileFilter *filter = gtk_file_filter_new();
        gtk_file_filter_set_name(filter, filter_name);
        for (const char *const *pattern = patterns; *pattern; pattern++)
            gtk_file_filter_add_pattern(filter, *pattern);
        GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
        g_list_store_append(filters, filter);
        gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
        gtk_file_dialog_set_default_filter(dialog, filter);
        g_object_unref(filters);
        g_object_unref(filter);
    }
    return dialog;
}

static gboolean dialog_cancelled(const GError *error)
{
    return g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
           g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED);
}

static char *native_path(GFile *file, GError **error)
{
    char *path = g_file_get_path(file);
    if (!path)
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Choose a local file.");
    return path;
}

static gboolean has_extension(const char *path, const char *extension)
{
    const char *dot = strrchr(path, '.');
    return dot && g_ascii_strcasecmp(dot, extension) == 0;
}

static Editor *find_open_project(GtkApplication *app, const char *path)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    for (GList *windows = gtk_application_get_windows(app); windows; windows = windows->next) {
        Editor *other = get_editor(windows->data);
        if (!other || !other->path)
            continue;
        g_autoptr(GFile) opened = g_file_new_for_path(other->path);
        if (g_file_equal(file, opened))
            return other;
    }
    return NULL;
}

static void open_workspace_project(GtkApplication *app, Editor *from, GFile *file)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *path = native_path(file, &error);
    Editor *opened = path ? find_open_project(app, path) : NULL;
    if (opened) {
        gtk_window_present(GTK_WINDOW(opened->window));
        note_recent(opened, path);
        return;
    }
    ErProject *project = path ? er_project_load(path, &error) : NULL;
    if (!project) {
        if (!from) {
            from = editor_new(app);
            gtk_window_present(GTK_WINDOW(from->window));
        }
        show_error(from, "Could not open the project.", error);
        return;
    }
    gboolean reuse = from && !from->path && !dirty(from) && !from->importing && !from->dialog_open;
    Editor *window = reuse ? from : editor_new(app);
    replace_project(window, project, path);
    note_recent(window, path);
    status(window, "Project opened");
    gtk_window_present(GTK_WINDOW(window->window));
}

static void open_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    editor->dialog_open = FALSE;
    update_actions(editor);
    if (file)
        open_workspace_project(gtk_window_get_application(GTK_WINDOW(editor->window)), editor, file);
    else if (!dialog_cancelled(error))
        show_error(editor, "Could not choose a project.", error);
}

static void accept_close(Editor *editor)
{
    editor->closing = TRUE;
    forget_recovery(editor);
    stop_playback(editor);
    gtk_window_destroy(GTK_WINDOW(editor->window));
}

static void continue_action(Editor *editor, Continuation next)
{
    if (next == CONTINUE_CLOSE_PROJECT) {
        replace_project(editor, er_project_new(), NULL);
        status(editor, "Project closed");
    } else if (next == CONTINUE_CLOSE) {
        accept_close(editor);
    }
}

static void save_to(Editor *editor, const char *path, Continuation next)
{
    g_autoptr(GError) error = NULL;
    if (er_project_save(editor->project, path, &error)) {
        char *saved_path = g_strdup(path);
        g_free(editor->path);
        editor->path = saved_path;
        editor->saved_revision = editor->revision;
        editor->export_target_dirty = FALSE;
        forget_recovery(editor);
        note_recent(editor, saved_path);
        update(editor);
        status(editor, "Project saved");
        continue_action(editor, next);
    } else {
        show_error(editor, "Could not save the project.", error);
    }
}

static gboolean autosaves(GtkApplication *app)
{
    return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(app), "editroom-autosave"));
}

static GKeyFile *load_preferences(char **path)
{
    *path = config_path("preferences.ini");
    GKeyFile *preferences = g_key_file_new();
    g_key_file_load_from_file(preferences, *path, G_KEY_FILE_NONE, NULL);
    return preferences;
}

static Editor *active_editor(GtkApplication *app)
{
    GtkWindow *window = gtk_application_get_active_window(app);
    Editor *editor = window ? get_editor(window) : NULL;
    return editor && !editor->closing ? editor : NULL;
}

static GtkWindow *update_parent(GtkApplication *app)
{
    Editor *editor = active_editor(app);
    return editor && !editor->dialog_open && !editor->importing && !editor->exporting ?
           GTK_WINDOW(editor->window) : NULL;
}

static gboolean mcp_state(gpointer data, ErMcpState *state)
{
    Editor *editor = active_editor(data);
    if (!editor)
        return FALSE;
    *state = (ErMcpState){
        .project = editor->project, .title = gtk_label_get_text(GTK_LABEL(editor->project_name)),
        .path = editor->path, .selection = editor->selection, .time = editor->time,
        .playing = editor->playback || editor->play_requested,
        .editable = !editor->dialog_open && !editor->importing, .editor = editor,
    };
    return TRUE;
}

static void mcp_commit(gpointer data, const ErMcpState *state, ErProject *before, const char *description)
{
    Editor *editor = state->editor;
    if (before->assets->len != editor->project->assets->len) {
        const ErAsset *asset = selected_asset(editor);
        refresh_media(editor, asset ? asset->id : NULL);
    }
    edited(editor, before, description);
    (void)data;
}

static gboolean start_mcp(GtkApplication *app, GError **error)
{
    const ErMcpActions actions = {.state = mcp_state, .commit = mcp_commit};
    g_autoptr(GError) failure = NULL;
    ErMcpServer *server = er_mcp_start(ER_MCP_PORT, &actions, app, &failure);
    if (!server && g_error_matches(failure, G_IO_ERROR, G_IO_ERROR_ADDRESS_IN_USE)) {
        g_clear_error(&failure);
        server = er_mcp_start(0, &actions, app, &failure);
    }
    if (!server) {
        g_propagate_error(error, g_steal_pointer(&failure));
        return FALSE;
    }
    g_object_set_data_full(G_OBJECT(app), "editroom-mcp-server", server, (GDestroyNotify)er_mcp_stop);
    return TRUE;
}

static void mcp_shutdown(GApplication *app, gpointer data)
{
    g_object_set_data(G_OBJECT(app), "editroom-mcp-server", NULL);
    (void)data;
}

static void mcp_endpoint_response(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GdkClipboard) clipboard = data;
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1) {
        const char *endpoint = g_object_get_data(source, "editroom-mcp-endpoint");
        gdk_clipboard_set_text(clipboard, endpoint);
    }
}

static void mcp_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    GtkApplication *app = data;
    Editor *editor = active_editor(app);
    if (!editor || editor->dialog_open)
        return;
    ErMcpServer *server = g_object_get_data(G_OBJECT(app), "editroom-mcp-server");
    if (g_str_equal(g_action_get_name(G_ACTION(action)), "mcp-endpoint")) {
        if (!server)
            return;
        guint port = er_mcp_port(server);
        const char *buttons[] = {"Close", "Copy HTTP Address", NULL};
        g_autofree char *endpoint = g_strdup_printf("http://127.0.0.1:%u/mcp", port);
        g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Editroom MCP");
        g_autofree char *message = g_strdup_printf("%s\n\nStdio: editroom.exe --mcp --mcp-port %u", endpoint, port);
        gtk_alert_dialog_set_detail(dialog, message);
        gtk_alert_dialog_set_buttons(dialog, buttons);
        gtk_alert_dialog_set_cancel_button(dialog, 0);
        g_object_set_data_full(G_OBJECT(dialog), "editroom-mcp-endpoint", g_steal_pointer(&endpoint), g_free);
        GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(editor->window));
        gtk_alert_dialog_choose(dialog, GTK_WINDOW(editor->window), NULL,
                                mcp_endpoint_response, g_object_ref(clipboard));
        return;
    }
    gboolean enabled = server == NULL;
    g_autoptr(GError) error = NULL;
    if (enabled && !start_mcp(app, &error)) {
        show_error(editor, "Could not listen for external agents.", error);
        return;
    }
    g_autofree char *path = NULL;
    g_autoptr(GKeyFile) preferences = load_preferences(&path);
    g_autofree char *directory = g_path_get_dirname(path);
    g_key_file_set_boolean(preferences, "Agents", "Enabled", enabled);
    if (g_mkdir_with_parents(directory, 0700) != 0 ||
        !g_key_file_save_to_file(preferences, path, &error)) {
        if (enabled)
            mcp_shutdown(G_APPLICATION(app), NULL);
        show_error(editor, "Could not save the agent connection setting.", error);
        return;
    }
    if (!enabled)
        mcp_shutdown(G_APPLICATION(app), NULL);
    g_simple_action_set_state(action, g_variant_new_boolean(enabled));
    GAction *endpoint = g_action_map_lookup_action(G_ACTION_MAP(app), "mcp-endpoint");
    g_simple_action_set_enabled(G_SIMPLE_ACTION(endpoint), enabled);
    (void)value;
}

static void install_mcp(GtkApplication *app)
{
    g_autofree char *path = NULL;
    g_autoptr(GKeyFile) preferences = load_preferences(&path);
    gboolean enabled = !g_key_file_has_key(preferences, "Agents", "Enabled", NULL) ||
                        g_key_file_get_boolean(preferences, "Agents", "Enabled", NULL);
    g_autoptr(GError) error = NULL;
    if (enabled && !start_mcp(app, &error)) {
        enabled = FALSE;
        g_warning("Could not start Editroom MCP: %s", error->message);
    }
    const GActionEntry actions[] = {
        {.name = "mcp-enabled", .activate = mcp_action, .state = "false"},
        {.name = "mcp-endpoint", .activate = mcp_action},
    };
    g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), app);
    GAction *toggle = g_action_map_lookup_action(G_ACTION_MAP(app), "mcp-enabled");
    g_simple_action_set_state(G_SIMPLE_ACTION(toggle), g_variant_new_boolean(enabled));
    GAction *endpoint = g_action_map_lookup_action(G_ACTION_MAP(app), "mcp-endpoint");
    g_simple_action_set_enabled(G_SIMPLE_ACTION(endpoint), enabled);
    g_signal_connect(app, "shutdown", G_CALLBACK(mcp_shutdown), NULL);
}

static void load_autosave(GtkApplication *app)
{
    g_autofree char *path = NULL;
    g_autoptr(GKeyFile) preferences = load_preferences(&path);
    g_autoptr(GError) error = NULL;
    gboolean enabled = g_key_file_get_boolean(preferences, "Editing", "Autosave", &error);
    g_object_set_data(G_OBJECT(app), "editroom-autosave", GINT_TO_POINTER(error ? TRUE : enabled));
}

static void set_autosave(Editor *editor, gboolean enabled)
{
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    g_autofree char *path = NULL;
    g_autoptr(GKeyFile) preferences = load_preferences(&path);
    g_autofree char *directory = g_path_get_dirname(path);
    if (g_mkdir_with_parents(directory, 0700) != 0) {
        show_error(editor, "Could not create the preferences directory.", NULL);
        return;
    }
    g_key_file_set_boolean(preferences, "Editing", "Autosave", enabled);
    g_autoptr(GError) error = NULL;
    if (!g_key_file_save_to_file(preferences, path, &error)) {
        show_error(editor, "Could not save the autosave setting.", error);
        return;
    }
    g_object_set_data(G_OBJECT(app), "editroom-autosave", GINT_TO_POINTER(enabled));
    for (GList *window = gtk_application_get_windows(app); window; window = window->next) {
        Editor *other = get_editor(window->data);
        if (!other)
            continue;
        GAction *action = g_action_map_lookup_action(G_ACTION_MAP(other->window), "autosave");
        g_simple_action_set_state(G_SIMPLE_ACTION(action), g_variant_new_boolean(enabled));
        schedule_autosave(other);
    }
}

static void forget_recovery(Editor *editor)
{
    if (editor->autosave_timer) {
        g_source_remove(editor->autosave_timer);
        editor->autosave_timer = 0;
    }
    if (!editor->has_recovery)
        return;
    g_autofree char *directory = config_path("Recovery");
    g_autofree char *path = er_recovery_path(directory, editor->document_id);
    if (g_unlink(path) == 0 || errno == ENOENT)
        editor->has_recovery = FALSE;
    else
        g_warning("Could not remove a superseded recovery copy: %s", g_strerror(errno));
}

static gboolean autosave_due(gpointer data)
{
    Editor *editor = data;
    editor->autosave_timer = 0;
    if (editor->closing || !dirty(editor))
        return G_SOURCE_REMOVE;
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    if (!app)
        return G_SOURCE_REMOVE;
    g_autoptr(GError) error = NULL;
    if (editor->path && autosaves(app) && er_project_save(editor->project, editor->path, &error)) {
        editor->saved_revision = editor->revision;
        editor->export_target_dirty = FALSE;
        forget_recovery(editor);
        update(editor);
        if (!editor->importing && !editor->exporting)
            status(editor, "Project autosaved");
        return G_SOURCE_REMOVE;
    }
    if (error)
        g_warning("Could not autosave the project: %s", error->message);
    gboolean autosave_failed = error != NULL;
    g_clear_error(&error);
    g_autofree char *directory = config_path("Recovery");
    g_autofree char *path = er_recovery_path(directory, editor->document_id);
    if (g_mkdir_with_parents(directory, 0700) != 0) {
        status(editor, "Could not create the recovery directory.");
    } else if (er_project_save_recovery(editor->project, path, editor->path, &error)) {
        editor->has_recovery = TRUE;
        if (autosave_failed)
            status(editor, "Autosave failed. A recovery copy was saved.");
    } else {
        g_warning("Could not save the recovery copy: %s", error->message);
        status(editor, "Could not write a recovery copy.");
    }
    return G_SOURCE_REMOVE;
}

static void schedule_autosave(Editor *editor)
{
    if (!dirty(editor)) {
        forget_recovery(editor);
        return;
    }
    if (editor->autosave_timer)
        g_source_remove(editor->autosave_timer);
    editor->autosave_timer = g_timeout_add(2100, autosave_due, editor);
}

typedef struct {
    GtkApplicationWindow *window;
    Continuation next;
} DialogContext;

static DialogContext *dialog_context(Editor *editor, Continuation next)
{
    DialogContext *ctx = g_new(DialogContext, 1);
    *ctx = (DialogContext){ g_object_ref(editor->window), next };
    return ctx;
}

static void dialog_context_free(DialogContext *ctx)
{
    g_object_unref(ctx->window);
    g_free(ctx);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(DialogContext, dialog_context_free)

static void save_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(DialogContext) ctx = data;
    Editor *editor = get_editor(ctx->window);
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    editor->dialog_open = FALSE;
    update_actions(editor);
    if (file) {
        g_autofree char *path = native_path(file, &error);
        if (path) {
            if (has_extension(path, ".room") || has_extension(path, ".cutplay"))
                save_to(editor, path, ctx->next);
            else
                show_error(editor, "Use a .room or .cutplay extension for this project.", NULL);
            return;
        }
    }
    if (!dialog_cancelled(error))
        show_error(editor, "Could not choose a save location.", error);
}

static void start_save(Editor *editor, gboolean save_as, Continuation next)
{
    if (editor->path && !save_as) {
        save_to(editor, editor->path, next);
        return;
    }
    g_autoptr(GtkFileDialog) dialog = file_dialog("Save project", NULL, NULL);
    if (editor->path) {
        g_autoptr(GFile) file = g_file_new_for_path(editor->path);
        gtk_file_dialog_set_initial_file(dialog, file);
    } else {
        gtk_file_dialog_set_initial_name(dialog, "Untitled.room");
    }
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_file_dialog_save(dialog, GTK_WINDOW(editor->window), NULL, save_done, dialog_context(editor, next));
}

static void unsaved_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(DialogContext) ctx = data;
    Editor *editor = get_editor(ctx->window);
    int button = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL);
    editor->dialog_open = FALSE;
    update_actions(editor);
    if (button == 1)
        continue_action(editor, ctx->next);
    else if (button == 2)
        start_save(editor, FALSE, ctx->next);
}

static void maybe_continue(Editor *editor, Continuation next)
{
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    if (dirty(editor) && editor->path && autosaves(app)) {
        if (editor->autosave_timer)
            g_source_remove(editor->autosave_timer);
        autosave_due(editor);
    }
    if (!dirty(editor)) {
        continue_action(editor, next);
        return;
    }
    const char *buttons[] = { "Cancel", "Discard", "Save", NULL };
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Save changes to the project?");
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_set_default_button(dialog, 2);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(editor->window), NULL, unsaved_done, dialog_context(editor, next));
}

static const double frame_rates[] = { 23.976, 24, 25, 29.97, 30, 50, 59.94, 60, 100, 119.88, 120 };

static double standard_fps(double fps)
{
    double best = 30;
    if (fps > 1)
        for (guint i = 0; i < G_N_ELEMENTS(frame_rates); i++)
            if (fabs(fps - frame_rates[i]) < fabs(fps - best))
                best = frame_rates[i];
    return best;
}

static void set_profile(Editor *editor, int width, int height, double fps)
{
    ErProject *project = editor->project;
    if (width > 8192 || height > 8192 || er_project_duration(project) * fps > G_MAXINT32 - 2) {
        show_error(editor, "The sequence exceeds the supported frame size or duration.", NULL);
        return;
    }
    if (project->settings_locked && project->width == width && project->height == height && project->fps == fps)
        return;
    g_autoptr(ErProject) before = er_project_copy(project);
    project->width = width;
    project->height = height;
    project->fps = fps;
    project->settings_locked = TRUE;
    edited(editor, g_steal_pointer(&before), "Sequence format updated");
}

static const ErAsset *matchable_video(Editor *editor)
{
    const ErClip *clip = selected_clip(editor);
    const ErTrack *track = clip ? er_project_track(editor->project, clip->track_id) : NULL;
    const ErAsset *asset = track && track->kind == ER_VIDEO ? er_project_asset(editor->project, clip->asset_id) :
                           selected_asset(editor);
    return asset && asset->kind == ER_MEDIA_VIDEO && asset->width > 0 && asset->height > 0 ? asset : NULL;
}

static void profile_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    const char *id = g_object_get_data(source, "editroom-profile-source");
    const ErAsset *asset = er_project_asset(editor->project, id);
    int button = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL);
    editor->dialog_open = FALSE;
    update_actions(editor);
    if (button == 1 && asset && !editor->project->clips->len)
        set_profile(editor, MAX(2, asset->width & ~1), MAX(2, asset->height & ~1), standard_fps(asset->fps));
}

static void offer_profile(Editor *editor, const ErAsset *asset)
{
    if (asset->width == editor->project->width && asset->height == editor->project->height &&
        standard_fps(asset->fps) == editor->project->fps)
        return;
    const char *buttons[] = { "Keep project format", "Match source", NULL };
    g_autofree char *description = g_strdup_printf("%s uses %d × %d at %.6g fps.", asset->name,
                                                  asset->width, asset->height, standard_fps(asset->fps));
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Match the first video’s format?");
    gtk_alert_dialog_set_detail(dialog, description);
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_set_default_button(dialog, 1);
    g_object_set_data_full(G_OBJECT(dialog), "editroom-profile-source", g_strdup(asset->id), g_free);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(editor->window), NULL, profile_done, g_object_ref(editor->window));
}

static void free_import(gpointer data)
{
    ImportResult *result = data;
    g_ptr_array_unref(result->assets);
    g_ptr_array_unref(result->folders);
    g_string_free(result->errors, TRUE);
    g_free(result);
}

static void free_import_job(gpointer data)
{
    ImportJob *job = data;
    g_object_unref(job->files);
    er_project_free(job->folder_snapshot);
    g_free(job);
}

static void probe_import_path(ImportResult *result, GHashTable *seen, GFile *file, const char *path)
{
    if (!g_hash_table_add(seen, g_object_ref(file)))
        return;
    g_autoptr(GError) error = NULL;
    ErAsset *asset = er_media_probe(path, &error);
    if (asset)
        g_ptr_array_add(result->assets, asset);
    else if (error)
        g_string_append_printf(result->errors, "%s\n", error->message);
}

static void probe_import(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
    ImportJob *job = data;
    ImportResult *result = g_new(ImportResult, 1);
    result->assets = g_ptr_array_new_with_free_func((GDestroyNotify)er_asset_free);
    result->folders = g_ptr_array_new_with_free_func(g_free);
    result->errors = g_string_new(NULL);
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_file_hash, (GEqualFunc)g_file_equal,
                                                     g_object_unref, NULL);
    if (job->folder_snapshot)
        for (guint i = 0; i < job->folder_snapshot->assets->len; i++) {
            const ErAsset *asset = job->folder_snapshot->assets->pdata[i];
            g_hash_table_add(seen, g_file_new_for_path(asset->path));
        }
    for (guint i = 0; i < g_list_model_get_n_items(job->files); i++) {
        g_autoptr(GFile) file = g_list_model_get_item(job->files, i);
        g_autoptr(GError) error = NULL;
        g_autofree char *path = native_path(file, &error);
        if (path && (job->folder_snapshot || g_file_test(path, G_FILE_TEST_IS_DIR))) {
            g_autoptr(GPtrArray) paths = er_media_folder_files(path, cancellable, &error);
            if (paths && !job->folder_snapshot)
                g_ptr_array_add(result->folders, g_strdup(path));
            for (guint j = 0; paths && j < paths->len; j++) {
                const char *child = paths->pdata[j];
                if (!job->folder_snapshot || !er_project_path_hidden(job->folder_snapshot, child)) {
                    g_autoptr(GFile) candidate = g_file_new_for_path(child);
                    probe_import_path(result, seen, candidate, child);
                }
            }
        } else if (path) {
            probe_import_path(result, seen, file, path);
        }
        if (error)
            g_string_append_printf(result->errors, "%s\n", error->message);
    }
    g_task_return_pointer(task, result, free_import);
    (void)source;
    (void)cancellable;
}

static void import_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = get_editor(source);
    ImportResult *import = g_task_propagate_pointer(G_TASK(result), NULL);
    const ImportJob *job = g_task_get_task_data(G_TASK(result));
    gboolean refreshing = job->folder_snapshot != NULL;
    editor->importing = FALSE;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    gboolean folder_changed = FALSE;
    for (guint i = 0; i < import->folders->len; i++) {
        const char *path = import->folders->pdata[i];
        const ErMediaFolder *previous = er_project_linked_folder(editor->project, path);
        guint hidden_count = editor->project->hidden_media->len;
        g_autoptr(GError) error = NULL;
        const ErMediaFolder *folder = er_project_link_folder(editor->project, path, &error);
        if (folder)
            folder_changed |= folder != previous || hidden_count != editor->project->hidden_media->len;
        else if (error)
            g_string_append_printf(import->errors, "%s\n", error->message);
    }
    const ErAsset *last = NULL, *first_video = NULL;
    for (guint i = 0; i < import->assets->len; i++) {
        const ErAsset *probe = g_ptr_array_index(import->assets, i);
        g_autoptr(GError) error = NULL;
        guint asset_count = editor->project->assets->len;
        const ErAsset *asset = er_project_add_asset(editor->project, probe, &error);
        if (asset) {
            if (!refreshing)
                folder_changed |= er_project_unhide_path(editor->project, probe->path);
            if (editor->project->assets->len > asset_count) {
                last = asset;
                if (!first_video && asset->kind == ER_MEDIA_VIDEO)
                    first_video = asset;
            }
        } else if (error) {
            g_string_append_printf(import->errors, "%s\n", error->message);
        }
    }
    gboolean ask = !refreshing && first_video && !editor->project->settings_locked && !editor->project->clips->len;
    if (last || folder_changed) {
        if (first_video)
            editor->project->settings_locked = TRUE;
        const ErAsset *selected = refreshing || !last ? selected_asset(editor) : last;
        refresh_media(editor, selected ? selected->id : NULL);
        edited(editor, g_steal_pointer(&before), refreshing ? "Linked folders refreshed" : "Media imported");
    } else {
        update_actions(editor);
        status(editor, refreshing ? "No new media in linked folders." : "No new media imported.");
    }
    if (import->errors->len && !ask) {
        g_autoptr(GError) error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, import->errors->str);
        show_error(editor, "Some files could not be imported.", error);
    } else if (ask) {
        if (import->errors->len)
            status(editor, import->errors->str);
        offer_profile(editor, first_video);
    }
    free_import(import);
    (void)data;
}

static void begin_media_scan(Editor *editor, GListModel *files, gboolean refresh)
{
    ImportJob *job = g_new0(ImportJob, 1);
    job->files = files;
    if (refresh)
        job->folder_snapshot = er_project_copy(editor->project);
    editor->importing = TRUE;
    status(editor, refresh ? "Scanning linked folders…" : "Importing media…");
    GTask *task = g_task_new(editor->window, NULL, import_ready, NULL);
    g_task_set_task_data(task, job, free_import_job);
    g_task_run_in_thread(task, probe_import);
    g_object_unref(task);
    update_actions(editor);
}

static void begin_import(Editor *editor, GListModel *files)
{
    begin_media_scan(editor, files, FALSE);
}

static void refresh_folders(Editor *editor)
{
    GListStore *folders = g_list_store_new(G_TYPE_FILE);
    for (guint i = 0; i < editor->project->folders->len; i++) {
        const ErMediaFolder *folder = editor->project->folders->pdata[i];
        if (!g_path_is_absolute(folder->path))
            continue;
        g_autoptr(GFile) file = g_file_new_for_path(folder->path);
        g_list_store_append(folders, file);
    }
    begin_media_scan(editor, G_LIST_MODEL(folders), TRUE);
}

static void import_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    g_autoptr(GError) error = NULL;
    GListModel *files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), result, &error);
    editor->dialog_open = FALSE;
    if (files) {
        begin_import(editor, files);
        return;
    } else if (!dialog_cancelled(error)) {
        show_error(editor, "Could not choose media.", error);
    }
    update_actions(editor);
}

static void import_folder_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, &error);
    editor->dialog_open = FALSE;
    if (folder) {
        GListStore *files = g_list_store_new(G_TYPE_FILE);
        g_list_store_append(files, folder);
        begin_import(editor, G_LIST_MODEL(files));
        return;
    }
    if (!dialog_cancelled(error))
        show_error(editor, "Could not choose a media folder.", error);
    update_actions(editor);
}

typedef struct {
    char *id, *path;
} RelinkJob;

static void relink_job_free(gpointer data)
{
    RelinkJob *job = data;
    g_free(job->id);
    g_free(job->path);
    g_free(job);
}

static void probe_relink(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
    RelinkJob *job = data;
    GError *error = NULL;
    ErAsset *asset = er_media_probe(job->path, &error);
    if (asset)
        g_task_return_pointer(task, asset, (GDestroyNotify)er_asset_free);
    else if (error)
        g_task_return_error(task, error);
    else
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not read the replacement file.");
    (void)source;
    (void)cancellable;
}

static void relink_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = get_editor(source);
    RelinkJob *job = g_task_get_task_data(G_TASK(result));
    g_autoptr(GError) error = NULL;
    g_autoptr(ErAsset) replacement = g_task_propagate_pointer(G_TASK(result), &error);
    editor->importing = FALSE;
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    if (replacement && er_project_relink_asset(editor->project, job->id, replacement, &error)) {
        refresh_media(editor, job->id);
        edited(editor, g_steal_pointer(&before), "Media relinked");
    } else {
        status(editor, "Media could not be relinked");
        show_error(editor, "Could not relink media.", error);
        update_actions(editor);
    }
    (void)data;
}

static void relink_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    g_autofree char *path = file ? native_path(file, &error) : NULL;
    editor->dialog_open = FALSE;
    if (path) {
        RelinkJob *job = g_new(RelinkJob, 1);
        job->id = g_strdup(g_object_get_data(source, "editroom-relink-id"));
        job->path = g_steal_pointer(&path);
        editor->importing = TRUE;
        status(editor, "Checking replacement media…");
        GTask *task = g_task_new(window, NULL, relink_ready, NULL);
        g_task_set_task_data(task, job, relink_job_free);
        g_task_run_in_thread(task, probe_relink);
        g_object_unref(task);
    } else if (!dialog_cancelled(error)) {
        show_error(editor, "Could not choose replacement media.", error);
    }
    update_actions(editor);
}

static void open_relink(Editor *editor)
{
    const ErAsset *asset = selected_asset(editor);
    if (!asset)
        return;
    g_autofree char *title = g_strdup_printf("Relink %s", asset->name);
    g_autoptr(GtkFileDialog) dialog = file_dialog(title, NULL, NULL);
    g_object_set_data_full(G_OBJECT(dialog), "editroom-relink-id", g_strdup(asset->id), g_free);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_file_dialog_open(dialog, GTK_WINDOW(editor->window), NULL, relink_chosen, g_object_ref(editor->window));
}

static void remove_media(Editor *editor, const char *id)
{
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    if (er_project_remove_asset(editor->project, id, &error)) {
        refresh_media(editor, NULL);
        edited(editor, g_steal_pointer(&before), "Media removed from project");
    } else {
        show_error(editor, "Could not remove media.", error);
    }
}

static void remove_media_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    int button = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL);
    editor->dialog_open = FALSE;
    update_actions(editor);
    if (button == 1)
        remove_media(editor, g_object_get_data(source, "editroom-remove-asset"));
}

static void confirm_remove_media(Editor *editor)
{
    const ErAsset *asset = selected_asset(editor);
    if (!asset)
        return;
    guint count = er_project_asset_clip_count(editor->project, asset->id);
    if (!count) {
        remove_media(editor, asset->id);
        return;
    }
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Remove %s from the project?", asset->name);
    const char *format = count == 1 ? "This removes %u clip from the timeline. The source file stays on disk." :
                                     "This removes %u clips from the timeline. The source file stays on disk.";
    g_autofree char *detail = g_strdup_printf(format, count);
    const char *buttons[] = { "Cancel", "Remove", NULL };
    gtk_alert_dialog_set_detail(dialog, detail);
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_default_button(dialog, 0);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    g_object_set_data_full(G_OBJECT(dialog), "editroom-remove-asset", g_strdup(asset->id), g_free);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(editor->window), NULL, remove_media_done, g_object_ref(editor->window));
}

static void reveal_media(Editor *editor)
{
    const ErAsset *asset = er_project_asset_for_clip(editor->project, editor->selection);
    if (!asset)
        return;
    gtk_editable_set_text(GTK_EDITABLE(editor->media_search), "");
    g_clear_pointer(&editor->media_filter, g_free);
    GtkListBox *list = GTK_LIST_BOX(editor->media_list);
    gtk_list_box_invalidate_filter(list);
    for (GtkWidget *row = gtk_widget_get_first_child(editor->media_list); row; row = gtk_widget_get_next_sibling(row)) {
        const char *id = g_object_get_data(G_OBJECT(row), "editroom-asset");
        if (g_strcmp0(id, asset->id) != 0)
            continue;
        gtk_list_box_select_row(list, GTK_LIST_BOX_ROW(row));
        gtk_widget_grab_focus(row);
        return;
    }
}

static void export_job_free(gpointer data)
{
    ExportJob *job = data;
    er_project_free(job->project);
    g_free(job->path);
    g_free(job);
}

static void encode_export(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
    ExportJob *job = data;
    GError *error = NULL;
    if (er_media_export_with_options(job->project, job->path, &job->options, cancellable, &error))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, error ? error : g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "The encoder stopped."));
    (void)source;
}

static void export_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = get_editor(source);
    ExportJob *job = g_task_get_task_data(G_TASK(result));
    g_autoptr(GError) error = NULL;
    editor->exporting = FALSE;
    g_clear_object(&editor->export_cancel);
    update_actions(editor);
    if (g_task_propagate_boolean(G_TASK(result), &error)) {
        g_autofree char *name = g_path_get_basename(job->path);
        g_autofree char *message = g_strdup_printf("Exported %s", name);
        status(editor, message);
    } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        status(editor, "Export canceled");
    } else {
        status(editor, "Export failed");
        show_error(editor, "Could not export the timeline.", error);
    }
    (void)data;
}

static const char *export_extension(ErExportFormat format)
{
    switch (format) {
    case ER_EXPORT_WAV: return ".wav";
    case ER_EXPORT_FCPXML: return ".fcpxml";
    default: return ".mp4";
    }
}

static char *export_basename(const char *path)
{
    char *basename = g_path_get_basename(path);
    char *dot = strrchr(basename, '.');
    if (dot && dot != basename)
        *dot = '\0';
    return basename;
}

static void remember_export_target(Editor *editor, const char *path)
{
    g_autofree char *name = export_basename(path);
    g_autofree char *directory = g_path_get_dirname(path);
    ErProject *project = editor->project;
    if (!g_strcmp0(project->export_name, name) && !g_strcmp0(project->export_dir, directory))
        return;
    g_free(project->export_name);
    g_free(project->export_dir);
    project->export_name = g_steal_pointer(&name);
    project->export_dir = g_steal_pointer(&directory);
    editor->export_target_dirty = TRUE;
    update(editor);
    schedule_autosave(editor);
}

static void export_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GObject) window = data;
    Editor *editor = get_editor(window);
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    editor->dialog_open = FALSE;
    g_autofree char *path = file ? native_path(file, &error) : NULL;
    const ErExportOptions *options = g_object_get_data(source, "editroom-export-options");
    ErExportFormat format = options->format;
    const char *extension = export_extension(format);
    if (path && !has_extension(path, extension)) {
        g_autofree char *message = g_strdup_printf("Use the %s extension.", extension);
        show_error(editor, message, NULL);
    } else if (path) {
        remember_export_target(editor, path);
        ExportJob *job = g_new(ExportJob, 1);
        job->path = g_steal_pointer(&path);
        job->project = g_object_steal_data(source, "editroom-export-project");
        job->options = *options;
        editor->exporting = TRUE;
        editor->export_cancel = g_cancellable_new();
        status(editor, "Exporting timeline…");
        GTask *task = g_task_new(window, editor->export_cancel, export_ready, NULL);
        g_task_set_check_cancellable(task, FALSE);
        g_task_set_task_data(task, job, export_job_free);
        g_task_run_in_thread(task, encode_export);
        g_object_unref(task);
    } else if (!dialog_cancelled(error)) {
        show_error(editor, "Could not choose an export location.", error);
    }
    update_actions(editor);
}

static void choose_export_file(Editor *editor, ErExportOptions options, gboolean is_range)
{
    double start, end;
    g_autoptr(ErProject) snapshot = NULL;
    if (is_range && er_project_range(editor->project, &start, &end))
        snapshot = er_project_crop(editor->project, start, end);
    else if (!is_range)
        snapshot = er_project_copy(editor->project);
    if (!snapshot || !snapshot->clips->len) {
        show_error(editor, "The selected export contains no clips.", NULL);
        return;
    }
    const char *title = "Export H.264 MP4", *filter = "MPEG-4 video", *pattern = "*.[mM][pP]4";
    switch (options.format) {
    case ER_EXPORT_HEVC: title = "Export HEVC MP4"; break;
    case ER_EXPORT_WAV: title = "Export WAV"; filter = "WAV audio"; pattern = "*.[wW][aA][vV]"; break;
    case ER_EXPORT_FCPXML:
        title = "Export FCPXML"; filter = "Final Cut Pro XML"; pattern = "*.[fF][cC][pP][xX][mM][lL]";
        break;
    case ER_EXPORT_H264: break;
    }
    const char *patterns[] = { pattern, NULL };
    g_autoptr(GtkFileDialog) dialog = file_dialog(title, filter, patterns);
    g_object_set_data_full(G_OBJECT(dialog), "editroom-export-project", g_steal_pointer(&snapshot),
                           (GDestroyNotify)er_project_free);
    g_object_set_data_full(G_OBJECT(dialog), "editroom-export-options", g_memdup2(&options, sizeof options), g_free);
    const char *remembered = editor->project->export_name;
    gboolean valid_name = remembered && *remembered && !strpbrk(remembered, "/\\:*?\"<>|");
    g_autofree char *basename = editor->path ? export_basename(editor->path) : g_strdup("Untitled");
    g_autofree char *filename = g_strconcat(valid_name ? remembered : basename,
                                            is_range && !valid_name ? "-range" : "",
                                            export_extension(options.format), NULL);
    gtk_file_dialog_set_initial_name(dialog, filename);
    const char *directory = editor->project->export_dir;
    g_autofree char *project_dir = editor->path ? g_path_get_dirname(editor->path) : NULL;
    if (!directory || !g_path_is_absolute(directory) || !g_file_test(directory, G_FILE_TEST_IS_DIR))
        directory = project_dir ? project_dir : g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
    if (directory && g_file_test(directory, G_FILE_TEST_IS_DIR)) {
        g_autoptr(GFile) folder = g_file_new_for_path(directory);
        gtk_file_dialog_set_initial_folder(dialog, folder);
    }
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_file_dialog_save(dialog, GTK_WINDOW(editor->window), NULL, export_chosen, g_object_ref(editor->window));
}

typedef struct {
    Editor *editor;
    GtkWindow *window;
    GtkDropDown *format, *quality, *shape, *resolution;
    GtkCheckButton *range, *audio;
    GtkScale *horizontal, *vertical;
    GtkWidget *picture_fields, *reframe_fields, *size_readout, *next;
    GtkPicture *still;
    GtkDrawingArea *guide;
    guint64 still_request;
    double drag_x, drag_y;
} ExportForm;

static ErExportOptions export_form_options(ExportForm *form)
{
    static const int resolutions[] = {0, 2160, 1440, 1080, 720};
    ErExportShape shape = gtk_drop_down_get_selected(form->shape);
    int height = resolutions[gtk_drop_down_get_selected(form->resolution)];
    const ErProject *project = form->editor->project;
    if (height && shape == ER_EXPORT_SEQUENCE && project->height > project->width)
        height = (int)lround((double)height * project->height / project->width);
    return (ErExportOptions){
        .format = gtk_drop_down_get_selected(form->format),
        .quality = gtk_drop_down_get_selected(form->quality),
        .include_audio = gtk_check_button_get_active(form->audio),
        .shape = shape, .height = height, .has_reframe = TRUE,
        .center_x = gtk_range_get_value(GTK_RANGE(form->horizontal)) / 100.0,
        .center_y = gtk_range_get_value(GTK_RANGE(form->vertical)) / 100.0,
    };
}

static gboolean export_form_layout(ExportForm *form, ErExportLayout *layout, GError **error)
{
    ErExportOptions options = export_form_options(form);
    return er_media_export_layout(form->editor->project, &options, layout, error);
}

static void export_form_update(ExportForm *form)
{
    ErExportFormat kind = gtk_drop_down_get_selected(form->format);
    gboolean video = kind == ER_EXPORT_H264 || kind == ER_EXPORT_HEVC;
    gtk_widget_set_visible(form->picture_fields, video);
    gtk_widget_set_visible(GTK_WIDGET(form->audio), video);
    ErExportLayout layout = {0};
    g_autoptr(GError) error = NULL;
    gboolean valid = !video || export_form_layout(form, &layout, &error);
    gtk_widget_set_sensitive(form->next, valid);
    if (video) {
        gboolean can_move_x = valid && layout.width < layout.canvas_width;
        gboolean can_move_y = valid && layout.height < layout.canvas_height;
        gtk_widget_set_visible(form->reframe_fields, can_move_x || can_move_y);
        gtk_widget_set_sensitive(GTK_WIDGET(form->horizontal), can_move_x);
        gtk_widget_set_sensitive(GTK_WIDGET(form->vertical), can_move_y);
        g_autofree char *dimensions = valid ? g_strdup_printf("%d × %d", layout.width, layout.height) : NULL;
        gtk_label_set_text(GTK_LABEL(form->size_readout), valid ? dimensions : error->message);
        gtk_widget_queue_draw(GTK_WIDGET(form->guide));
    }
}

static void export_form_option_changed(GObject *object, GParamSpec *property, gpointer data)
{
    ExportForm *form = data;
    if (object == G_OBJECT(form->shape)) {
        gtk_range_set_value(GTK_RANGE(form->horizontal), 50);
        gtk_range_set_value(GTK_RANGE(form->vertical), 50);
    }
    export_form_update(form);
    (void)property;
}

static void export_form_position_changed(GtkRange *range, gpointer data)
{
    gtk_widget_queue_draw(GTK_WIDGET(((ExportForm *)data)->guide));
    (void)range;
}

static graphene_rect_t export_guide_picture(ExportForm *form, int width, int height)
{
    GdkPaintable *paintable = gtk_picture_get_paintable(form->still);
    double aspect = paintable ? gdk_paintable_get_intrinsic_aspect_ratio(paintable) : 0;
    if (!(aspect > 0))
        aspect = (double)form->editor->project->width / form->editor->project->height;
    double w = MIN(width, height * aspect);
    double h = MIN(height, width / aspect);
    return GRAPHENE_RECT_INIT((width - w) / 2, (height - h) / 2, w, h);
}

static void draw_export_guide(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data)
{
    ExportForm *form = data;
    ErExportLayout layout;
    if (!export_form_layout(form, &layout, NULL) ||
        (layout.canvas_width == layout.width && layout.canvas_height == layout.height))
        return;
    graphene_rect_t picture = export_guide_picture(form, width, height);
    double sx = (double)picture.size.width / layout.canvas_width;
    double sy = (double)picture.size.height / layout.canvas_height;
    double x = picture.origin.x + layout.x * sx, y = picture.origin.y + layout.y * sy;
    double w = layout.width * sx, h = layout.height * sy;
    cairo_rectangle(cr, picture.origin.x, picture.origin.y, picture.size.width, picture.size.height);
    cairo_rectangle(cr, x, y, w, h);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.63);
    cairo_fill(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    (void)area;
}

static void export_guide_begin(GtkGestureDrag *gesture, double x, double y, gpointer data)
{
    ExportForm *form = data;
    ErExportLayout layout;
    if (!export_form_layout(form, &layout, NULL))
        return;
    form->drag_x = 100 * (layout.x + layout.width / 2.0) / layout.canvas_width;
    form->drag_y = 100 * (layout.y + layout.height / 2.0) / layout.canvas_height;
    (void)gesture;
    (void)x;
    (void)y;
}

static void export_guide_drag(GtkGestureDrag *gesture, double x, double y, gpointer data)
{
    ExportForm *form = data;
    GtkWidget *widget = GTK_WIDGET(form->guide);
    graphene_rect_t picture = export_guide_picture(form, gtk_widget_get_width(widget),
                                                    gtk_widget_get_height(widget));
    ErExportLayout layout;
    if (!export_form_layout(form, &layout, NULL) || picture.size.width <= 0 || picture.size.height <= 0)
        return;
    double min_x = 50.0 * layout.width / layout.canvas_width;
    double min_y = 50.0 * layout.height / layout.canvas_height;
    gtk_range_set_value(GTK_RANGE(form->horizontal),
                        CLAMP(form->drag_x + 100 * x / picture.size.width, min_x, 100 - min_x));
    gtk_range_set_value(GTK_RANGE(form->vertical),
                        CLAMP(form->drag_y + 100 * y / picture.size.height, min_y, 100 - min_y));
    (void)gesture;
}

static void export_still_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    ExportForm *form = g_object_get_data(source, "editroom-export-form");
    PreviewJob *job = g_task_get_task_data(G_TASK(result));
    if (!g_task_propagate_boolean(G_TASK(result), NULL) || !gtk_widget_get_visible(GTK_WIDGET(source)) ||
        job->request != form->still_request)
        return;
    GdkTexture *texture = gdk_memory_texture_new(job->width, job->height, GDK_MEMORY_R8G8B8A8,
                                                 job->pixels, (gsize)job->width * 4);
    gtk_picture_set_paintable(form->still, GDK_PAINTABLE(texture));
    g_object_unref(texture);
    gtk_widget_queue_draw(GTK_WIDGET(form->guide));
    (void)data;
}

static void export_form_still(GtkCheckButton *range, gpointer data)
{
    ExportForm *form = data;
    const ErProject *project = form->editor->project;
    double time = form->editor->time, start, end;
    if (gtk_check_button_get_active(range) && er_project_range(project, &start, &end) &&
        (time < start || time >= end))
        time = start;
    PreviewJob *job = g_new0(PreviewJob, 1);
    job->project = er_project_copy(project);
    job->time = time;
    job->request = ++form->still_request;
    GTask *task = g_task_new(form->window, NULL, export_still_ready, NULL);
    g_task_set_task_data(task, job, preview_job_free);
    g_task_run_in_thread(task, decode_preview);
    g_object_unref(task);
}

static gboolean export_form_close(GtkWindow *window, gpointer data)
{
    ExportForm *form = data;
    form->editor->dialog_open = FALSE;
    update_actions(form->editor);
    (void)window;
    return FALSE;
}

static void export_form_next(GtkButton *button, gpointer data)
{
    ExportForm *form = data;
    Editor *editor = form->editor;
    ErExportOptions options = export_form_options(form);
    gboolean range = gtk_check_button_get_active(form->range);
    editor->dialog_open = FALSE;
    gtk_window_destroy(form->window);
    update_actions(editor);
    choose_export_file(editor, options, range);
    (void)button;
}

static void export_picture_fields(ExportForm *form, GtkGrid *grid)
{
    const char *qualities[] = {"High Quality", "Web", NULL};
    const char *shapes[] = {"Sequence Shape", "Vertical 9:16", "Square 1:1", "Portrait 4:5", NULL};
    const char *resolutions[] = {"Source", "4K", "1440p", "1080p", "720p", NULL};
    form->quality = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(qualities));
    form->shape = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(shapes));
    form->resolution = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(resolutions));
    add_field(grid, 0, "_Quality", GTK_WIDGET(form->quality));
    add_field(grid, 1, "_Shape", GTK_WIDGET(form->shape));
    add_field(grid, 2, "_Resolution", GTK_WIDGET(form->resolution));
    form->size_readout = gtk_label_new(NULL);
    gtk_label_set_wrap(GTK_LABEL(form->size_readout), TRUE);
    gtk_label_set_xalign(GTK_LABEL(form->size_readout), 0);
    gtk_grid_attach(grid, form->size_readout, 1, 3, 1, 1);

    GtkWidget *overlay = gtk_overlay_new();
    form->still = GTK_PICTURE(gtk_picture_new());
    gtk_picture_set_content_fit(form->still, GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_paintable(form->still, gtk_picture_get_paintable(GTK_PICTURE(form->editor->picture)));
    gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(form->still));
    gtk_widget_set_size_request(overlay, 320, 188);
    form->guide = GTK_DRAWING_AREA(gtk_drawing_area_new());
    gtk_drawing_area_set_draw_func(form->guide, draw_export_guide, form, NULL);
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(export_guide_begin), form);
    g_signal_connect(drag, "drag-update", G_CALLBACK(export_guide_drag), form);
    gtk_widget_add_controller(GTK_WIDGET(form->guide), GTK_EVENT_CONTROLLER(drag));
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), GTK_WIDGET(form->guide));
    gtk_grid_attach(grid, overlay, 0, 4, 2, 1);

    GtkGrid *position = GTK_GRID(gtk_grid_new());
    gtk_grid_set_column_spacing(position, 12);
    form->reframe_fields = GTK_WIDGET(position);
    form->horizontal = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1));
    form->vertical = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1));
    add_field(position, 0, "Crop _X", GTK_WIDGET(form->horizontal));
    add_field(position, 1, "Crop _Y", GTK_WIDGET(form->vertical));
    gtk_range_set_value(GTK_RANGE(form->horizontal), 50);
    gtk_range_set_value(GTK_RANGE(form->vertical), 50);
    gtk_grid_attach(grid, form->reframe_fields, 0, 5, 2, 1);
    g_signal_connect(form->horizontal, "value-changed", G_CALLBACK(export_form_position_changed), form);
    g_signal_connect(form->vertical, "value-changed", G_CALLBACK(export_form_position_changed), form);
}

static void open_export_form(Editor *editor, gboolean range)
{
    ExportForm *form = g_new0(ExportForm, 1);
    form->editor = editor;
    form->window = GTK_WINDOW(gtk_window_new());
    g_object_set_data_full(G_OBJECT(form->window), "editroom-export-form", form, g_free);
    g_signal_connect(form->window, "close-request", G_CALLBACK(export_form_close), form);
    gtk_window_set_title(form->window, "Export Timeline");
    gtk_window_set_modal(form->window, TRUE);
    gtk_window_set_transient_for(form->window, GTK_WINDOW(editor->window));
    gtk_window_set_destroy_with_parent(form->window, TRUE);
    gtk_window_set_default_size(form->window, 420, -1);

    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    GtkWidget *body = GTK_WIDGET(grid);
    gtk_grid_set_row_spacing(grid, 10);
    gtk_grid_set_column_spacing(grid, 12);
    gtk_widget_set_margin_start(body, 16);
    gtk_widget_set_margin_end(body, 16);
    gtk_widget_set_margin_top(body, 16);
    gtk_widget_set_margin_bottom(body, 16);
    gtk_window_set_child(form->window, body);
    const char *formats[] = { "H.264 MP4", "HEVC MP4", "WAV Audio", "FCPXML", NULL };
    form->format = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(formats));
    add_field(grid, 0, "_Format", GTK_WIDGET(form->format));
    GtkGrid *fields = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(fields, 8);
    gtk_grid_set_column_spacing(fields, 12);
    form->picture_fields = GTK_WIDGET(fields);
    export_picture_fields(form, fields);
    gtk_grid_attach(grid, form->picture_fields, 0, 1, 2, 1);
    form->audio = GTK_CHECK_BUTTON(gtk_check_button_new_with_label("Include audio"));
    form->range = GTK_CHECK_BUTTON(gtk_check_button_new_with_label("In/out range only"));
    gtk_check_button_set_active(form->audio, TRUE);
    gtk_check_button_set_active(form->range, range);
    double start, end;
    gtk_widget_set_sensitive(GTK_WIDGET(form->range), er_project_range(editor->project, &start, &end)
                             && start < er_project_duration(editor->project));
    gtk_grid_attach(grid, GTK_WIDGET(form->audio), 0, 2, 2, 1);
    gtk_grid_attach(grid, GTK_WIDGET(form->range), 0, 3, 2, 1);
    form->next = gtk_button_new_with_label("Choose Location…");
    gtk_widget_set_halign(form->next, GTK_ALIGN_END);
    gtk_widget_add_css_class(form->next, "suggested-action");
    gtk_grid_attach(grid, form->next, 0, 4, 2, 1);
    g_signal_connect(form->format, "notify::selected", G_CALLBACK(export_form_option_changed), form);
    g_signal_connect(form->shape, "notify::selected", G_CALLBACK(export_form_option_changed), form);
    g_signal_connect(form->resolution, "notify::selected", G_CALLBACK(export_form_option_changed), form);
    g_signal_connect(form->range, "toggled", G_CALLBACK(export_form_still), form);
    g_signal_connect(form->next, "clicked", G_CALLBACK(export_form_next), form);
    gtk_window_set_default_widget(form->window, form->next);
    stop_playback(editor);
    editor->dialog_open = TRUE;
    update_actions(editor);
    export_form_update(form);
    gtk_window_present(form->window);
    export_form_still(form->range, form);
}

typedef struct {
    Editor *editor;
    GtkWindow *window;
    GtkSpinButton *width, *height;
    GtkDropDown *fps;
} SequenceForm;

static const struct { const char *name; int width, height; } sequence_sizes[] = {
    { "4K", 3840, 2160 }, { "1440p", 2560, 1440 }, { "1080p", 1920, 1080 }, { "720p", 1280, 720 },
    { "Vertical", 1080, 1920 }, { "Vertical 4K", 2160, 3840 }, { "Square", 1080, 1080 },
};

static void sequence_preset(GObject *object, GParamSpec *property, gpointer data)
{
    SequenceForm *form = data;
    guint preset = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
    if (preset > 0 && preset <= G_N_ELEMENTS(sequence_sizes)) {
        gtk_spin_button_set_value(form->width, sequence_sizes[preset - 1].width);
        gtk_spin_button_set_value(form->height, sequence_sizes[preset - 1].height);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(object), 0);
    }
    (void)property;
}

static gboolean sequence_form_close(GtkWindow *window, gpointer data)
{
    SequenceForm *form = data;
    form->editor->dialog_open = FALSE;
    update_actions(form->editor);
    (void)window;
    return FALSE;
}

static void sequence_apply(GtkButton *button, gpointer data)
{
    SequenceForm *form = data;
    Editor *editor = form->editor;
    gtk_spin_button_update(form->width);
    gtk_spin_button_update(form->height);
    int width = gtk_spin_button_get_value_as_int(form->width) & ~1;
    int height = gtk_spin_button_get_value_as_int(form->height) & ~1;
    guint index = gtk_drop_down_get_selected(form->fps);
    double fps = index < G_N_ELEMENTS(frame_rates) ? frame_rates[index] : editor->project->fps;
    gtk_window_close(form->window);
    set_profile(editor, width, height, fps);
    (void)button;
}

static void add_field(GtkGrid *grid, int row, const char *caption, GtkWidget *field)
{
    GtkWidget *label = gtk_label_new_with_mnemonic(caption);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), field);
    gtk_widget_set_hexpand(field, TRUE);
    gtk_grid_attach(grid, label, 0, row, 1, 1);
    gtk_grid_attach(grid, field, 1, row, 1, 1);
}

typedef struct {
    Editor *editor;
    GtkWindow *window;
    char *clip_id;
    GtkTextBuffer *text;
    GtkFontDialogButton *font;
    GtkColorDialogButton *color, *outline_color, *shadow_color;
    GtkSpinButton *size, *x, *y, *outline_width, *opacity, *blur, *distance;
    GtkCheckButton *bold, *outline, *shadow;
} GeneratedForm;

static void generated_form_free(gpointer data)
{
    GeneratedForm *form = data;
    g_free(form->clip_id);
    g_free(form);
}

static gboolean generated_form_close(GtkWindow *window, gpointer data)
{
    GeneratedForm *form = data;
    form->editor->dialog_open = FALSE;
    update_actions(form->editor);
    (void)window;
    return FALSE;
}

static GtkColorDialogButton *color_field(GtkGrid *grid, int row, const char *caption, ErColor color)
{
    GtkColorDialog *chooser = gtk_color_dialog_new();
    gtk_color_dialog_set_with_alpha(chooser, TRUE);
    GtkColorDialogButton *field = GTK_COLOR_DIALOG_BUTTON(gtk_color_dialog_button_new(chooser));
    GdkRGBA value = { color.r, color.g, color.b, color.a };
    gtk_color_dialog_button_set_rgba(field, &value);
    add_field(grid, row, caption, GTK_WIDGET(field));
    return field;
}

static ErColor read_color(GtkColorDialogButton *field, ErColor original)
{
    const GdkRGBA *color = gtk_color_dialog_button_get_rgba(field);
    if (fabs(color->red - original.r) < 1e-6 && fabs(color->green - original.g) < 1e-6 &&
        fabs(color->blue - original.b) < 1e-6 && fabs(color->alpha - original.a) < 1e-6)
        return original;
    return (ErColor){ color->red, color->green, color->blue, color->alpha };
}

static GtkSpinButton *number_field(GtkGrid *grid, int row, const char *caption,
                                   double min, double max, double value)
{
    GtkSpinButton *field = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(MIN(min, value), MAX(max, value), 1));
    gtk_spin_button_set_digits(field, 2);
    gtk_spin_button_set_numeric(field, TRUE);
    gtk_spin_button_set_update_policy(field, GTK_UPDATE_IF_VALID);
    gtk_spin_button_set_value(field, value);
    add_field(grid, row, caption, GTK_WIDGET(field));
    return field;
}

static double read_number(GtkSpinButton *field, double original)
{
    gtk_spin_button_update(field);
    double value = gtk_spin_button_get_value(field);
    return fabs(value - original) <= 0.005 ? original : value;
}

static double read_percent(GtkSpinButton *field, double original)
{
    double percent = original * 100;
    double value = read_number(field, percent);
    return value == percent ? original : value / 100;
}

static void generated_style_apply(GtkButton *button, gpointer data)
{
    GeneratedForm *form = data;
    Editor *editor = form->editor;
    const ErClip *clip = er_project_clip(editor->project, form->clip_id);
    if (!clip)
        return;

    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    gboolean changed;
    if (clip->kind == ER_CLIP_TEXT) {
        ErTextStyle style = clip->text;
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(form->text, &start, &end);
        g_autofree char *title = gtk_text_buffer_get_text(form->text, &start, &end, FALSE);
        style.string = title;
        const PangoFontDescription *font = gtk_font_dialog_button_get_font_desc(form->font);
        const char *family = font ? pango_font_description_get_family(font) : NULL;
        if (family)
            style.font_name = (char *)family;
        style.bold = gtk_check_button_get_active(form->bold);
        style.size = read_number(form->size, style.size);
        style.x = read_percent(form->x, style.x);
        style.y = read_percent(form->y, style.y);
        style.color = read_color(form->color, style.color);
        style.outline.on = gtk_check_button_get_active(form->outline);
        style.outline.present |= style.outline.on;
        style.outline.color = read_color(form->outline_color, style.outline.color);
        style.outline.width = read_number(form->outline_width, style.outline.width);
        style.shadow.on = gtk_check_button_get_active(form->shadow);
        style.shadow.present |= style.shadow.on;
        style.shadow.color = read_color(form->shadow_color, style.shadow.color);
        style.shadow.opacity = read_percent(form->opacity, style.shadow.opacity);
        style.shadow.blur = read_number(form->blur, style.shadow.blur);
        style.shadow.distance = read_number(form->distance, style.shadow.distance);
        changed = er_project_set_text_style(editor->project, form->clip_id, &style, &error);
    } else {
        ErColor color = read_color(form->color, clip->color);
        changed = er_project_set_solid_color(editor->project, form->clip_id, &color, &error);
    }
    if (error) {
        g_autoptr(GtkAlertDialog) alert = gtk_alert_dialog_new("Could not apply the clip style.");
        gtk_alert_dialog_set_detail(alert, error->message);
        gtk_alert_dialog_show(alert, form->window);
        return;
    }
    gtk_window_close(form->window);
    if (changed)
        edited(editor, g_steal_pointer(&before), "Clip style updated");
    (void)button;
}

static void title_style_fields(GeneratedForm *form, GtkGrid *grid, const ErTextStyle *style)
{
    GtkWidget *input = gtk_text_view_new();
    form->text = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input));
    gtk_text_buffer_set_text(form->text, style->string, -1);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(input), GTK_WRAP_WORD_CHAR);
    GtkWidget *text_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(text_scroll), 72);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(text_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(text_scroll), input);
    add_field(grid, 0, "_Text", text_scroll);

    form->font = GTK_FONT_DIALOG_BUTTON(gtk_font_dialog_button_new(gtk_font_dialog_new()));
    gtk_font_dialog_button_set_level(form->font, GTK_FONT_LEVEL_FAMILY);
    g_autoptr(PangoFontDescription) description = pango_font_description_new();
    pango_font_description_set_family(description, style->font_name);
    gtk_font_dialog_button_set_font_desc(form->font, description);
    add_field(grid, 1, "_Font", GTK_WIDGET(form->font));
    form->bold = GTK_CHECK_BUTTON(gtk_check_button_new_with_mnemonic("_Bold"));
    gtk_check_button_set_active(form->bold, style->bold);
    gtk_grid_attach(grid, GTK_WIDGET(form->bold), 1, 2, 1, 1);
    form->size = number_field(grid, 3, "_Size", 12, 600, style->size);
    form->color = color_field(grid, 4, "_Text Color", style->color);
    form->x = number_field(grid, 5, "_Horizontal (%)", 0, 100, style->x * 100);
    form->y = number_field(grid, 6, "_Vertical (%)", 0, 100, style->y * 100);
    form->outline = GTK_CHECK_BUTTON(gtk_check_button_new_with_mnemonic("Show _Outline"));
    gtk_check_button_set_active(form->outline, style->outline.present && style->outline.on);
    gtk_grid_attach(grid, GTK_WIDGET(form->outline), 0, 7, 2, 1);
    form->outline_color = color_field(grid, 8, "Outline C_olor", style->outline.color);
    form->outline_width = number_field(grid, 9, "Outline _Width", 1, 40, style->outline.width);
    form->shadow = GTK_CHECK_BUTTON(gtk_check_button_new_with_mnemonic("Show S_hadow"));
    gtk_check_button_set_active(form->shadow, style->shadow.present && style->shadow.on);
    gtk_grid_attach(grid, GTK_WIDGET(form->shadow), 0, 10, 2, 1);
    form->shadow_color = color_field(grid, 11, "Shadow Co_lor", style->shadow.color);
    form->opacity = number_field(grid, 12, "_Opacity (%)", 0, 100, style->shadow.opacity * 100);
    form->blur = number_field(grid, 13, "Bl_ur", 0, 60, style->shadow.blur);
    form->distance = number_field(grid, 14, "_Distance", 0, 60, style->shadow.distance);
}

static void open_generated_style(Editor *editor)
{
    const ErClip *clip = selected_clip(editor);
    if (!clip || clip->kind == ER_CLIP_MEDIA)
        return;
    GeneratedForm *form = g_new0(GeneratedForm, 1);
    form->editor = editor;
    form->clip_id = g_strdup(clip->id);
    form->window = GTK_WINDOW(gtk_window_new());
    g_object_set_data_full(G_OBJECT(form->window), "editroom-generated-form", form, generated_form_free);
    g_signal_connect(form->window, "close-request", G_CALLBACK(generated_form_close), form);
    gboolean title = clip->kind == ER_CLIP_TEXT;
    gtk_window_set_title(form->window, title ? "Title Style" : "Solid Color");
    gtk_window_set_modal(form->window, TRUE);
    gtk_window_set_transient_for(form->window, GTK_WINDOW(editor->window));
    gtk_window_set_destroy_with_parent(form->window, TRUE);
    gtk_window_set_default_size(form->window, 390, title ? 580 : -1);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_widget_set_margin_top(box, 16);
    gtk_widget_set_margin_bottom(box, 16);
    gtk_window_set_child(form->window, box);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_append(GTK_BOX(box), scroll);
    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(grid, 9);
    gtk_grid_set_column_spacing(grid, 12);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(grid));
    if (title)
        title_style_fields(form, grid, &clip->text);
    else
        form->color = color_field(grid, 0, "_Color", clip->color);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), !title);
    GtkWidget *apply = gtk_button_new_with_label("Apply");
    gtk_widget_set_halign(apply, GTK_ALIGN_END);
    gtk_widget_add_css_class(apply, "suggested-action");
    gtk_box_append(GTK_BOX(box), apply);
    g_signal_connect(apply, "clicked", G_CALLBACK(generated_style_apply), form);
    gtk_window_set_default_widget(form->window, apply);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_window_present(form->window);
}

typedef struct {
    Editor *editor;
    GtkWindow *window;
    char *clip_id;
    GtkSpinButton *fade_in, *fade_out, *gain, *speed;
    GtkDropDown *in_curve, *out_curve;
} ClipForm;

static void clip_form_free(gpointer data)
{
    ClipForm *form = data;
    g_free(form->clip_id);
    g_free(form);
}

static gboolean clip_form_close(GtkWindow *window, gpointer data)
{
    ClipForm *form = data;
    form->editor->dialog_open = FALSE;
    update_actions(form->editor);
    (void)window;
    return FALSE;
}

static void clip_properties_apply(GtkButton *button, gpointer data)
{
    ClipForm *form = data;
    Editor *editor = form->editor;
    const ErClip *clip = er_project_clip(editor->project, form->clip_id);
    const ErTrack *track = clip ? er_project_track(editor->project, clip->track_id) : NULL;
    if (!track || track->locked)
        return;

    gtk_spin_button_update(form->fade_in);
    gtk_spin_button_update(form->fade_out);
    double in = gtk_spin_button_get_value(form->fade_in);
    double out = gtk_spin_button_get_value(form->fade_out);
    ErFadeCurve in_curve = gtk_drop_down_get_selected(form->in_curve);
    ErFadeCurve out_curve = gtk_drop_down_get_selected(form->out_curve);
    gboolean fade_changed = fabs(clip->fade_in - in) > 0.0005 || fabs(clip->fade_out - out) > 0.0005 ||
                            clip->fade_in_curve != in_curve || clip->fade_out_curve != out_curve;
    double speed = clip->speed;
    if (form->speed) {
        gtk_spin_button_update(form->speed);
        speed = gtk_spin_button_get_value(form->speed) / 100;
    }
    double gain = clip->gain_db;
    if (form->gain) {
        gtk_spin_button_update(form->gain);
        gain = gtk_spin_button_get_value(form->gain);
    }
    gboolean speed_changed = fabs(clip->speed - speed) > 0.00005;
    gboolean gain_changed = fabs(clip->gain_db - gain) > 0.005;
    if (!speed_changed && !fade_changed && !gain_changed) {
        gtk_window_close(form->window);
        return;
    }

    g_autoptr(ErProject) next = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    if (speed_changed)
        speed_changed = er_project_set_speed(next, form->clip_id, speed, &error);
    if (!error && fade_changed)
        er_project_set_fade(next, form->clip_id, in, out, in_curve, out_curve, &error);
    if (error) {
        GtkAlertDialog *alert = gtk_alert_dialog_new("Could not apply clip properties.");
        gtk_alert_dialog_set_detail(alert, error->message);
        gtk_alert_dialog_show(alert, form->window);
        g_object_unref(alert);
        return;
    }
    if (gain_changed) {
        ErClip *edited_clip = (ErClip *)er_project_clip(next, form->clip_id);
        edited_clip->gain_db = gain;
    }
    gtk_window_close(form->window);
    if (speed_changed || fade_changed || gain_changed) {
        ErProject *before = editor->project;
        editor->project = g_steal_pointer(&next);
        edited(editor, before, "Clip properties updated");
    }
    (void)button;
}

static void open_clip_properties(Editor *editor)
{
    const ErClip *clip = selected_clip(editor);
    if (!clip)
        return;
    const ErTrack *track = er_project_track(editor->project, clip->track_id);
    if (!track || track->locked)
        return;
    const ErAsset *asset = er_project_asset(editor->project, clip->asset_id);
    ClipForm *form = g_new0(ClipForm, 1);
    form->editor = editor;
    form->clip_id = g_strdup(clip->id);
    form->window = GTK_WINDOW(gtk_window_new());
    g_object_set_data_full(G_OBJECT(form->window), "editroom-clip-form", form, clip_form_free);
    g_signal_connect(form->window, "close-request", G_CALLBACK(clip_form_close), form);
    g_autofree char *caption = asset ? g_strdup_printf("Clip Properties — %s", asset->name) : NULL;
    gtk_window_set_title(form->window, caption ? caption : "Clip Properties");
    gtk_window_set_modal(form->window, TRUE);
    gtk_window_set_transient_for(form->window, GTK_WINDOW(editor->window));
    gtk_window_set_destroy_with_parent(form->window, TRUE);
    gtk_window_set_default_size(form->window, 360, -1);

    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    GtkWidget *body = GTK_WIDGET(grid);
    gtk_grid_set_row_spacing(grid, 10);
    gtk_grid_set_column_spacing(grid, 12);
    gtk_widget_set_margin_start(body, 16);
    gtk_widget_set_margin_end(body, 16);
    gtk_widget_set_margin_top(body, 16);
    gtk_widget_set_margin_bottom(body, 16);
    gtk_window_set_child(form->window, body);
    double step = MIN(0.01, clip->duration);
    form->fade_in = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0, clip->duration, step));
    form->fade_out = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0, clip->duration, step));
    gtk_spin_button_set_digits(form->fade_in, 3);
    gtk_spin_button_set_digits(form->fade_out, 3);
    gtk_spin_button_set_value(form->fade_in, clip->fade_in);
    gtk_spin_button_set_value(form->fade_out, clip->fade_out);
    const char *curves[] = { "Linear", "Ease In", "Ease Out", "Smooth", NULL };
    form->in_curve = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(curves));
    form->out_curve = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(curves));
    gtk_drop_down_set_selected(form->in_curve, clip->fade_in_curve);
    gtk_drop_down_set_selected(form->out_curve, clip->fade_out_curve);
    add_field(grid, 0, "Fade _in (s)", GTK_WIDGET(form->fade_in));
    add_field(grid, 1, "In _curve", GTK_WIDGET(form->in_curve));
    add_field(grid, 2, "Fade _out (s)", GTK_WIDGET(form->fade_out));
    add_field(grid, 3, "Out cur_ve", GTK_WIDGET(form->out_curve));
    int row = 4;
    if (track->kind == ER_AUDIO) {
        form->gain = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(MIN(-60, clip->gain_db), MAX(12, clip->gain_db), 0.1));
        gtk_spin_button_set_digits(form->gain, 2);
        gtk_spin_button_set_value(form->gain, clip->gain_db);
        add_field(grid, row++, "_Gain (dB)", GTK_WIDGET(form->gain));
    }
    if (asset && asset->kind != ER_MEDIA_IMAGE && !clip->freeze) {
        double percent = clip->speed * 100;
        form->speed = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(
            MIN(ER_CLIP_SPEED_MIN * 100, percent), MAX(ER_CLIP_SPEED_MAX * 100, percent), 1));
        gtk_spin_button_set_digits(form->speed, 2);
        gtk_spin_button_set_numeric(form->speed, TRUE);
        gtk_spin_button_set_value(form->speed, percent);
        add_field(grid, row++, "_Speed (%)", GTK_WIDGET(form->speed));
    }
    GtkWidget *apply = gtk_button_new_with_label("Apply");
    gtk_widget_set_halign(apply, GTK_ALIGN_END);
    gtk_widget_add_css_class(apply, "suggested-action");
    gtk_grid_attach(grid, apply, 0, row, 2, 1);
    g_signal_connect(apply, "clicked", G_CALLBACK(clip_properties_apply), form);
    gtk_window_set_default_widget(form->window, apply);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_window_present(form->window);
}

static void open_sequence_form(Editor *editor)
{
    SequenceForm *form = g_new0(SequenceForm, 1);
    form->editor = editor;
    form->window = GTK_WINDOW(gtk_window_new());
    g_object_set_data_full(G_OBJECT(form->window), "editroom-sequence-form", form, g_free);
    g_signal_connect(form->window, "close-request", G_CALLBACK(sequence_form_close), form);
    gtk_window_set_title(form->window, "Sequence Settings");
    gtk_window_set_modal(form->window, TRUE);
    gtk_window_set_transient_for(form->window, GTK_WINDOW(editor->window));
    gtk_window_set_destroy_with_parent(form->window, TRUE);
    gtk_window_set_default_size(form->window, 360, -1);

    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    GtkWidget *body = GTK_WIDGET(grid);
    gtk_grid_set_row_spacing(grid, 10);
    gtk_grid_set_column_spacing(grid, 12);
    gtk_widget_set_margin_start(body, 16);
    gtk_widget_set_margin_end(body, 16);
    gtk_widget_set_margin_top(body, 16);
    gtk_widget_set_margin_bottom(body, 16);
    gtk_window_set_child(form->window, body);
    g_autoptr(GtkStringList) sizes = gtk_string_list_new(NULL);
    gtk_string_list_append(sizes, "Choose a preset");
    for (guint i = 0; i < G_N_ELEMENTS(sequence_sizes); i++) {
        g_autofree char *text = g_strdup_printf("%s  ·  %d × %d", sequence_sizes[i].name,
                                               sequence_sizes[i].width, sequence_sizes[i].height);
        gtk_string_list_append(sizes, text);
    }
    GtkWidget *preset = gtk_drop_down_new(G_LIST_MODEL(g_object_ref(sizes)), NULL);
    add_field(grid, 0, "_Preset", preset);

    form->width = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(16, 8192, 2));
    form->height = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(16, 8192, 2));
    gtk_spin_button_set_value(form->width, editor->project->width);
    gtk_spin_button_set_value(form->height, editor->project->height);
    add_field(grid, 1, "_Width", GTK_WIDGET(form->width));
    add_field(grid, 2, "_Height", GTK_WIDGET(form->height));

    g_autoptr(GtkStringList) rates = gtk_string_list_new(NULL);
    guint selected = G_N_ELEMENTS(frame_rates);
    for (guint i = 0; i < G_N_ELEMENTS(frame_rates); i++) {
        g_autofree char *text = g_strdup_printf("%.6g fps", frame_rates[i]);
        gtk_string_list_append(rates, text);
        if (fabs(editor->project->fps - frame_rates[i]) < 1e-7)
            selected = i;
    }
    if (selected == G_N_ELEMENTS(frame_rates)) {
        g_autofree char *custom = g_strdup_printf("%.9g fps", editor->project->fps);
        gtk_string_list_append(rates, custom);
    }
    form->fps = GTK_DROP_DOWN(gtk_drop_down_new(G_LIST_MODEL(g_object_ref(rates)), NULL));
    gtk_drop_down_set_selected(form->fps, selected);
    add_field(grid, 3, "Frame _rate", GTK_WIDGET(form->fps));
    GtkWidget *apply = gtk_button_new_with_label("Apply");
    gtk_widget_set_halign(apply, GTK_ALIGN_END);
    gtk_widget_add_css_class(apply, "suggested-action");
    gtk_grid_attach(grid, apply, 0, 4, 2, 1);
    g_signal_connect(preset, "notify::selected", G_CALLBACK(sequence_preset), form);
    g_signal_connect(apply, "clicked", G_CALLBACK(sequence_apply), form);
    gtk_window_set_default_widget(form->window, apply);
    editor->dialog_open = TRUE;
    update_actions(editor);
    gtk_window_present(form->window);
}

static void file_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "new")) {
        GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
        Editor *new_editor = editor_new(app);
        gtk_window_present(GTK_WINDOW(new_editor->window));
    } else if (g_str_equal(name, "open")) {
        const char *patterns[] = { "*.[rR][oO][oO][mM]", "*.[cC][uU][tT][pP][lL][aA][yY]", NULL };
        g_autoptr(GtkFileDialog) dialog = file_dialog("Open Project", "Editroom projects", patterns);
        editor->dialog_open = TRUE;
        update_actions(editor);
        gtk_file_dialog_open(dialog, GTK_WINDOW(editor->window), NULL, open_done, g_object_ref(editor->window));
    } else if (g_str_equal(name, "open-recent")) {
        GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
        g_autoptr(GFile) file = g_file_new_for_path(g_variant_get_string(value, NULL));
        open_workspace_project(app, editor, file);
    } else if (g_str_equal(name, "close-project")) {
        GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
        maybe_continue(editor, g_list_length(gtk_application_get_windows(app)) > 1 ?
                       CONTINUE_CLOSE : CONTINUE_CLOSE_PROJECT);
    } else if (g_str_equal(name, "clear-recents")) {
        RecentProjects *recents = recent_projects(editor);
        g_ptr_array_set_size(recents->paths, 0);
        refresh_recents(recents);
        save_recents(recents);
        status(editor, "Recent projects cleared");
    } else if (g_str_equal(name, "autosave")) {
        set_autosave(editor, !autosaves(gtk_window_get_application(GTK_WINDOW(editor->window))));
    } else if (g_str_equal(name, "save") || g_str_equal(name, "save-as")) {
        start_save(editor, g_str_equal(name, "save-as"), CONTINUE_NONE);
    } else if (g_str_equal(name, "import")) {
        g_autoptr(GtkFileDialog) dialog = file_dialog("Import media", NULL, NULL);
        editor->dialog_open = TRUE;
        update_actions(editor);
        gtk_file_dialog_open_multiple(dialog, GTK_WINDOW(editor->window), NULL, import_chosen,
                                      g_object_ref(editor->window));
    } else if (g_str_equal(name, "import-folder")) {
        g_autoptr(GtkFileDialog) dialog = file_dialog("Import Media Folder", NULL, NULL);
        editor->dialog_open = TRUE;
        update_actions(editor);
        gtk_file_dialog_select_folder(dialog, GTK_WINDOW(editor->window), NULL, import_folder_chosen,
                                      g_object_ref(editor->window));
    } else if (g_str_equal(name, "refresh-folders")) {
        refresh_folders(editor);
    } else if (g_str_equal(name, "relink")) {
        open_relink(editor);
    } else if (g_str_equal(name, "remove-media")) {
        confirm_remove_media(editor);
    } else if (g_str_equal(name, "reveal-media")) {
        reveal_media(editor);
    } else if (g_str_equal(name, "about")) {
        gtk_show_about_dialog(GTK_WINDOW(editor->window),
                              "program-name", "Editroom",
                              "version", er_windows_update_current_version(),
                              "comments", "Video editing with GTK, MLT and FFmpeg.",
                              "website", "https://github.com/Sakura520222/Editroom",
                              "license-type", GTK_LICENSE_MIT_X11, NULL);
    } else if (g_str_equal(name, "cancel-export")) {
        g_cancellable_cancel(editor->export_cancel);
        status(editor, "Canceling export…");
        update_actions(editor);
    } else if (g_str_equal(name, "sequence")) {
        open_sequence_form(editor);
    } else if (g_str_equal(name, "clip-properties")) {
        open_clip_properties(editor);
    } else if (g_str_equal(name, "match-sequence")) {
        const ErAsset *asset = matchable_video(editor);
        if (asset)
            set_profile(editor, MAX(2, asset->width & ~1), MAX(2, asset->height & ~1), standard_fps(asset->fps));
    } else if (g_str_equal(name, "export") || g_str_equal(name, "export-range")) {
        open_export_form(editor, g_str_equal(name, "export-range"));
    }
    (void)value;
}

static void edit_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "add")) {
        const ErAsset *asset = selected_asset(editor);
        if (asset) {
            const char *target = asset->kind == ER_MEDIA_AUDIO ? editor->audio_target : editor->video_target;
            place_asset(editor, asset->id, er_project_track(editor->project, target), editor->time);
        }
        return;
    }
    if (g_str_equal(name, "add-title") || g_str_equal(name, "add-solid")) {
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        g_autoptr(GError) error = NULL;
        gboolean title = g_str_equal(name, "add-title");
        const ErClip *added = title ? er_project_add_text(editor->project, editor->time, 5.0, NULL, NULL, &error)
                                    : er_project_add_solid(editor->project, editor->time, 5.0, NULL, NULL, &error);
        if (!added) {
            show_error(editor, title ? "Could not add a title." : "Could not add a solid color.", error);
            return;
        }
        editor->time = added->start;
        select_clip(editor, added->id, er_project_track(editor->project, added->track_id));
        edited(editor, g_steal_pointer(&before), title ? "Title added" : "Solid color added");
        er_timeline_follow(editor->timeline);
        open_generated_style(editor);
        return;
    }
    const ErClip *clip = selected_clip(editor);
    if (!clip)
        return;
    if (g_str_equal(name, "generated-style")) {
        open_generated_style(editor);
    } else if (g_str_equal(name, "trim-head")) {
        trim_clip(editor, clip->id, editor->time, clip->start + clip->duration);
    } else if (g_str_equal(name, "trim-tail")) {
        trim_clip(editor, clip->id, clip->start, editor->time);
    } else if (g_str_equal(name, "freeze-frame")) {
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        g_autoptr(GError) error = NULL;
        char *id = er_project_insert_freeze(editor->project, clip->id, editor->time, 2.0, &error);
        if (id) {
            g_free(editor->selection);
            editor->selection = id;
            edited(editor, g_steal_pointer(&before), "Freeze frame inserted");
        } else {
            show_error(editor, "Could not insert a freeze frame.", error);
        }
    } else if (g_str_equal(name, "reverse-clip")) {
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        g_autoptr(GError) error = NULL;
        if (er_project_reverse_clip(editor->project, clip->id, &error))
            edited(editor, g_steal_pointer(&before), clip->reversed ? "Clip reversed" : "Forward playback restored");
        else
            show_error(editor, "Could not reverse the clip.", error);
    } else {
        gboolean split = g_str_equal(name, "split");
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        g_autoptr(GError) error = NULL;
        gboolean ok = split ? er_project_split(editor->project, clip->id, editor->time, &error)
                            : er_project_remove(editor->project, clip->id, &error);
        if (ok)
            edited(editor, g_steal_pointer(&before), split ? "Clip split at playhead" : "Clip removed");
        else
            show_error(editor, split ? "Could not split the clip." : "Could not remove the clip.", error);
    }
    (void)value;
}

static void ripple_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    g_autoptr(ErProject) before = er_project_copy(editor->project);
    g_autoptr(GError) error = NULL;
    gboolean changed;
    const char *message;
    if (g_str_equal(name, "ripple-delete")) {
        changed = er_project_ripple_delete(editor->project, editor->selection, &error);
        message = "Clip removed and gap closed";
    } else if (g_str_equal(name, "ripple-head") || g_str_equal(name, "ripple-tail")) {
        double playhead = editor->time;
        changed = er_project_ripple_trim(editor->project, editor->selection, editor->time,
                                         g_str_equal(name, "ripple-head"), &playhead);
        if (changed)
            editor->time = playhead;
        message = "Timeline trimmed and gap closed";
    } else if (g_str_equal(name, "close-gap")) {
        changed = er_project_close_gap(editor->project, focused_track(editor), editor->time);
        message = "Gap closed";
    } else if (g_str_equal(name, "close-all-gaps")) {
        changed = er_project_close_all_gaps(editor->project, NULL);
        message = "Timeline gaps closed";
    } else {
        changed = er_project_detach_audio(editor->project, editor->selection);
        message = "Audio detached";
    }
    if (changed)
        edited(editor, g_steal_pointer(&before), message);
    else if (error)
        show_error(editor, "Could not edit the timeline.", error);
    (void)value;
}

static void app_clipboard_free(gpointer data)
{
    AppClipboard *clipboard = data;
    er_clipboard_free(clipboard->contents);
    g_free(clipboard->source);
    g_free(clipboard);
}

static void clipboard_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    AppClipboard *clipboard = app_clipboard(editor);
    if (!clipboard)
        return;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "paste")) {
        if (!clipboard->contents)
            return;
        g_autoptr(ErProject) before = er_project_copy(editor->project);
        g_autoptr(GError) error = NULL;
        double end;
        gboolean same_project = g_strcmp0(clipboard->source, editor->document_id) == 0;
        g_autoptr(GPtrArray) added = er_clipboard_paste(clipboard->contents, editor->project,
                                                       same_project, editor->time, &end, &error);
        if (!added) {
            show_error(editor, "Could not paste clips.", error);
            return;
        }
        if (added->len) {
            const ErAsset *asset = selected_asset(editor);
            g_autofree char *asset_id = asset ? g_strdup(asset->id) : NULL;
            const ErClip *clip = er_project_clip(editor->project, added->pdata[0]);
            if (clip)
                select_clip(editor, clip->id, er_project_track(editor->project, clip->track_id));
            if (before->assets->len != editor->project->assets->len)
                refresh_media(editor, asset_id);
            editor->time = end;
            edited(editor, g_steal_pointer(&before), "Clips pasted");
            er_timeline_follow(editor->timeline);
        }
    } else {
        if (!selected_clip(editor))
            return;
        const char *selection[] = { editor->selection };
        gboolean cut = g_str_equal(name, "cut");
        g_autoptr(ErProject) before = cut ? er_project_copy(editor->project) : NULL;
        ErClipboard *next = cut ? er_clipboard_cut(editor->project, selection, G_N_ELEMENTS(selection)) :
                                  er_clipboard_copy(editor->project, selection, G_N_ELEMENTS(selection));
        if (!next)
            return;
        er_clipboard_free(clipboard->contents);
        clipboard->contents = next;
        g_free(clipboard->source);
        clipboard->source = g_strdup(editor->document_id);
        if (cut)
            edited(editor, g_steal_pointer(&before), "Clips cut");
        else
            status(editor, "Clips copied");
        GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
        for (GList *window = gtk_application_get_windows(app); window; window = window->next) {
            Editor *other = get_editor(window->data);
            if (other)
                update_actions(other);
        }
    }
    (void)value;
}

static void history_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    gboolean undo = g_str_equal(g_action_get_name(G_ACTION(action)), "undo");
    GPtrArray *source = undo ? editor->undo : editor->redo;
    GPtrArray *destination = undo ? editor->redo : editor->undo;
    if (!source->len)
        return;
    stop_playback(editor);
    const ErAsset *asset = selected_asset(editor);
    g_autofree char *id = asset ? g_strdup(asset->id) : NULL;
    add_history(destination, editor->project, editor->revision);
    Snapshot *snapshot = g_ptr_array_steal_index(source, source->len - 1);
    g_free(snapshot->project->export_name);
    g_free(snapshot->project->export_dir);
    snapshot->project->export_name = g_strdup(editor->project->export_name);
    snapshot->project->export_dir = g_strdup(editor->project->export_dir);
    editor->project = snapshot->project;
    editor->revision = snapshot->revision;
    g_free(snapshot);
    if (!er_project_track(editor->project, editor->video_target) ||
        !er_project_track(editor->project, editor->audio_target))
        reset_target(editor);
    refresh_media(editor, id);
    update(editor);
    status(editor, undo ? "Edit undone" : "Edit redone");
    schedule_autosave(editor);
    request_preview(editor);
    (void)value;
}

static double closer_edit(double point, double threshold, gboolean forward, double nearest)
{
    if (forward)
        return point > threshold ? MIN(nearest, point) : nearest;
    return point < threshold ? MAX(nearest, point) : nearest;
}

static void jump_to_edit(Editor *editor, gboolean forward)
{
    double delta = 0.5 / editor->project->fps;
    double limit = editor->time + (forward ? delta : -delta);
    double target = closer_edit(0, limit, forward, forward ? INFINITY : -INFINITY);
    for (guint i = 0; i < editor->project->clips->len; i++) {
        const ErClip *clip = editor->project->clips->pdata[i];
        target = closer_edit(clip->start, limit, forward, target);
        target = closer_edit(clip->start + clip->duration, limit, forward, target);
    }
    for (guint i = 0; i < editor->project->markers->len; i++) {
        const ErMarker *marker = editor->project->markers->pdata[i];
        target = closer_edit(marker->time, limit, forward, target);
    }
    if (isfinite(target)) {
        seek(editor, target);
        er_timeline_follow(editor->timeline);
    }
}

static void transport_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "play")) {
        if (editor->playback || editor->play_requested) {
            stop_playback(editor);
            update_actions(editor);
        } else if (er_project_duration(editor->project) > 0) {
            if (editor->time >= er_project_duration(editor->project) - 1e-7)
                editor->time = 0;
            editor->play_requested = TRUE;
            update_time(editor);
            pump_preview(editor);
        }
    } else if (g_str_equal(name, "start")) {
        seek(editor, 0);
        er_timeline_follow(editor->timeline);
    } else if (g_str_equal(name, "end")) {
        seek(editor, er_project_duration(editor->project));
        er_timeline_follow(editor->timeline);
    } else if (g_str_equal(name, "previous-edit") || g_str_equal(name, "next-edit")) {
        jump_to_edit(editor, g_str_equal(name, "next-edit"));
    } else if (g_str_equal(name, "fullscreen")) {
        GtkWindow *window = GTK_WINDOW(editor->window);
        if (gtk_window_is_fullscreen(window))
            gtk_window_unfullscreen(window);
        else
            gtk_window_fullscreen(window);
    } else {
        double delta = g_str_equal(name, "previous-frame") ? -1 : 1;
        seek(editor, editor->time + delta / editor->project->fps);
        er_timeline_follow(editor->timeline);
    }
    (void)value;
}

static void zoom_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "fit"))
        er_timeline_fit(editor->timeline);
    else
        er_timeline_zoom(editor->timeline, g_str_equal(name, "zoom-in") ? 1.5 : 1.0 / 1.5);
    (void)value;
}

static gboolean close_requested(GtkWindow *window, gpointer data)
{
    Editor *editor = data;
    if (editor->closing)
        return FALSE;
    if (editor->exporting || editor->importing || editor->dialog_open)
        return TRUE;
    if (dirty(editor)) {
        maybe_continue(editor, CONTINUE_CLOSE);
        return TRUE;
    }
    editor->closing = TRUE;
    forget_recovery(editor);
    stop_playback(editor);
    (void)window;
    return FALSE;
}

static void media_selected(GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
    update_actions(data);
    (void)list;
    (void)row;
}

static void media_activated(GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
    Editor *editor = data;
    gtk_list_box_select_row(list, row);
    g_action_group_activate_action(G_ACTION_GROUP(editor->window), "add", NULL);
}

static gboolean filter_media(GtkListBoxRow *row, gpointer data)
{
    Editor *editor = data;
    if (!editor->media_filter || !*editor->media_filter)
        return TRUE;
    const char *title = g_object_get_data(G_OBJECT(row), "editroom-asset-search");
    return title && strstr(title, editor->media_filter);
}

static void media_search_changed(GtkSearchEntry *entry, gpointer data)
{
    Editor *editor = data;
    g_free(editor->media_filter);
    editor->media_filter = g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(entry)), -1);
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(editor->media_list));
    update_actions(editor);
}

static gboolean drop_media(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data)
{
    Editor *editor = data;
    GdkFileList *list = g_value_get_boxed(value);
    GSList *items = list ? gdk_file_list_get_files(list) : NULL;
    if (!items || editor->dialog_open || editor->importing)
        return FALSE;
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    g_autoptr(GListStore) files = g_list_store_new(G_TYPE_FILE);
    for (GSList *item = items; item; item = item->next) {
        GFile *file = item->data;
        g_autofree char *name = g_file_get_basename(file);
        if (name && (has_extension(name, ".room") || has_extension(name, ".cutplay")))
            open_workspace_project(app, editor, file);
        else
            g_list_store_append(files, file);
    }
    if (g_list_model_get_n_items(G_LIST_MODEL(files)))
        begin_import(editor, G_LIST_MODEL(g_steal_pointer(&files)));
    (void)target;
    (void)x;
    (void)y;
    return TRUE;
}

static GtkWidget *button(const char *text, const char *action, const char *hint)
{
    GtkWidget *widget = gtk_button_new_with_label(text);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(widget), action);
    if (hint)
        gtk_widget_set_tooltip_text(widget, hint);
    return widget;
}

static GtkWidget *styled_label(const char *text, const char *style)
{
    GtkWidget *label = gtk_label_new(text);
    if (style)
        gtk_widget_add_css_class(label, style);
    return label;
}

static GtkWidget *tool_row(void)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(row, "toolbar");
    return row;
}

static GtkWidget *spacer(void)
{
    GtkWidget *blank = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(blank, TRUE);
    return blank;
}

static GtkWidget *media_pane(Editor *editor)
{
    GtkWidget *pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(pane, 224, -1);
    gtk_widget_set_hexpand(pane, FALSE);
    gtk_widget_add_css_class(pane, "media-pane");
    GtkWidget *tools = tool_row();
    gtk_box_append(GTK_BOX(tools), styled_label("Media", "section-title"));
    gtk_box_append(GTK_BOX(tools), spacer());
    gtk_box_append(GTK_BOX(tools), button("Import…", "win.import", "Import media (Ctrl+I)"));
    gtk_box_append(GTK_BOX(pane), tools);

    editor->media_search = GTK_SEARCH_ENTRY(gtk_search_entry_new());
    GtkWidget *search = GTK_WIDGET(editor->media_search);
    g_object_set(search, "placeholder-text", "Search media", NULL);
    gtk_widget_set_margin_start(search, 8);
    gtk_widget_set_margin_end(search, 8);
    gtk_widget_set_margin_top(search, 8);
    gtk_box_append(GTK_BOX(pane), search);

    editor->media_stack = gtk_stack_new();
    gtk_widget_set_vexpand(editor->media_stack, TRUE);
    GtkWidget *empty = styled_label("Import footage or audio\nto start editing.", "muted");
    gtk_label_set_justify(GTK_LABEL(empty), GTK_JUSTIFY_CENTER);
    gtk_stack_add_named(GTK_STACK(editor->media_stack), empty, "empty");
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    editor->media_list = gtk_list_box_new();
    gtk_list_box_set_filter_func(GTK_LIST_BOX(editor->media_list), filter_media, editor, NULL);
    g_signal_connect(editor->media_search, "search-changed", G_CALLBACK(media_search_changed), editor);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(editor->media_list), FALSE);
    gtk_widget_add_css_class(editor->media_list, "media-list");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), editor->media_list);
    gtk_stack_add_named(GTK_STACK(editor->media_stack), scroll, "media");
    gtk_box_append(GTK_BOX(pane), editor->media_stack);

    GtkWidget *commands = tool_row();
    GtkWidget *add = button("Add to timeline", "win.add", "Place selection on the target track at the playhead (Enter)");
    gtk_widget_set_hexpand(add, TRUE);
    gtk_box_append(GTK_BOX(commands), add);
    gtk_box_append(GTK_BOX(pane), commands);

    GtkDropTarget *drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(drop_media), editor);
    gtk_widget_add_controller(pane, GTK_EVENT_CONTROLLER(drop));
    return pane;
}

static GtkWidget *viewer_pane(Editor *editor)
{
    GtkWidget *pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(pane, TRUE);
    gtk_widget_add_css_class(pane, "viewer-pane");
    editor->viewer_stack = gtk_stack_new();
    gtk_widget_add_css_class(editor->viewer_stack, "viewer");
    gtk_widget_set_hexpand(editor->viewer_stack, TRUE);
    gtk_widget_set_vexpand(editor->viewer_stack, TRUE);
    gtk_stack_add_named(GTK_STACK(editor->viewer_stack), styled_label("Timeline preview", "muted"), "empty");
    editor->picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(editor->picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(editor->picture), TRUE);
    gtk_stack_add_named(GTK_STACK(editor->viewer_stack), editor->picture, "picture");
    gtk_box_append(GTK_BOX(pane), editor->viewer_stack);

    GtkWidget *transport = tool_row();
    editor->timecode = styled_label(NULL, "timecode");
    gtk_box_append(GTK_BOX(transport), editor->timecode);
    gtk_box_append(GTK_BOX(transport), spacer());
    gtk_box_append(GTK_BOX(transport), button("Prev Cut", "win.previous-edit", "Previous cut or marker (Up)"));
    gtk_box_append(GTK_BOX(transport), button("Prev Frame", "win.previous-frame", "Previous frame (Left)"));
    editor->play_button = button("Play", "win.play", "Play or pause (Space)");
    gtk_widget_add_css_class(editor->play_button, "play");
    gtk_box_append(GTK_BOX(transport), editor->play_button);
    gtk_box_append(GTK_BOX(transport), button("Next Frame", "win.next-frame", "Next frame (Right)"));
    gtk_box_append(GTK_BOX(transport), button("Next Cut", "win.next-edit", "Next cut or marker (Down)"));
    gtk_box_append(GTK_BOX(transport), spacer());
    gtk_box_append(GTK_BOX(pane), transport);
    return pane;
}

static const GActionEntry actions[] = {
    { .name = "new", .activate = file_action },
    { .name = "open", .activate = file_action },
    { .name = "open-recent", .activate = file_action, .parameter_type = "s" },
    { .name = "close-project", .activate = file_action },
    { .name = "clear-recents", .activate = file_action },
    { .name = "save", .activate = file_action },
    { .name = "save-as", .activate = file_action },
    { .name = "autosave", .activate = file_action, .state = "true" },
    { .name = "import", .activate = file_action },
    { .name = "import-folder", .activate = file_action },
    { .name = "refresh-folders", .activate = file_action },
    { .name = "relink", .activate = file_action },
    { .name = "remove-media", .activate = file_action },
    { .name = "reveal-media", .activate = file_action },
    { .name = "export", .activate = file_action },
    { .name = "export-range", .activate = file_action },
    { .name = "cancel-export", .activate = file_action },
    { .name = "about", .activate = file_action },
    { .name = "sequence", .activate = file_action },
    { .name = "clip-properties", .activate = file_action },
    { .name = "match-sequence", .activate = file_action },
    { .name = "add-track", .activate = add_track_action, .parameter_type = "s" },
    { .name = "mark", .activate = timeline_action },
    { .name = "marker-go", .activate = timeline_action, .parameter_type = "s" },
    { .name = "clear-markers", .activate = timeline_action },
    { .name = "in-point", .activate = timeline_action },
    { .name = "out-point", .activate = timeline_action },
    { .name = "clear-range", .activate = timeline_action },
    { .name = "loop", .activate = timeline_action, .state = "false" },
    { .name = "add", .activate = edit_action },
    { .name = "add-title", .activate = edit_action },
    { .name = "add-solid", .activate = edit_action },
    { .name = "generated-style", .activate = edit_action },
    { .name = "split", .activate = edit_action },
    { .name = "trim-head", .activate = edit_action },
    { .name = "trim-tail", .activate = edit_action },
    { .name = "freeze-frame", .activate = edit_action },
    { .name = "reverse-clip", .activate = edit_action },
    { .name = "delete", .activate = edit_action },
    { .name = "ripple-delete", .activate = ripple_action },
    { .name = "ripple-head", .activate = ripple_action },
    { .name = "ripple-tail", .activate = ripple_action },
    { .name = "close-gap", .activate = ripple_action },
    { .name = "close-all-gaps", .activate = ripple_action },
    { .name = "detach-audio", .activate = ripple_action },
    { .name = "cut", .activate = clipboard_action },
    { .name = "copy", .activate = clipboard_action },
    { .name = "paste", .activate = clipboard_action },
    { .name = "undo", .activate = history_action },
    { .name = "redo", .activate = history_action },
    { .name = "play", .activate = transport_action },
    { .name = "start", .activate = transport_action },
    { .name = "end", .activate = transport_action },
    { .name = "previous-frame", .activate = transport_action },
    { .name = "next-frame", .activate = transport_action },
    { .name = "previous-edit", .activate = transport_action },
    { .name = "next-edit", .activate = transport_action },
    { .name = "fullscreen", .activate = transport_action },
    { .name = "fit", .activate = zoom_action },
    { .name = "zoom-in", .activate = zoom_action },
    { .name = "zoom-out", .activate = zoom_action },
};

static GtkWidget *title_bar(Editor *editor)
{
    GtkWidget *bar = gtk_header_bar_new();
    editor->project_name = styled_label("Untitled", "section-title");
    gtk_label_set_ellipsize(GTK_LABEL(editor->project_name), PANGO_ELLIPSIZE_MIDDLE);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(bar), editor->project_name);
    GMenu *menu = g_menu_new();
    g_menu_append(menu, "New Project", "win.new");
    g_menu_append(menu, "Open Project…", "win.open");
    g_menu_append_submenu(menu, "Open Recent", G_MENU_MODEL(recent_projects(editor)->menu));
    g_menu_append(menu, "Close Project", "win.close-project");
    g_menu_append(menu, "Save", "win.save");
    g_menu_append(menu, "Save As…", "win.save-as");
    g_menu_append(menu, "Autosave Projects", "win.autosave");
    g_menu_append(menu, "Import Media Folder…", "win.import-folder");
    g_menu_append(menu, "Refresh Linked Folders", "win.refresh-folders");
    g_menu_append(menu, "Relink Selected Media…", "win.relink");
    g_menu_append(menu, "Remove Selected Media…", "win.remove-media");
    g_autoptr(GMenu) agents = g_menu_new();
    g_menu_append(agents, "Allow External Agents", "app.mcp-enabled");
    g_menu_append(agents, "Connection Details…", "app.mcp-endpoint");
    g_menu_append_submenu(menu, "Agents", G_MENU_MODEL(agents));
    er_update_ui_add_menu(menu);
    g_menu_append(menu, "About Editroom", "win.about");
    GtkWidget *files = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(files), "File");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(files), G_MENU_MODEL(menu));
    g_object_unref(menu);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), files);
    GtkApplication *app = gtk_window_get_application(GTK_WINDOW(editor->window));
    GMenuModel *windows = g_object_get_data(G_OBJECT(app), "editroom-project-windows");
    editor->project_windows = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_label(editor->project_windows, "Projects");
    gtk_menu_button_set_menu_model(editor->project_windows, windows);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), GTK_WIDGET(editor->project_windows));
    GtkWidget *export = button("Export…", "win.export", "Export the timeline (Ctrl+E)");
    gtk_widget_add_css_class(export, "suggested-action");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), export);
    return bar;
}

static void menu_target(GMenu *menu, const char *name, const char *action, const char *target)
{
    g_autoptr(GMenuItem) item = g_menu_item_new(name, NULL);
    g_menu_item_set_action_and_target(item, action, "s", target);
    g_menu_append_item(menu, item);
}

static void refresh_project_windows(GtkApplication *app, GtkWindow *removed)
{
    GMenu *menu = g_object_get_data(G_OBJECT(app), "editroom-project-windows");
    if (!menu)
        return;
    g_menu_remove_all(menu);
    GList *windows = gtk_application_get_windows(app);
    for (GList *entry = windows; entry; entry = entry->next) {
        Editor *editor = get_editor(entry->data);
        if (entry->data == removed || !editor || !editor->document_id)
            continue;
        g_autofree char *name = editor->path ? g_filename_display_name(editor->path) : g_strdup("Untitled");
        g_autofree char *label = g_strconcat(name, dirty(editor) ? " *" : "", NULL);
        menu_target(menu, label, "app.pick-project-window", editor->document_id);
    }
    gboolean multiple = g_menu_model_get_n_items(G_MENU_MODEL(menu)) > 1;
    for (GList *entry = windows; entry; entry = entry->next) {
        Editor *editor = get_editor(entry->data);
        if (entry->data != removed && editor && editor->project_windows)
            gtk_widget_set_visible(GTK_WIDGET(editor->project_windows), multiple);
    }
}

static void project_window_removed(GtkApplication *app, GtkWindow *window, gpointer data)
{
    refresh_project_windows(app, window);
    (void)data;
}

static void pick_project_window(GSimpleAction *action, GVariant *value, gpointer data)
{
    GtkApplication *app = data;
    const char *id = g_variant_get_string(value, NULL);
    for (GList *entry = gtk_application_get_windows(app); entry; entry = entry->next) {
        Editor *editor = get_editor(entry->data);
        if (editor && g_strcmp0(editor->document_id, id) == 0) {
            gtk_window_present(GTK_WINDOW(editor->window));
            break;
        }
    }
    (void)action;
}

static gint marker_time_compare(gconstpointer first, gconstpointer second)
{
    const ErMarker *left = *(const ErMarker *const *)first;
    const ErMarker *right = *(const ErMarker *const *)second;
    return (left->time > right->time) - (left->time < right->time);
}

static void refresh_timeline_menu(Editor *editor)
{
    g_autoptr(GMenu) menu = g_menu_new();
    g_autoptr(GMenu) sequence = g_menu_new();
    g_menu_append(sequence, "Sequence Settings…", "win.sequence");
    g_menu_append(sequence, "Match Sequence to Video", "win.match-sequence");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(sequence));
    g_autoptr(GMenu) tracks = g_menu_new();
    menu_target(tracks, "Add Video Track", "win.add-track", "video");
    menu_target(tracks, "Add Audio Track", "win.add-track", "audio");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(tracks));

    g_autoptr(GMenu) generated = g_menu_new();
    g_menu_append(generated, "Add Title…", "win.add-title");
    g_menu_append(generated, "Add Solid Color…", "win.add-solid");
    g_menu_append(generated, "Edit Title or Color…", "win.generated-style");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(generated));

    g_autoptr(GMenu) edits = g_menu_new();
    g_menu_append(edits, "Ripple Delete", "win.ripple-delete");
    g_menu_append(edits, "Cut", "win.cut");
    g_menu_append(edits, "Copy", "win.copy");
    g_menu_append(edits, "Paste", "win.paste");
    g_menu_append(edits, "Ripple Trim Start", "win.ripple-head");
    g_menu_append(edits, "Ripple Trim End", "win.ripple-tail");
    g_menu_append(edits, "Close Gap at Playhead", "win.close-gap");
    g_menu_append(edits, "Close All Gaps", "win.close-all-gaps");
    g_menu_append(edits, "Detach Audio", "win.detach-audio");
    g_menu_append(edits, "Freeze Frame at Playhead", "win.freeze-frame");
    g_menu_append(edits, "Reverse Clip", "win.reverse-clip");
    g_menu_append(edits, "Clip Properties…", "win.clip-properties");
    g_menu_append(edits, "Reveal in Media", "win.reveal-media");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(edits));

    g_autoptr(GMenu) range = g_menu_new();
    g_menu_append(range, "Set In Point", "win.in-point");
    g_menu_append(range, "Set Out Point", "win.out-point");
    g_menu_append(range, "Clear In/Out", "win.clear-range");
    g_menu_append(range, "Loop Playback", "win.loop");
    g_menu_append(range, "Full Screen", "win.fullscreen");
    g_menu_append(range, "Export In/Out Range…", "win.export-range");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(range));

    g_autoptr(GMenu) markers = g_menu_new();
    g_menu_append(markers, "Add Marker", "win.mark");
    g_menu_append(markers, "Clear All Markers", "win.clear-markers");
    if (editor->project->markers->len) {
        g_autoptr(GPtrArray) ordered = g_ptr_array_copy(editor->project->markers, NULL, NULL);
        g_ptr_array_set_free_func(ordered, NULL);
        g_ptr_array_sort(ordered, marker_time_compare);
        g_autoptr(GMenu) jump = g_menu_new();
        for (guint i = 0; i < ordered->len; i++) {
            const ErMarker *marker = ordered->pdata[i];
            char position[48];
            format_time(position, sizeof position, marker->time, editor->project->fps);
            g_autofree char *label = g_strdup_printf("%s   %s", position, marker->name);
            menu_target(jump, label, "win.marker-go", marker->id);
        }
        g_menu_append_submenu(markers, "Go to Marker", G_MENU_MODEL(jump));
    }
    g_menu_append_section(menu, NULL, G_MENU_MODEL(markers));
    gtk_menu_button_set_menu_model(editor->timeline_menu, G_MENU_MODEL(menu));
}

static GtkWidget *editing_toolbar(Editor *editor)
{
    GtkWidget *tool = tool_row();
    gtk_box_append(GTK_BOX(tool), button("Undo", "win.undo", "Undo (Ctrl+Z)"));
    gtk_box_append(GTK_BOX(tool), button("Redo", "win.redo", "Redo (Ctrl+Shift+Z)"));
    gtk_box_append(GTK_BOX(tool), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    gtk_box_append(GTK_BOX(tool), button("Split", "win.split", "Split selected clip at the playhead (S)"));
    gtk_box_append(GTK_BOX(tool), button("Trim start", "win.trim-head", "Trim selected clip up to the playhead"));
    gtk_box_append(GTK_BOX(tool), button("Trim end", "win.trim-tail", "Trim selected clip after the playhead"));
    gtk_box_append(GTK_BOX(tool), button("Delete", "win.delete", "Remove selected clip (Delete)"));
    editor->timeline_menu = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_label(editor->timeline_menu, "Timeline");
    gtk_box_append(GTK_BOX(tool), GTK_WIDGET(editor->timeline_menu));
    gtk_box_append(GTK_BOX(tool), spacer());
    gtk_box_append(GTK_BOX(tool), button("−", "win.zoom-out", "Zoom timeline out"));
    gtk_box_append(GTK_BOX(tool), button("Fit", "win.fit", "Fit the timeline to the window"));
    gtk_box_append(GTK_BOX(tool), button("+", "win.zoom-in", "Zoom timeline in"));
    return tool;
}

static Editor *editor_new(GtkApplication *app)
{
    Editor *editor = g_new0(Editor, 1);
    editor->undo = g_ptr_array_new_with_free_func(snapshot_free);
    editor->redo = g_ptr_array_new_with_free_func(snapshot_free);
    editor->window = GTK_APPLICATION_WINDOW(gtk_application_window_new(app));
    GtkWidget *window = GTK_WIDGET(editor->window);
    g_object_set_data_full(G_OBJECT(window), "editroom-editor", editor, editor_free);
    g_action_map_add_action_entries(G_ACTION_MAP(window), actions, G_N_ELEMENTS(actions), editor);
    GAction *autosave = g_action_map_lookup_action(G_ACTION_MAP(window), "autosave");
    g_simple_action_set_state(G_SIMPLE_ACTION(autosave), g_variant_new_boolean(autosaves(app)));
    g_signal_connect(window, "close-request", G_CALLBACK(close_requested), editor);
    gtk_window_set_default_size(GTK_WINDOW(window), 1200, 780);
    gtk_widget_set_size_request(window, 860, 600);
    gtk_widget_add_css_class(window, "editroom");
    gtk_window_set_titlebar(GTK_WINDOW(window), title_bar(editor));

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *workspace = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_vexpand(workspace, TRUE);
    gtk_box_append(GTK_BOX(workspace), media_pane(editor));
    gtk_box_append(GTK_BOX(workspace), viewer_pane(editor));
    gtk_box_append(GTK_BOX(root), workspace);
    gtk_box_append(GTK_BOX(root), editing_toolbar(editor));

    const ErTimelineActions timeline_actions = {
        .seek = seek, .select = select_clip, .trim = trim_clip, .fade = fade_clip,
        .place = place_asset,
        .move = move_clip, .add_track = add_track, .track_menu = track_menu,
        .edit_marker = edit_marker, .move_marker = move_marker, .range_edge = range_edge,
    };
    GtkWidget *timeline;
    editor->timeline = er_timeline_new(&timeline, &timeline_actions, editor);
    gtk_box_append(GTK_BOX(root), timeline);

    GtkWidget *info = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(info, "statusbar");
    editor->status = styled_label("", "muted");
    gtk_label_set_ellipsize(GTK_LABEL(editor->status), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(editor->status), 0);
    gtk_widget_set_hexpand(editor->status, TRUE);
    editor->project_profile = styled_label(NULL, "muted");
    editor->cancel_export_button = button("Cancel Export", "win.cancel-export", NULL);
    gtk_box_append(GTK_BOX(info), editor->status);
    gtk_box_append(GTK_BOX(info), editor->cancel_export_button);
    gtk_box_append(GTK_BOX(info), editor->project_profile);
    gtk_box_append(GTK_BOX(root), info);
    gtk_window_set_child(GTK_WINDOW(window), root);
    replace_project(editor, er_project_new(), NULL);
    g_signal_connect(editor->media_list, "row-selected", G_CALLBACK(media_selected), editor);
    g_signal_connect(editor->media_list, "row-activated", G_CALLBACK(media_activated), editor);
    return editor;
}

static void startup(GApplication *application, gpointer data)
{
    GtkApplication *app = GTK_APPLICATION(application);
    load_recents(app);
    load_autosave(app);
    install_mcp(app);
    g_autofree char *preferences = config_path("preferences.ini");
    er_update_ui_install(app, preferences, update_parent);
    g_object_set_data_full(G_OBJECT(app), "editroom-project-windows", g_menu_new(), g_object_unref);
    g_signal_connect(app, "window-removed", G_CALLBACK(project_window_removed), NULL);
    const GActionEntry pick_window = {
        .name = "pick-project-window", .activate = pick_project_window, .parameter_type = "s",
    };
    g_action_map_add_action_entries(G_ACTION_MAP(app), &pick_window, 1, app);
    g_object_set_data_full(G_OBJECT(app), "editroom-clipboard", g_new0(AppClipboard, 1), app_clipboard_free);
    const struct { const char *action, *accelerators[3]; } shortcuts[] = {
        { "win.new", { "<Primary>n" } }, { "win.open", { "<Primary>o" } },
        { "win.close-project", { "<Primary>w" } },
        { "win.save", { "<Primary>s" } }, { "win.save-as", { "<Primary><Shift>s" } },
        { "win.import", { "<Primary>i" } }, { "win.export", { "<Primary>e" } },
        { "win.add", { "Return" } }, { "win.undo", { "<Primary>z" } },
        { "win.redo", { "<Primary><Shift>z", "<Primary>y" } }, { "win.play", { "space" } },
        { "win.split", { "s" } }, { "win.delete", { "Delete", "BackSpace" } },
        { "win.cut", { "<Primary>x" } }, { "win.copy", { "<Primary>c" } }, { "win.paste", { "<Primary>v" } },
        { "win.ripple-delete", { "<Shift>Delete", "<Shift>BackSpace" } },
        { "win.freeze-frame", { "<Alt>f" } },
        { "win.reverse-clip", { "<Alt>r" } },
        { "win.ripple-head", { "q" } }, { "win.ripple-tail", { "w" } },
        { "win.mark", { "m" } }, { "win.in-point", { "i" } }, { "win.out-point", { "o" } },
        { "win.clear-range", { "<Alt>x" } },
        { "win.start", { "Home" } }, { "win.end", { "End" } },
        { "win.previous-frame", { "Left" } }, { "win.next-frame", { "Right" } },
        { "win.previous-edit", { "Up" } }, { "win.next-edit", { "Down" } }, { "win.fullscreen", { "F11" } },
    };
    for (guint i = 0; i < G_N_ELEMENTS(shortcuts); i++)
        gtk_application_set_accels_for_action(app, shortcuts[i].action, shortcuts[i].accelerators);

    GtkSettings *settings = gtk_settings_get_default();
#if GTK_CHECK_VERSION(4, 20, 0)
    if (!gtk_check_version(4, 20, 0))
        g_object_set(settings, "gtk-interface-color-scheme", GTK_INTERFACE_COLOR_SCHEME_DARK, NULL);
    else
#endif
    g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, NULL);
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        ".editroom { background: #18191b; color: #eeeff0; }"
        ".editroom headerbar { background: #202123; color: #eeeff0; border-bottom: 1px solid #37383b; }"
        ".editroom .toolbar { background: #212224; padding: 6px 10px; border-bottom: 1px solid #35363a; }"
        ".editroom .section-title { font-weight: 650; }"
        ".editroom .muted { color: #b0b3b8; }"
        ".editroom .media-pane { background: #191a1c; border-right: 1px solid #3b3c40; }"
        ".editroom .media-list { background: #191a1c; padding: 6px; }"
        ".editroom .media-list row { padding: 8px; margin-bottom: 2px; border-radius: 4px; }"
        ".editroom .media-list row:hover { background: #2c2e32; }"
        ".editroom .media-list row:selected { background: #3a414e; color: #fff; }"
        ".editroom .viewer { background: #0d0e10; }"
        ".editroom .timecode { font-family: monospace; font-size: 13px; color: #e6e6e8; }"
        ".editroom .play { min-width: 52px; background: #36383c; color: #f5f5f5; }"
        ".editroom .play:hover { background: #45474c; }"
        ".editroom .play:disabled { background: #26282b; color: #919596; }"
        ".editroom .statusbar { padding: 5px 12px; background: #202123; border-top: 1px solid #36373a; }"
    );
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    (void)data;
}

static const char *restore_origin(GtkApplication *app, const char *origin, const char *recovery_path)
{
    GStatBuf original, recovery;
    if (!origin || !g_file_test(origin, G_FILE_TEST_IS_REGULAR) || find_open_project(app, origin) ||
        g_stat(origin, &original) != 0 || g_stat(recovery_path, &recovery) != 0 ||
        original.st_mtime > recovery.st_mtime)
        return NULL;
    return origin;
}

static void restore_recovery(GtkApplication *app)
{
    if (g_object_get_data(G_OBJECT(app), "editroom-recovery-checked"))
        return;
    g_object_set_data(G_OBJECT(app), "editroom-recovery-checked", GINT_TO_POINTER(TRUE));
    g_autofree char *directory = config_path("Recovery");
    g_autoptr(GError) error = NULL;
    g_autoptr(GPtrArray) candidates = er_recovery_unowned(directory, &error);
    if (!candidates) {
        g_warning("Could not scan for recovery copies: %s", error->message);
        return;
    }

    for (guint i = 0; i < candidates->len; i++) {
        const char *candidate = candidates->pdata[i];
        g_autoptr(GError) failure = NULL;
        g_autofree char *origin = NULL;
        g_autoptr(ErProject) recovered = er_project_load_recovery(candidate, &origin, &failure);
        if (!recovered) {
            if (!g_error_matches(failure, G_FILE_ERROR, G_FILE_ERROR_NOENT))
                g_warning("Could not open recovery copy %s: %s", candidate, failure->message);
            continue;
        }
        const char *path = restore_origin(app, origin, candidate);
        g_autofree char *id = er_recovery_claim(directory, candidate, &failure);
        if (!id)
            continue;
        Editor *editor = editor_new(app);
        replace_project(editor, g_steal_pointer(&recovered), path);
        g_free(editor->document_id);
        editor->document_id = g_steal_pointer(&id);
        editor->has_recovery = TRUE;
        editor->revision = ++editor->next_revision;
        update(editor);
        status(editor, origin && !path ? "Recovered edits in a new project. Save to keep them." :
                                        "Recovered unsaved edits.");
        gtk_window_present(GTK_WINDOW(editor->window));
    }
}

static void activate(GtkApplication *app, gpointer data)
{
    restore_recovery(app);
    GtkWindow *window = gtk_application_get_active_window(app);
    if (!window)
        window = GTK_WINDOW(editor_new(app)->window);
    gtk_window_present(window);
    (void)data;
}

static void open_projects(GApplication *app, GFile **files, int count, const char *hint, gpointer data)
{
    GtkApplication *application = GTK_APPLICATION(app);
    restore_recovery(application);
    g_autoptr(GListStore) media = g_list_store_new(G_TYPE_FILE);
    for (int i = 0; i < count; i++) {
        g_autofree char *name = g_file_get_basename(files[i]);
        if (!name || (!has_extension(name, ".room") && !has_extension(name, ".cutplay"))) {
            g_list_store_append(media, files[i]);
            continue;
        }
        GtkWindow *active = gtk_application_get_active_window(application);
        open_workspace_project(application, active ? get_editor(active) : NULL, files[i]);
    }
    if (g_list_model_get_n_items(G_LIST_MODEL(media))) {
        GtkWindow *window = gtk_application_get_active_window(application);
        Editor *editor = window ? get_editor(window) : NULL;
        if (!editor || editor->dialog_open || editor->importing)
            editor = editor_new(application);
        gtk_window_present(GTK_WINDOW(editor->window));
        begin_import(editor, G_LIST_MODEL(g_steal_pointer(&media)));
    }
    (void)hint;
    (void)data;
}

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
    g_auto(GStrv) utf8_argv = g_win32_get_command_line();
    if (utf8_argv) {
        argv = utf8_argv;
        argc = (int)g_strv_length(utf8_argv);
    }
#endif
    if (argc > 1 && g_str_equal(argv[1], "--format-check"))
        return er_format_check(argc - 2, argv + 2);
    if (argc > 1 && g_str_equal(argv[1], "--check-for-updates"))
        return er_windows_update_cli(argc - 2, argv + 2);
    if (argc > 1 && g_str_equal(argv[1], "--mcp"))
        return er_mcp_bridge(argc, argv);

    g_autoptr(GtkApplication) app = gtk_application_new("com.editroom.Editor", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(open_projects), NULL);
    return g_application_run(G_APPLICATION(app), argc, argv);
}
