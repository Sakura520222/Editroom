#include "fcpxml.h"
#include "clip_time.h"
#include "clip_transform.h"

#include <gio/gio.h>
#include <libavutil/rational.h>
#include <math.h>
#include <string.h>

typedef struct {
    const ErAsset *asset;
    guint id, format_id;
    char *uri;
} Resource;

typedef struct Item {
    const ErClip *clip;
    const ErTrack *track;
    const Resource *resource;
    gint lane;
    gint64 start, end, source;
    struct Item *audio;
    gboolean absorbed;
} Item;

typedef struct {
    const Item *item;
    gint64 start, end;
} Segment;

static const char *const title_ref = "rTitle";
static const char *const solid_ref = "rSolid";

static AVRational frame_duration(double fps)
{
    const int ntsc[] = {24000, 30000, 60000, 120000};
    for (guint i = 0; i < G_N_ELEMENTS(ntsc); i++) {
        if (fabs(fps - ntsc[i] / 1001.0) < 0.001)
            return (AVRational){1001, ntsc[i]};
    }
    return av_d2q(1 / fps, 1001000);
}

static char *time_at(gint64 frame, AVRational rate)
{
    gint64 num = frame * rate.num;
    gint64 den = rate.den;
    gint64 a = num, b = den;
    while (b) {
        gint64 remainder = a % b;
        a = b;
        b = remainder;
    }
    num /= a;
    den /= a;
    if (den == 1)
        return g_strdup_printf("%" G_GINT64_FORMAT "s", num);
    return g_strdup_printf("%" G_GINT64_FORMAT "/%" G_GINT64_FORMAT "s", num, den);
}

static char *escape_attribute(const char *value)
{
    g_autofree char *valid = g_utf8_make_valid(value, -1);
    g_autoptr(GString) out = g_string_new(NULL);
    for (const char *at = valid; *at; at = g_utf8_next_char(at)) {
        gunichar c = g_utf8_get_char(at);
        switch (c) {
        case '<': g_string_append(out, "&lt;"); break;
        case '>': g_string_append(out, "&gt;"); break;
        case '&': g_string_append(out, "&amp;"); break;
        case '"': g_string_append(out, "&quot;"); break;
        case '\'': g_string_append(out, "&apos;"); break;
        case '\n': g_string_append(out, "&#10;"); break;
        case '\t': g_string_append(out, "&#9;"); break;
        case '\r': g_string_append(out, "&#13;"); break;
        default:
            g_string_append_unichar(out, c < 0x20 || c == 0xFFFE || c == 0xFFFF ? 0xFFFD : c);
            break;
        }
    }
    return g_string_free(g_steal_pointer(&out), FALSE);
}

static gboolean windows_path(const char *path)
{
    return (g_ascii_isalpha(path[0]) && path[1] == ':' && (path[2] == '/' || path[2] == '\\')) ||
           g_str_has_prefix(path, "\\\\");
}

static char *asset_uri(const ErAsset *asset, const ErProject *project)
{
    const char *path = asset->path;
    /* A missing asset can retain its original absolute path from another OS. */
    if (windows_path(path)) {
        g_autofree char *slashes = g_strdup(path);
        g_strdelimit(slashes, "\\", '/');
        const char *normal = g_str_has_prefix(slashes, "//?/") ? slashes + 4 : slashes;
        g_autofree char *encoded = g_uri_escape_string(normal, "/:", FALSE);
        if (g_str_has_prefix(encoded, "//"))
            return g_strconcat("file:", encoded, NULL);
        if (g_str_has_prefix(slashes, "//?/UNC/"))
            return g_strconcat("file://", encoded + 4, NULL);
        return g_strconcat("file:///", encoded, NULL);
    }
    if (g_str_has_prefix(path, "/")) {
        g_autofree char *encoded = g_uri_escape_string(path, "/:", FALSE);
        return g_strconcat(g_str_has_prefix(path, "//") ? "file:" : "file://", encoded, NULL);
    }
    g_autofree char *absolute = g_canonicalize_filename(path, project->directory);
    return g_filename_to_uri(absolute, NULL, NULL);
}

