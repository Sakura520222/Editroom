#include "mcp.hpp"
#include "editor.hpp"
#include "speech_library.hpp"

extern "C" {
#include "captions.h"
#include "mcp_tools.h"
}

#include <QJsonDocument>
#include <QPointer>
#include <QTemporaryFile>
#include <cmath>
#include <limits>

namespace {

gboolean mcpError(GError **error, GIOErrorEnum code, const QString &message)
{
    g_set_error_literal(error, G_IO_ERROR, code, message.toUtf8().constData());
    return FALSE;
}

struct CaptionsWork {
    QPointer<EditorController> editor;
    QUuid documentToken;
    quint64 revision = 0;
    QStringList targets; /* Sound clip ids that get the captioned flag. */
    QStringList removeIds;
    QList<QPair<double, QString>> edits;
    bool remove = false;
    bool removeTrack = false;
    bool hasSize = false, hasPosition = false, hasHighlight = false, hasHidden = false;
    double size = 64, position = 0.78;
    bool highlight = true, hidden = false;
    QList<QPair<QString, std::shared_ptr<SpeechLibrary::Reply>>> pending; /* Asset id, recognition. */
    std::shared_ptr<JsonNode> result;
};

using CaptionsReply = std::shared_ptr<CaptionsWork>;

SpeechAsset describeAsset(const ErAsset &asset)
{
    return {QString::fromUtf8(asset.id), QString::fromUtf8(asset.name), QString::fromUtf8(asset.path),
            asset.duration, asset.kind == ER_MEDIA_AUDIO || (asset.kind == ER_MEDIA_VIDEO && asset.has_audio)};
}

QStringList linkedSoundClips(const ErProject *project, const QStringList &given)
{
    QStringList targets;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
        const ErTrack *track = er_project_track(project, clip->track_id);
        if (!track || track->kind != ER_AUDIO || clip->kind != ER_CLIP_MEDIA ||
            clip->freeze || clip->reversed || track->locked)
            continue;
        for (const QString &id : given) {
            const QByteArray utf8 = id.toUtf8();
            const ErClip *picked = er_project_clip(project, utf8.constData());
            if (clip == picked || (picked && picked->linked_id && clip->linked_id &&
                                   g_ascii_strcasecmp(clip->linked_id, picked->linked_id) == 0)) {
                targets.append(QString::fromUtf8(clip->id));
                break;
            }
        }
    }
    return targets;
}

QStringList defaultSoundClips(const ErProject *project)
{
    QStringList voices;
    for (guint i = 0; i < project->audio_tracks->len; i++) {
        const ErTrack *track = static_cast<const ErTrack *>(project->audio_tracks->pdata[i]);
        if (track->duck_under && *track->duck_under)
            voices.append(QString::fromUtf8(track->duck_under));
    }
    QStringList targets;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
        const ErTrack *track = er_project_track(project, clip->track_id);
        const ErAsset *asset = er_project_asset(project, clip->asset_id);
        if (!track || track->kind != ER_AUDIO || track->locked || clip->kind != ER_CLIP_MEDIA ||
            clip->freeze || clip->reversed || !asset)
            continue;
        if (asset->kind == ER_MEDIA_VIDEO || voices.contains(QString::fromUtf8(track->id)))
            targets.append(QString::fromUtf8(clip->id));
    }
    return targets;
}

} // namespace

