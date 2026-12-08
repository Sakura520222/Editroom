#include "editor.hpp"

#include <QThreadPool>
#include <QtConcurrentRun>

namespace {
class PreviewRenderPool final : public QThreadPool
{
public:
    PreviewRenderPool()
    {
        setMaxThreadCount(1);
        setThreadPriority(QThread::LowPriority);
    }
};
}

void EditorController::preparePlaybackPreview()
{
    if (m_renderCancel || m_project->hdr || duration() <= 0)
        return;
    double first, last;
    playbackSpan(first, last);
    auto snapshot = ProjectSnapshot(er_project_copy(m_project.get()), ProjectDeleter{});
    refreshScrubPaths();
    m_renderCancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    m_renderGeneration = m_modelGeneration;
    auto previous = m_renderedPlayback ? m_renderedPlayback : m_reusablePlayback;
    static PreviewRenderPool pool;
    m_renderJob.setFuture(QtConcurrent::run(static_cast<QThreadPool *>(&pool),
        [snapshot = std::move(snapshot), paths = m_scrubPaths, first, last,
         cancel = m_renderCancel, previous = std::move(previous)] {
            return RenderedTimelinePreview::render(snapshot, paths, first, last, cancel.get(), previous);
        }));
    setStatus(tr("Preparing playback preview…"));
    Q_EMIT playbackPreviewChanged();
}

void EditorController::cancelPlaybackPreview()
{
    if (!m_renderCancel)
        return;
    g_cancellable_cancel(m_renderCancel.get());
    setStatus(tr("Playback preview cancelled"));
}

void EditorController::invalidatePlaybackPreview(bool keepReusable)
{
    if (m_renderCancel)
        g_cancellable_cancel(m_renderCancel.get());
    if (!keepReusable)
        m_reusablePlayback.reset();
    if (m_renderedPlayback) {
        if (keepReusable)
            m_reusablePlayback = std::move(m_renderedPlayback);
        else
            m_renderedPlayback.reset();
        Q_EMIT playbackPreviewChanged();
    }
}

void EditorController::finishPlaybackPreview()
{
    if (!m_renderCancel)
        return;
    const bool useResult = m_renderGeneration == m_modelGeneration && !g_cancellable_is_cancelled(m_renderCancel.get());
    auto result = useResult ? m_renderJob.result() : TimelinePreviewResult{};
    m_renderCancel.reset();
    m_renderJob.setFuture({});
    if (result.preview) {
        m_renderedPlayback = std::move(result.preview);
        m_reusablePlayback.reset();
        setStatus(tr("Playback preview ready"));
    } else if (!result.error.isEmpty()) {
        setStatus(result.error);
    }
    Q_EMIT playbackPreviewChanged();
}
