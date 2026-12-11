#include "editor.hpp"
#ifdef Q_OS_WIN
#include "agent_connect.hpp"
#include "magic_controller.hpp"
#endif
#include "scene_library.hpp"
#include "audio_analysis.hpp"
#include "audio_scrub.hpp"
#include "mcp.hpp"
#include "speech_library.hpp"
#include "preview.hpp"
#include "media_watch.hpp"
#include "scrub_cache.hpp"
#include "source_preview.hpp"
#include "workspace.hpp"
#include "history.hpp"

extern "C" {
#include "project_internal.h"
}

#include <QClipboard>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSet>
#include <QSettings>
#include <QVariantMap>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
QString text(const char *value)
{
    return QString::fromUtf8(value);
}

QString errorMessage(const CoreError &error, const QString &fallback)
{
    return coreFailure(error.get(), fallback);
}

QString mediaKind(ErMediaKind kind)
{
    switch (kind) {
    case ER_MEDIA_VIDEO: return QStringLiteral("video");
    case ER_MEDIA_AUDIO: return QStringLiteral("audio");
    case ER_MEDIA_IMAGE: return QStringLiteral("image");
    }
    return {};
}

QString localPath(const QUrl &url)
{
    return url.isLocalFile() ? QFileInfo(url.toLocalFile()).absoluteFilePath() : QString{};
}

ErExportOptions exportOptions(const QVariantMap &settings)
{
    ErExportOptions options{};
    options.format = static_cast<ErExportFormat>(settings.value(QStringLiteral("format"), ER_EXPORT_H264).toInt());
    options.quality = static_cast<ErExportQuality>(settings.value(QStringLiteral("quality"), ER_EXPORT_HIGH).toInt());
    options.include_audio = settings.value(QStringLiteral("includeAudio"), true).toBool();
    options.shape = static_cast<ErExportShape>(settings.value(QStringLiteral("shape"), ER_EXPORT_SEQUENCE).toInt());
    options.height = settings.value(QStringLiteral("height"), 0).toInt();
    options.has_reframe = settings.contains(QStringLiteral("centerX")) || settings.contains(QStringLiteral("centerY"));
    options.center_x = settings.value(QStringLiteral("centerX"), 0.5).toDouble();
    options.center_y = settings.value(QStringLiteral("centerY"), 0.5).toDouble();
    const QVariant loudness = settings.value(QStringLiteral("loudnessLufs"));
    if (loudness.isValid() && !loudness.isNull()) {
        bool numeric = false;
        options.normalize_loudness = true;
        options.target_lufs = loudness.toDouble(&numeric);
        if (!numeric)
            options.target_lufs = std::numeric_limits<double>::quiet_NaN();
    }
    return options;
}

void probeMedia(ImportedMedia &result, QSet<QString> &seen, const QString &path)
{
    if (seen.contains(path))
        return;
    seen.insert(path);
    GError *failure = nullptr;
    std::shared_ptr<ErAsset> asset(er_media_probe(path.toUtf8().constData(), &failure), AssetDeleter{});
    CoreError error(failure);
    if (asset)
        result.assets.push_back(std::move(asset));
    else
        result.errors.append(errorMessage(error, QObject::tr("Could not read %1.").arg(path)));
}

ImportedMedia scanMedia(const QStringList &paths)
{
    ImportedMedia result;
    QSet<QString> seen;
    for (const QString &path : paths) {
        if (!QFileInfo(path).isDir()) {
            probeMedia(result, seen, path);
            continue;
        }
        GError *failure = nullptr;
        std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> files(
            er_media_folder_files(path.toUtf8().constData(), nullptr, &failure), g_ptr_array_unref);
        CoreError error(failure);
        if (!files) {
            result.errors.append(errorMessage(error, QObject::tr("Could not scan %1.").arg(path)));
            continue;
        }
        result.folders.append(path);
        for (guint index = 0; index < files->len; ++index)
            probeMedia(result, seen, text(static_cast<const char *>(files->pdata[index])));
    }
    return result;
}
} // namespace

EditorController::EditorController(std::shared_ptr<PreviewStore> preview, QObject *parent,
                                   const EditorServices &services)
    : QObject(parent), m_project(er_project_new()), m_status(tr("Ready")),
      m_clipboard(services.clipboard ? services.clipboard : std::make_shared<EditorClipboard>()),
      m_audioAnalysis(std::make_unique<QtAudioAnalysis>()),
      m_exports(services.exports ? services.exports : std::make_shared<QtExportQueue>()),
      m_preview(std::move(preview)),
      m_previewThread(services.previewThread ? services.previewThread : std::make_shared<PreviewThread>()),
      m_scrubCache(services.scrubCache),
      m_mcp(services.mcp ? services.mcp : std::make_shared<QtMcp>(*this)),
      m_scenes(std::make_unique<SceneLibrary>()),
      m_transcription(std::make_unique<QtTranscription>())
{
    connect(m_scenes.get(), &SceneLibrary::changed, this, &EditorController::sceneIndexChanged);
    connect(m_clipboard.get(), &EditorClipboard::changed, this, &EditorController::clipboardChanged);
    m_mediaWatch = std::make_unique<QtMediaWatch>();
    m_mediaWatch->setActive(true);
    connect(m_mediaWatch.get(), &QtMediaWatch::changesReady, this, &EditorController::applyMediaChanges);
    connect(&m_mediaRepair, &QFutureWatcher<MediaRepair>::finished, this, &EditorController::finishMediaRepair);
    connect(&m_renderJob, &QFutureWatcher<TimelinePreviewResult>::finished, this, &EditorController::finishPlaybackPreview);
    connect(&m_scrubAudioJob, &QFutureWatcher<ScrubAudioResult>::finished, this, &EditorController::finishScrubAudio);
    connect(&m_previewThread->audioOutput(), &AudioScrubOutput::transportReleased, this,
            &EditorController::playPendingAudition, Qt::QueuedConnection);
    connect(m_audioAnalysis.get(), &QtAudioAnalysis::waveformsChanged, this, &EditorController::waveformsChanged);
    connect(m_audioAnalysis.get(), &QtAudioAnalysis::metersChanged, this, &EditorController::audioMetersChanged);
    m_audioMeterTimer.setTimerType(Qt::PreciseTimer);
    m_audioMeterTimer.setInterval(16);
    connect(&m_audioMeterTimer, &QTimer::timeout, this, &EditorController::updateAudioMeters);
    if (m_scrubCache) {
        connect(m_scrubCache.get(), &QtScrubCache::ready, this, [this] {
            if (m_foreground && refreshScrubPaths() && (m_scrubbing || m_skimTime >= 0)) {
                m_firstScrubRequest = m_requestId + 1;
                requestPreview();
            }
        }, Qt::QueuedConnection);
        connect(m_scrubCache.get(), &QtScrubCache::invalidated, this, [this] {
            if (!m_foreground || !refreshScrubPaths())
                return;
            invalidatePlaybackPreview();
            ++m_modelGeneration;
            m_previewSnapshot.reset();
            const bool shownProxy = m_proxyFrame;
            if (m_proxyFrame) {
                m_preview->setFrame({});
                m_renderedFrame = m_proxyFrame = m_hasFrame = false;
                Q_EMIT previewChanged();
            }
            if (!m_playing || shownProxy) {
                m_firstScrubRequest = m_requestId + 1;
                requestPreview();
            }
        }, Qt::QueuedConnection);
    }
    connect(&m_importJob, &QFutureWatcher<ImportedMedia>::finished, this, &EditorController::importFinished);
    connect(m_exports.get(), &QtExportQueue::changed, this, &EditorController::exportingChanged);
    connect(m_exports.get(), &QtExportQueue::completed, this,
        [this](const QString &, const QString &, const QString &message) { setStatus(message); });
    connect(m_transcription.get(), &QtTranscription::failed, this, &EditorController::setStatus);
    connect(m_transcription.get(), &QtTranscription::ready, this, [this](const QString &path) {
        QString failure;
        const auto transcript = QtTranscriptCache::readRecognition(path, &failure);
        if (!transcript) {
            setStatus(failure);
            return;
        }
        if (m_recognitionKey) {
            if (!m_recognitionKey->current()) {
                setStatus(tr("The source or transcription runtime changed during recognition."));
                return;
            }
            m_mcp->speechLibrary().cache().store(*m_recognitionKey, *transcript);
        }
        const QByteArray clip = m_recognitionClip.toUtf8();
        const ErAsset *asset = er_project_caption_asset(m_project.get(), clip.constData());
        if (m_recognitionDocument != m_documentToken || !asset ||
            m_recognitionAsset != text(asset->id) || m_recognitionPath != text(asset->path)) {
            setStatus(tr("The original clip changed before recognition finished."));
            return;
        }
        if (transcript->words.isEmpty()) {
            setStatus(tr("No speech was recognized in the source."));
            return;
        }
        importCaptionSource(QUrl::fromLocalFile(path), m_recognitionClip, true);
    });
}

