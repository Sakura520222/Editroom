#include "captions_internal.h"

#include "clip_time.h"

#include <gio/gio.h>
#include <math.h>
#include <string.h>

typedef struct {
    gboolean words;
    GPtrArray *cues;
} CaptionSource;

struct ErCaptionData {
    gboolean active;
    ErCaptionStyle style;
    GHashTable *sources;
    JsonArray *fixes;
    JsonObject *track_extra;
};

static const ErCaptionStyle default_style = {
    .size = 64, .y = 0.78, .highlight = TRUE, .outline = TRUE,
    .text_color = {1, 1, 1, 1}, .highlight_color = {1, 0.84, 0.25, 1},
    .outline_color = {0, 0, 0, 1}
};

static gboolean caption_error(GError **error, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, message);
    return FALSE;
}

static gboolean same_id(const char *first, const char *second)
{
    return first && second && g_ascii_strcasecmp(first, second) == 0;
}

static JsonNode *member(JsonObject *object, const char *key)
{
    JsonNode *value = object ? json_object_get_member(object, key) : NULL;
    return value && !JSON_NODE_HOLDS_NULL(value) ? value : NULL;
}

static JsonObject *object_of(JsonNode *node)
{
    return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
}

static JsonArray *array_of(JsonNode *node)
{
    return node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
}

static const char *string_of(JsonNode *node)
{
    return node && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : NULL;
}

static double number(JsonObject *object, const char *key, double fallback)
{
    JsonNode *node = member(object, key);
    if (!node)
        return fallback;
    GType type = json_node_get_value_type(node);
    return type == G_TYPE_INT64 || type == G_TYPE_DOUBLE ? json_node_get_double(node) : NAN;
}

static gboolean read_bool(JsonObject *object, const char *key, gboolean *value)
{
    JsonNode *node = member(object, key);
    if (!node)
        return TRUE;
    if (json_node_get_value_type(node) != G_TYPE_BOOLEAN)
        return FALSE;
    *value = json_node_get_boolean(node);
    return TRUE;
}

static gboolean unit(double value)
{
    return value >= 0 && value <= 1;
}

static gboolean valid_color(ErColor color)
{
    return unit(color.r) && unit(color.g) && unit(color.b) && unit(color.a);
}

static gboolean style_valid(const ErCaptionStyle *style)
{
    return style->size > 0 && style->size <= 1000 && unit(style->y) &&
           valid_color(style->text_color) && valid_color(style->highlight_color) &&
           valid_color(style->outline_color);
}

static gboolean equal_color(ErColor first, ErColor second)
{
    return first.r == second.r && first.g == second.g &&
           first.b == second.b && first.a == second.a;
}

static gboolean read_color(JsonObject *style, const char *key, ErColor *color)
{
    JsonNode *node = member(style, key);
    if (!node)
        return TRUE;
    JsonObject *value = object_of(node);
    if (!value)
        return FALSE;
    *color = (ErColor){number(value, "r", NAN), number(value, "g", NAN),
                       number(value, "b", NAN), number(value, "a", NAN)};
    return valid_color(*color);
}

static void cue_free(gpointer data)
{
    ErCaptionCue *cue = data;
    g_free(cue->text);
    g_free(cue);
}

static void free_source(gpointer data)
{
    CaptionSource *source = data;
    g_ptr_array_unref(source->cues);
    g_free(source);
}

static ErCaptionCue *make_cue(double start, double end, const char *text)
{
    ErCaptionCue *cue = g_new(ErCaptionCue, 1);
    *cue = (ErCaptionCue){start, end, g_strdup(text)};
    return cue;
}

static ErCaptionData *data_new(void)
{
    ErCaptionData *data = g_new0(ErCaptionData, 1);
    data->style = default_style;
    data->sources = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_source);
    return data;
}

ErCaptionData *er_caption_data_copy(const ErCaptionData *data)
{
    if (!data)
        return NULL;
    ErCaptionData *copy = data_new();
    copy->active = data->active;
    copy->style = data->style;
    if (data->fixes)
        copy->fixes = json_array_ref(data->fixes);
    if (data->track_extra)
        copy->track_extra = json_object_ref(data->track_extra);
    GHashTableIter iterator;
    gpointer key, value;
    g_hash_table_iter_init(&iterator, data->sources);
    while (g_hash_table_iter_next(&iterator, &key, &value)) {
        const CaptionSource *original = value;
        CaptionSource *source = g_new(CaptionSource, 1);
        *source = (CaptionSource){original->words, g_ptr_array_ref(original->cues)};
        g_hash_table_insert(copy->sources, g_strdup(key), source);
    }
    return copy;
}

void er_caption_data_free(ErCaptionData *data)
{
    if (data) {
        g_hash_table_unref(data->sources);
        g_clear_pointer(&data->fixes, json_array_unref);
        g_clear_pointer(&data->track_extra, json_object_unref);
        g_free(data);
    }
}

