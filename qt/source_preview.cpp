#include "source_preview.hpp"
#include "audio_scrub.hpp"

#include "preview.hpp"

extern "C" {
#include "placement.h"
}

#include <QDir>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {

QString text(const char *value)
{
    return value ? QString::fromUtf8(value) : QString{};
}

bool localMediaPath(const QString &path)
{
    const QString native = QDir::fromNativeSeparators(path);
#ifdef Q_OS_WIN
    return native.startsWith(QStringLiteral("//")) ||
           (native.size() >= 3 && native[0].isLetter() && native[1] == u':' && native[2] == u'/');
#else
    return native.startsWith(u'/');
#endif
}

ProjectSnapshot sourceSequence(const ErAsset &asset, GError **error)
{
    Project sequence(er_project_new());
    if (asset.width > 0 && asset.height > 0) {
        const double scale = std::min(1.0, 8192.0 / std::max(asset.width, asset.height));
        sequence->width = std::max(2, qRound(asset.width * scale));
        sequence->height = std::max(2, qRound(asset.height * scale));
    }
    if (std::isfinite(asset.fps) && asset.fps >= 1 && asset.fps <= 1000)
        sequence->fps = asset.fps;

    ErAsset original = asset;
    original.relative_path = nullptr;
    original.extra = nullptr;
    const ErAsset *copy = er_project_add_asset(sequence.get(), &original, error);
    if (!copy || !er_project_place_at_playhead(sequence.get(), copy->id, nullptr, 0, error))
        return {};
    return ProjectSnapshot(std::move(sequence));
}

} // namespace

QtSourcePreview::QtSourcePreview(std::shared_ptr<PreviewThread> thread,
                                 std::shared_ptr<PreviewRegistry> registry, QObject *parent)
    : QObject(parent),
      m_thread(thread ? std::move(thread) : std::make_shared<PreviewThread>()),
      m_registry(registry ? std::move(registry) : std::make_shared<PreviewRegistry>()),
      m_store(std::make_shared<PreviewStore>()),
      m_previewId(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    m_registry->insert(m_previewId, m_store);
}

QtSourcePreview::~QtSourcePreview()
{
    if (m_worker) {
        QMetaObject::invokeMethod(m_worker, &PreviewWorker::suspend, Qt::QueuedConnection);
        m_worker->deleteLater();
    }
    m_registry->remove(m_previewId);
}

bool QtSourcePreview::active() const { return bool(m_source); }
QString QtSourcePreview::assetId() const { return m_assetId; }
QString QtSourcePreview::assetPath() const { return m_assetPath; }
QString QtSourcePreview::title() const { return m_title; }
bool QtSourcePreview::playable() const { return active() && m_duration > 0; }
double QtSourcePreview::duration() const { return m_duration; }
double QtSourcePreview::fps() const { return m_source ? m_source->fps : 30.0; }
double QtSourcePreview::time() const { return m_time; }
bool QtSourcePreview::playing() const { return m_playing; }
QString QtSourcePreview::status() const { return m_status; }

QUrl QtSourcePreview::previewSource() const
{
    return m_hasFrame ? QUrl(QStringLiteral("image://preview/%1/frame-%2").arg(m_previewId).arg(m_frame)) : QUrl{};
}

bool QtSourcePreview::open(const ErAsset &asset)
{
    const QString path = text(asset.path);
    const QString id = text(asset.id);
    if (!localMediaPath(path)) {
        setStatus(tr("This media has no local path to preview."));
        return false;
    }
    if (active() && m_assetId == id && m_assetPath == path)
        return true;

    GError *failure = nullptr;
    ProjectSnapshot source = sourceSequence(asset, &failure);
    const CoreError error(failure);
    if (!source) {
        setStatus(coreFailure(error.get(), tr("This media could not be previewed.")));
        return false;
    }

    const bool switching = active();
    if (!switching)
        Q_EMIT aboutToOpen();
    m_source = std::move(source);
    ++m_generation;
    m_assetId = id;
    m_assetPath = path;
    const auto *copy = static_cast<const ErAsset *>(m_source->assets->pdata[0]);
    m_title = text(copy->name);
    m_duration = copy->kind == ER_MEDIA_IMAGE ? 0.0 : er_project_duration(m_source.get());
    setTime(0);
    setPlaying(false);
    setStatus({});
    clearFrame();
    Q_EMIT sourceChanged();
    if (!switching)
        Q_EMIT activeChanged();
    requestFrame();
    return true;
}