void EditorController::startPreviewWorker()
{
    m_previewWorker = new PreviewWorker;
    m_previewWorker->moveToThread(m_previewThread.get());
    connect(m_previewThread.get(), &QThread::finished, m_previewWorker, &QObject::deleteLater);
    connect(m_previewWorker, &PreviewWorker::completed, this,
        [this](quint64 request, bool, const QString &error) {
            m_previewBusy = false;
            if (request == m_requestId && !error.isEmpty()) {
                setPlaying(false);
                setStatus(error);
                Q_EMIT previewFailed(error);
            }
            submitPreview();
        });
    connect(m_previewWorker, &PreviewWorker::frameReady, this,
        [this](quint64 request, const QImage &image, double seconds, bool proxy, bool rendered) {
            // While dragging, show completed frames from this gesture even if the pointer has moved again.
            const bool currentScrub = (m_scrubbing || m_skimTime >= 0) &&
                request >= m_firstScrubRequest && request > m_displayedRequest;
            if (request != m_requestId && !currentScrub)
                return;
            m_preview->setFrame(image);
            m_hasFrame = !image.isNull();
            m_proxyFrame = proxy;
            m_renderedFrame = rendered;
            m_displayedRequest = request;
            ++m_frameSerial;
            if (m_playing) {
                setTime(seconds);
                if (!m_audioMeterTimer.isActive()) {
                    updateAudioMeters();
                    m_audioMeterTimer.start();
                }
            }
            Q_EMIT previewChanged();
        });
    connect(m_previewWorker, &PreviewWorker::renderedPreviewRejected, this, [this](quint64 request) {
        if (request == m_requestId && m_renderedPlayback) {
            invalidatePlaybackPreview();
            setStatus(tr("The rendered preview is no longer current."));
        }
    });
    connect(m_previewWorker, &PreviewWorker::playbackFailed, this, [this](quint64 request, const QString &error) {
        if (request == m_requestId) {
            setPlaying(false);
            setStatus(error);
            Q_EMIT previewFailed(error);
        }
    });
    connect(m_previewWorker, &PreviewWorker::playbackEnded, this,
        [this](quint64 request, double seconds) {
            if (request == m_requestId) {
                if (m_playing && m_loop) {
                    double start, end;
                    playbackSpan(start, end);
                    setTime(start);
                    requestPreview();
                    return;
                }
                setTime(seconds);
                setPlaying(false);
                    if (m_proxyFrame)
                        requestPreview();
            }
        });
    if (!m_previewThread->isRunning())
        m_previewThread->start();
}

EditorController::~EditorController()
{
#ifdef Q_OS_WIN
    m_magic.reset();
#endif
    m_foreground = false;
    invalidateScrubAudio();
    m_scrubAudioJob.waitForFinished();
    m_sourcePreview.reset();
    if (m_renderCancel)
        g_cancellable_cancel(m_renderCancel.get());
    m_renderJob.waitForFinished();
    m_transcription->cancel();
    if (m_mcp.use_count() == 1)
        m_mcp->stop();
    m_importJob.waitForFinished();
    m_mediaRepair.waitForFinished();
    if (m_previewWorker)
        m_previewWorker->deleteLater();
}

void EditorController::enableWorkspace(const QString &directory, bool reopen)
{
    if (m_workspace)
        return;
    m_workspace = std::make_unique<QtWorkspaceRecovery>(directory);
    connect(m_workspace.get(), &QtWorkspaceRecovery::autosaveEnabledChanged, this, &EditorController::autosaveChanged);
    connect(m_workspace.get(), &QtWorkspaceRecovery::recentProjectsChanged, this, &EditorController::recentProjectsChanged);
    connect(m_workspace.get(), &QtWorkspaceRecovery::problem, this, &EditorController::setStatus);
    connect(m_workspace.get(), &QtWorkspaceRecovery::autosaved, this,
        [this](quint64 revision, const QString &path) {
            if (!m_projectPath.isEmpty() && QFileInfo(path) == QFileInfo(m_projectPath)) {
                m_savedRevision = revision;
                Q_EMIT documentChanged();
                if (revision == m_revision && !exporting() && !m_importing)
                    setStatus(tr("Project autosaved"));
            }
        });
    if (reopen) {
        WorkspaceDocument document = m_workspace->restore();
        if (document.project) {
            replaceProject(std::move(document.project), document.path);
            if (document.dirty) {
                m_savedRevision = 0;
                Q_EMIT documentChanged();
            }
        }
        if (!document.message.isEmpty())
            setStatus(document.message);
    }
    Q_EMIT autosaveChanged();
    Q_EMIT recentProjectsChanged();
}

void EditorController::updateRecovery()
{
    if (!m_workspace)
        return;
    if (dirty())
        m_workspace->schedule(*m_project, m_projectPath, m_revision);
    else
        m_workspace->clearRecovery();
}

bool EditorController::autosaveEnabled() const
{
    return m_workspace && m_workspace->autosaveEnabled();
}

QStringList EditorController::recentProjects() const
{
    return m_workspace ? m_workspace->recentProjects() : QStringList{};
}

void EditorController::setAutosaveEnabled(bool enabled)
{
    if (m_workspace) {
        m_workspace->setAutosaveEnabled(enabled);
        updateRecovery();
    }
}

void EditorController::clearRecentProjects()
{
    if (m_workspace)
        m_workspace->clearRecentProjects();
}

QUrl EditorController::localFileUrl(const QString &path) const
{
    return QUrl::fromLocalFile(path);
}

void EditorController::discardRecovery()
{
    if (m_workspace)
        m_workspace->clearRecovery();
}

QString EditorController::title() const
{
    return m_projectPath.isEmpty() ? tr("Untitled") : QFileInfo(m_projectPath).completeBaseName();
}

QUrl EditorController::projectUrl() const
{
    return m_projectPath.isEmpty() ? QUrl{} : QUrl::fromLocalFile(m_projectPath);
}