static CaptionSource *source_for(const ErCaptionData *data, const char *asset_id)
{
    if (!data || !asset_id)
        return NULL;
    g_autofree char *key = g_ascii_strdown(asset_id, -1);
    return g_hash_table_lookup(data->sources, key);
}

static gboolean valid_cue(double start, double end, const char *text)
{
    return start >= 0 && isfinite(end) && end > start &&
           text && g_utf8_validate(text, -1, NULL);
}

static gint compare_cues(gconstpointer left, gconstpointer right)
{
    const ErCaptionCue *a = *(ErCaptionCue *const *)left;
    const ErCaptionCue *b = *(ErCaptionCue *const *)right;
    return (a->start > b->start) - (a->start < b->start);
}

static GPtrArray *read_cues(JsonArray *items, GError **error)
{
    if (!items) {
        caption_error(error, "字幕计时列表无效。");
        return NULL;
    }
    g_autoptr(GPtrArray) cues = g_ptr_array_new_with_free_func(cue_free);
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *value = object_of(json_array_get_element(items, i));
        double start = number(value, "start", NAN), end = number(value, "end", NAN);
        const char *text = string_of(member(value, "text"));
        if (!valid_cue(start, end, text)) {
            caption_error(error, "字幕时间或文字无效。");
            return NULL;
        }
        g_ptr_array_add(cues, make_cue(start, end, text));
    }
    g_ptr_array_sort(cues, compare_cues);
    return g_steal_pointer(&cues);
}

static gboolean read_fixes(JsonArray *fixes)
{
    if (!fixes || json_array_get_length(fixes) % 2)
        return FALSE;
    for (guint i = 0; i < json_array_get_length(fixes); i += 2) {
        const char *id = string_of(json_array_get_element(fixes, i));
        JsonArray *entries = array_of(json_array_get_element(fixes, i + 1));
        if (!id || !g_uuid_string_is_valid(id) || !entries)
            return FALSE;
        for (guint j = 0; j < json_array_get_length(entries); j++) {
            JsonObject *entry = object_of(json_array_get_element(entries, j));
            const char *text = string_of(member(entry, "text"));
            double start = number(entry, "start", NAN);
            gboolean merged = FALSE;
            if (!isfinite(start) || start < 0 || !text || !g_utf8_validate(text, -1, NULL) ||
                !read_bool(entry, "merged", &merged))
                return FALSE;
        }
    }
    return TRUE;
}

static gboolean read_track(ErCaptionData *data, JsonObject *track)
{
    JsonObject *style = object_of(member(track, "style"));
    if (!track || (member(track, "style") && !style))
        return FALSE;
    ErCaptionStyle *value = &data->style;
    value->size = number(style, "size", value->size);
    value->y = number(style, "y", value->y);
    if (!read_bool(track, "hidden", &value->hidden) || !read_bool(style, "highlight", &value->highlight) ||
        !read_bool(style, "outline", &value->outline) || !read_color(style, "textColor", &value->text_color) ||
        !read_color(style, "highlightColor", &value->highlight_color) ||
        !read_color(style, "outlineColor", &value->outline_color) || !style_valid(value))
        return FALSE;
    data->active = TRUE;
    data->track_extra = json_object_ref(track);
    return TRUE;
}

gboolean er_caption_read_project(ErProject *project, JsonObject *object, GError **error)
{
    JsonNode *track = member(object, "captions"), *fixes = member(object, "captionFixes");
    JsonNode *sources = member(object, "editroomCaptionSources");
    if (!track && !fixes && !sources)
        return TRUE;
    ErCaptionData *data = data_new();
    project->captions = data;
    if (track && !read_track(data, object_of(track)))
        return caption_error(error, "工程字幕轨道设置无效。");
    if (fixes) {
        JsonArray *array = array_of(fixes);
        if (!read_fixes(array))
            return caption_error(error, "工程字幕纠正数据无效。");
        data->fixes = json_array_ref(array);
    }
    if (!sources)
        return TRUE;
    JsonArray *items = array_of(sources);
    if (!items)
        return caption_error(error, "工程导入字幕列表无效。");
    for (guint i = 0; i < json_array_get_length(items); i++) {
        JsonObject *item = object_of(json_array_get_element(items, i));
        const char *id = string_of(member(item, "assetID"));
        gboolean words = FALSE;
        if (!id || !g_uuid_string_is_valid(id) || source_for(data, id) ||
            !read_bool(item, "wordTiming", &words))
            return caption_error(error, "工程字幕素材标识无效。");
        GPtrArray *cues = read_cues(array_of(member(item, "cues")), error);
        if (!cues)
            return FALSE;
        CaptionSource *source = g_new(CaptionSource, 1);
        *source = (CaptionSource){words, cues};
        g_hash_table_insert(data->sources, g_ascii_strdown(id, -1), source);
    }
    return TRUE;
}

static JsonObject *copy_object(JsonObject *original)
{
    JsonObject *copy = json_object_new();
    if (original) {
        JsonObjectIter iterator;
        const char *name;
        JsonNode *value;
        json_object_iter_init(&iterator, original);
        while (json_object_iter_next(&iterator, &name, &value))
            json_object_set_member(copy, name, json_node_copy(value));
    }
    return copy;
}