gpointer QtMcp::captionsStart(gpointer self, const ErMcpState *state, const ErMcpCaptionsRequest *request,
                              GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!state || state->editor != mcp.m_editor) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The captions project is unavailable.");
        return nullptr;
    }
    auto work = std::make_shared<CaptionsWork>();
    work->editor = mcp.m_editor;
    work->documentToken = work->editor.data()->m_documentToken;
    work->revision = mcp.m_editor->m_revision;
    work->remove = request->remove != FALSE;
    for (guint i = 0; request->edits && i < json_array_get_length(request->edits); ++i) {
        JsonObject *edit = er_mcp_object(json_array_get_element(request->edits, i));
        JsonNode *at = edit ? json_object_get_member(edit, "at") : nullptr;
        JsonNode *text = edit ? json_object_get_member(edit, "text") : nullptr;
        if (!at || (json_node_get_value_type(at) != G_TYPE_DOUBLE &&
                    json_node_get_value_type(at) != G_TYPE_INT64) ||
            !text || json_node_get_value_type(text) != G_TYPE_STRING ||
            !std::isfinite(json_node_get_double(at))) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Each edit needs at (timeline seconds) and text.");
            return nullptr;
        }
        work->edits.append({json_object_get_double_member(edit, "at"),
                            QString::fromUtf8(json_object_get_string_member(edit, "text"))});
    }
    work->hasSize = std::isfinite(request->size);
    work->size = work->hasSize ? CLAMP(request->size, 28, 140) : 64;
    work->hasPosition = std::isfinite(request->position);
    work->position = work->hasPosition ? CLAMP(request->position, 0.1, 0.95) : 0.78;
    work->hasHighlight = request->has_highlight != 0;
    work->highlight = request->highlight != FALSE;
    work->hasHidden = request->has_hidden != 0;
    work->hidden = request->hidden != FALSE;
    QStringList given;
    for (const char *const *clip = request->clip_ids; clip && *clip; ++clip)
        given.append(QString::fromUtf8(*clip));

    const ErProject *project = state->project;
    const bool trackExists = er_project_get_caption_style(project, nullptr);
    if (work->remove) {
        work->removeTrack = given.isEmpty();
        work->removeIds = given.isEmpty() ? QStringList() : linkedSoundClips(project, given);
    } else {
        work->targets = given.isEmpty()
            ? (trackExists ? QStringList() : defaultSoundClips(project))
            : linkedSoundClips(project, given);
        if (!given.isEmpty() && work->targets.isEmpty()) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Those clips have no sound to caption.");
            return nullptr;
        }
        if (!trackExists && work->targets.isEmpty()) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "There's no one talking to caption: give clip_ids of clips with speech.");
            return nullptr;
        }
    }

    if (work->remove || (given.isEmpty() && work->targets.isEmpty()))
        return new CaptionsReply(std::move(work));

    if (!SpeechRuntime::load().available()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Captions need speech recognition. Set it up in Editroom's captions panel first.");
        return nullptr;
    }
    /* Recognition first, so the captions are there when this returns. */
    EditorController &editor = *mcp.m_editor;
    QSet<QString> seen;
    for (const QString &clipId : work->targets) {
        const ErAsset *asset = er_project_caption_asset(editor.m_project.get(), clipId.toUtf8().constData());
        if (!asset || seen.contains(QString::fromUtf8(asset->id)))
            continue;
        seen.insert(QString::fromUtf8(asset->id));
        auto reply = mcp.m_speech->transcript(describeAsset(*asset), true);
        if (!reply) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY,
                                "Too many speech requests are running.");
            return nullptr;
        }
        work->pending.append({QString::fromUtf8(asset->id), std::move(reply)});
    }
    return new CaptionsReply(std::move(work));
}