bool EditorController::dirty() const { return m_revision != m_savedRevision; }
bool EditorController::canUndo() const { return !m_undo.empty(); }
bool EditorController::canRedo() const { return !m_redo.empty(); }
QString EditorController::status() const { return m_status; }
QString EditorController::selectedClipId() const { return m_selectedClip; }
QString EditorController::selectedAssetId() const { return m_selectedAsset; }
double EditorController::duration() const { return er_project_duration(m_project.get()); }
double EditorController::fps() const { return m_project->fps; }
int EditorController::frameWidth() const { return m_project->width; }
int EditorController::frameHeight() const { return m_project->height; }
bool EditorController::hdrEnabled() const { return m_project->hdr; }
bool EditorController::hdrExportAvailable() const { return er_media_hdr_export_supported(); }
double EditorController::inPoint() const { return std::isfinite(m_project->in_point) ? m_project->in_point : -1; }
double EditorController::outPoint() const { return std::isfinite(m_project->out_point) ? m_project->out_point : -1; }
bool EditorController::hasRange() const
{
    double start, end;
    return er_project_range(m_project.get(), &start, &end) && start < duration();
}
double EditorController::time() const { return m_time; }
bool EditorController::playing() const { return m_playing; }
bool EditorController::loopPlayback() const { return m_loop; }
bool EditorController::importing() const { return m_importing; }
bool EditorController::exporting() const { return m_exports->busy(); }
QtExportQueue *EditorController::exportQueue() const { return m_exports.get(); }

QUrl EditorController::previewSource() const
{
    return m_hasFrame ? QUrl(QStringLiteral("image://preview/%1/frame-%2").arg(m_previewId).arg(m_frameSerial))
                      : QUrl{};
}

bool EditorController::previewIsProxy() const { return m_proxyFrame; }

bool EditorController::previewIsRendered() const { return m_renderedFrame; }
bool EditorController::playbackPreviewPreparing() const { return bool(m_renderCancel); }
bool EditorController::playbackPreviewReady() const { return bool(m_renderedPlayback); }

QtSourcePreview *EditorController::sourcePreview() const { return m_sourcePreview.get(); }

bool EditorController::playbackProxiesEnabled() const { return m_playbackProxiesEnabled; }

QString EditorController::viewIdentity() const
{
    return m_previewId;
}

void EditorController::setForeground(bool foreground)
{
    if (m_foreground == foreground)
        return;
    m_foreground = foreground;
#ifdef Q_OS_WIN
    if (!foreground && m_magic)
        m_magic->cancel();
#endif
    m_scenes->setActive(foreground && !m_draftPreview && !m_playing);
    m_mediaWatch->setActive(foreground && !m_draftPreview);
    m_audioAnalysis->setSources(m_project.get(), foreground && !m_draftPreview);
    if (!foreground) {
        if (m_sourcePreview)
            m_sourcePreview->close();
        m_scrubbing = false;
        clearSkim();
        invalidateScrubAudio();
        setPlaying(false);
        // Queue device teardown before the next tab can queue any preview work.
        if (m_previewWorker)
            QMetaObject::invokeMethod(m_previewWorker, &PreviewWorker::suspend, Qt::QueuedConnection);
        m_previewSnapshot.reset();
        m_preview->setFrame({});
        m_renderedFrame = m_proxyFrame = m_hasFrame = false;
        Q_EMIT previewChanged();
    } else if (m_scrubCache) {
        syncScrubSources();
        m_scrubCache->setPlaybackActive(m_playing);
    }
    if (foreground && !m_draftPreview) {
        syncMediaWatch();
        prepareScrubAudio();
    }
    requestPreview();
}

void EditorController::setPreviewReserved(bool reserved)
{
    m_previewReserved = reserved;
    if (reserved) {
        if (m_sourcePreview)
            m_sourcePreview->close();
        m_scrubbing = false;
        clearSkim();
        invalidateScrubAudio();
        setPlaying(false);
        if (m_previewWorker)
            QMetaObject::invokeMethod(m_previewWorker, &PreviewWorker::suspend, Qt::QueuedConnection);
    }
    if (m_foreground) {
        if (!reserved)
            prepareScrubAudio();
        requestPreview();
    }
}

QVariantList EditorController::assets() const
{
    QVariantList result;
    for (guint index = 0; index < m_project->assets->len; ++index) {
        const auto *asset = static_cast<const ErAsset *>(m_project->assets->pdata[index]);
        result.append(QVariantMap{
            {QStringLiteral("id"), text(asset->id)}, {QStringLiteral("name"), text(asset->name)},
            {QStringLiteral("path"), text(asset->path)}, {QStringLiteral("kind"), mediaKind(asset->kind)},
            {QStringLiteral("offline"), m_unavailableAssets.value(text(asset->id)) == text(asset->path)},
            {QStringLiteral("duration"), asset->duration}, {QStringLiteral("width"), asset->width},
            {QStringLiteral("height"), asset->height}, {QStringLiteral("fps"), asset->fps}
        });
    }
    return result;
}

QVariantList EditorController::tracks() const
{
    QHash<QString, QVariantList> trackClips;
    for (guint i = 0; i < m_project->clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(m_project->clips->pdata[i]);
        const ErAsset *asset = er_project_asset(m_project.get(), clip->asset_id);
        const ErTrack *track = er_project_track(m_project.get(), clip->track_id);
        QString name, kind;
        if (clip->kind == ER_CLIP_SOLID) {
            name = tr("Solid color");
            kind = QStringLiteral("solid");
        } else if (clip->kind == ER_CLIP_TEXT) {
            name = text(clip->text.string);
            kind = QStringLiteral("text");
        } else if (asset) {
            name = text(asset->name);
            kind = track && track->kind == ER_AUDIO ? QStringLiteral("audio") : mediaKind(asset->kind);
        }
        QVariantMap entry{
            {QStringLiteral("id"), text(clip->id)}, {QStringLiteral("name"), name},
            {QStringLiteral("start"), clip->start}, {QStringLiteral("duration"), clip->duration},
            {QStringLiteral("kind"), kind}, {QStringLiteral("linkId"), text(clip->linked_id)},
            {QStringLiteral("reversed"), bool(clip->reversed)}, {QStringLiteral("freeze"), bool(clip->freeze)}
        };
        double start, end;
        if (clip->transition_in != ER_TRANSITION_NONE &&
            er_project_transition_span(m_project.get(), clip->id, &start, &end)) {
            entry.insert(QStringLiteral("transition"), int(clip->transition_in));
            entry.insert(QStringLiteral("transitionStart"), start);
            entry.insert(QStringLiteral("transitionEnd"), end);
        }
        trackClips[text(clip->track_id)].append(entry);
    }

    QVariantList result;
    const GPtrArray *groups[] = {m_project->video_tracks, m_project->audio_tracks};
    for (const GPtrArray *group : groups) {
        const bool video = group == m_project->video_tracks;
        for (guint row = 0; row < group->len; ++row) {
            const guint index = video ? group->len - row - 1 : row;
            const auto *track = static_cast<const ErTrack *>(group->pdata[index]);
            const QString id = text(track->id);
            result.append(QVariantMap{
                {QStringLiteral("id"), id},
                {QStringLiteral("label"), QStringLiteral("%1%2").arg(video ? u'V' : u'A').arg(index + 1)},
                {QStringLiteral("kind"), video ? QStringLiteral("video") : QStringLiteral("audio")},
                {QStringLiteral("locked"), bool(track->locked)}, {QStringLiteral("hidden"), bool(track->hidden)},
                {QStringLiteral("muted"), bool(track->muted)}, {QStringLiteral("solo"), bool(track->solo)},
                {QStringLiteral("gainDb"), track->gain_db},
                {QStringLiteral("duckUnder"), text(track->duck_under)}, {QStringLiteral("duckDb"), track->duck_db},
                {QStringLiteral("canMoveUp"), row > 0}, {QStringLiteral("canMoveDown"), row + 1 < group->len},
                {QStringLiteral("canRemove"), group->len > 1}, {QStringLiteral("clips"), trackClips.value(id)}
            });
        }
    }
    return result;
}