static void write_color(JsonObject *style, const char *key, ErColor value)
{
    JsonObject *color = copy_object(object_of(member(style, key)));
    json_object_set_double_member(color, "r", value.r);
    json_object_set_double_member(color, "g", value.g);
    json_object_set_double_member(color, "b", value.b);
    json_object_set_double_member(color, "a", value.a);
    json_object_set_object_member(style, key, color);
}

void er_caption_write_project(const ErProject *project, JsonObject *object)
{
    const ErCaptionData *data = project->captions;
    json_object_remove_member(object, "captions");
    json_object_remove_member(object, "captionFixes");
    json_object_remove_member(object, "editroomCaptionSources");
    if (!data)
        return;
    if (data->active) {
        JsonObject *track = copy_object(data->track_extra);
        JsonObject *style = copy_object(object_of(member(track, "style")));
        const ErCaptionStyle *value = &data->style;
        json_object_set_boolean_member(track, "hidden", value->hidden);
        json_object_set_double_member(style, "size", value->size);
        json_object_set_double_member(style, "y", value->y);
        json_object_set_boolean_member(style, "highlight", value->highlight);
        json_object_set_boolean_member(style, "outline", value->outline);
        write_color(style, "textColor", value->text_color);
        write_color(style, "highlightColor", value->highlight_color);
        write_color(style, "outlineColor", value->outline_color);
        json_object_set_object_member(track, "style", style);
        json_object_set_object_member(object, "captions", track);
    }
    if (data->fixes)
        json_object_set_array_member(object, "captionFixes", json_array_ref(data->fixes));

    g_autoptr(JsonArray) sources = json_array_new();
    for (guint i = 0; i < project->assets->len; i++) {
        const ErAsset *asset = project->assets->pdata[i];
        const CaptionSource *source = source_for(data, asset->id);
        if (!source)
            continue;
        JsonObject *record = json_object_new();
        JsonArray *cues = json_array_new();
        json_object_set_string_member(record, "assetID", asset->id);
        json_object_set_boolean_member(record, "wordTiming", source->words);
        for (guint j = 0; j < source->cues->len; j++) {
            const ErCaptionCue *cue = source->cues->pdata[j];
            JsonObject *item = json_object_new();
            json_object_set_double_member(item, "start", cue->start);
            json_object_set_double_member(item, "end", cue->end);
            json_object_set_string_member(item, "text", cue->text);
            json_array_add_object_element(cues, item);
        }
        json_object_set_array_member(record, "cues", cues);
        json_array_add_object_element(sources, record);
    }
    if (json_array_get_length(sources))
        json_object_set_array_member(object, "editroomCaptionSources", g_steal_pointer(&sources));
}


static const ErClip *caption_target(const ErProject *project, const char *clip_id)
{
    const ErClip *selected = er_project_clip(project, clip_id);
    if (!selected)
        return NULL;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (clip != selected && !same_id(clip->linked_id, selected->linked_id))
            continue;
        const ErTrack *track = er_project_track(project, clip->track_id);
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        if (track && track->kind == ER_AUDIO && !track->locked && asset && asset->has_audio)
            return clip;
    }
    return NULL;
}

const ErAsset *er_project_caption_asset(const ErProject *project, const char *clip_id)
{
    const ErClip *clip = caption_target(project, clip_id);
    return clip ? er_project_asset(project, clip->asset_id) : NULL;
}

gboolean er_project_clip_has_captions(const ErProject *project, const char *clip_id)
{
    const ErClip *clip = caption_target(project, clip_id);
    return clip && clip->captioned && project->captions && project->captions->active;
}

gboolean er_project_set_captioned(ErProject *project, const char *clip_id, gboolean enabled, GError **error)
{
    ErClip *selected = (ErClip *)caption_target(project, clip_id);
    if (!selected)
        return caption_error(error, "请选择未锁定的声音片段或带联动声音的视频片段。");
    if (enabled && !project->captions)
        project->captions = data_new();
    gboolean changed = FALSE;
    if (enabled && !project->captions->active) {
        project->captions->active = TRUE;
        changed = TRUE;
    }
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        const ErTrack *track = er_project_track(project, clip->track_id);
        if ((clip == selected || same_id(clip->linked_id, selected->linked_id)) &&
            track && track->kind == ER_AUDIO && !track->locked && clip->captioned != enabled) {
            clip->captioned = enabled;
            changed = TRUE;
        }
    }
    if (changed && !enabled) {
        for (guint i = 0; i < project->clips->len; i++) {
            const ErClip *clip = project->clips->pdata[i];
            if (clip->captioned)
                return TRUE;
        }
        er_project_remove_caption_track(project);
    }
    return changed;
}

