#include "windows_update.h"

#include <json-glib/json-glib.h>
#include <string.h>

#ifdef G_OS_WIN32
#include <glib/gwin32.h>
#include <windows.h>
#include <winhttp.h>
#include <wchar.h>
#endif

#ifndef ER_APP_VERSION
#define ER_APP_VERSION ""
#endif

#ifndef ER_UPDATE_REPOSITORY
#define ER_UPDATE_REPOSITORY "Sakura520222/Editroom"
#endif

typedef struct {
    char **numbers;
    char **prerelease;
} Version;

static void version_free(Version *version)
{
    g_strfreev(version->numbers);
    g_strfreev(version->prerelease);
    g_free(version);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(Version, version_free)

static gboolean digits(const char *value)
{
    return *value && !value[strspn(value, "0123456789")];
}

static gboolean valid_number(const char *value)
{
    return digits(value) && (*value != '0' || !value[1]);
}

static gboolean valid_identifiers(char *const *identifiers, gboolean prerelease)
{
    for (gsize i = 0; identifiers[i]; i++) {
        const char *id = identifiers[i];
        if (!*id || id[strspn(id, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-")] ||
            (prerelease && digits(id) && !valid_number(id)))
            return FALSE;
    }
    return identifiers[0] != NULL;
}

static Version *parse_version(const char *value, gboolean from_workflow_tag)
{
    if (!value || (from_workflow_tag && *value != 'v'))
        return NULL;
    if (*value == 'v')
        value++;

    g_auto(GStrv) build = g_strsplit(value, "+", 2);
    if (!build[0])
        return NULL;
    if (build[1]) {
        g_auto(GStrv) identifiers = g_strsplit(build[1], ".", -1);
        if (from_workflow_tag || !valid_identifiers(identifiers, FALSE))
            return NULL;
    }

    g_auto(GStrv) split = g_strsplit(build[0], "-", 2);
    if (!split[0])
        return NULL;
    g_autoptr(Version) version = g_new0(Version, 1);
    version->numbers = g_strsplit(split[0], ".", -1);
    if (g_strv_length(version->numbers) != 3)
        return NULL;
    for (int i = 0; i < 3; i++)
        if (!valid_number(version->numbers[i]))
            return NULL;
    if (split[1]) {
        version->prerelease = g_strsplit(split[1], ".", -1);
        if (!valid_identifiers(version->prerelease, TRUE))
            return NULL;
    }
    return g_steal_pointer(&version);
}

static int number_compare(const char *first, const char *second)
{
    /* Equal-length decimal numbers sort lexicographically without integer overflow. */
    gsize a = strlen(first), b = strlen(second);
    return a == b ? strcmp(first, second) : (a < b ? -1 : 1);
}

static int version_compare(const Version *first, const Version *second)
{
    for (int i = 0; i < 3; i++) {
        int order = number_compare(first->numbers[i], second->numbers[i]);
        if (order)
            return order;
    }
    if (!first->prerelease || !second->prerelease)
        return (second->prerelease != NULL) - (first->prerelease != NULL);
    for (gsize i = 0; ; i++) {
        const char *a = first->prerelease[i], *b = second->prerelease[i];
        if (!a || !b)
            return (a != NULL) - (b != NULL);
        gboolean a_numeric = digits(a), b_numeric = digits(b);
        if (a_numeric != b_numeric)
            return b_numeric ? 1 : -1;
        int order = a_numeric ? number_compare(a, b) : strcmp(a, b);
        if (order)
            return order;
    }
}

static gboolean valid_repository(const char *repository)
{
    if (!repository)
        return FALSE;
    g_auto(GStrv) segments = g_strsplit(repository, "/", -1);
    if (g_strv_length(segments) != 2 || !*segments[0] || !*segments[1] ||
        g_str_equal(segments[1], ".") || g_str_equal(segments[1], ".."))
        return FALSE;
    const char *owner = segments[0], *name = segments[1];
    const char *alnum = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    g_autofree char *owner_chars = g_strconcat(alnum, "-", NULL);
    g_autofree char *name_chars = g_strconcat(alnum, "-_.", NULL);
    return !owner[strspn(owner, owner_chars)] && !name[strspn(name, name_chars)];
}

static JsonNode *value_member(JsonObject *object, const char *name, GType type)
{
    JsonNode *member = json_object_get_member(object, name);
    return member && JSON_NODE_HOLDS_VALUE(member) && json_node_get_value_type(member) == type
        ? member : NULL;
}

static const char *string_member(JsonObject *object, const char *name)
{
    JsonNode *member = value_member(object, name, G_TYPE_STRING);
    return member ? json_node_get_string(member) : NULL;
}

static JsonObject *find_asset(JsonArray *assets, const char *name, const char *url)
{
    for (guint i = 0; i < json_array_get_length(assets); i++) {
        JsonNode *node = json_array_get_element(assets, i);
        if (!JSON_NODE_HOLDS_OBJECT(node))
            continue;
        JsonObject *asset = json_node_get_object(node);
        JsonNode *size = value_member(asset, "size", G_TYPE_INT64);
        if (size && json_node_get_int(size) > 0 &&
            g_strcmp0(string_member(asset, "state"), "uploaded") == 0 &&
            g_strcmp0(string_member(asset, "name"), name) == 0 &&
            g_strcmp0(string_member(asset, "browser_download_url"), url) == 0)
            return asset;
    }
    return NULL;
}

static char *parse_digest(const char *digest)
{
    if (!digest || !g_str_has_prefix(digest, "sha256:"))
        return NULL;
    const char *hex = digest + strlen("sha256:");
    if (strlen(hex) != 64 || strspn(hex, "0123456789abcdefABCDEF") != 64)
        return NULL;
    return g_ascii_strdown(hex, -1);
}

static const char *edition_suffix(ErWindowsUpdateEdition edition)
{
    switch (edition) {
    case ER_WINDOWS_UPDATE_GTK: return "windows-x64.zip";
    case ER_WINDOWS_UPDATE_QT: return "windows-qt-x64.zip";
    }
    return NULL;
}

static ErWindowsUpdate *release_update(JsonObject *object, const char *repository,
                                       const char *tag, gboolean prerelease, const char *suffix)
{
    JsonNode *assets_node = json_object_get_member(object, "assets");
    if (!assets_node || !JSON_NODE_HOLDS_ARRAY(assets_node))
        return NULL;
    JsonArray *assets = json_node_get_array(assets_node);
    g_autofree char *archive = g_strdup_printf("Editroom-%s-%s", tag, suffix);
    g_autofree char *base = g_strdup_printf("https://github.com/%s/releases/download/%s/", repository, tag);
    g_autofree char *archive_url = g_strconcat(base, archive, NULL);
    JsonObject *asset = find_asset(assets, archive, archive_url);
    if (!asset)
        return NULL;
    g_autofree char *checksums_url = g_strconcat(base, "SHA256SUMS.txt", NULL);
    ErWindowsUpdate *result = g_new0(ErWindowsUpdate, 1);
    result->tag = g_strdup(tag);
    result->prerelease = prerelease;
    result->download_url = g_steal_pointer(&archive_url);
    result->size = (guint64)json_object_get_int_member(asset, "size");
    result->sha256 = parse_digest(string_member(asset, "digest"));
    if (find_asset(assets, "SHA256SUMS.txt", checksums_url))
        result->checksums_url = g_steal_pointer(&checksums_url);
    result->release_notes = g_strdup(string_member(object, "body"));
    return result;
}

gboolean er_windows_update_select_for_edition(const char *json, gssize length, const char *repository,
                                              const char *current_version, ErWindowsUpdateChannel channel,
                                              ErWindowsUpdateEdition edition,
                                              ErWindowsUpdate **update, GError **error)
{
    if (update)
        *update = NULL;
    g_autoptr(Version) newest_version = parse_version(current_version, FALSE);
    const char *suffix = edition_suffix(edition);
    if (!json || length < -1 || !update || !valid_repository(repository) || !newest_version || !suffix ||
        (channel != ER_WINDOWS_UPDATE_STABLE && channel != ER_WINDOWS_UPDATE_BETA)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid Windows update check arguments");
        return FALSE;
    }

    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, json, length, error))
        return FALSE;
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_ARRAY(root)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "GitHub releases response must be an array");
        return FALSE;
    }
    JsonArray *releases = json_node_get_array(root);
    g_autoptr(ErWindowsUpdate) selected = NULL;
    for (guint i = 0; i < json_array_get_length(releases); i++) {
        JsonNode *node = json_array_get_element(releases, i);
        if (!JSON_NODE_HOLDS_OBJECT(node))
            continue;
        JsonObject *release = json_node_get_object(node);
        JsonNode *draft = value_member(release, "draft", G_TYPE_BOOLEAN);
        JsonNode *preview = value_member(release, "prerelease", G_TYPE_BOOLEAN);
        if (!draft || json_node_get_boolean(draft) || !preview)
            continue;
        const char *tag = string_member(release, "tag_name");
        g_autoptr(Version) version = parse_version(tag, TRUE);
        if (!version || version_compare(version, newest_version) <= 0)
            continue;
        gboolean prerelease = version->prerelease || json_node_get_boolean(preview);
        if (channel == ER_WINDOWS_UPDATE_STABLE && prerelease)
            continue;
        ErWindowsUpdate *candidate = release_update(release, repository, tag, prerelease, suffix);
        if (candidate) {
            g_clear_pointer(&selected, er_windows_update_free);
            g_clear_pointer(&newest_version, version_free);
            selected = candidate;
            newest_version = g_steal_pointer(&version);
        }
    }
    *update = g_steal_pointer(&selected);
    return TRUE;
}