QVariantList EditorController::markers() const
{
    QVariantList result;
    for (guint i = 0; i < m_project->markers->len; ++i) {
        const auto *marker = static_cast<const ErMarker *>(m_project->markers->pdata[i]);
        result.append(QVariantMap{
            {QStringLiteral("id"), text(marker->id)}, {QStringLiteral("name"), text(marker->name)},
            {QStringLiteral("time"), marker->time}
        });
    }
    return result;
}

void EditorController::setStatus(const QString &message)
{
    if (m_status == message)
        return;
    m_status = message;
    Q_EMIT statusChanged();
}

void EditorController::setTime(double seconds)
{
    seconds = std::clamp(seconds, 0.0, duration());
    if (m_time == seconds)
        return;
    m_time = seconds;
    Q_EMIT timeChanged();
}

double EditorController::frameTime(double seconds) const
{
    return std::round(std::max(0.0, seconds) * fps()) / fps();
}

void EditorController::setPlaying(bool value)
{
    if (m_playing == value)
        return;
    m_playing = value;
    m_scenes->setActive(m_foreground && !m_draftPreview && !value && !m_scrubbing);
    resetAudioMeters();
    if (m_foreground && m_scrubCache)
        m_scrubCache->setPlaybackActive(value);
    if (value) {
        silenceScrubAudio(true);
        if (m_scrubAudioCancel)
            g_cancellable_cancel(m_scrubAudioCancel.get());
    }
    Q_EMIT playingChanged();
    if (!value)
        QMetaObject::invokeMethod(this, &EditorController::applyMediaChanges, Qt::QueuedConnection);
}

void EditorController::playbackSpan(double &start, double &end) const
{
    start = 0;
    end = duration();
    double in, out;
    if (m_loop && er_project_range(m_project.get(), &in, &out) && in < end) {
        start = in;
        end = std::min(out, end);
    }
}

void EditorController::requestPreview()
{
    ++m_requestId;
    m_previewPending = true;
    submitPreview();
}

void EditorController::submitPreview()
{
    if (m_previewBusy || !m_previewPending)
        return;
    if (m_sourcePreview && m_sourcePreview->active())
        return;
    m_previewPending = false;
    const bool hasClips = m_foreground && !m_previewReserved && m_project->clips->len > 0;
    if (!m_previewWorker) {
        if (!hasClips)
            return;
        startPreviewWorker();
    }
    m_previewBusy = true;
    if (hasClips && !m_previewSnapshot)
        m_previewSnapshot = ProjectSnapshot(er_project_copy(m_project.get()), ProjectDeleter{});
    double start, end;
    playbackSpan(start, end);
    QHash<QString, QString> proxyPaths;
    if (m_scrubbing || m_skimTime >= 0 || (m_playing && m_playbackProxiesEnabled))
        proxyPaths = m_scrubPaths;
    if (m_playing) {
        proxyPaths.removeIf([&](QHash<QString, QString>::iterator entry) {
            const auto *asset = er_project_asset(m_project.get(), entry.key().toUtf8().constData());
            return !asset || qint64(asset->width) * asset->height <= 1920LL * 1080;
        });
    }
    auto *worker = m_previewWorker;
    auto rendered = m_playing && m_playbackProxiesEnabled ? m_renderedPlayback : nullptr;
    auto transport = hasClips && m_playing ? std::make_shared<PreviewAudioTransport>(m_previewThread->audioOutput()) : nullptr;
    QMetaObject::invokeMethod(worker, [worker, project = hasClips ? m_previewSnapshot : nullptr, generation = m_modelGeneration,
                                     request = m_requestId, start = m_skimTime >= 0 ? m_skimTime : m_time,
                                     end, transport = std::move(transport), volume = m_monitorVolume,
                                     proxyPaths = std::move(proxyPaths), rendered = std::move(rendered)] {
        worker->submit(project, generation, request, start, end, transport, proxyPaths, rendered, volume);
    }, Qt::QueuedConnection);
}

void EditorController::syncScrubSources()
{
    if (!m_foreground || !m_scrubCache)
        return;
    m_scrubSources.clear();
    if (!m_project->hdr) {
        for (guint i = 0; i < m_project->clips->len; ++i) {
            const auto *clip = static_cast<const ErClip *>(m_project->clips->pdata[i]);
            const auto *track = er_project_track(m_project.get(), clip->track_id);
            if (!track || track->kind != ER_VIDEO || track->hidden ||
                clip->freeze || clip->reversed || clip->has_ramp)
                continue;
            const auto *asset = er_project_asset(m_project.get(), clip->asset_id);
            if (asset && asset->kind == ER_MEDIA_VIDEO && asset->path)
                m_scrubSources.insert(text(asset->id), text(asset->path));
        }
    }
    QStringList sources = m_scrubSources.values();
    sources.removeDuplicates();
    m_scrubCache->retainSources(sources);
    refreshScrubPaths();
}

bool EditorController::refreshScrubPaths()
{
    QHash<QString, QString> paths;
    for (auto it = m_scrubSources.cbegin(); it != m_scrubSources.cend(); ++it) {
        const QString path = m_scrubCache->request(it.value());
        if (!path.isEmpty())
            paths.insert(it.key(), path);
    }
    if (paths == m_scrubPaths)
        return false;
    m_scrubPaths.swap(paths);
    return true;
}

void EditorController::refreshProject()
{
    invalidatePlaybackPreview(true);
    invalidateScrubAudio();
    ++m_modelGeneration;
    m_scrubbing = false;
    m_scenes->setActive(m_foreground && !m_draftPreview && !m_playing);
    clearSkim();
    m_previewSnapshot.reset();
    setPlaying(false);
    setTime(m_time);
    if (!er_project_clip(m_project.get(), m_selectedClip.toUtf8().constData()))
        m_selectedClip.clear();
    if (!er_project_asset(m_project.get(), m_selectedAsset.toUtf8().constData()))
        m_selectedAsset.clear();
    if (m_sourcePreview && m_sourcePreview->active()) {
        const auto *source = er_project_asset(m_project.get(), m_sourcePreview->assetId().toUtf8().constData());
        if (!source || text(source->path) != m_sourcePreview->assetPath())
            m_sourcePreview->close();
    }
    if (!m_project->clips->len && m_hasFrame) {
        m_renderedFrame = m_proxyFrame = m_hasFrame = false;
        m_preview->setFrame({});
        Q_EMIT previewChanged();
    }
    Q_EMIT modelsChanged();
    Q_EMIT documentChanged();
    Q_EMIT selectionChanged();
    syncMediaWatch();
    syncScrubSources();
    m_audioAnalysis->setSources(m_project.get(), m_foreground && !m_draftPreview);
    prepareScrubAudio();
    requestPreview();
}

void EditorController::replaceProject(Project project, const QString &path)
{
    if (m_sourcePreview)
        m_sourcePreview->close();
    m_transcription->cancel();
    m_mediaWatch->clear();
    m_unavailableAssets.clear();
    m_unavailableFolders.clear();
    invalidatePlaybackPreview();
    m_project = std::move(project);
    m_projectPath = path;
    clearHistory();
    m_documentToken = QUuid::createUuid();
    m_revision = ++m_lastRevision;
    m_savedRevision = m_revision;
    m_selectedClip.clear();
    m_selectedAsset.clear();
    setTime(0);
    m_hasFrame = false;
    m_renderedFrame = m_proxyFrame = false;
    m_preview->setFrame({});
    Q_EMIT previewChanged();
    refreshProject();
}

