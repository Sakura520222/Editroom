#include "mcp.hpp"
#include "auto_edit.hpp"
#include "editor.hpp"

extern "C" {
#include "project_internal.h"
}

#include <QDir>
#include <QFileInfo>
#include <QFuture>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <algorithm>

namespace {
using namespace Qt::StringLiterals;
struct Input { QString id; AnalysisSource source; QByteArray key; bool song = false; };
struct AutoJob {
    QPointer<EditorController> editor;
    QUuid document;
    quint64 revision = 0;
    QList<Input> inputs;
    std::shared_ptr<GCancellable> cancel;
    QFuture<std::shared_ptr<AutoEditPlan>> future;
    std::shared_ptr<JsonNode> result;
};
gboolean fail(GError **error, GIOErrorEnum code, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, code, message);
    return FALSE;
}
}

gpointer QtMcp::autoEditStart(gpointer self, const ErMcpState *state, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!state || !mcp.m_editor || state->editor != mcp.m_editor) {
        fail(error, G_IO_ERROR_CLOSED, "The original project is no longer open."); return nullptr;
    }
    if (!mcp.m_autoEditSlots.tryAcquire()) {
        fail(error, G_IO_ERROR_BUSY, "An auto edit is already running."); return nullptr;
    }
    auto slot = qScopeGuard([&] { mcp.m_autoEditSlots.release(); });
    auto job = std::make_unique<AutoJob>();
    job->editor = mcp.m_editor;
    job->document = mcp.m_editor->m_documentToken;
    job->revision = mcp.m_editor->m_revision;
    job->cancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    Project snapshot(er_project_copy(state->project));
    const bool improving = autoEditHasPicture(*snapshot);
    const QString song = autoEditSong(*snapshot, improving);
    QSet<QString> used;
    for (guint i = 0; improving && i < snapshot->clips->len; ++i) {
        const auto *c = static_cast<const ErClip *>(snapshot->clips->pdata[i]);
        const auto *t = er_project_track(snapshot.get(), c->track_id);
        if (t->kind == ER_VIDEO && c->kind == ER_CLIP_MEDIA && c->asset_id) used.insert(QString::fromUtf8(c->asset_id).toLower());
    }
    for (guint i = 0; i < snapshot->assets->len; ++i) {
        const auto *a = static_cast<const ErAsset *>(snapshot->assets->pdata[i]);
        const QString assetId = QString::fromUtf8(a->id).toLower();
        const bool visual = (a->kind == ER_MEDIA_IMAGE || (a->kind == ER_MEDIA_VIDEO && a->duration >= 1)) && (!improving || used.contains(assetId));
        if (!visual && assetId != song) continue;
        AnalysisSource source{QString::fromUtf8(a->path), a->kind, a->duration};
        const auto key = mediaAnalysisKey(source);
        if (!key.isEmpty()) job->inputs.append({assetId, source, key, assetId == song});
    }
    if (std::none_of(job->inputs.begin(), job->inputs.end(), [](const auto &i) { return !i.song; })) {
        fail(error, G_IO_ERROR_NOT_FOUND, "No online video or photos to make a cut from."); return nullptr;
    }
    const auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const auto cache = base.isEmpty() ? QString{} : QDir(base).filePath(u"Analysis"_s);
    job->future = QtConcurrent::run(&mcp.m_analysisPool,
        [project = std::move(snapshot), inputs = job->inputs, cancel = job->cancel, cache, song,
         slots = &mcp.m_autoEditSlots]() mutable -> std::shared_ptr<AutoEditPlan> {
            const auto release = qScopeGuard([slots] { slots->release(); });
            try {
                QHash<QString, ClipAnalysis> visuals;
                std::optional<MusicAnalysis> music;
                QStringList notes;
                for (const auto &input : inputs) {
                    if (g_cancellable_is_cancelled(cancel.get())) break;
                    auto a = analyzeMedia(input.source, cache, cancel.get());
                    if (a.clip) visuals.insert(input.id, std::move(*a.clip));
                    else if (a.music) music = std::move(a.music);
                    else notes.append(u"Could not analyze %1: %2"_s.arg(QFileInfo(input.source.path).fileName(), a.error));
                }
                auto plan = std::make_shared<AutoEditPlan>(planAutoEdit(std::move(project), visuals, song, music, cancel.get()));
                plan->notes.append(notes);
                return plan;
            } catch (const std::exception &e) {
                auto plan = std::make_shared<AutoEditPlan>();
                plan->error = u"Auto edit failed: %1"_s.arg(QString::fromUtf8(e.what()));
                return plan;
            }
        });
    slot.dismiss();
    return job.release();
}

