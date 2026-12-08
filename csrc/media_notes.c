#include "media_notes.h"

#include <json-glib/json-glib.h>
#include <gio/gio.h>

static char *notes_file(const char *path)
{
    g_autofree char *directory =
        g_build_filename(g_get_user_data_dir(), "Editroom", "Notes", NULL);
    g_mkdir_with_parents(directory, 0700);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    GError *query_failure = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(file,
        G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_ID_FILE,
        G_FILE_QUERY_INFO_NONE, NULL, &query_failure);
    g_autofree char *stamp = info
        ? g_strdup_printf("%s|%" G_GOFFSET_FORMAT "|%s|%s", path,
            g_file_info_get_attribute_int64(info, G_FILE_ATTRIBUTE_STANDARD_SIZE),
            g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_TIME_MODIFIED)
                ? g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_TIME_MODIFIED) : "",
            g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_ID_FILE)
                ? g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE) : "")
        : (query_failure ? g_strdup_printf("%s|%s", path, query_failure->message) : g_strdup(path));
    g_clear_error(&query_failure);
    g_autofree char *fingerprint =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, stamp, -1);
    g_autofree char *name = g_path_get_basename(path);
    char *dot = strrchr(name, '.');
    if (dot && dot != name)
        *dot = '\0';
    g_autofree char *leaf = g_strconcat(name, "-", fingerprint, ".json", NULL);
    return g_build_filename(directory, leaf, NULL);
}

static JsonNode *notes_read(const char *path, char **diagnosis)
{
    g_autofree char *file = notes_file(path);
    g_autoptr(JsonParser) parser = json_parser_new();
    GError *failure = NULL;
    if (!g_file_test(file, G_FILE_TEST_EXISTS)) {
        if (diagnosis)
            *diagnosis = g_strdup_printf("missing %s", file);
        return NULL;
    }
    if (!json_parser_load_from_file(parser, file, &failure)) {
        if (diagnosis)
            *diagnosis = failure ? g_strdup(failure->message) : g_strdup("parse failed");
        g_clear_error(&failure);
        return NULL;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        if (diagnosis)
            *diagnosis = g_strdup("root is not an object");
        return NULL;
    }
    return json_node_copy(root);
}

char *er_media_notes_load(const char *path)
{
    g_autoptr(JsonNode) note = notes_read(path, NULL);
    JsonObject *object = note && JSON_NODE_HOLDS_OBJECT(note) ? json_node_get_object(note) : NULL;
    const char *text = object ? json_object_get_string_member(object, "text") : NULL;
    return text && *text ? g_strdup(text) : NULL;
}

gboolean er_media_notes_save(const char *path, const char *text, const char *by, GError **error)
{
    g_autofree char *trimmed = text ? g_strstrip(g_strdup(text)) : NULL;
    if (!trimmed || !*trimmed) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "Give notes: what's in it, with times.");
        return FALSE;
    }
    if (strlen(trimmed) > ER_MEDIA_NOTES_MAX)
        trimmed[ER_MEDIA_NOTES_MAX] = '\0';
    g_autofree char *file = notes_file(path);
    g_autoptr(JsonBuilder) builder = json_builder_new();
    json_builder_begin_object(builder);
    json_builder_set_member_name(builder, "text");
    json_builder_add_string_value(builder, trimmed);
    json_builder_set_member_name(builder, "by");
    if (by && *by)
        json_builder_add_string_value(builder, by);
    else
        json_builder_add_null_value(builder);
    json_builder_set_member_name(builder, "date");
    g_autofree char *date = g_date_time_format(g_date_time_new_now_local(), "%Y-%m-%dT%H:%M:%S%z");
    json_builder_add_string_value(builder, date);
    json_builder_end_object(builder);
    g_autoptr(JsonGenerator) generator = json_generator_new();
    json_generator_set_root(generator, json_builder_get_root(builder));
    json_generator_set_pretty(generator, FALSE);
    g_autofree char *json = json_generator_to_data(generator, NULL);
    return g_file_set_contents_full(file, json, -1, G_FILE_SET_CONTENTS_DURABLE, 0600, error);
}