bool EditorController::setSequenceProfile(int width, int height, double fps, bool hdr)
{
    if (m_project->width == width && m_project->height == height && m_project->fps == fps &&
        bool(m_project->hdr) == hdr) {
        // Confirming the current profile in the dialog does not create a
        // history item, even if the imported project has not locked it yet.
        ErProject unchanged = *m_project;
        GError *failure = nullptr;
        const bool valid = er_project_update_sequence(&unchanged, width, height, fps, hdr, nullptr, &failure);
        const CoreError error(failure);
        if (!valid)
            setStatus(errorMessage(error, tr("The sequence settings are invalid.")));
        return valid;
    }
    bool valid = false;
    mutate(tr("Sequence settings updated"), [&](GError **error) {
        gboolean changed = FALSE;
        valid = er_project_update_sequence(m_project.get(), width, height, fps, hdr, &changed, error);
        return valid && changed;
    });
    return valid;
}

void EditorController::newProject()
{
    if (m_importing)
        return;
    if (m_workspace)
        m_workspace->recordOpened({});
    replaceProject(Project(er_project_new()), {});
    setStatus(tr("New project"));
}

bool EditorController::openProject(const QUrl &file)
{
    const QString path = localPath(file);
    if (path.isEmpty() || m_importing)
        return false;
    if (m_workspace)
        m_workspace->waitForWrite();
    GError *failure = nullptr;
    Project loaded(er_project_load(path.toUtf8().constData(), &failure));
    CoreError error(failure);
    if (!loaded) {
        setStatus(errorMessage(error, tr("Could not open %1.").arg(path)));
        return false;
    }
    if (m_workspace)
        m_workspace->recordOpened(path);
    replaceProject(std::move(loaded), path);
    setStatus(tr("Project opened"));
    return true;
}

bool EditorController::saveProject(const QUrl &file)
{
    const QString path = file.isEmpty() ? m_projectPath : localPath(file);
    if (path.isEmpty())
        return false;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QStringLiteral("room") && suffix != QStringLiteral("cutplay")) {
        setStatus(tr("Save the project as a .room or .cutplay file."));
        return false;
    }
    if (m_workspace)
        m_workspace->waitForWrite();
    GError *failure = nullptr;
    const bool saved = er_project_save(m_project.get(), path.toUtf8().constData(), &failure);
    CoreError error(failure);
    if (!saved) {
        setStatus(errorMessage(error, tr("Could not save %1.").arg(path)));
        return false;
    }
    m_projectPath = path;
    m_savedRevision = m_revision;
    if (m_workspace)
        m_workspace->recordSaved(path);
    Q_EMIT documentChanged();
    setStatus(tr("Project saved"));
    return true;
}

void EditorController::importMedia(const QVariantList &urls)
{
    QStringList paths;
    for (const QVariant &value : urls) {
        const QString path = localPath(value.toUrl());
        if (!path.isEmpty())
            paths.append(path);
    }
    if (!paths.isEmpty())
        queueImport({std::move(paths), {}});
}

void EditorController::queueImport(ImportRequest request)
{
    if (m_importing) {
        if (!request.completion && !m_pendingImports.empty() && !m_pendingImports.back().completion)
            m_pendingImports.back().paths.append(request.paths);
        else
            m_pendingImports.push_back(std::move(request));
        return;
    }
    m_importing = true;
    Q_EMIT importingChanged();
    startImport(std::move(request));
}

void EditorController::startImport(ImportRequest request)
{
    m_importCompletion = std::move(request.completion);
    setStatus(tr("Importing media…"));
    m_importJob.setFuture(QtConcurrent::run([paths = std::move(request.paths)] { return scanMedia(paths); }));
}

void EditorController::importFinished()
{
    ImportedMedia result = m_importJob.result();
    const guint assetsBefore = m_project->assets->len;
    const guint foldersBefore = m_project->folders->len;
    const guint hiddenBefore = m_project->hidden_media->len;
    std::vector<const ErAsset *> imported;
    QSet<const ErAsset *> seen;
    for (const QString &folder : result.folders) {
        GError *failure = nullptr;
        const ErMediaFolder *linked = er_project_link_folder(m_project.get(), folder.toUtf8().constData(), &failure);
        CoreError error(failure);
        if (!linked)
            result.errors.append(errorMessage(error, tr("Could not link the media folder.")));
    }
    for (const auto &asset : result.assets) {
        GError *failure = nullptr;
        const ErAsset *added = er_project_add_asset(m_project.get(), asset.get(), &failure);
        CoreError error(failure);
        if (added) {
            er_project_unhide_path(m_project.get(), added->path);
            if (!m_importCompletion)
                m_selectedAsset = text(added->id);
            else if (!seen.contains(added)) {
                imported.push_back(added);
                seen.insert(added);
            }
        } else {
            result.errors.append(errorMessage(error, tr("Could not add a media file.")));
        }
    }
    const auto count = m_project->assets->len - assetsBefore;
    const bool changed = count || m_project->folders->len != foldersBefore ||
                         m_project->hidden_media->len != hiddenBefore;
    const QString message = result.errors.isEmpty() ? tr("Imported %n media file(s)", nullptr, count)
                                                    : result.errors.join(u'\n');
    if (changed)
        commitLibraryChange(message);
    else {
        Q_EMIT selectionChanged();
        setStatus(message);
    }
    if (auto complete = std::exchange(m_importCompletion, {}))
        complete(m_project.get(), imported, result.errors.size());
    finishImportChain();
}

void EditorController::finishImportChain()
{
    if (m_pendingImports.empty()) {
        m_importing = false;
        Q_EMIT importingChanged();
        QMetaObject::invokeMethod(this, &EditorController::applyMediaChanges, Qt::QueuedConnection);
    } else {
        ImportRequest next = std::move(m_pendingImports.front());
        m_pendingImports.pop_front();
        startImport(std::move(next));
    }
}

void EditorController::selectAsset(const QString &id)
{
    if (m_selectedAsset == id || (!id.isEmpty() && !er_project_asset(m_project.get(), id.toUtf8().constData())))
        return;
    m_selectedAsset = id;
    Q_EMIT selectionChanged();
}

void EditorController::selectClip(const QString &id)
{
    if (m_selectedClip == id || (!id.isEmpty() && !er_project_clip(m_project.get(), id.toUtf8().constData())))
        return;
    m_selectedClip = id;
    Q_EMIT selectionChanged();
}

void EditorController::commit(Project before, const QString &message)
{
    for (const auto &snapshot : m_redo)
        m_historyBytes -= snapshot.bytes;
    m_redo.clear();
    const size_t bytes = projectHistoryBytes(*before);
    m_undo.push_back({std::move(before), m_revision, {}, bytes});
    m_historyBytes += bytes;
    const bool budgetExceeded = m_historyBytes > historyBudget;
    trimHistory();
    m_revision = ++m_lastRevision;
    refreshProject();
    setStatus(budgetExceeded ? tr("%1 — Old history released to stay within the memory budget.").arg(message) : message);
    updateRecovery();
}

void EditorController::clearHistory()
{
    m_undo.clear();
    m_redo.clear();
    m_historyBytes = 0;
}

void EditorController::trimHistory()
{
    while (m_undo.size() + m_redo.size() > historyLimit || m_historyBytes > historyBudget) {
        // Drop oldest undo first, then furthest redo; preserve the next step when it fits.
        auto &stack = !m_undo.empty() ? m_undo : m_redo;
        m_historyBytes -= stack.front().bytes;
        stack.erase(stack.begin());
    }
}

void EditorController::commitLibraryChange(const QString &message, bool resetHistory)
{
    if (resetHistory)
        clearHistory();
    // Library mutations survive undo: old saved revisions can no longer mean clean.
    m_savedRevision = 0;
    m_revision = ++m_lastRevision;
    refreshProject();
    setStatus(message);
    updateRecovery();
}