static void resource_free(gpointer data)
{
    Resource *resource = data;
    g_free(resource->uri);
    g_free(resource);
}

static void emit_format(GString *xml, guint id, int width, int height, AVRational rate)
{
    g_autofree char *frame = time_at(1, rate);
    g_string_append_printf(xml, "    <format id=\"r%u\" frameDuration=\"%s\" width=\"%d\" height=\"%d\"",
                           id, frame, width, height);
    if (id == 1)
        g_string_append(xml, " colorSpace=\"1-1-1 (Rec. 709)\"");
    g_string_append(xml, "/>\n");
}

static void emit_resource(GString *xml, const Resource *resource, double sequence_fps)
{
    const ErAsset *asset = resource->asset;
    gboolean video = asset->kind != ER_MEDIA_AUDIO;
    gboolean audio = asset->kind == ER_MEDIA_AUDIO || asset->has_audio;
    double fps = asset->fps > 0 ? asset->fps : sequence_fps;
    AVRational rate = frame_duration(fps);
    gint64 frames = asset->kind == ER_MEDIA_IMAGE ? 0 : MAX(1, (gint64)ceil(asset->duration * fps - 1e-7));
    g_autofree char *duration = time_at(frames, rate);
    g_autofree char *name = escape_attribute(asset->name);
    g_autofree char *uri = escape_attribute(resource->uri);
    g_string_append_printf(xml, "    <asset id=\"r%u\" name=\"%s\" start=\"0s\" duration=\"%s\"",
                           resource->id, name, duration);
    if (video)
        g_string_append_printf(xml, " hasVideo=\"1\" format=\"r%u\"", resource->format_id);
    if (audio)
        g_string_append(xml, " hasAudio=\"1\"");
    g_string_append_printf(xml, ">\n      <media-rep kind=\"original-media\" src=\"%s\"/>\n    </asset>\n", uri);
}

static gint sort_item(gconstpointer lhs, gconstpointer rhs)
{
    const Item *a = *(Item * const *)lhs;
    const Item *b = *(Item * const *)rhs;
    if (a->start != b->start)
        return a->start < b->start ? -1 : 1;
    if (a->lane != b->lane)
        return a->lane < b->lane ? -1 : 1;
    return g_strcmp0(a->clip->id, b->clip->id);
}

static gint sort_marker(gconstpointer lhs, gconstpointer rhs)
{
    const ErMarker *a = *(ErMarker * const *)lhs;
    const ErMarker *b = *(ErMarker * const *)rhs;
    if (a->time != b->time)
        return a->time < b->time ? -1 : 1;
    return g_strcmp0(a->id, b->id);
}

static gboolean has_time_map(const Item *item)
{
    const ErClip *clip = item->clip;
    return item->resource && item->resource->asset->kind != ER_MEDIA_IMAGE &&
           (clip->freeze || clip->reversed || clip->has_ramp || clip->speed != 1);
}

