#include "history.hpp"

extern "C" {
#include "captions_internal.h"
}
#include <cstring>

namespace {
size_t stringBytes(const char *value) { return value ? std::strlen(value) + 1 + 32 : 0; }
size_t jsonBytes(JsonObject *object)
{
    if (!object)
        return 0;
    JsonNode *node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, object);
    char *json = json_to_string(node, FALSE);
    // Includes shared extension trees on every snapshot, deliberately overcharging.
    const size_t bytes = 128 + 4 * stringBytes(json);
    g_free(json);
    json_node_free(node);
    return bytes;
}
}

size_t projectHistoryBytes(const ErProject &p)
{
    size_t bytes = sizeof(p) + 256 + stringBytes(p.directory) + stringBytes(p.export_name) +
        stringBytes(p.export_dir) + jsonBytes(p.extra) + jsonBytes(p.document_extra);
    for (auto *array : {p.video_tracks, p.audio_tracks, p.assets, p.clips, p.markers, p.folders, p.hidden_media})
        bytes += 64 + 2 * array->len * sizeof(void *);
    for (auto *tracks : {p.video_tracks, p.audio_tracks})
        for (guint i = 0; i < tracks->len; ++i) {
            const auto &t = *static_cast<const ErTrack *>(tracks->pdata[i]);
            bytes += sizeof(t) + 32 + stringBytes(t.id) + stringBytes(t.duck_under) + jsonBytes(t.extra);
        }
    for (guint i = 0; i < p.assets->len; ++i) {
        const auto &a = *static_cast<const ErAsset *>(p.assets->pdata[i]);
        bytes += sizeof(a) + 32 + stringBytes(a.id) + stringBytes(a.path) + stringBytes(a.relative_path) +
            stringBytes(a.name) + jsonBytes(a.extra);
        // Redo's known-ID set, QString storage and hash-table capacity.
        bytes += 256 + (a.id ? 2 * std::strlen(a.id) : 0);
    }
    for (guint i = 0; i < p.clips->len; ++i) {
        const auto &c = *static_cast<const ErClip *>(p.clips->pdata[i]);
        bytes += sizeof(c) + 32 + stringBytes(c.id) + stringBytes(c.track_id) + stringBytes(c.asset_id) +
            stringBytes(c.linked_id) + stringBytes(c.text.string) + stringBytes(c.text.font_name) + jsonBytes(c.extra);
        if (c.grade)
            bytes += sizeof(*c.grade) + 32 + stringBytes(c.grade->look);
    }
    for (guint i = 0; i < p.markers->len; ++i) {
        const auto &m = *static_cast<const ErMarker *>(p.markers->pdata[i]);
        bytes += sizeof(m) + 32 + stringBytes(m.id) + stringBytes(m.name) + jsonBytes(m.extra);
    }
    for (guint i = 0; i < p.folders->len; ++i) {
        const auto &f = *static_cast<const ErMediaFolder *>(p.folders->pdata[i]);
        bytes += sizeof(f) + 32 + stringBytes(f.id) + stringBytes(f.path) + stringBytes(f.relative_path) + jsonBytes(f.extra);
    }
    for (guint i = 0; i < p.hidden_media->len; ++i)
        bytes += stringBytes(static_cast<const char *>(p.hidden_media->pdata[i]));
    JsonObject *captions = json_object_new();
    er_caption_write_project(&p, captions);
    bytes += jsonBytes(captions);
    json_object_unref(captions);
    return bytes;
}