void EditorController::commitMediaUpdate(Project update, bool resetHistory, const QString &message)
{
    bool fitted = update->clips->len != m_project->clips->len;
    for (guint i = 0; !fitted && i < update->clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(update->clips->pdata[i]);
        const auto *old = er_project_clip(m_project.get(), clip->id);
        fitted = !old || old->duration != clip->duration || old->source_start != clip->source_start;
    }
    if (fitted && !resetHistory) {
        // Reload metadata belongs to the library; only the tail-fit is undoable.
        Project before(er_project_copy(update.get()));
        std::swap(before->clips, m_project->clips);
        m_project = std::move(update);
        m_savedRevision = 0;
        commit(std::move(before), message);
    } else {
        m_project = std::move(update);
        commitLibraryChange(message, resetHistory);
    }
}

void EditorController::mutate(const QString &message, const std::function<bool(GError **)> &operation)
{
    Project before(er_project_copy(m_project.get()));
    GError *failure = nullptr;
    const bool changed = operation(&failure);
    CoreError error(failure);
    if (changed)
        commit(std::move(before), message);
    else if (error)
        setStatus(coreFailure(error.get(), tr("Could not apply the edit.")));
}

void EditorController::placeSelected(const QString &trackId)
{
    if (m_selectedAsset.isEmpty())
        return;
    const QByteArray track = trackId.toUtf8();
    const QByteArray asset = m_selectedAsset.toUtf8();
    mutate(tr("Added to timeline"), [this, &asset, &track](GError **error) {
        const ErClip *placed = er_project_place_at_playhead(m_project.get(), asset.constData(),
            track.isEmpty() ? nullptr : track.constData(), frameTime(m_time), error);
        if (placed)
            m_selectedClip = text(placed->id);
        return placed != nullptr;
    });
}

void EditorController::seek(double seconds)
{
    if (!std::isfinite(seconds))
        return;
    if (m_sourcePreview)
        m_sourcePreview->close();
    m_scrubbing = false;
    clearSkim();
    silenceScrubAudio();
    setPlaying(false);
    setTime(frameTime(seconds));
    requestPreview();
    QMetaObject::invokeMethod(this, &EditorController::applyMediaChanges, Qt::QueuedConnection);
}

void EditorController::scrubTo(double seconds)
{
    if (!m_foreground || !std::isfinite(seconds))
        return;
    if (m_sourcePreview)
        m_sourcePreview->close();
    clearSkim();
    const double target = std::min(frameTime(seconds), duration());
    if (m_scrubbing && target == m_time)
        return;
    if (!m_scrubbing) {
        m_scrubbing = true;
        m_scenes->setActive(false);
        m_firstScrubRequest = m_requestId + 1;
        if (m_scrubCache)
            refreshScrubPaths();
    }
    setPlaying(false);
    setTime(target);
    requestPreview();
    audition(target);
}

void EditorController::finishScrub()
{
    if (m_scrubbing) {
        m_scrubbing = false;
        m_scenes->setActive(m_foreground && !m_playing);
        silenceScrubAudio();
        requestPreview();
        QMetaObject::invokeMethod(this, &EditorController::applyMediaChanges, Qt::QueuedConnection);
    }
}

bool EditorController::clearSkim()
{
    if (m_skimTime < 0)
        return false;
    m_skimTime = -1;
    Q_EMIT skimTimeChanged();
    return true;
}

void EditorController::skimTo(double seconds)
{
    if (!m_skimming || !m_foreground || m_playing || m_scrubbing || duration() <= 0 ||
        !std::isfinite(seconds) || (m_sourcePreview && m_sourcePreview->active()))
        return;
    const double target = std::min(frameTime(seconds), duration());
    if (target == m_skimTime)
        return;
    if (m_skimTime < 0) {
        m_firstScrubRequest = m_requestId + 1;
        if (m_scrubCache)
            refreshScrubPaths();
    }
    m_skimTime = target;
    Q_EMIT skimTimeChanged();
    requestPreview();
    audition(target);
}

void EditorController::finishSkim()
{
    if (clearSkim()) {
        silenceScrubAudio();
        requestPreview();
    }
}

void EditorController::togglePlayback()
{
    setTimelinePlayback(!m_playing);
}

void EditorController::setTimelinePlayback(bool playing)
{
    const double length = duration();
    if (!m_foreground || m_previewReserved || length <= 0 || m_playing == playing)
        return;
    if (m_sourcePreview)
        m_sourcePreview->close();
    m_scrubbing = false;
    if (playing && m_skimTime >= 0)
        setTime(m_skimTime);
    clearSkim();
    double start, end;
    playbackSpan(start, end);
    if (playing && (m_time < start || m_time >= end - 0.5 / fps()))
        setTime(start);
    setPlaying(playing);
    requestPreview();
}

void EditorController::setPlaybackProxiesEnabled(bool enabled)
{
    if (m_playbackProxiesEnabled == enabled)
        return;
    m_playbackProxiesEnabled = enabled;
    Q_EMIT playbackProxiesChanged();
    if (m_playing)
        requestPreview();
}

void EditorController::attachSourcePreview(const std::shared_ptr<PreviewRegistry> &registry)
{
    m_previewRegistry = registry;
    m_sourcePreview = std::make_unique<QtSourcePreview>(m_previewThread, registry);
    connect(m_sourcePreview.get(), &QtSourcePreview::aboutToOpen, this, [this] {
        m_scrubbing = false;
        clearSkim();
        silenceScrubAudio(true);
        if (m_scrubAudioCancel)
            g_cancellable_cancel(m_scrubAudioCancel.get());
        ++m_requestId;
        m_previewPending = false;
        setPlaying(false);
        if (m_previewWorker)
            QMetaObject::invokeMethod(m_previewWorker, &PreviewWorker::suspend, Qt::QueuedConnection);
    });
    connect(m_sourcePreview.get(), &QtSourcePreview::activeChanged, this, [this] {
        if (m_foreground && !m_sourcePreview->active()) {
            prepareScrubAudio();
            requestPreview();
        }
    });
    connect(m_sourcePreview.get(), &QtSourcePreview::playingChanged, this, [this] {
        if (m_foreground && m_scrubCache)
            m_scrubCache->setPlaybackActive(m_playing || m_sourcePreview->playing());
    });
}

bool EditorController::openSourcePreview(const QString &id)
{
    if (!m_foreground || m_previewReserved || !m_sourcePreview)
        return false;
    const auto *asset = er_project_asset(m_project.get(), id.toUtf8().constData());
    if (!asset)
        return false;
    if (m_sourcePreview->open(*asset))
        return true;
    setStatus(m_sourcePreview->status());
    return false;
}

void EditorController::setLoopPlayback(bool enabled)
{
    if (m_loop == enabled)
        return;
    m_loop = enabled;
    Q_EMIT loopPlaybackChanged();
    if (m_playing) {
        double start, end;
        playbackSpan(start, end);
        if (m_time < start || m_time >= end - 0.5 / fps())
            setTime(start);
        requestPreview();
    }
}

void EditorController::splitSelected()
{
    if (!m_selectedClip.isEmpty())
        mutate(tr("Clip split"), [this](GError **error) {
            return er_project_split(m_project.get(), m_selectedClip.toUtf8().constData(), frameTime(m_time), error);
        });
}

void EditorController::removeSelected()
{
    if (!m_selectedClip.isEmpty())
        mutate(tr("Clip removed"), [this](GError **error) {
            return er_project_remove(m_project.get(), m_selectedClip.toUtf8().constData(), error);
        });
}