static void link_items(GArray *items, const ErProject *project)
{
    g_autoptr(GHashTable) sound = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                                        (GDestroyNotify)g_ptr_array_unref);
    for (guint i = 0; i < items->len; i++) {
        Item *item = &g_array_index(items, Item, i);
        if (item->lane >= 0 || !item->resource || !item->clip->linked_id ||
            !er_project_track_audible(project, item->track))
            continue;
        g_autofree char *key = g_ascii_strdown(item->clip->linked_id, -1);
        GPtrArray *group = g_hash_table_lookup(sound, key);
        if (!group) {
            group = g_ptr_array_new();
            g_hash_table_insert(sound, g_steal_pointer(&key), group);
        }
        g_ptr_array_add(group, item);
    }
    for (guint i = 0; i < items->len; i++) {
        Item *item = &g_array_index(items, Item, i);
        if (item->lane < 0 || !item->resource || !item->clip->linked_id || item->clip->freeze ||
            item->track->hidden || !item->resource->asset->has_audio)
            continue;
        g_autofree char *key = g_ascii_strdown(item->clip->linked_id, -1);
        GPtrArray *group = g_hash_table_lookup(sound, key);
        for (guint n = 0; group && n < group->len; n++) {
            Item *clip = g_ptr_array_index(group, n);
            if (!clip->absorbed && clip->resource == item->resource && clip->start == item->start &&
                clip->end == item->end && clip->source == item->source &&
                clip->clip->reversed == item->clip->reversed && clip->clip->speed == item->clip->speed &&
                er_clip_same_ramp(clip->clip, item->clip) &&
                (!has_time_map(item) ||
                 (fabs(clip->clip->source_start - item->clip->source_start) < 1e-6 &&
                  fabs(clip->clip->duration - item->clip->duration) < 1e-6))) {
                item->audio = clip;
                clip->absorbed = TRUE;
                break;
            }
        }
    }
}

static void indent(GString *xml, int depth)
{
    g_string_append_printf(xml, "%*s", depth * 2, "");
}

static void emit_time_map(GString *xml, const Item *item, AVRational rate, int depth)
{
    const ErClip *clip = item->clip;
    const ErAsset *asset = item->resource->asset;
    gint64 frames = item->end - item->start;
    const ErRampSample ends[] = {{0, clip->source_start},
        {frames, clip->source_start + er_clip_source_length(clip)}};
    double fps = av_q2d(av_inv_q(rate));
    double asset_fps = asset->fps > 0 ? asset->fps : fps;
    g_autoptr(GArray) samples = clip->has_ramp
        ? er_clip_sample_ramp(clip, fps, frames, 0.01 / asset_fps) : NULL;
    const ErRampSample *points = samples ? (const ErRampSample *)samples->data : ends;
    guint count = samples ? samples->len : G_N_ELEMENTS(ends);
    AVRational source_units = {1, 60000};
    indent(xml, depth);
    g_string_append(xml, "<timeMap>\n");
    for (guint i = 0; i < count; i++) {
        double source = clip->reversed ? asset->duration - points[i].source : points[i].source;
        g_autofree char *time = time_at(points[i].frame, rate);
        g_autofree char *value = time_at(llround(CLAMP(source, 0, asset->duration) *
                                                source_units.den), source_units);
        indent(xml, depth + 1);
        g_string_append_printf(xml, "<timept time=\"%s\" value=\"%s\" interp=\"linear\"/>\n", time, value);
    }
    indent(xml, depth);
    g_string_append(xml, "</timeMap>\n");
}

static char *color_value(ErColor color)
{
    char r[G_ASCII_DTOSTR_BUF_SIZE], g[G_ASCII_DTOSTR_BUF_SIZE];
    char b[G_ASCII_DTOSTR_BUF_SIZE], a[G_ASCII_DTOSTR_BUF_SIZE];
    return g_strdup_printf("%s %s %s %s",
        g_ascii_formatd(r, sizeof r, "%.3f", color.r),
        g_ascii_formatd(g, sizeof g, "%.3f", color.g),
        g_ascii_formatd(b, sizeof b, "%.3f", color.b),
        g_ascii_formatd(a, sizeof a, "%.3f", color.a));
}

