#include "update_ui.h"

#include "windows_update.h"

typedef struct {
    GtkApplication *app;
    ErUpdateParent parent;
    char *path;
    ErWindowsUpdatePreferences preferences;
    ErWindowsUpdate *pending;
    GCancellable *check;
    guint timer;
    gboolean presenting, closing;
} UpdateUi;

static UpdateUi *update_ui(GtkApplication *app)
{
    return g_object_get_data(G_OBJECT(app), "editroom-update-ui");
}

static void alert(GtkWindow *window, const char *message, const char *detail)
{
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("%s", message);
    if (detail)
        gtk_alert_dialog_set_detail(dialog, detail);
    gtk_alert_dialog_show(dialog, window);
}

static gboolean save_preferences(UpdateUi *ui, gboolean report)
{
    g_autofree char *directory = g_path_get_dirname(ui->path);
    g_autoptr(GKeyFile) settings = g_key_file_new();
    g_key_file_load_from_file(settings, ui->path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    er_windows_update_preferences_write(&ui->preferences, settings);
    g_autoptr(GError) error = NULL;
    if (g_mkdir_with_parents(directory, 0700) == 0 &&
        g_key_file_save_to_file(settings, ui->path, &error))
        return TRUE;
    const char *detail = error ? error->message : "Could not create the preferences directory.";
    GtkWindow *window = report ? ui->parent(ui->app) : NULL;
    if (window)
        alert(window, "Could not save update settings.", detail);
    else
        g_warning("Could not save update settings: %s", detail);
    return FALSE;
}

static void download_opened(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkApplication) app = data;
    g_autoptr(GError) error = NULL;
    UpdateUi *ui = update_ui(app);
    GtkWindow *parent = ui->closing ? NULL : ui->parent(app);
    if (!gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(source), result, &error) && parent)
        alert(parent, "Could not open the download.", error->message);
}

static void update_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkApplication) app = data;
    UpdateUi *ui = update_ui(app);
    g_autoptr(ErWindowsUpdate) update = g_steal_pointer(&ui->pending);
    ui->presenting = FALSE;
    int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL);
    if (ui->closing || !update)
        return;
    if (choice == 1) {
        g_free(ui->preferences.skip_tag);
        ui->preferences.skip_tag = g_strdup(update->tag);
        save_preferences(ui, TRUE);
    } else if (choice == 2) {
        GtkWindow *parent = ui->parent(app);
        if (parent) {
            g_autoptr(GtkUriLauncher) launcher = gtk_uri_launcher_new(update->download_url);
            gtk_uri_launcher_launch(launcher, parent, NULL, download_opened, g_object_ref(app));
        }
    } else {
        ui->preferences.remind_after = g_get_real_time() / G_TIME_SPAN_SECOND + 24 * 60 * 60;
        save_preferences(ui, FALSE);
    }
}

static void present_update(UpdateUi *ui)
{
    GtkWindow *parent = ui->parent(ui->app);
    if (!parent || ui->presenting || !ui->pending)
        return;
    const ErWindowsUpdate *update = ui->pending;
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Editroom %s is available", update->tag);
    if (update->release_notes && *update->release_notes) {
        const char *end = g_utf8_offset_to_pointer(update->release_notes,
            MIN(1200, g_utf8_strlen(update->release_notes, -1)));
        g_autofree char *notes = g_strndup(update->release_notes, end - update->release_notes);
        gtk_alert_dialog_set_detail(dialog, notes);
    }
    const char *buttons[] = {"Remind Me Tomorrow", "Skip This Version", "Open Download", NULL};
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_set_default_button(dialog, 2);
    ui->presenting = TRUE;
    gtk_alert_dialog_choose(dialog, parent, NULL, update_chosen, g_object_ref(ui->app));
}

static void set_check_enabled(UpdateUi *ui, gboolean enabled)
{
    GAction *action = g_action_map_lookup_action(G_ACTION_MAP(ui->app), "check-for-updates");
    g_simple_action_set_enabled(G_SIMPLE_ACTION(action), enabled);
}

static void check_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    UpdateUi *ui = update_ui(GTK_APPLICATION(source));
    gboolean manual = GPOINTER_TO_INT(data);
    g_autoptr(ErWindowsUpdate) update = NULL;
    g_autoptr(GError) error = NULL;
    gboolean ok = er_windows_update_check_finish(result, &update, &error);
    g_clear_object(&ui->check);
    if (ui->closing)
        return;
    set_check_enabled(ui, TRUE);
    GtkWindow *parent = ui->parent(ui->app);
    if (!ok) {
        if (manual && parent)
            alert(parent, "Could not check for updates.", error->message);
    } else if (update) {
        ui->pending = g_steal_pointer(&update);
        present_update(ui);
    } else if (manual && parent) {
        alert(parent, "You're up to date.", NULL);
    }
}