void EditorController::restore(std::vector<Snapshot> &from, std::vector<Snapshot> &to, const QString &message, bool redo)
{
    if (from.empty())
        return;
    if (m_workspace)
        m_workspace->waitForWrite();
    Snapshot next = std::move(from.back());
    from.pop_back();
    m_historyBytes -= next.bytes;
    QSet<QString> known;
    if (!redo)
        for (guint i = 0; i < next.project->assets->len; ++i)
            known.insert(text(static_cast<const ErAsset *>(next.project->assets->pdata[i])->id));
    auto *merged = g_ptr_array_new_with_free_func(reinterpret_cast<GDestroyNotify>(er_asset_free));
    if (!redo)
        for (guint i = 0; i < next.project->assets->len; ++i) {
            const auto *old = static_cast<const ErAsset *>(next.project->assets->pdata[i]);
            const auto *now = er_project_asset(m_project.get(), old->id);
            g_ptr_array_add(merged, er_project_copy_asset(now ? now : old));
        }
    for (guint i = 0; i < m_project->assets->len; ++i) {
        const auto *now = static_cast<const ErAsset *>(m_project->assets->pdata[i]);
        const bool present = er_project_asset(next.project.get(), now->id);
        if (redo ? (!next.knownAssets.contains(text(now->id)) || present) : !present)
            g_ptr_array_add(merged, er_project_copy_asset(now));
    }
    g_ptr_array_unref(next.project->assets);
    next.project->assets = merged;
    // Current folder paths win (a folder rename must never be undone).
    // Union folders and exclusions, then prune roots no longer holding a library item.
    for (guint i = 0; i < m_project->folders->len; ++i) {
        const auto *folder = static_cast<const ErMediaFolder *>(m_project->folders->pdata[i]);
        for (guint j = next.project->folders->len; j > 0;)
            if (g_strcmp0(folder->id, static_cast<const ErMediaFolder *>(next.project->folders->pdata[--j])->id) == 0)
                g_ptr_array_remove_index(next.project->folders, j);
        g_ptr_array_add(next.project->folders, er_project_copy_folder(folder));
    }
    for (guint i = next.project->folders->len; i > 0;) {
        const auto *f = static_cast<const ErMediaFolder *>(next.project->folders->pdata[--i]);
        bool used = false;
        for (guint j = 0; j < merged->len; ++j)
            used |= er_media_path_suffix(f->path, static_cast<const ErAsset *>(merged->pdata[j])->path) != nullptr;
        if (!used)
            g_ptr_array_remove_index(next.project->folders, i);
    }
    for (guint i = 0; i < m_project->hidden_media->len; ++i) {
        const auto *path = static_cast<const char *>(m_project->hidden_media->pdata[i]);
        if (!g_ptr_array_find_with_equal_func(next.project->hidden_media, path, g_str_equal, nullptr))
            g_ptr_array_add(next.project->hidden_media, g_strdup(path));
    }
    for (guint i = next.project->hidden_media->len; i > 0;)
        if (!er_project_linked_folder(next.project.get(), static_cast<const char *>(next.project->hidden_media->pdata[--i])))
            g_ptr_array_remove_index(next.project->hidden_media, i);
    const size_t bytes = projectHistoryBytes(*m_project) +
        (known.size() > m_project->assets->len ? (known.size() - m_project->assets->len) * 384 : 0);
    to.push_back({std::move(m_project), m_revision, std::move(known), bytes});
    m_historyBytes += bytes;
    er_project_set_magic_history(next.project.get(), er_project_magic_history(to.back().project.get()));
    m_project = std::move(next.project);
    m_revision = next.revision;
    trimHistory();
    refreshProject();
    setStatus(message);
    updateRecovery();
}

void EditorController::updateMagicHistory(JsonArray *entries)
{
    er_project_set_magic_history(m_project.get(), entries);
    // Every reachable timeline revision now carries these unsaved prompts.
    // Preserve the undo/redo stacks while invalidating previous saved revisions.
    for (auto &snapshot : m_undo)
        snapshot.revision = ++m_lastRevision;
    for (auto &snapshot : m_redo)
        snapshot.revision = ++m_lastRevision;
    m_revision = ++m_lastRevision;
    updateRecovery();
    Q_EMIT documentChanged();
}

void EditorController::undo() { restore(m_undo, m_redo, tr("Edit undone"), false); }
void EditorController::redo() { restore(m_redo, m_undo, tr("Edit redone"), true); }

void EditorController::moveClip(const QString &clipId, const QString &trackId, double start)
{
    if (!std::isfinite(start))
        return;
    const auto id = clipId.toUtf8();
    const ErClip *clip = er_project_clip(m_project.get(), id.constData());
    if (!clip)
        return;
    const ErTrack *source = er_project_track(m_project.get(), clip->track_id);
    const ErTrack *target = er_project_track(m_project.get(), trackId.toUtf8().constData());
    if (!source || !target || target->kind != source->kind || target->locked) {
        setStatus(tr("The clip needs an unlocked track of the same type."));
        return;
    }
    GPtrArray *tracks = target->kind == ER_VIDEO ? m_project->video_tracks : m_project->audio_tracks;
    guint index = 0;
    if (!g_ptr_array_find(tracks, target, &index))
        return;
    start = frameTime(start);
    if (source == target && std::abs(start - clip->start) < 1e-7)
        return;
    mutate(tr("Clip moved"), [&, this](GError **error) {
        return er_project_move_clip(m_project.get(), id.constData(), index, start, FALSE, error);
    });
}

void EditorController::trimClip(const QString &clipId, double start, double end)
{
    if (!std::isfinite(start) || !std::isfinite(end))
        return;
    const auto id = clipId.toUtf8();
    const ErClip *clip = er_project_clip(m_project.get(), id.constData());
    start = frameTime(start);
    end = frameTime(end);
    if (!clip || (std::abs(start - clip->start) < 1e-7 && std::abs(end - clip->start - clip->duration) < 1e-7))
        return;
    mutate(tr("Clip trimmed"), [&, this](GError **error) {
        return er_project_trim(m_project.get(), id.constData(), start, end, error);
    });
}

void EditorController::addMarker()
{
    if (er_project_marker_at(m_project.get(), m_time))
        return;
    mutate(tr("Marker added"), [this](GError **) {
        return er_project_add_marker(m_project.get(), frameTime(m_time)) != nullptr;
    });
}

void EditorController::setRangePoint(bool isIn)
{
    const double value = frameTime(m_time);
    if ((isIn ? inPoint() : outPoint()) == value)
        return;
    mutate(isIn ? tr("In point set") : tr("Out point set"), [this, isIn, value](GError **) {
        er_project_set_range_edge(m_project.get(), isIn, value);
        return true;
    });
}

void EditorController::clearRange()
{
    if (inPoint() < 0 && outPoint() < 0)
        return;
    mutate(tr("In/out points cleared"), [this](GError **) {
        er_project_clear_range(m_project.get());
        return true;
    });
}

void EditorController::addTrack(const QString &kind)
{
    if (kind != QStringLiteral("video") && kind != QStringLiteral("audio"))
        return;
    const ErTrackKind type = kind == QStringLiteral("video") ? ER_VIDEO : ER_AUDIO;
    mutate(tr("Track added"), [this, type](GError **error) {
        return er_project_add_track(m_project.get(), type, error) != nullptr;
    });
}

void EditorController::reverseSelected()
{
    if (!m_selectedClip.isEmpty())
        mutate(tr("Playback direction changed"), [this](GError **error) {
            return er_project_reverse_clip(m_project.get(), m_selectedClip.toUtf8().constData(), error);
        });
}

void EditorController::freezeSelected()
{
    if (m_selectedClip.isEmpty())
        return;
    mutate(tr("Freeze frame inserted"), [this](GError **error) {
        std::unique_ptr<char, decltype(&g_free)> id(
            er_project_insert_freeze(m_project.get(), m_selectedClip.toUtf8().constData(), m_time, 2, error), g_free);
        if (!id)
            return false;
        m_selectedClip = text(id.get());
        return true;
    });
}