gboolean er_project_remove_caption_track(ErProject *project)
{
    gboolean changed = project->captions && project->captions->active;
    if (project->captions) {
        ErCaptionData *data = project->captions;
        data->active = FALSE;
        data->style = default_style;
        changed |= data->fixes != NULL;
        g_clear_pointer(&data->fixes, json_array_unref);
        g_clear_pointer(&data->track_extra, json_object_unref);
    }
    for (guint i = 0; i < project->clips->len; i++) {
        ErClip *clip = project->clips->pdata[i];
        changed |= clip->captioned;
        clip->captioned = FALSE;
    }
    return changed;
}

gboolean er_project_get_caption_style(const ErProject *project, ErCaptionStyle *style)
{
    gboolean active = project->captions && project->captions->active;
    if (style)
        *style = active ? project->captions->style : default_style;
    return active;
}

gboolean er_project_set_caption_style(ErProject *project, const ErCaptionStyle *style, GError **error)
{
    ErCaptionData *data = project->captions;
    if (!data || !data->active || !style || !style_valid(style))
        return caption_error(error, "字幕轨道设置无效。");
    const ErCaptionStyle *before = &data->style;
    if (before->size == style->size && before->y == style->y &&
        before->hidden == style->hidden && before->highlight == style->highlight &&
        before->outline == style->outline && equal_color(before->text_color, style->text_color) &&
        equal_color(before->highlight_color, style->highlight_color) &&
        equal_color(before->outline_color, style->outline_color))
        return FALSE;
    data->style = *style;
    return TRUE;
}

static gboolean bounded_integer(const char *text, guint limit, guint *number)
{
    if (!text || !*text)
        return FALSE;
    guint value = 0;
    for (const char *p = text; *p; p++) {
        if (!g_ascii_isdigit(*p) || value > limit / 10)
            return FALSE;
        value = value * 10 + (guint)(*p - '0');
        if (value > limit)
            return FALSE;
    }
    *number = value;
    return TRUE;
}

static double timestamp(const char *text)
{
    g_autofree char *value = g_strdup(text);
    char *token = g_strstrip(value);
    token[strcspn(token, " \t")] = '\0';
    g_auto(GStrv) pieces = g_strsplit(token, ":", -1);
    if (g_strv_length(pieces) != 3)
        return NAN;
    char *decimal = strpbrk(pieces[2], ",.");
    if (!decimal || strlen(decimal + 1) != 3)
        return NAN;
    *decimal = '\0';
    guint hours, minutes, seconds, milliseconds;
    if (!bounded_integer(pieces[0], 100000, &hours) || !bounded_integer(pieces[1], 59, &minutes) ||
        !bounded_integer(pieces[2], 59, &seconds) || !bounded_integer(decimal + 1, 999, &milliseconds))
        return NAN;
    return hours * 3600.0 + minutes * 60.0 + seconds + milliseconds / 1000.0;
}

static GPtrArray *parse_srt(const char *text, GError **error)
{
    if (g_str_has_prefix(text, "\xef\xbb\xbf"))
        text += 3;
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (guint i = 0; lines[i]; i++)
        g_strchomp(lines[i]);
    g_autoptr(GPtrArray) cues = g_ptr_array_new_with_free_func(cue_free);
    for (guint i = 0; lines[i];) {
        if (!*lines[i]) {
            i++;
            continue;
        }
        if (strspn(lines[i], "0123456789") == strlen(lines[i]))
            i++;
        char *arrow = lines[i] ? strstr(lines[i], "-->") : NULL;
        if (!arrow) {
            caption_error(error, "SRT 字幕缺少开始和结束时间。");
            return NULL;
        }
        *arrow = '\0';
        double start = timestamp(lines[i]), end = timestamp(arrow + 3);
        g_autoptr(GString) cue = g_string_new(NULL);
        for (i++; lines[i] && *lines[i]; i++) {
            if (cue->len)
                g_string_append_c(cue, '\n');
            g_string_append(cue, lines[i]);
        }
        if (!cue->len || !valid_cue(start, end, cue->str)) {
            caption_error(error, "SRT 字幕包含无效的时间或空行。");
            return NULL;
        }
        g_ptr_array_add(cues, make_cue(start, end, cue->str));
    }
    g_ptr_array_sort(cues, compare_cues);
    return g_steal_pointer(&cues);
}