gboolean QtMcp::captionsPoll(gpointer jobPointer, JsonNode **result, GError **error)
{
    auto &work = *static_cast<CaptionsReply *>(jobPointer);
    if (work->result) {
        *result = json_node_copy(work->result.get());
        return TRUE;
    }
    if (!work->editor)
        return mcpError(error, G_IO_ERROR_CLOSED, QObject::tr("The original project is no longer open."));
    EditorController &editor = *work->editor;
    if (editor.m_documentToken != work->documentToken || editor.m_revision != work->revision)
        return mcpError(error, G_IO_ERROR_FAILED,
                        QObject::tr("The project changed before captions were ready. Please try again."));
    if (editor.m_importing)
        return mcpError(error, G_IO_ERROR_BUSY, QObject::tr("Wait for the current import to finish."));
    for (auto &entry : work->pending) {
        if (!entry.second->result.has_value())
            return FALSE;
        const QJsonObject data = entry.second->result.value();
        if (data.value(QStringLiteral("status")) != QStringLiteral("ready")) {
            return mcpError(error, G_IO_ERROR_FAILED,
                QObject::tr("Captions need speech recognition, which failed for %1.")
                    .arg(data.value(QStringLiteral("asset_id")).toString()));
        }
    }
    /* Build on an isolated copy: a failed import or style change must not leave
     * partial flags/words in the live project or create a history entry. */
    Project edited(er_project_copy(editor.m_project.get()));
    bool changed = false;
    if (work->removeTrack) {
        changed = er_project_remove_caption_track(edited.get());
    } else if (work->remove) {
        for (const QString &id : work->removeIds) {
            changed |= er_project_set_captioned(edited.get(), id.toUtf8().constData(), FALSE, error);
            if (*error)
                return FALSE;
        }
    } else {
        for (const auto &entry : work->pending) {
            /* The MCP transcript carries words as [start, end, "text"]; the project importer
             * expects the recognition document with {start, end, text} objects. */
            const QJsonArray triplets = entry.second->result.value().value(QStringLiteral("words")).toArray();
            QJsonArray items;
            for (const auto &triplet : triplets) {
                const auto parts = triplet.toArray();
                if (parts.size() == 3)
                    items.append(QJsonObject{{QStringLiteral("start"), parts.at(0)},
                                             {QStringLiteral("end"), parts.at(1)},
                                             {QStringLiteral("text"), parts.at(2)}});
            }
            const QByteArray document = QJsonDocument(QJsonObject{
                {QStringLiteral("words"), items}}).toJson(QJsonDocument::Compact);
            QTemporaryFile file;
            if (!file.open() || file.write(document) != document.size() || !file.flush())
                return mcpError(error, G_IO_ERROR_FAILED, QObject::tr("Could not stage the recognized speech."));
            for (const QString &clipId : work->targets) {
                const ErAsset *asset = er_project_caption_asset(
                    edited.get(), clipId.toUtf8().constData());
                if (asset && QString::fromUtf8(asset->id) == entry.first) {
                    if (!er_project_import_caption_words(edited.get(), clipId.toUtf8().constData(),
                                                         file.fileName().toUtf8().constData(), error))
                        return FALSE;
                    changed = true;
                    break; // Words are stored once per asset, not per clip.
                }
            }
        }
        for (const QString &id : work->targets) {
            changed |= er_project_set_captioned(edited.get(), id.toUtf8().constData(), TRUE, error);
            if (*error)
                return FALSE;
        }
        if (!work->edits.isEmpty()) {
            // Match every entry against one captured layout, as Swift does.
            // Earlier replacements may delete or regroup phrases in the copy.
            std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> layout(
                er_project_caption_edit_layout(edited.get()), g_ptr_array_unref);
            for (const auto &request : work->edits) {
                const ErTimelineCaption *nearest = nullptr;
                for (guint i = 0; i < layout->len; ++i) {
                    const auto *block = static_cast<const ErTimelineCaption *>(layout->pdata[i]);
                    if (request.first >= block->start && request.first < block->end) {
                        nearest = block;
                        break;
                    }
                }
                if (!nearest) {
                    double distance = std::numeric_limits<double>::infinity();
                    for (guint i = 0; i < layout->len; ++i) {
                        const auto *block = static_cast<const ErTimelineCaption *>(layout->pdata[i]);
                        const double candidate = std::abs((block->start + block->end) / 2 - request.first);
                        if (candidate < distance) {
                            distance = candidate;
                            nearest = block;
                        }
                    }
                    if (nearest && !(request.first >= nearest->start - 0.5 &&
                                     request.first < nearest->end + 0.5))
                        nearest = nullptr;
                }
                if (!nearest)
                    return mcpError(error, G_IO_ERROR_INVALID_ARGUMENT,
                                    QObject::tr("No caption at %1s.").arg(request.first, 0, 'f', 2));
                changed |= er_project_set_caption_block_text(edited.get(), nearest,
                                                             request.second.toUtf8().constData(), error);
                if (*error)
                    return FALSE;
            }
        }
        if (work->hasSize || work->hasPosition || work->hasHighlight || work->hasHidden) {
            ErCaptionStyle style{};
            er_project_get_caption_style(edited.get(), &style);
            if (work->hasSize)
                style.size = work->size;
            if (work->hasPosition)
                style.y = work->position;
            if (work->hasHighlight)
                style.highlight = work->highlight;
            if (work->hasHidden)
                style.hidden = work->hidden;
            changed |= er_project_set_caption_style(edited.get(), &style, error);
            if (*error)
                return FALSE;
        }
    }
    if (changed) {
        editor.m_project.swap(edited);
        editor.commit(std::move(edited), work->remove ? EditorController::tr("No captions")
                                                     : EditorController::tr("Captions"));
    }
    JsonObject *payload = json_object_new();
    json_object_set_member(payload, "captions", er_mcp_captions_json(editor.m_project.get()));
    JsonNode *node = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(node, payload);
    work->result = std::shared_ptr<JsonNode>(node, json_node_unref);
    *result = json_node_copy(node);
    return TRUE;
}

void QtMcp::captionsFree(gpointer job)
{
    delete static_cast<CaptionsReply *>(job);
}