gboolean er_windows_update_select(const char *json, gssize length, const char *repository,
                                  const char *current_version, ErWindowsUpdateChannel channel,
                                  ErWindowsUpdate **update, GError **error)
{
    return er_windows_update_select_for_edition(json, length, repository, current_version, channel,
                                                ER_WINDOWS_UPDATE_GTK, update, error);
}

void er_windows_update_free(ErWindowsUpdate *update)
{
    if (!update)
        return;
    g_free(update->tag);
    g_free(update->download_url);
    g_free(update->sha256);
    g_free(update->checksums_url);
    g_free(update->release_notes);
    g_free(update);
}

const char *er_windows_update_current_version(void)
{
    return ER_APP_VERSION;
}

gboolean er_windows_update_available(void)
{
#ifdef G_OS_WIN32
    g_autoptr(Version) version = parse_version(ER_APP_VERSION, FALSE);
    return version && valid_repository(ER_UPDATE_REPOSITORY);
#else
    return FALSE;
#endif
}

#ifdef G_OS_WIN32

G_DEFINE_AUTO_CLEANUP_FREE_FUNC(HINTERNET, WinHttpCloseHandle, NULL)

static void set_http_error(GError **error, DWORD code, const char *operation)
{
    g_autofree char *message = g_win32_error_message(code);
    g_set_error(error, G_IO_ERROR, code == ERROR_WINHTTP_TIMEOUT ? G_IO_ERROR_TIMED_OUT : G_IO_ERROR_FAILED,
        "%s: %s (WinHTTP %lu)", operation, message, (unsigned long)code);
}