void EditorController::exportProject(const QUrl &file, int format, bool includeAudio, bool rangeOnly)
{
    exportWithSettings(file, {{QStringLiteral("format"), format},
                              {QStringLiteral("includeAudio"), includeAudio},
                              {QStringLiteral("rangeOnly"), rangeOnly}});
}

QVariantMap EditorController::exportLayout(const QVariantMap &settings) const
{
    const ErExportOptions options = exportOptions(settings);
    ErExportLayout layout{};
    GError *failure = nullptr;
    const bool valid = er_media_export_layout(m_project.get(), &options, &layout, &failure);
    const CoreError error(failure);
    if (!valid)
        return {{QStringLiteral("error"), errorMessage(error, tr("Invalid export dimensions."))}};
    return {
        {QStringLiteral("width"), layout.width}, {QStringLiteral("height"), layout.height},
        {QStringLiteral("left"), static_cast<double>(layout.x) / layout.canvas_width},
        {QStringLiteral("top"), static_cast<double>(layout.y) / layout.canvas_height},
        {QStringLiteral("cropWidth"), static_cast<double>(layout.width) / layout.canvas_width},
        {QStringLiteral("cropHeight"), static_cast<double>(layout.height) / layout.canvas_height},
    };
}

void EditorController::exportWithSettings(const QUrl &file, const QVariantMap &settings)
{
    const QString path = localPath(file);
    const ErExportOptions options = exportOptions(settings);
    const auto format = options.format;
    const bool rangeOnly = settings.value(QStringLiteral("rangeOnly")).toBool();
    if (path.isEmpty() || format < ER_EXPORT_H264 || format > ER_EXPORT_FCPXML)
        return;
    QString error;
    const QString job = enqueueExport(path, options, rangeOnly, nullptr, &error);
    setStatus(job.isEmpty() ? error : tr("Queued export of %1").arg(QFileInfo(path).fileName()));
}

QString EditorController::enqueueExport(const QString &path, const ErExportOptions &options,
                                        bool rangeOnly, ErExportLayout *layout, QString *error)
{
    const auto reject = [error](const QString &message) {
        if (error)
            *error = message;
        return QString{};
    };
    const auto format = options.format;
    const QFileInfo output(path);
    const QString suffix = format == ER_EXPORT_WAV ? QStringLiteral("wav") :
                           format == ER_EXPORT_FCPXML ? QStringLiteral("fcpxml") : QStringLiteral("mp4");
    if (output.suffix().compare(suffix, Qt::CaseInsensitive) != 0)
        return reject(tr("Export this format to a .%1 file.").arg(suffix));
    if (!m_projectPath.isEmpty() && output == QFileInfo(m_projectPath))
        return reject(tr("Choose a file other than the open project."));
    double start, end;
    if (rangeOnly && (!hasRange() || !er_project_range(m_project.get(), &start, &end)))
        return reject(tr("Set a valid in/out range before exporting."));
    ProjectSnapshot project(rangeOnly ? er_project_crop(m_project.get(), start, std::min(end, duration()))
                                      : er_project_copy(m_project.get()), ProjectDeleter{});
    if (!project || !project->clips->len)
        return reject(tr("The export has no clips."));
    if (layout) {
        if (format == ER_EXPORT_WAV) {
            bool hasSound = false;
            for (guint i = 0; i < project->clips->len && !hasSound; i++) {
                const auto *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
                const auto *track = er_project_track(project.get(), clip->track_id);
                const auto *asset = er_project_asset(project.get(), clip->asset_id);
                hasSound = track && asset && asset->has_audio && er_project_track_audible(project.get(), track);
            }
            if (!hasSound)
                return reject(tr("There's no sound in the export range."));
            *layout = {};
        } else {
            GError *failure = nullptr;
            const bool valid = er_media_export_layout(project.get(), &options, layout, &failure);
            const CoreError owned(failure);
            if (!valid)
                return reject(errorMessage(owned, tr("Invalid export dimensions.")));
        }
    }
    return m_exports->enqueue(std::move(project), path, options, error);
}

void EditorController::cancelExport()
{
    m_exports->cancelActive();
}

bool EditorController::mcpEnabled() const
{
    return m_mcp->port() != 0;
}

#ifdef Q_OS_WIN
MagicController *EditorController::magic()
{
    if (!m_magic)
        m_magic = std::make_unique<MagicController>(*this);
    return m_magic.get();
}
#endif

QUrl EditorController::mcpEndpoint() const
{
    const auto port = m_mcp->port();
    return port ? QUrl(QStringLiteral("http://127.0.0.1:%1/mcp").arg(port)) : QUrl{};
}

void EditorController::startMcp()
{
    QSettings settings;
    if (!settings.value(QStringLiteral("agents/enabled"), true).toBool())
        return;
    QString error;
    if (!m_mcp->start(ER_MCP_PORT, &error) && !m_mcp->start(0, &error))
        setStatus(error);
    Q_EMIT mcpChanged();
}

void EditorController::setMcpEnabled(bool enabled)
{
    if (enabled == mcpEnabled())
        return;
    if (enabled) {
        QString error;
        if (!m_mcp->start(ER_MCP_PORT, &error) && !m_mcp->start(0, &error)) {
            setStatus(error);
            return;
        }
    } else {
        m_mcp->stop();
    }
    QSettings settings;
    settings.setValue(QStringLiteral("agents/enabled"), enabled);
    Q_EMIT mcpChanged();
    setStatus(enabled ? tr("External agents enabled") : tr("External agents disabled"));
}

void EditorController::copyMcpEndpoint()
{
    const QUrl endpoint = mcpEndpoint();
    if (endpoint.isEmpty())
        return;
    QGuiApplication::clipboard()->setText(endpoint.toString());
    setStatus(tr("Copied MCP endpoint"));
}

QVariantList EditorController::agentConnections() const
{
    QVariantList rows;
#ifdef Q_OS_WIN
    using AgentConnect::State;
    const auto program = QCoreApplication::applicationFilePath();
    const bool standardPort = m_mcp->port() == ER_MCP_PORT;
    for (const auto &client : AgentConnect::discover()) {
        const auto state = AgentConnect::status(client, program);
        QString label;
        switch (state) {
        case State::Unavailable: label = tr("Client configuration not found"); break;
        case State::Ready: label = standardPort ? tr("Ready to configure") : tr("Default MCP port unavailable"); break;
        case State::Configured: label = standardPort ? tr("Configured") : tr("Configured, MCP port unavailable"); break;
        case State::Repair: label = tr("Editroom path changed"); break;
        case State::Conflict: label = tr("Configuration conflict"); break;
        case State::Invalid: label = tr("Configuration unreadable"); break;
        }
        rows.append(QVariantMap{{QStringLiteral("name"), AgentConnect::name(client.kind)},
            {QStringLiteral("status"), label}, {QStringLiteral("repair"), state == State::Repair},
            {QStringLiteral("canConnect"), standardPort && (state == State::Ready || state == State::Repair)},
            {QStringLiteral("canDisconnect"), state == State::Configured || state == State::Repair}});
    }
#endif
    return rows;
}

QString EditorController::configureAgent(const QString &name, bool enabled) const
{
#ifdef Q_OS_WIN
    for (const auto &client : AgentConnect::discover()) {
        if (AgentConnect::name(client.kind) == name) {
            QString error;
            AgentConnect::change(client, QCoreApplication::applicationFilePath(), m_mcp->port(), enabled, error);
            return error;
        }
    }
#else
    Q_UNUSED(name);
    Q_UNUSED(enabled);
#endif
    return tr("Unknown agent client.");
}