static void emit_generator_body(GString *xml, const ErClip *clip, const char *text, int depth)
{
    if (clip->kind == ER_CLIP_SOLID) {
        g_autofree char *rgba = color_value(clip->color);
        indent(xml, depth);
        g_string_append_printf(xml, "<param name=\"Color\" key=\"9999/999166631/999166633/5/999166635\" value=\"%s\"/>\n", rgba);
        return;
    }

    const ErTextStyle *style = &clip->text;
    g_autofree char *font = escape_attribute(*style->font_name ? style->font_name : "Helvetica");
    g_autofree char *rgba = color_value(style->color);
    char size[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(size, sizeof size, "%.3f", style->size);
    indent(xml, depth);
    g_string_append_printf(xml, "<text><text-style ref=\"ts_%s\">%s</text-style></text>\n", clip->id, text);
    indent(xml, depth);
    g_string_append_printf(xml, "<text-style-def id=\"ts_%s\">\n", clip->id);
    indent(xml, depth + 1);
    g_string_append_printf(xml, "<text-style font=\"%s\" fontSize=\"%s\" fontColor=\"%s\"%s alignment=\"center\"/>\n",
                           font, size, rgba, style->bold ? " bold=\"1\"" : "");
    indent(xml, depth);
    g_string_append(xml, "</text-style-def>\n");
}

static void emit_item(GString *xml, const ErProject *project, const Item *item, gint64 offset,
                      AVRational rate, const GString *children, int depth)
{
    const ErClip *clip = item->clip;
    const ErAsset *asset = item->resource ? item->resource->asset : NULL;
    const char *element = clip->kind == ER_CLIP_TEXT ? "title" : (asset ? "asset-clip" : "video");
    gboolean audio = item->lane < 0;
    gboolean enabled = audio ? er_project_track_audible(project, item->track) : !item->track->hidden;
    gboolean retimed = has_time_map(item);
    g_autofree char *at = time_at(offset, rate);
    g_autofree char *length = time_at(item->end - item->start, rate);
    g_autofree char *source = time_at(retimed ? 0 : item->source, rate);
    const char *label = clip->kind == ER_CLIP_TEXT ? clip->text.string : "Solid";
    g_autofree char *name = escape_attribute(asset ? asset->name : label);
    g_autofree char *media_ref = item->resource ? g_strdup_printf("r%u", item->resource->id) : NULL;
    const char *ref = media_ref ? media_ref : (clip->kind == ER_CLIP_TEXT ? title_ref : solid_ref);
    indent(xml, depth);
    g_string_append_printf(xml, "<%s ref=\"%s\" name=\"%s\" offset=\"%s\" start=\"%s\" duration=\"%s\"",
                           element, ref, name, at, source, length);
    if (item->lane)
        g_string_append_printf(xml, " lane=\"%d\"", item->lane);
    if (!enabled)
        g_string_append(xml, " enabled=\"0\"");
    if (asset && audio) {
        if (asset->has_audio && asset->kind == ER_MEDIA_VIDEO)
            g_string_append(xml, " srcEnable=\"audio\"");
        g_string_append(xml, " audioRole=\"dialogue\"");
    } else if (asset && !item->audio && asset->has_audio) {
        g_string_append(xml, " srcEnable=\"video\"");
    }
    const Item *sound = audio ? item : item->audio;
    double gain = sound ? sound->clip->gain_db + sound->track->gain_db : 0;
    gboolean positioned = !audio && er_clip_transform_active(clip);
    if (asset && !retimed && !positioned && fabs(gain) < 0.0005 && (!children || !children->len)) {
        g_string_append(xml, "/>\n");
        return;
    }
    g_string_append(xml, ">\n");
    if (!asset)
        emit_generator_body(xml, clip, name, depth + 1);
    if (retimed)
        emit_time_map(xml, item, rate, depth + 1);
    if (positioned) {
        /* Swift exports the target framing. FCPXML position is expressed in
         * percentages of the frame height with positive Y pointing up. */
        const ErClipTransform *transform = &clip->transform;
        double aspect = (double)project->width / project->height;
        char x[G_ASCII_DTOSTR_BUF_SIZE], y[G_ASCII_DTOSTR_BUF_SIZE], scale[G_ASCII_DTOSTR_BUF_SIZE];
        g_ascii_formatd(x, sizeof(x), "%.3f", CLAMP(transform->x, -8, 8) * 100 * aspect);
        g_ascii_formatd(y, sizeof(y), "%.3f", -CLAMP(transform->y, -8, 8) * 100);
        g_ascii_formatd(scale, sizeof(scale), "%.3f", transform->scale);
        indent(xml, depth + 1);
        g_string_append_printf(xml, "<adjust-transform position=\"%s %s\" scale=\"%s %s\"/>\n",
                               x, y, scale, scale);
    }
    if (fabs(gain) >= 0.0005) {
        char amount[G_ASCII_DTOSTR_BUF_SIZE];
        g_ascii_formatd(amount, sizeof amount, "%.3f", gain);
        indent(xml, depth + 1);
        g_string_append_printf(xml, "<adjust-volume amount=\"%sdB\"/>\n", amount);
    }
    if (children)
        g_string_append_len(xml, children->str, children->len);
    indent(xml, depth);
    g_string_append_printf(xml, "</%s>\n", element);
}

static void emit_gap(GString *xml, const Segment *segment, AVRational rate, const GString *children)
{
    g_autofree char *start = time_at(segment->start, rate);
    g_autofree char *duration = time_at(segment->end - segment->start, rate);
    indent(xml, 5);
    g_string_append_printf(xml, "<gap name=\"Gap\" offset=\"%s\" start=\"0s\" duration=\"%s\"", start, duration);
    if (children->len) {
        g_string_append(xml, ">\n");
        g_string_append_len(xml, children->str, children->len);
        indent(xml, 5);
        g_string_append(xml, "</gap>\n");
    } else {
        g_string_append(xml, "/>\n");
    }
}

static void emit_spine(GString *xml, const ErProject *project, const GArray *segments,
                       const GPtrArray *connected, AVRational rate, guint dissolve)
{
    g_autoptr(GPtrArray) markers = g_ptr_array_new();
    g_ptr_array_extend(markers, project->markers, NULL, NULL);
    g_ptr_array_sort(markers, sort_marker);
    g_autofree char *frame = time_at(1, rate);
    g_autoptr(GString) children = g_string_new(NULL);
    guint next_connected = 0, next_marker = 0;
    const Segment *last = &g_array_index(segments, Segment, segments->len - 1);
    for (guint i = 0; i < segments->len; i++) {
        const Segment *segment = &g_array_index(segments, Segment, i);
        gint64 local = segment->item && !has_time_map(segment->item) ? segment->item->source : 0;
        g_string_truncate(children, 0);
        while (next_connected < connected->len) {
            const Item *item = g_ptr_array_index(connected, next_connected);
            if (item->start >= segment->end)
                break;
            emit_item(children, project, item, local + item->start - segment->start, rate, NULL, 6);
            next_connected++;
        }
        while (next_marker < markers->len) {
            const ErMarker *marker = g_ptr_array_index(markers, next_marker);
            gint64 at = llround(marker->time * project->fps);
            if (at > last->end || (at == last->end && i != segments->len - 1))
                break;
            /* The final frame is the last position at which FCPXML can contain a marker. */
            at = MIN(at, last->end - 1);
            if (at >= segment->end)
                break;
            g_autofree char *start = time_at(local + at - segment->start, rate);
            g_autofree char *name = escape_attribute(*marker->name ? marker->name : "Marker");
            indent(children, 6);
            g_string_append_printf(children, "<marker start=\"%s\" duration=\"%s\" value=\"%s\"/>\n",
                                   start, frame, name);
            next_marker++;
        }
        double first, end;
        if (dissolve && i && segment->item && g_array_index(segments, Segment, i - 1).item &&
            er_project_transition_span(project, segment->item->clip->id, &first, &end)) {
            gint64 frames = MAX(1, llround((end - first) * project->fps));
            AVRational half_frame = {rate.num, 2 * rate.den};
            g_autofree char *offset = time_at(MAX(0, 2 * segment->start - frames), half_frame);
            g_autofree char *duration = time_at(frames, rate);
            /* The Swift interchange writer maps primary-story transitions to
             * Final Cut Pro's built-in Cross Dissolve. */
            g_string_append_printf(xml, "          <transition name=\"Cross Dissolve\" offset=\"%s\" duration=\"%s\">\n"
                "            <filter-video ref=\"r%u\" name=\"Cross Dissolve\"/>\n"
                "          </transition>\n", offset, duration, dissolve);
        }
        if (segment->item)
            emit_item(xml, project, segment->item, segment->start, rate, children, 5);
        else
            emit_gap(xml, segment, rate, children);
    }
}

gboolean er_fcpxml_export(const ErProject *project, const char *path, GError **error)
{
    if (!(project->fps >= 1 && project->fps <= 1000) || project->width < 2 || project->height < 2) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "序列画幅或帧率无效。");
        return FALSE;
    }
    g_autoptr(GFile) target = g_file_new_for_path(path);
    g_autofree char *target_uri = g_file_get_uri(target);
    g_autoptr(GHashTable) resources = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, resource_free);
    g_autoptr(GHashTable) lanes = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_autoptr(GArray) items = g_array_sized_new(FALSE, FALSE, sizeof(Item), project->clips->len);
    g_autoptr(GPtrArray) primary = g_ptr_array_new();
    g_autoptr(GPtrArray) connected = g_ptr_array_new();
    g_autoptr(GArray) segments = g_array_new(FALSE, FALSE, sizeof(Segment));
    AVRational rate = frame_duration(project->fps);
    guint next_id = 2;
    gboolean has_title = FALSE, has_solid = FALSE;
    gint64 period = 1;
    for (guint i = 0; i < project->video_tracks->len; i++)
        g_hash_table_insert(lanes, project->video_tracks->pdata[i], GINT_TO_POINTER((gint)i));
    for (guint i = 0; i < project->audio_tracks->len; i++)
        g_hash_table_insert(lanes, project->audio_tracks->pdata[i], GINT_TO_POINTER(-((gint)i + 1)));

    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = g_ptr_array_index(project->clips, i);
        const ErAsset *asset = clip->kind == ER_CLIP_MEDIA ? er_project_asset(project, clip->asset_id) : NULL;
        const ErTrack *track = er_project_track(project, clip->track_id);
        gboolean generated = clip->kind == ER_CLIP_TEXT || clip->kind == ER_CLIP_SOLID;
        if (!track || (!generated && !asset) || (generated && track->kind != ER_VIDEO)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "片段引用的素材或轨道不存在。");
            return FALSE;
        }
        Resource *resource = asset ? g_hash_table_lookup(resources, asset) : NULL;
        if (asset && !resource) {
            resource = g_new0(Resource, 1);
            resource->asset = asset;
            resource->uri = asset_uri(asset, project);
            g_hash_table_insert(resources, (gpointer)asset, resource);
            if (!resource->uri) {
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "无法引用素材路径：%s", asset->path);
                return FALSE;
            }
            g_autoptr(GFile) source = g_file_new_for_uri(resource->uri);
            if (g_file_equal(target, source) || g_str_equal(target_uri, resource->uri)) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "导出路径与素材路径相同。");
                return FALSE;
            }
            resource->id = next_id++;
            if (asset->kind != ER_MEDIA_AUDIO) {
                AVRational source_rate = frame_duration(asset->fps > 0 ? asset->fps : project->fps);
                resource->format_id = asset->width == project->width && asset->height == project->height &&
                    av_cmp_q(source_rate, rate) == 0 ? 1 : next_id++;
            }
        }
        Item item = {.clip = clip, .track = track, .resource = resource};
        has_title |= clip->kind == ER_CLIP_TEXT;
        has_solid |= clip->kind == ER_CLIP_SOLID;
        item.lane = GPOINTER_TO_INT(g_hash_table_lookup(lanes, track));
        item.start = llround(clip->start * project->fps);
        item.end = MAX(item.start + 1, llround((clip->start + clip->duration) * project->fps));
        item.source = asset && asset->kind != ER_MEDIA_IMAGE ? llround(clip->source_start * project->fps) : 0;
        period = MAX(period, item.end);
        g_array_append_val(items, item);
    }

    link_items(items, project);
    for (guint i = 0; i < items->len; i++) {
        Item *item = &g_array_index(items, Item, i);
        if (!item->absorbed)
            g_ptr_array_add(item->lane ? connected : primary, item);
    }
    g_ptr_array_sort(primary, sort_item);
    g_ptr_array_sort(connected, sort_item);
    gint64 cursor = 0;
    guint dissolve = 0;
    for (guint i = 0; i < primary->len; i++) {
        const Item *item = primary->pdata[i];
        if (item->start < cursor) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "主视频轨上的片段在取整到帧后发生重叠。");
            return FALSE;
        }
        if (item->start > cursor) {
            Segment gap = {.start = cursor, .end = item->start};
            g_array_append_val(segments, gap);
        } else if (i && !dissolve && er_project_transition_span(project, item->clip->id, NULL, NULL)) {
            dissolve = next_id++;
        }
        Segment segment = {.item = item, .start = item->start, .end = item->end};
        g_array_append_val(segments, segment);
        cursor = item->end;
    }
    if (cursor < period) {
        Segment gap = {.start = cursor, .end = period};
        g_array_append_val(segments, gap);
    }

    g_autoptr(GString) xml = g_string_new("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE fcpxml>\n<fcpxml version=\"1.10\">\n  <resources>\n");
    emit_format(xml, 1, project->width, project->height, rate);
    for (guint i = 0; i < project->assets->len; i++) {
        const Resource *resource = g_hash_table_lookup(resources, project->assets->pdata[i]);
        if (resource && resource->format_id > 1) {
            const ErAsset *asset = resource->asset;
            double fps = asset->fps > 0 ? asset->fps : project->fps;
            emit_format(xml, resource->format_id, asset->width, asset->height, frame_duration(fps));
        }
    }
    for (guint i = 0; i < project->assets->len; i++) {
        const Resource *resource = g_hash_table_lookup(resources, project->assets->pdata[i]);
        if (resource)
            emit_resource(xml, resource, project->fps);
    }
    if (has_title)
        g_string_append_printf(xml, "    <effect id=\"%s\" name=\"Basic Title\" "
            "uid=\".../Titles.localized/Bumper:Opener.localized/Basic Title.localized/Basic Title.moti\"/>\n", title_ref);
    if (has_solid)
        g_string_append_printf(xml, "    <effect id=\"%s\" name=\"Custom\" "
            "uid=\".../Generators.localized/Solids.localized/Custom.localized/Custom.motn\"/>\n", solid_ref);
    if (dissolve)
        g_string_append_printf(xml, "    <effect id=\"r%u\" name=\"Cross Dissolve\" "
            "uid=\"FxPlug:4731E73A-8DAC-4113-9A30-AE85B1761265\"/>\n", dissolve);

    g_autofree char *base = g_path_get_basename(path);
    if (g_str_has_suffix(base, ".fcpxml"))
        base[strlen(base) - strlen(".fcpxml")] = '\0';
    g_autofree char *name = escape_attribute(*base ? base : "Untitled");
    g_autofree char *duration = time_at(period, rate);
    g_string_append_printf(xml, "  </resources>\n  <library>\n    <event name=\"%s\">\n      <project name=\"%s\">\n"
        "        <sequence format=\"r1\" duration=\"%s\" tcStart=\"0s\" tcFormat=\"NDF\" audioLayout=\"stereo\" audioRate=\"48k\">\n"
        "          <spine>\n", name, name, duration);
    emit_spine(xml, project, segments, connected, rate, dissolve);
    g_string_append(xml, "          </spine>\n        </sequence>\n      </project>\n    </event>\n  </library>\n</fcpxml>\n");
    return g_file_set_contents_full(path, xml->str, xml->len,
                                    G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE,
                                    0666, error);
}