static gboolean import_captions(ErProject *project, const char *clip_id, const char *filename,
                                gboolean words, GError **error)
{
    const ErAsset *asset = er_project_caption_asset(project, clip_id);
    if (!asset)
        return caption_error(error, "请选择未锁定的声音片段或带联动声音的视频片段。");
    g_autoptr(GFile) file = g_file_new_for_path(filename);
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_SIZE ","
                                                G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                                G_FILE_QUERY_INFO_NONE, NULL, error);
    if (!info)
        return FALSE;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR)
        return caption_error(error, "字幕来源必须为普通文件。");
    const gsize bytes_limit = 16 * 1024 * 1024;
    if (g_file_info_get_size(info) > (goffset)bytes_limit)
        return caption_error(error, "字幕文件大于 16 MB。");
    g_autofree char *text = NULL;
    gsize size = 0;
    if (!g_file_get_contents(filename, &text, &size, error))
        return FALSE;
    if (size > bytes_limit || !g_utf8_validate(text, size, NULL))
        return caption_error(error, "字幕文件必须为 UTF-8 且不超过 16 MB。");

    g_autoptr(GPtrArray) cues = NULL;
    if (words) {
        g_autoptr(JsonParser) parser = json_parser_new();
        if (!json_parser_load_from_data(parser, text, size, error))
            return FALSE;
        JsonObject *transcript = object_of(json_parser_get_root(parser));
        cues = read_cues(array_of(member(transcript, "words")), error);
    } else {
        cues = parse_srt(text, error);
    }
    if (!cues)
        return FALSE;
    if (!cues->len)
        return caption_error(error, "字幕文件里没有可导入的字幕。");
    if (!project->captions)
        project->captions = data_new();
    CaptionSource *source = g_new(CaptionSource, 1);
    *source = (CaptionSource){words, g_steal_pointer(&cues)};
    g_hash_table_replace(project->captions->sources, g_ascii_strdown(asset->id, -1), source);
    er_project_set_captioned(project, clip_id, TRUE, NULL);
    return TRUE;
}

gboolean er_project_import_srt(ErProject *project, const char *clip_id, const char *filename, GError **error)
{
    return import_captions(project, clip_id, filename, FALSE, error);
}

gboolean er_project_import_caption_words(ErProject *project, const char *clip_id, const char *filename, GError **error)
{
    return import_captions(project, clip_id, filename, TRUE, error);
}

const GPtrArray *er_project_caption_cues(const ErProject *project, const char *asset_id)
{
    const CaptionSource *source = source_for(project->captions, asset_id);
    return source ? source->cues : NULL;
}

static JsonArray *fixes_for(const ErCaptionData *data, const char *asset_id)
{
    if (!data || !data->fixes)
        return NULL;
    for (guint i = 0; i + 1 < json_array_get_length(data->fixes); i += 2)
        if (same_id(asset_id, string_of(json_array_get_element(data->fixes, i))))
            return array_of(json_array_get_element(data->fixes, i + 1));
    return NULL;
}

void er_caption_transfer(ErCaptionData **destination, const ErCaptionData *source,
                          const char *source_id, const char *destination_id, gboolean activate)
{
    if (!source)
        return;
    const CaptionSource *input = source_for(source, source_id);
    JsonArray *fixes = fixes_for(source, source_id);
    activate = activate && source->active;
    if (!input && !fixes && !activate)
        return;
    if (!*destination)
        *destination = data_new();
    ErCaptionData *data = *destination;
    if (activate && !data->active) {
        data->active = TRUE;
        data->style = source->style;
        g_clear_pointer(&data->track_extra, json_object_unref);
        if (source->track_extra)
            data->track_extra = json_object_ref(source->track_extra);
    }
    gboolean occupied = source_for(data, destination_id) != NULL;
    if (input && !occupied) {
        CaptionSource *copy = g_new(CaptionSource, 1);
        *copy = (CaptionSource){input->words, g_ptr_array_ref(input->cues)};
        g_hash_table_insert(data->sources, g_ascii_strdown(destination_id, -1), copy);
    }
    if (fixes && !occupied && !fixes_for(data, destination_id)) {
        JsonArray *merged = json_array_new();
        for (guint i = 0; data->fixes && i < json_array_get_length(data->fixes); i++)
            json_array_add_element(merged, json_node_copy(json_array_get_element(data->fixes, i)));
        json_array_add_string_element(merged, destination_id);
        json_array_add_array_element(merged, json_array_ref(fixes));
        g_clear_pointer(&data->fixes, json_array_unref);
        data->fixes = merged;
    }
}

static JsonObject *word_fix(JsonArray *fixes, double start)
{
    for (guint i = 0; fixes && i < json_array_get_length(fixes); i++) {
        JsonObject *entry = object_of(json_array_get_element(fixes, i));
        if (fabs(number(entry, "start", NAN) - start) < 0.0005)
            return entry;
    }
    return NULL;
}

const char *er_project_caption_cue_text(const ErProject *project, const char *asset_id,
                                       const ErCaptionCue *cue)
{
    const CaptionSource *source = source_for(project->captions, asset_id);
    if (source && source->words) {
        JsonObject *fix = word_fix(fixes_for(project->captions, asset_id), cue->start);
        const char *text = string_of(member(fix, "text"));
        if (text)
            return text;
    }
    return cue->text;
}

static void add_fix(JsonArray *array, double start, const char *text, gboolean merged)
{
    JsonObject *fix = json_object_new();
    json_object_set_double_member(fix, "start", start);
    json_object_set_string_member(fix, "text", text);
    if (merged)
        json_object_set_boolean_member(fix, "merged", TRUE);
    json_array_add_object_element(array, fix);
}

