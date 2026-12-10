#include "mcp.hpp"
#include "media_analyzer.hpp"

#include <QDir>
#include <QFuture>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <cmath>

namespace {
struct AnalysisJob {
    AnalysisSource source;
    double length = 2;
    std::shared_ptr<GCancellable> cancel;
    QFuture<MediaAnalysis> future;
};
}

gpointer QtMcp::analysisStart(gpointer self, const ErMcpState *state, const ErAsset *asset,
                             double momentLength, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    // Dispatch and this callback run synchronously on the UI thread. Copy the
    // source below: background work and polling must not borrow the active tab.
    if (!state || !state->project || !asset || !asset->path) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CLOSED, "The analysis source project is unavailable.");
        return nullptr;
    }
    if (!std::isfinite(momentLength) || momentLength <= 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "moment_length must be finite and positive.");
        return nullptr;
    }
    if (!mcp.m_analysisSlots.tryAcquire()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "Too many media analysis requests are running.");
        return nullptr;
    }
    auto slot = qScopeGuard([&] { mcp.m_analysisSlots.release(); });
    auto job = std::make_unique<AnalysisJob>();
    job->source = {QString::fromUtf8(asset->path), asset->kind, asset->duration};
    job->length = momentLength;
    job->cancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    const auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const auto cache = base.isEmpty() ? QString{} : QDir(base).filePath(QStringLiteral("Analysis"));
    job->future = QtConcurrent::run(&mcp.m_analysisPool,
        [source = job->source, cancel = job->cancel, cache, slots = &mcp.m_analysisSlots] {
            const auto release = qScopeGuard([slots] { slots->release(); });
            try { return analyzeMedia(source, cache, cancel.get()); }
            catch (const std::exception &e) {
                MediaAnalysis failed;
                failed.error = QStringLiteral("Could not analyze the source: %1").arg(QString::fromUtf8(e.what()));
                return failed;
            }
        });
    slot.dismiss();
    return job.release();
}

gboolean QtMcp::analysisPoll(gpointer data, JsonNode **result, GError **error)
{
    const auto &job = *static_cast<AnalysisJob *>(data);
    if (!job.future.isFinished()) return FALSE;
    const auto analysis = job.future.result();
    if (!analysis.error.isEmpty() || (!analysis.clip && !analysis.music)) {
        const auto reason = analysis.error.isEmpty() ? QStringLiteral("Could not analyze the source media.") : analysis.error;
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, reason.toUtf8().constData());
        return FALSE;
    }
    if (mediaAnalysisKey(job.source) != analysis.sourceKey) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY, "The source changed during media analysis.");
        return FALSE;
    }
    const auto bytes = QJsonDocument(mediaAnalysisJson(analysis, job.length)).toJson(QJsonDocument::Compact);
    const std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    if (!json_parser_load_from_data(parser.get(), bytes.constData(), bytes.size(), error)) return FALSE;
    *result = json_node_copy(json_parser_get_root(parser.get()));
    return TRUE;
}

void QtMcp::analysisFree(gpointer data)
{
    const std::unique_ptr<AnalysisJob> job(static_cast<AnalysisJob *>(data));
    if (job) g_cancellable_cancel(job->cancel.get());
}
