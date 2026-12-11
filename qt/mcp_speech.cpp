#include "mcp.hpp"
#include "editor.hpp"
#include "speech_library.hpp"

#include <QJsonDocument>

namespace {

using SpeechReply = std::shared_ptr<SpeechLibrary::Reply>;

SpeechAsset describe(const ErAsset &asset)
{
    return {QString::fromUtf8(asset.id), QString::fromUtf8(asset.name), QString::fromUtf8(asset.path),
            asset.duration, asset.kind == ER_MEDIA_AUDIO || (asset.kind == ER_MEDIA_VIDEO && asset.has_audio),
            asset.kind != ER_MEDIA_AUDIO, {}};
}

gpointer wrap(SpeechReply reply, GError **error)
{
    if (reply)
        return new SpeechReply(std::move(reply));
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Too many speech requests are running.");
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
    QList<SpeechAsset> assets;
    assets.reserve(state->project->assets->len);
    const QString visualQuery = QString::fromUtf8(shows);
    for (guint i = 0; i < state->project->assets->len; ++i) {
        auto asset = describe(*static_cast<const ErAsset *>(state->project->assets->pdata[i]));
        if (asset.hasVisual && !visualQuery.isEmpty()) {
            if (const auto *scene = mcp.m_editor->sceneEntry(asset.path))
                asset.scene = *scene;
        }
        assets.append(std::move(asset));
    }
    return wrap(mcp.m_speech->search(std::move(assets), visualQuery, QString::fromUtf8(said)), error);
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