static gboolean number_header(HINTERNET request, const wchar_t *name, DWORD *value)
{
    DWORD size = sizeof *value;
    return WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM | WINHTTP_QUERY_FLAG_NUMBER,
        name, value, &size, WINHTTP_NO_HEADER_INDEX);
}

static void set_status_error(HINTERNET request, const char *repository, DWORD status, GError **error)
{
    DWORD remaining = 0, retry = 0, reset = 0;
    gboolean limited = FALSE;
    if (status == HTTP_STATUS_FORBIDDEN || status == 429) {
        gboolean has_retry = number_header(request, L"Retry-After", &retry);
        gboolean exhausted = number_header(request, L"X-RateLimit-Remaining", &remaining) && !remaining;
        limited = status == 429 || has_retry || exhausted;
    }
    if (limited) {
        gint64 now = g_get_real_time() / G_USEC_PER_SEC;
        number_header(request, L"X-RateLimit-Reset", &reset);
        gint64 again = MAX((gint64)reset, retry ? now + retry : 0);
        if (again > now) {
            g_autoptr(GDateTime) date = g_date_time_new_from_unix_local(again);
            g_autofree char *time = date ? g_date_time_format(date, "%Y-%m-%d %H:%M:%S") : NULL;
            if (time) {
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_BUSY, "GitHub rate limit reached. Try again after %s.", time);
                return;
            }
        }
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "GitHub rate limit reached. Try again later.");
        return;
    }
    g_set_error(error, G_IO_ERROR, status == HTTP_STATUS_NOT_FOUND ? G_IO_ERROR_NOT_FOUND : G_IO_ERROR_FAILED,
        "GitHub releases for %s returned HTTP %lu", repository, (unsigned long)status);
}