void QtSourcePreview::close()
{
    if (!active())
        return;
    // The owner may queue the project's resume as soon as activeChanged is emitted.
    if (m_worker)
        QMetaObject::invokeMethod(m_worker, &PreviewWorker::suspend, Qt::QueuedConnection);
    ++m_request;
    m_pending = false;
    m_source.reset();
    m_assetId.clear();
    m_assetPath.clear();
    m_title.clear();
    m_duration = 0;
    setTime(0);
    setPlaying(false);
    setStatus({});
    clearFrame();
    Q_EMIT sourceChanged();
    Q_EMIT activeChanged();
}

void QtSourcePreview::seek(double seconds)
{
    if (!playable() || !std::isfinite(seconds))
        return;
    const double target = std::clamp(seconds, 0.0, m_duration);
    const double fps = m_source->fps;
    setTime(std::min(m_duration, std::round(target * fps) / fps));
    setPlaying(false);
    requestFrame();
}

void QtSourcePreview::togglePlayback()
{
    if (!playable())
        return;
    if (!m_playing && m_time >= m_duration)
        setTime(0);
    setPlaying(!m_playing);
    requestFrame();
}

void QtSourcePreview::startWorker()
{
    m_worker = new PreviewWorker;
    m_worker->moveToThread(m_thread.get());
    connect(m_thread.get(), &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &PreviewWorker::completed, this,
        [this](quint64 request, bool, const QString &error) {
            if (request != m_inFlight)
                return;
            m_inFlight = 0;
            if (request == m_request && !error.isEmpty()) {
                setPlaying(false);
                clearFrame();
                setStatus(error);
            }
            submitPending();
        });
    connect(m_worker, &PreviewWorker::frameReady, this,
        [this](quint64 request, const QImage &image, double seconds, bool) {
            if (request != m_request || !active())
                return;
            m_store->setFrame(image);
            m_hasFrame = !image.isNull();
            ++m_frame;
            if (m_playing)
                setTime(seconds);
            Q_EMIT previewChanged();
        });
    connect(m_worker, &PreviewWorker::playbackEnded, this, [this](quint64 request, double seconds) {
        if (request == m_request && active()) {
            setTime(seconds);
            setPlaying(false);
        }
    });
    connect(m_worker, &PreviewWorker::playbackFailed, this, [this](quint64 request, const QString &error) {
        if (request == m_request && active()) {
            setPlaying(false);
            setStatus(error);
        }
    });
    if (!m_thread->isRunning())
        m_thread->start();
}

void QtSourcePreview::requestFrame()
{
    ++m_request;
    m_pending = true;
    setStatus({});
    submitPending();
}

void QtSourcePreview::submitPending()
{
    if (!active() || m_inFlight || !m_pending)
        return;
    if (!m_worker)
        startWorker();
    m_inFlight = m_request;
    m_pending = false;
    auto *worker = m_worker;
    const double end = er_project_duration(m_source.get());
    auto transport = m_playing ? std::make_shared<PreviewAudioTransport>(m_thread->audioOutput()) : nullptr;
    QMetaObject::invokeMethod(worker, [worker, project = m_source, generation = m_generation,
                                     request = m_request, time = m_time, end, transport = std::move(transport)] {
        worker->submit(project, generation, request, time, end, transport, {});
    }, Qt::QueuedConnection);
}

void QtSourcePreview::setTime(double seconds)
{
    seconds = std::clamp(seconds, 0.0, m_duration);
    if (m_time != seconds) {
        m_time = seconds;
        Q_EMIT timeChanged();
    }
}

void QtSourcePreview::setPlaying(bool playing)
{
    if (m_playing != playing) {
        m_playing = playing;
        Q_EMIT playingChanged();
    }
}

void QtSourcePreview::setStatus(QString status)
{
    if (m_status != status) {
        m_status = std::move(status);
        Q_EMIT statusChanged();
    }
}

void QtSourcePreview::clearFrame()
{
    if (m_hasFrame) {
        m_store->setFrame({});
        m_hasFrame = false;
        Q_EMIT previewChanged();
    }
}
