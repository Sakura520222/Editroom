#include "mcp.hpp"
#include "editor.hpp"
#include "speech_library.hpp"

#include <QJsonDocument>

extern "C" {
#include "mcp_tools.h"
}

namespace {

using SpeechReply = std::shared_ptr<SpeechLibrary::Reply>;

SpeechAsset describe(const ErAsset &asset)
{
    return {QString::fromUtf8(asset.id), QString::fromUtf8(asset.name), QString::fromUtf8(asset.path),
            asset.duration, asset.kind == ER_MEDIA_AUDIO || (asset.kind == ER_MEDIA_VIDEO && asset.has_audio),
            asset.kind != ER_MEDIA_AUDIO, {}};
}

QList<SpeechAsset> describeLibrary(const ErProject &project, const EditorController &editor, bool withScenes)
{
    QList<SpeechAsset> assets;
    assets.reserve(project.assets->len);
    for (guint i = 0; i < project.assets->len; ++i) {
        auto asset = describe(*static_cast<const ErAsset *>(project.assets->pdata[i]));
        if (withScenes && asset.hasVisual) {
            if (const auto *scene = editor.sceneEntry(asset.path))
                asset.scene = *scene;
        }
        assets.append(std::move(asset));
    }
    return assets;
}

gpointer wrap(SpeechReply reply, GError **error)
{
    if (reply)
        return new SpeechReply(std::move(reply));
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Too many media index requests are running.");
    return nullptr;
}

} // namespace

gpointer QtMcp::transcriptStart(gpointer self, const ErMcpState *state, const ErAsset *asset,
                                gboolean words, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!state || !asset || state->editor != mcp.m_editor) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The source project is unavailable.");
        return nullptr;
    }
    return wrap(mcp.m_speech->transcript(describe(*asset), words), error);
}

gpointer QtMcp::searchMedia(gpointer self, const ErMcpState *state, const char *shows,
                            const char *said, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!state || !state->project || state->editor != mcp.m_editor) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The source project is unavailable.");
        return nullptr;
    }
    const QString visualQuery = QString::fromUtf8(shows);
    const auto *index = mcp.m_draftIndexSource ? mcp.m_draftIndexSource.data() : mcp.m_editor;
    auto assets = describeLibrary(*state->project, *index, !visualQuery.isEmpty());
    return wrap(mcp.m_speech->search(std::move(assets), visualQuery, QString::fromUtf8(said)), error);
}

gpointer QtMcp::libraryStart(gpointer self, const ErMcpState *state, JsonNode *library, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!state || !state->project || state->editor != mcp.m_editor) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The source project is unavailable.");
        return nullptr;
    }
    gsize length = 0;
    const std::unique_ptr<char, decltype(&g_free)> encoded(er_mcp_json(library, &length), g_free);
    const auto json = QJsonDocument::fromJson(QByteArray::fromRawData(encoded.get(), qsizetype(length)));
    if (!json.isArray() || json.array().size() != state->project->assets->len) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The project library could not be read.");
        return nullptr;
    }
    const auto *index = mcp.m_draftIndexSource ? mcp.m_draftIndexSource.data() : mcp.m_editor;
    return wrap(mcp.m_speech->describe(describeLibrary(*state->project, *index, true), json.array()), error);
}

gboolean QtMcp::transcriptPoll(gpointer job, JsonNode **result, GError **error)
{
    const auto &reply = **static_cast<SpeechReply *>(job);
    if (!reply.result)
        return FALSE;
    const QByteArray json = QJsonDocument(*reply.result).toJson(QJsonDocument::Compact);
    // Allow room for the second serialized copy in MCP text content.
    if (json.size() > 6 * 1024 * 1024) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The speech response is too large. Omit word details or narrow the search.");
        return FALSE;
    }
    const std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    if (!json_parser_load_from_data(parser.get(), json.constData(), json.size(), error))
        return FALSE;
    *result = json_node_copy(json_parser_get_root(parser.get()));
    return TRUE;
}

void QtMcp::transcriptFree(gpointer job)
{
    delete static_cast<SpeechReply *>(job);
}