static void replace_fix(ErCaptionData *data, const char *asset_id, double start, const char *text,
                        gboolean merged)
{
    JsonArray *result = json_array_new();
    JsonArray *old = fixes_for(data, asset_id);
    for (guint i = 0; data->fixes && i < json_array_get_length(data->fixes); i += 2) {
        JsonNode *key = json_array_get_element(data->fixes, i);
        if (!same_id(asset_id, string_of(key))) {
            json_array_add_element(result, json_node_copy(key));
            json_array_add_element(result, json_node_copy(json_array_get_element(data->fixes, i + 1)));
        }
    }
    JsonArray *changed = json_array_new();
    gboolean added = FALSE;
    for (guint i = 0; old && i < json_array_get_length(old); i++) {
        JsonNode *entry = json_array_get_element(old, i);
        double position = number(object_of(entry), "start", NAN);
        if (!added && position >= start) {
            add_fix(changed, start, text, merged);
            added = TRUE;
        }
        if (fabs(position - start) >= 0.0005)
            json_array_add_element(changed, json_node_copy(entry));
    }
    if (!added)
        add_fix(changed, start, text, merged);
    json_array_add_string_element(result, asset_id);
    json_array_add_array_element(result, changed);
    g_clear_pointer(&data->fixes, json_array_unref);
    data->fixes = result;
}

gboolean er_project_set_caption_cue_text(ErProject *project, const char *asset_id,
                                         double source_start, const char *text, GError **error)
{
    ErCaptionData *data = project->captions;
    const CaptionSource *source = source_for(data, asset_id);
    if (!source || !isfinite(source_start) || source_start < 0 || !text || !g_utf8_validate(text, -1, NULL))
        return caption_error(error, "字幕文字或来源无效。");
    for (guint i = 0; i < source->cues->len; i++) {
        const ErCaptionCue *cue = source->cues->pdata[i];
        if (fabs(cue->start - source_start) >= 0.0005)
            continue;
        if (g_str_equal(er_project_caption_cue_text(project, asset_id, cue), text))
            return FALSE;
        if (source->words) {
            replace_fix(data, asset_id, cue->start, text, FALSE);
        } else {
            CaptionSource *copy = g_new(CaptionSource, 1);
            *copy = (CaptionSource){FALSE, g_ptr_array_new_with_free_func(cue_free)};
            for (guint j = 0; j < source->cues->len; j++) {
                const ErCaptionCue *item = source->cues->pdata[j];
                g_ptr_array_add(copy->cues, make_cue(item->start, item->end, j == i ? text : item->text));
            }
            g_hash_table_replace(data->sources, g_ascii_strdown(asset_id, -1), copy);
        }
        return TRUE;
    }
    return caption_error(error, "找不到指定时刻的字幕。");
}


static void timeline_caption_free(gpointer value)
{
    ErTimelineCaption *caption = value;
    g_free(caption->text);
    g_free(caption->asset_id);
    g_array_unref(caption->source_starts);
    g_array_unref(caption->word_spans);
    g_free(caption);
}

static ErTimelineCaption *make_caption(double start, double end)
{
    ErTimelineCaption *caption = g_new0(ErTimelineCaption, 1);
    caption->start = start;
    caption->end = end;
    caption->word_spans = g_array_new(FALSE, FALSE, sizeof(ErCaptionWordSpan));
    caption->source_starts = g_array_new(FALSE, FALSE, sizeof(double));
    return caption;
}

static double timeline_at_source(const ErClip *clip, double time)
{
    return CLAMP(clip->start + er_clip_timeline_span(clip, clip->source_start, time),
                 clip->start, clip->start + clip->duration);
}