static gboolean next_page(HINTERNET request, gboolean *more, GError **error)
{
    DWORD bytes = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Link", NULL, &bytes, WINHTTP_NO_HEADER_INDEX);
    DWORD code = GetLastError();
    *more = FALSE;
    if (code == ERROR_WINHTTP_HEADER_NOT_FOUND)
        return TRUE;
    if (code != ERROR_INSUFFICIENT_BUFFER) {
        set_http_error(error, code, "Read GitHub pagination headers");
        return FALSE;
    }
    g_autofree wchar_t *links = g_malloc0((gsize)bytes + sizeof(wchar_t));
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Link", links, &bytes, WINHTTP_NO_HEADER_INDEX)) {
        set_http_error(error, GetLastError(), "Read GitHub pagination headers");
        return FALSE;
    }
    *more = wcsstr(links, L"rel=\"next\"") != NULL;
    return TRUE;
}

static GBytes *release_page(HINTERNET connection, const char *repository, guint page,
                            GCancellable *cancellable, gboolean *more, GError **error)
{
    static const gsize page_limit = 32 * 1024 * 1024;
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return NULL;
    g_autofree char *api_path = g_strdup_printf("/repos/%s/releases?per_page=30&page=%u", repository, page);
    g_autofree gunichar2 *object = g_utf8_to_utf16(api_path, -1, NULL, NULL, error);
    if (!object)
        return NULL;
    g_auto(HINTERNET) request = WinHttpOpenRequest(connection, L"GET", (const wchar_t *)object,
        NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        set_http_error(error, GetLastError(), "Open GitHub releases request");
        return NULL;
    }
    const wchar_t headers[] = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2026-03-10\r\n";
    if (!WinHttpSendRequest(request, headers, -1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        set_http_error(error, GetLastError(), "Request GitHub releases");
        return NULL;
    }
    DWORD status = 0, status_size = sizeof status;
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX)) {
        set_http_error(error, GetLastError(), "Read GitHub HTTP status");
        return NULL;
    }
    if (status != HTTP_STATUS_OK) {
        set_status_error(request, repository, status, error);
        return NULL;
    }
    if (!next_page(request, more, error))
        return NULL;
    g_autoptr(GByteArray) body = g_byte_array_new();
    for (;;) {
        if (g_cancellable_set_error_if_cancelled(cancellable, error))
            return NULL;
        guint8 buffer[8192];
        DWORD bytes = 0;
        if (!WinHttpReadData(request, buffer, sizeof buffer, &bytes)) {
            set_http_error(error, GetLastError(), "Read GitHub releases response");
            return NULL;
        }
        if (!bytes)
            break;
        if (body->len + (gsize)bytes > page_limit) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "GitHub releases page exceeds 32 MiB");
            return NULL;
        }
        g_byte_array_append(body, buffer, bytes);
    }
    if (!body->len) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "GitHub returned an empty releases response");
        return NULL;
    }
    return g_byte_array_free_to_bytes(g_steal_pointer(&body));
}

static gboolean fetch_releases(const char *repository, const char *current_version, ErWindowsUpdateChannel channel,
                               ErWindowsUpdateEdition edition, GCancellable *cancellable,
                               ErWindowsUpdate **update, GError **error)
{
    g_auto(HINTERNET) session = WinHttpOpen(L"Editroom-Windows-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        set_http_error(error, GetLastError(), "Open WinHTTP session");
        return FALSE;
    }
    DWORD never_redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_ALL;
    if (!WinHttpSetTimeouts(session, 10000, 10000, 15000, 15000) ||
        !WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &never_redirect, sizeof never_redirect) ||
        !WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &decompress, sizeof decompress)) {
        set_http_error(error, GetLastError(), "Configure WinHTTP session");
        return FALSE;
    }
    g_auto(HINTERNET) connection = WinHttpConnect(session, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connection) {
        set_http_error(error, GetLastError(), "Connect to GitHub");
        return FALSE;
    }
    g_autoptr(ErWindowsUpdate) best = NULL;
    gboolean more = TRUE;
    for (guint page = 1; more; page++) {
        g_autoptr(GBytes) response = release_page(connection, repository, page, cancellable, &more, error);
        if (!response)
            return FALSE;
        gsize size;
        const char *json = g_bytes_get_data(response, &size);
        g_autoptr(ErWindowsUpdate) newer = NULL;
        if (!er_windows_update_select_for_edition(json, (gssize)size, repository, best ? best->tag : current_version,
            channel, edition, &newer, error))
            return FALSE;
        if (newer) {
            g_clear_pointer(&best, er_windows_update_free);
            best = g_steal_pointer(&newer);
        }
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
    *update = g_steal_pointer(&best);
    return TRUE;
}
#endif

static void apply_skipped_tag(ErWindowsUpdate **update, const char *skip_tag)
{
    if (*update && g_strcmp0((*update)->tag, skip_tag) == 0)
        g_clear_pointer(update, er_windows_update_free);
}

