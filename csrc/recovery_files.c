#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "recovery_files.h"

#include <string.h>

#ifdef G_OS_WIN32
#include <glib/gwin32.h>
#include <windows.h>
#else
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#endif

static guint32 process_id(void)
{
#ifdef G_OS_WIN32
    return GetCurrentProcessId();
#else
    return (guint32)getpid();
#endif
}

static gboolean process_has_exited(guint32 pid)
{
    /* A reused PID or an owner we cannot inspect must be treated as active. */
    if (pid == process_id())
        return FALSE;
#ifdef G_OS_WIN32
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process)
        return GetLastError() == ERROR_INVALID_PARAMETER;
    gboolean exited = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
    CloseHandle(process);
    return exited;
#else
    return kill((pid_t)pid, 0) < 0 && errno == ESRCH;
#endif
}

static guint32 parse_owner(const char *name)
{
    char id[37];
    const char *separator = strchr(name, '-');
    if (!separator || strlen(separator) != sizeof(id) + sizeof(".room") - 1 ||
        !g_str_has_suffix(separator, ".room") ||
        !g_ascii_isdigit(*name) || *name == '0')
        return 0;
    memcpy(id, separator + 1, sizeof(id) - 1);
    id[sizeof(id) - 1] = '\0';
    if (!g_uuid_string_is_valid(id))
        return 0;
    char *end;
    guint64 pid = g_ascii_strtoull(name, &end, 10);
#ifdef G_OS_WIN32
    guint64 limit = G_MAXUINT32;
#else
    guint64 limit = G_MAXINT;
#endif
    return end == separator && pid <= limit ? (guint32)pid : 0;
}

char *er_recovery_path(const char *directory, const char *document_id)
{
    if (!directory || !*directory || !document_id || !g_uuid_string_is_valid(document_id))
        return NULL;
    g_autofree char *name = g_strdup_printf("%" G_GUINT32_FORMAT "-%s.room", process_id(), document_id);
    g_autofree char *absolute = g_canonicalize_filename(directory, NULL);
    return g_build_filename(absolute, name, NULL);
}

GPtrArray *er_recovery_unowned(const char *directory, GError **error)
{
    if (!directory || !*directory) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid recovery directory");
        return NULL;
    }
    g_autofree char *absolute = g_canonicalize_filename(directory, NULL);
    g_autoptr(GFile) root = g_file_new_for_path(absolute);
    g_autoptr(GError) local_error = NULL;
    g_autoptr(GFileEnumerator) files = g_file_enumerate_children(root,
        G_FILE_ATTRIBUTE_STANDARD_NAME "," G_FILE_ATTRIBUTE_STANDARD_TYPE,
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &local_error);
    g_autoptr(GPtrArray) candidates = g_ptr_array_new_with_free_func(g_free);
    if (!files) {
        if (g_error_matches(local_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
            return g_steal_pointer(&candidates);
        g_propagate_error(error, g_steal_pointer(&local_error));
        return NULL;
    }
    for (;;) {
        g_autoptr(GFileInfo) info = g_file_enumerator_next_file(files, NULL, &local_error);
        if (!info)
            break;
        if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR)
            continue;
        const char *name = g_file_info_get_name(info);
        guint32 owner = parse_owner(name);
        if (owner && process_has_exited(owner))
            g_ptr_array_add(candidates, g_build_filename(absolute, name, NULL));
    }
    if (local_error) {
        g_propagate_error(error, g_steal_pointer(&local_error));
        return NULL;
    }
    return g_steal_pointer(&candidates);
}

static gboolean move_snapshot(GFile *source, const char *destination_path, GError **error)
{
#ifdef G_OS_WIN32
    g_autofree char *source_path = g_file_get_path(source);
    g_autofree gunichar2 *from = g_utf8_to_utf16(source_path, -1, NULL, NULL, error);
    if (!from)
        return FALSE;
    g_autofree gunichar2 *to = g_utf8_to_utf16(destination_path, -1, NULL, NULL, error);
    if (!to)
        return FALSE;
    if (MoveFileExW((const wchar_t *)from, (const wchar_t *)to, 0))
        return TRUE;
    DWORD code = GetLastError();
    g_autofree char *message = g_win32_error_message(code);
    GIOErrorEnum kind = G_IO_ERROR_FAILED;
    if (code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS)
        kind = G_IO_ERROR_EXISTS;
    else if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
        kind = G_IO_ERROR_NOT_FOUND;
    g_set_error(error, G_IO_ERROR, kind, "Could not claim recovery file: %s", message);
    return FALSE;
#else
    g_autoptr(GFile) destination = g_file_new_for_path(destination_path);
    return g_file_move(source, destination, G_FILE_COPY_NO_FALLBACK_FOR_MOVE,
                       NULL, NULL, NULL, error);
#endif
}

char *er_recovery_claim_as(const char *directory, const char *path,
                           const char *document_id, GError **error)
{
    if (!directory || !*directory || !path || !g_path_is_absolute(path)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid recovery path");
        return NULL;
    }
    if (!document_id || !g_uuid_string_is_valid(document_id)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid recovery document ID");
        return NULL;
    }
    g_autoptr(GFile) root = g_file_new_for_path(directory);
    g_autoptr(GFile) source = g_file_new_for_path(path);
    g_autoptr(GFile) parent = g_file_get_parent(source);
    g_autofree char *name = g_file_get_basename(source);
    guint32 owner = name ? parse_owner(name) : 0;
    if (!parent || !g_file_equal(parent, root) || !owner) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid recovery path");
        return NULL;
    }
    if (!process_has_exited(owner)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Recovery file is owned by an active process");
        return NULL;
    }
    g_autoptr(GFileInfo) info = g_file_query_info(source, G_FILE_ATTRIBUTE_STANDARD_TYPE,
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, error);
    if (!info)
        return NULL;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid recovery file type");
        return NULL;
    }
    g_autofree char *destination = er_recovery_path(directory, document_id);
    if (!move_snapshot(source, destination, error))
        return NULL;
    return g_strdup(document_id);
}

char *er_recovery_claim(const char *directory, const char *path, GError **error)
{
    g_autofree char *id = g_uuid_string_random();
    return er_recovery_claim_as(directory, path, id, error);
}