static gboolean has_text(const char *text)
{
    for (const char *p = text; *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return TRUE;
    return FALSE;
}

static void append_subrip(GPtrArray *result, const CaptionSource *source, const ErClip *clip, double last)
{
    for (guint i = 0; i < source->cues->len; i++) {
        const ErCaptionCue *cue = source->cues->pdata[i];
        if (cue->start >= last)
            break;
        double start = timeline_at_source(clip, MAX(cue->start, clip->source_start));
        double end = timeline_at_source(clip, MIN(cue->end, last));
        if (end > start && has_text(cue->text)) {
            ErTimelineCaption *caption = make_caption(start, end);
            caption->text = g_strdup(cue->text);
            g_array_append_val(caption->source_starts, cue->start);
            g_ptr_array_add(result, caption);
        }
    }
}

typedef struct {
    double start, end, source, covered;
    char *text;
    GArray *sources;
} SpeechWord;

static void speech_word_free(gpointer value)
{
    SpeechWord *word = value;
    g_free(word->text);
    g_array_unref(word->sources);
    g_free(word);
}

static SpeechWord *word_new(double start, double end, double source, const char *text)
{
    SpeechWord *word = g_new(SpeechWord, 1);
    *word = (SpeechWord){start, end, source, source, g_strdup(text),
                         g_array_new(FALSE, FALSE, sizeof(double))};
    g_array_append_val(word->sources, source);
    return word;
}

static GPtrArray *map_speech(const CaptionSource *source, const ErClip *clip, JsonArray *fixes, double last)
{
    g_autoptr(GPtrArray) mapped = g_ptr_array_new_with_free_func(speech_word_free);
    double previous = NAN;
    for (guint i = 0; i < source->cues->len; i++) {
        const ErCaptionCue *cue = source->cues->pdata[i];
        double middle = (cue->start + cue->end) * 0.5;
        if (middle < clip->source_start || middle >= last)
            continue;
        double start = timeline_at_source(clip, MAX(cue->start, clip->source_start));
        double end = timeline_at_source(clip, MIN(cue->end, last));
        JsonObject *fix = word_fix(fixes, cue->start);
        gboolean merged = FALSE;
        read_bool(fix, "merged", &merged);
        if (merged) {
            SpeechWord *word = mapped->len ? mapped->pdata[mapped->len - 1] : NULL;
            if (word && word->covered == previous) {
                word->end = MAX(word->end, end);
                word->covered = cue->start;
                g_array_append_val(word->sources, cue->start);
            }
        } else {
            const char *text = fix ? string_of(member(fix, "text")) : cue->text;
            if (text && end > start && has_text(text))
                g_ptr_array_add(mapped, word_new(start, end, cue->start, text));
        }
        previous = cue->start;
    }

    GPtrArray *words = g_ptr_array_new_with_free_func(speech_word_free);
    for (guint i = 0; i < mapped->len; i++) {
        const SpeechWord *entry = mapped->pdata[i];
        g_auto(GStrv) parts = g_strsplit_set(entry->text, " \t\r\n", -1);
        double weight = 0;
        for (guint n = 0; parts[n]; n++)
            if (*parts[n])
                weight += g_utf8_strlen(parts[n], -1) + 1;
        double at = entry->start;
        for (guint n = 0; parts[n]; n++) {
            if (*parts[n]) {
                double duration = (entry->end - entry->start) * (g_utf8_strlen(parts[n], -1) + 1) / weight;
                SpeechWord *word = word_new(at, at + duration, entry->source, parts[n]);
                g_array_set_size(word->sources, 0);
                g_array_append_vals(word->sources, entry->sources->data, entry->sources->len);
                g_ptr_array_add(words, word);
                at += duration;
            }
        }
    }
    return words;
}

static void append_phrase(GPtrArray *result, const GPtrArray *words, guint begin, guint end, double clip_end)
{
    const SpeechWord *first = words->pdata[begin], *last = words->pdata[end - 1];
    double next = end < words->len ? ((const SpeechWord *)words->pdata[end])->start : clip_end;
    double held_end = MIN(MIN(next, clip_end), MAX(last->end + 0.25, first->start + 0.6));
    ErTimelineCaption *caption = make_caption(first->start, MAX(last->end, held_end));
    g_autoptr(GString) text = g_string_new(NULL);
    for (guint i = begin; i < end; i++) {
        const SpeechWord *word = words->pdata[i];
        if (text->len)
            g_string_append_c(text, ' ');
        ErCaptionWordSpan span = {word->start, word->end, (guint)text->len, 0};
        g_string_append(text, word->text);
        span.end_byte = (guint)text->len;
        g_array_append_val(caption->word_spans, span);
        for (guint j = 0; j < word->sources->len; j++) {
            double source = g_array_index(word->sources, double, j);
            gboolean found = FALSE;
            for (guint k = 0; k < caption->source_starts->len; k++)
                found |= g_array_index(caption->source_starts, double, k) == source;
            if (!found)
                g_array_append_val(caption->source_starts, source);
        }
    }
    caption->text = g_string_free(g_steal_pointer(&text), FALSE);
    g_ptr_array_add(result, caption);
}

static void append_word_run(GPtrArray *result, const GPtrArray *words, guint begin, guint end, double clip_end)
{
    guint count = end - begin;
    const SpeechWord *first = words->pdata[begin], *last = words->pdata[end - 1];
    g_autofree guint *lengths = g_new(guint, count);
    guint chars = 0;
    for (guint i = 0; i < count; i++) {
        const SpeechWord *word = words->pdata[begin + i];
        chars += (i != 0) + (guint)g_utf8_strlen(word->text, -1);
        lengths[i] = chars;
    }
    guint phrases = (guint)MIN(count, MAX(1.0, MAX(ceil(chars / 26.0), ceil((last->end - first->start) / 2.6))));
    guint from = 0;
    for (guint part = 1; part < phrases; part++) {
        guint selected = G_MAXUINT;
        double target = chars * (double)part / phrases;
        double best = INFINITY;
        for (guint i = from; i < count - (phrases - part); i++) {
            if (lengths[i] > target + 6 + best)
                break;
            const SpeechWord *word = words->pdata[begin + i], *next = words->pdata[begin + i + 1];
            if (word->source == next->source)
                continue;
            double score = fabs(lengths[i] - target) - (g_str_has_suffix(word->text, ",") ? 6.0 : 0.0);
            if (score < best) {
                best = score;
                selected = i + 1;
            }
        }
        if (selected == G_MAXUINT)
            break;
        append_phrase(result, words, begin + from, begin + selected, clip_end);
        from = selected;
    }
    append_phrase(result, words, begin + from, end, clip_end);
}

static void append_speech(GPtrArray *result, const CaptionSource *source, const ErClip *clip,
                          JsonArray *fixes, double last)
{
    g_autoptr(GPtrArray) words = map_speech(source, clip, fixes, last);
    for (guint begin = 0; begin < words->len;) {
        guint end = begin + 1;
        for (; end < words->len; end++) {
            const SpeechWord *previous = words->pdata[end - 1], *next = words->pdata[end];
            if (next->start - previous->end >= 0.5 || g_str_has_suffix(previous->text, ".") ||
                g_str_has_suffix(previous->text, "?") || g_str_has_suffix(previous->text, "!"))
                break;
        }
        append_word_run(result, words, begin, end, clip->start + clip->duration);
        begin = end;
    }
}

static gint compare_timeline_captions(gconstpointer left, gconstpointer right)
{
    const ErTimelineCaption *a = *(ErTimelineCaption *const *)left;
    const ErTimelineCaption *b = *(ErTimelineCaption *const *)right;
    return (a->start > b->start) - (a->start < b->start);
}

static GPtrArray *caption_layout(const ErProject *project, gboolean include_hidden)
{
    GPtrArray *result = g_ptr_array_new_with_free_func(timeline_caption_free);
    const ErCaptionData *data = project->captions;
    if (!data || !data->active || (data->style.hidden && !include_hidden))
        return result;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (!clip->captioned || clip->reversed || clip->freeze || clip->kind != ER_CLIP_MEDIA)
            continue;
        const ErTrack *track = er_project_track(project, clip->track_id);
        const CaptionSource *source = source_for(data, clip->asset_id);
        if (!track || track->kind != ER_AUDIO || !source)
            continue;
        double last = clip->source_start + er_clip_source_length(clip);
        guint begin = result->len;
        if (source->words)
            append_speech(result, source, clip, fixes_for(data, clip->asset_id), last);
        else
            append_subrip(result, source, clip, last);
        for (guint j = begin; j < result->len; j++) {
            ErTimelineCaption *caption = result->pdata[j];
            caption->asset_id = g_strdup(clip->asset_id);
        }
    }
    g_ptr_array_sort(result, compare_timeline_captions);
    for (guint i = 1; i < result->len; i++) {
        ErTimelineCaption *previous = result->pdata[i - 1];
        const ErTimelineCaption *next = result->pdata[i];
        previous->end = MIN(previous->end, next->start);
    }
    return result;
}