static gboolean check_version(const char *repository, const char *version, ErWindowsUpdateChannel channel,
                              ErWindowsUpdateEdition edition, const char *skip_tag, GCancellable *cancellable,
                              ErWindowsUpdate **update, GError **error)
{
    if (update)
        *update = NULL;
    g_autoptr(Version) parsed = parse_version(version, FALSE);
    if (!update || !parsed || !valid_repository(repository) || !edition_suffix(edition) ||
        (channel != ER_WINDOWS_UPDATE_STABLE && channel != ER_WINDOWS_UPDATE_BETA)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "A valid version and GitHub repository are required");
        return FALSE;
    }
    if (g_cancellable_set_error_if_cancelled(cancellable, error))
        return FALSE;
#ifdef G_OS_WIN32
    if (!fetch_releases(repository, version, channel, edition, cancellable, update, error))
        return FALSE;
    apply_skipped_tag(update, skip_tag);
    return TRUE;
#else
    (void)skip_tag;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Live Windows update checks require WinHTTP");
    return FALSE;
#endif
}

gboolean er_windows_update_check(ErWindowsUpdateChannel channel, const char *skip_tag,
                                 GCancellable *cancellable, ErWindowsUpdate **update, GError **error)
{
    return er_windows_update_check_for_edition(channel, ER_WINDOWS_UPDATE_GTK, skip_tag, cancellable, update, error);
}

gboolean er_windows_update_check_for_edition(ErWindowsUpdateChannel channel, ErWindowsUpdateEdition edition,
                                             const char *skip_tag, GCancellable *cancellable,
                                             ErWindowsUpdate **update, GError **error)
{
    return check_version(ER_UPDATE_REPOSITORY, ER_APP_VERSION, channel, edition, skip_tag, cancellable, update, error);
}

typedef struct {
    ErWindowsUpdateChannel channel;
    char *skip_tag;
} CheckOptions;

static char check_task_tag;

static void free_check_options(gpointer data)
{
    CheckOptions *options = data;
    g_free(options->skip_tag);
    g_free(options);
}

static void check_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
    const CheckOptions *options = data;
    g_autoptr(GError) error = NULL;
    ErWindowsUpdate *update = NULL;
    if (er_windows_update_check(options->channel, options->skip_tag, cancellable, &update, &error))
        g_task_return_pointer(task, update, (GDestroyNotify)er_windows_update_free);
    else
        g_task_return_error(task, g_steal_pointer(&error));
    (void)source;
}

void er_windows_update_check_async(GObject *source, ErWindowsUpdateChannel channel, const char *skip_tag,
                                   GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data)
{
    g_autoptr(GTask) task = g_task_new(source, cancellable, callback, user_data);
    g_task_set_source_tag(task, &check_task_tag);
    CheckOptions *options = g_new0(CheckOptions, 1);
    options->channel = channel;
    options->skip_tag = g_strdup(skip_tag);
    g_task_set_task_data(task, options, free_check_options);
    g_task_set_return_on_cancel(task, TRUE);
    g_task_run_in_thread(task, check_worker);
}

gboolean er_windows_update_check_finish(GAsyncResult *result, ErWindowsUpdate **update, GError **error)
{
    g_return_val_if_fail(G_IS_TASK(result) && g_async_result_is_tagged(result, &check_task_tag) && update, FALSE);
    g_autoptr(GError) failure = NULL;
    *update = g_task_propagate_pointer(G_TASK(result), &failure);
    if (failure) {
        g_propagate_error(error, g_steal_pointer(&failure));
        return FALSE;
    }
    return TRUE;
}

static const char *const preferences_group = "Updates";

void er_windows_update_preferences_clear(ErWindowsUpdatePreferences *preferences)
{
    g_free(preferences->skip_tag);
    *preferences = (ErWindowsUpdatePreferences){0};
}

void er_windows_update_preferences_read(ErWindowsUpdatePreferences *preferences, GKeyFile *settings)
{
    er_windows_update_preferences_clear(preferences);
    g_autofree char *channel = g_key_file_get_string(settings, preferences_group, "channel", NULL);
    preferences->channel = g_strcmp0(channel, "beta") == 0 ? ER_WINDOWS_UPDATE_BETA : ER_WINDOWS_UPDATE_STABLE;
    preferences->automatic = g_key_file_get_boolean(settings, preferences_group, "automatic", NULL);
    preferences->last_check = MAX(0, g_key_file_get_int64(settings, preferences_group, "last-check", NULL));
    preferences->remind_after = MAX(0, g_key_file_get_int64(settings, preferences_group, "remind-after", NULL));
    g_autofree char *skip = g_key_file_get_string(settings, preferences_group, "skip-tag", NULL);
    g_autoptr(Version) skipped = parse_version(skip, TRUE);
    if (skipped)
        preferences->skip_tag = g_steal_pointer(&skip);
}