static void start_check(UpdateUi *ui, gboolean manual)
{
    if (ui->pending) {
        present_update(ui);
        return;
    }
    if (!er_windows_update_available() || ui->closing || ui->check || !ui->parent(ui->app))
        return;
    ui->check = g_cancellable_new();
    set_check_enabled(ui, FALSE);
    ui->preferences.last_check = g_get_real_time() / G_TIME_SPAN_SECOND;
    save_preferences(ui, FALSE);
    er_windows_update_check_async(G_OBJECT(ui->app), ui->preferences.channel,
                                  manual ? NULL : ui->preferences.skip_tag, ui->check,
                                  check_finished, GINT_TO_POINTER(manual));
}

static gboolean automatic_check(gpointer data)
{
    UpdateUi *ui = data;
    if (ui->pending || er_windows_update_automatic_due(&ui->preferences,
                                                      g_get_real_time() / G_TIME_SPAN_SECOND))
        start_check(ui, FALSE);
    return G_SOURCE_CONTINUE;
}

static void update_action(GSimpleAction *action, GVariant *value, gpointer data)
{
    UpdateUi *ui = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "check-for-updates")) {
        start_check(ui, TRUE);
    } else {
        g_autoptr(GVariant) current = g_action_get_state(G_ACTION(action));
        gboolean enabled = !g_variant_get_boolean(current);
        gboolean automatic = g_str_equal(name, "automatic-updates");
        if (automatic)
            ui->preferences.automatic = enabled;
        else
            ui->preferences.channel = enabled ? ER_WINDOWS_UPDATE_BETA : ER_WINDOWS_UPDATE_STABLE;
        if (save_preferences(ui, TRUE)) {
            g_simple_action_set_state(action, g_variant_new_boolean(enabled));
            automatic_check(ui);
        } else if (automatic) {
            ui->preferences.automatic = !enabled;
        } else {
            ui->preferences.channel = enabled ? ER_WINDOWS_UPDATE_STABLE : ER_WINDOWS_UPDATE_BETA;
        }
    }
    (void)value;
}

static void update_ui_shutdown(GApplication *app, gpointer data)
{
    UpdateUi *ui = data;
    ui->closing = TRUE;
    if (ui->timer) {
        g_source_remove(ui->timer);
        ui->timer = 0;
    }
    if (ui->check)
        g_cancellable_cancel(ui->check);
    (void)app;
}

static void update_ui_free(gpointer data)
{
    UpdateUi *ui = data;
    update_ui_shutdown(NULL, ui);
    g_clear_object(&ui->check);
    er_windows_update_free(ui->pending);
    er_windows_update_preferences_clear(&ui->preferences);
    g_free(ui->path);
    g_free(ui);
}

void er_update_ui_install(GtkApplication *app, const char *preferences_path, ErUpdateParent parent)
{
    UpdateUi *ui = g_new0(UpdateUi, 1);
    ui->app = app;
    ui->parent = parent;
    ui->path = g_strdup(preferences_path);
    g_autoptr(GKeyFile) settings = g_key_file_new();
    g_key_file_load_from_file(settings, ui->path, G_KEY_FILE_NONE, NULL);
    er_windows_update_preferences_read(&ui->preferences, settings);
    g_object_set_data_full(G_OBJECT(app), "editroom-update-ui", ui, update_ui_free);
    g_signal_connect(app, "shutdown", G_CALLBACK(update_ui_shutdown), ui);
    const GActionEntry actions[] = {
        {.name = "check-for-updates", .activate = update_action},
        {.name = "automatic-updates", .activate = update_action, .state = "false"},
        {.name = "include-betas", .activate = update_action, .state = "false"},
    };
    g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), ui);
    gboolean available = er_windows_update_available();
    set_check_enabled(ui, available);
    GSimpleAction *automatic = G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "automatic-updates"));
    GSimpleAction *beta = G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "include-betas"));
    g_simple_action_set_enabled(automatic, available);
    g_simple_action_set_enabled(beta, available);
    g_simple_action_set_state(automatic, g_variant_new_boolean(ui->preferences.automatic));
    g_simple_action_set_state(beta, g_variant_new_boolean(ui->preferences.channel == ER_WINDOWS_UPDATE_BETA));
    if (available)
        ui->timer = g_timeout_add_seconds(15, automatic_check, ui);
}

void er_update_ui_add_menu(GMenu *menu)
{
    if (!er_windows_update_available())
        return;
    g_autoptr(GMenu) updates = g_menu_new();
    g_menu_append(updates, "Check for Updates…", "app.check-for-updates");
    g_menu_append(updates, "Automatically Check for Updates", "app.automatic-updates");
    g_menu_append(updates, "Include Beta Releases", "app.include-betas");
    g_menu_append_submenu(menu, "Updates", G_MENU_MODEL(updates));
}