gboolean QtMcp::autoEditPoll(gpointer pointer, JsonNode **result, GError **error)
{
    auto &job = *static_cast<AutoJob *>(pointer);
    if (job.result) { *result = json_node_copy(job.result.get()); return TRUE; }
    if (!job.editor) return fail(error, G_IO_ERROR_CLOSED, "The original project is no longer open.");
    auto &editor = *job.editor;
    if (editor.m_documentToken != job.document || editor.m_revision != job.revision)
        return fail(error, G_IO_ERROR_BUSY, "The project changed before auto edit was ready; no edits were applied.");
    if (editor.m_importing) return fail(error, G_IO_ERROR_BUSY, "An import started during auto edit; no edits were applied.");
    if (!job.future.isFinished()) return FALSE;
    const auto plan = job.future.result();
    if (!plan->error.isEmpty()) return fail(error, G_IO_ERROR_FAILED, plan->error.toUtf8().constData());
    if (!plan->project) return fail(error, G_IO_ERROR_FAILED, "Auto edit did not return a project.");
    for (const auto &input : job.inputs)
        if (mediaAnalysisKey(input.source) != input.key)
            return fail(error, G_IO_ERROR_BUSY, "A source changed during auto edit; no edits were applied.");
    if (g_cancellable_is_cancelled(job.cancel.get()))
        return fail(error, G_IO_ERROR_CANCELLED, "Auto edit was cancelled; no edits were applied.");
    // Validate the completed cut before taking the live snapshot or touching history.
    for (guint i = 0; i < plan->project->clips->len; ++i) {
        const auto *c = static_cast<const ErClip *>(plan->project->clips->pdata[i]);
        const auto *t = er_project_track(plan->project.get(), c->track_id);
        if (!t || !er_project_valid_clip(plan->project.get(), c, er_project_asset(plan->project.get(), c->asset_id), t->kind))
            return fail(error, G_IO_ERROR_INVALID_DATA, "The planned clip state is invalid; no edits were applied.");
    }
    if (plan->changed) {
        editor.setTimelinePlayback(false);
        editor.m_project.swap(plan->project);
        editor.commit(std::move(plan->project), QObject::tr("Timeline updated by an external agent"));
    }
    const auto title = editor.title().toUtf8();
    ErMcpState state{};
    state.project = editor.m_project.get(); state.title = title.constData(); state.time = editor.time();
    JsonNode *node = er_mcp_project_json(&state);
    auto *o = json_node_get_object(node);
    json_object_set_string_member(o, "auto_edit_mode", plan->improving ? "improve" : "build");
    json_object_set_boolean_member(o, "changed", plan->changed);
    JsonArray *notes = json_array_new();
    for (const auto &note : plan->notes) json_array_add_string_element(notes, note.toUtf8().constData());
    json_object_set_array_member(o, "notes", notes);
    job.result = std::shared_ptr<JsonNode>(node, json_node_unref);
    *result = json_node_copy(node);
    return TRUE;
}

void QtMcp::autoEditFree(gpointer pointer)
{
    const std::unique_ptr<AutoJob> job(static_cast<AutoJob *>(pointer));
    if (job) g_cancellable_cancel(job->cancel.get());
}