GPtrArray *er_project_caption_layout(const ErProject *project)
{
    return caption_layout(project, FALSE);
}

GPtrArray *er_project_caption_edit_layout(const ErProject *project)
{
    return caption_layout(project, TRUE);
}

gboolean er_project_set_caption_block_text(ErProject *project, const ErTimelineCaption *block,
                                           const char *text, GError **error)
{
    if (!block || !block->asset_id || !block->source_starts || !block->source_starts->len ||
        !text || !g_utf8_validate(text, -1, NULL))
        return caption_error(error, "字幕文字或来源无效。");
    const CaptionSource *source = source_for(project->captions, block->asset_id);
    if (!source)
        return caption_error(error, "字幕文字或来源无效。");
    /* Validate every captured source before writing any fixes. */
    for (guint i = 0; i < block->source_starts->len; i++) {
        double start = g_array_index(block->source_starts, double, i);
        if (!isfinite(start) || start < 0)
            return caption_error(error, "字幕文字或来源无效。");
        gboolean found = FALSE;
        for (guint j = 0; j < source->cues->len; j++) {
            const ErCaptionCue *cue = source->cues->pdata[j];
            found |= fabs(cue->start - start) < 0.0005;
        }
        if (!found)
            return caption_error(error, "找不到指定时刻的字幕。");
    }
    if (!source->words)
        return er_project_set_caption_cue_text(project, block->asset_id,
            g_array_index(block->source_starts, double, 0), text, error);

    g_autoptr(GPtrArray) parts = g_ptr_array_new_with_free_func(g_free);
    const char *begin = NULL;
    for (const char *p = text;; p = g_utf8_next_char(p)) {
        if (!*p || g_unichar_isspace(g_utf8_get_char(p))) {
            if (begin)
                g_ptr_array_add(parts, g_strndup(begin, p - begin));
            begin = NULL;
            if (!*p)
                break;
        } else if (!begin) {
            begin = p;
        }
    }
    g_autoptr(GString) joined = g_string_new(NULL);
    for (guint i = 0; i < parts->len; i++) {
        if (i)
            g_string_append_c(joined, ' ');
        g_string_append(joined, parts->pdata[i]);
    }
    for (guint i = 0; i < block->source_starts->len; i++) {
        gboolean one_for_one = parts->len == block->source_starts->len;
        const char *replacement = one_for_one ? parts->pdata[i] : i == 0 ? joined->str : "";
        replace_fix(project->captions, block->asset_id,
                    g_array_index(block->source_starts, double, i), replacement,
                    parts->len && !one_for_one && i > 0);
    }
    return TRUE;
}