void er_windows_update_preferences_write(const ErWindowsUpdatePreferences *preferences, GKeyFile *settings)
{
    g_key_file_set_string(settings, preferences_group, "channel",
        preferences->channel == ER_WINDOWS_UPDATE_BETA ? "beta" : "stable");
    g_key_file_set_boolean(settings, preferences_group, "automatic", preferences->automatic);
    g_key_file_set_int64(settings, preferences_group, "last-check", preferences->last_check);
    g_key_file_set_int64(settings, preferences_group, "remind-after", preferences->remind_after);
    if (preferences->skip_tag)
        g_key_file_set_string(settings, preferences_group, "skip-tag", preferences->skip_tag);
    else
        g_key_file_remove_key(settings, preferences_group, "skip-tag", NULL);
}

gboolean er_windows_update_automatic_due(const ErWindowsUpdatePreferences *preferences, gint64 now)
{
    return preferences->automatic && now > 0 && now >= preferences->remind_after &&
        (preferences->last_check <= 0 || now < preferences->last_check ||
         now - preferences->last_check >= G_TIME_SPAN_DAY / G_TIME_SPAN_SECOND);
}

int er_windows_update_cli_for_edition(int argc, char *const *argv, ErWindowsUpdateEdition edition)
{
    gboolean beta = FALSE;
    g_autofree char *repository = NULL, *version = NULL, *fixture = NULL, *skip = NULL;
    GOptionEntry entries[] = {
        {"beta", 0, 0, G_OPTION_ARG_NONE, &beta, "Include prereleases", NULL},
        {"repo", 0, 0, G_OPTION_ARG_STRING, &repository, "GitHub release repository", "OWNER/REPO"},
        {"current", 0, 0, G_OPTION_ARG_STRING, &version, "Installed release version", "VERSION"},
        {"fixture", 0, 0, G_OPTION_ARG_FILENAME, &fixture, "Read releases from a local JSON fixture", "FILE"},
        {"skip", 0, 0, G_OPTION_ARG_STRING, &skip, "Suppress this release tag", "TAG"},
        {0},
    };
    g_autoptr(GOptionContext) context = g_option_context_new(NULL);
    g_option_context_add_main_entries(context, entries, NULL);
    g_auto(GStrv) args = g_new0(char *, argc + 2);
    args[0] = g_strdup("editroom --check-for-updates");
    for (int i = 0; i < argc; i++)
        args[i + 1] = g_strdup(argv[i]);
    g_autoptr(GError) error = NULL;
    if (!g_option_context_parse_strv(context, &args, &error) || args[1]) {
        g_printerr("%s\n", error ? error->message : "Unexpected argument for --check-for-updates");
        return 2;
    }
    const char *installed = version ? version : ER_APP_VERSION;
    if (!*installed) {
        g_printerr("This build has no release version; supply --current VERSION.\n");
        return 2;
    }
    const char *repo = repository ? repository : ER_UPDATE_REPOSITORY;
    ErWindowsUpdateChannel channel = beta ? ER_WINDOWS_UPDATE_BETA : ER_WINDOWS_UPDATE_STABLE;
    g_autoptr(ErWindowsUpdate) update = NULL;
    gboolean success;
    if (fixture) {
        g_autofree char *json = NULL;
        gsize size;
        success = g_file_get_contents(fixture, &json, &size, &error) &&
            er_windows_update_select_for_edition(json, (gssize)size, repo, installed, channel, edition, &update, &error);
        if (success)
            apply_skipped_tag(&update, skip);
    } else {
        success = check_version(repo, installed, channel, edition, skip, NULL, &update, &error);
    }
    if (!success) {
        g_printerr("Update check failed: %s\n", error->message);
        return 1;
    }
    if (update)
        g_print("Update %s available\n%s\n", update->tag, update->download_url);
    else
        g_print("No update available\n");
    return 0;
}

int er_windows_update_cli(int argc, char *const *argv)
{
    return er_windows_update_cli_for_edition(argc, argv, ER_WINDOWS_UPDATE_GTK);
}
