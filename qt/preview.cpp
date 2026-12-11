#include "preview.hpp"
#include "audio_scrub.hpp"
#include "scrub_cache.hpp"
#include "timeline_preview.hpp"

#include <QMutexLocker>
#include <algorithm>
#include <atomic>
#include <limits>
#include <utility>

namespace {

constexpr int previewWidth = 960;
constexpr int previewHeight = 540;

void releasePixels(void *data)
{
    g_bytes_unref(static_cast<GBytes *>(data));
}

} // namespace

QImage rgbaPreviewImage(GBytes *bytes, int width, int height)
{
    std::unique_ptr<GBytes, decltype(&g_bytes_unref)> owned(bytes, g_bytes_unref);
    if (!owned || width <= 0 || height <= 0 || width > 8192 || height > 8192)
        return {};
    gsize size = 0;
    const auto *data = static_cast<const uchar *>(g_bytes_get_data(owned.get(), &size));
    const qsizetype stride = qsizetype(width) * 4;
    if (!data || size != gsize(stride * height))
        return {};
    QImage image(data, width, height, stride, QImage::Format_RGBA8888, releasePixels, owned.get());
    if (!image.isNull())
        owned.release();
    return image;
}

namespace {

QString errorMessage(GError *error, QString fallback)
{
    CoreError owned(error);
    return coreFailure(owned.get(), fallback);
}

QImage seekImage(ErMedia *graph, double time, GError **error)
{
    int width = 0, height = 0;
    GBytes *pixels = er_media_seek(graph, time, previewWidth, previewHeight, &width, &height, error);
    return rgbaPreviewImage(pixels, width, height);
}

} // namespace

struct PreviewWorker::PlaybackWake {
    PreviewWorker *worker;
    quint64 epoch;
    std::atomic_bool queued{false};
};

PreviewThread::PreviewThread() : audioOutput_(std::make_unique<AudioScrubOutput>())
{
}

PreviewThread::~PreviewThread()
{
    quit();
    wait();
}

AudioScrubOutput &PreviewThread::audioOutput() const { return *audioOutput_; }

PreviewWorker::PreviewWorker(QObject *parent)
    : QObject(parent), deadlineTimer_(new QTimer(this))
{
    deadlineTimer_->setSingleShot(true);
    deadlineTimer_->setTimerType(Qt::PreciseTimer);
    connect(deadlineTimer_, &QTimer::timeout, this, &PreviewWorker::drainPlayback);
}

PreviewWorker::~PreviewWorker()
{
    suspend();
}

void PreviewWorker::submit(ProjectSnapshot project, quint64 modelGeneration, quint64 requestId,
                           double time, double end, std::shared_ptr<PreviewAudioTransport> transport,
                           const QHash<QString, QString> &proxyPaths,
                           std::shared_ptr<const RenderedTimelinePreview> rendered, double volume)
{
    if (!project) {
        suspend();
        Q_EMIT completed(requestId, false, {});
        return;
    }
    stopPlayback();
    monitorVolume_ = volume;

    if (modelGeneration_ != modelGeneration) {
        graph_.reset();
        scrubGraph_.reset();
        scrubPaths_.clear();
        rejectedProxy_ = false;
        modelGeneration_ = modelGeneration;
    }

    const bool play = bool(transport);
    const double endTime = std::min(end, er_project_duration(project.get()));
    if (play && rendered && rendered->covers(time, endTime)) {
        if (rendered->sourcesCurrent()) {
            graph_.reset();
            scrubGraph_.reset();
            scrubPaths_.clear();
            renderedGraph_.reset(er_media_new(rendered->project(), nullptr));
            if (renderedGraph_ && startPlayback(renderedGraph_.get(), time, endTime, nullptr)) {
                renderedPlayback_ = std::move(rendered);
            } else {
                renderedGraph_.reset();
                Q_EMIT renderedPreviewRejected(requestId);
            }
        } else {
            Q_EMIT renderedPreviewRejected(requestId);
        }
    }

    QImage image;
    if (!playingGraph_ && !proxyPaths.isEmpty()) {
        auto currentPaths = proxyPaths;
        currentPaths.removeIf([&](QHash<QString, QString>::iterator entry) {
            const auto *asset = er_project_asset(project.get(), entry.key().toUtf8().constData());
            return !asset || !asset->path || !QtScrubCache::matchesSource(QString::fromUtf8(asset->path), entry.value());
        });
        const bool rejected = currentPaths.size() != proxyPaths.size();
        if (rejected && (!rejectedProxy_ || scrubPaths_ != currentPaths))
            graph_.reset();
        rejectedProxy_ = rejected;
        if (scrubPaths_ != currentPaths) {
            scrubGraph_.reset();
            scrubPaths_ = std::move(currentPaths);
            if (!scrubPaths_.isEmpty()) {
                const std::unique_ptr<GHashTable, decltype(&g_hash_table_unref)> paths(
                    g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free), g_hash_table_unref);
                for (auto it = scrubPaths_.cbegin(); it != scrubPaths_.cend(); ++it) {
                    g_hash_table_insert(paths.get(), g_strdup(it.key().toUtf8().constData()),
                                        g_strdup(it.value().toUtf8().constData()));
                }
                if (play)
                    graph_.reset();
                scrubGraph_.reset(er_media_new_preview(project.get(), paths.get(), nullptr));
                if (scrubGraph_ && !er_media_uses_proxies(scrubGraph_.get()))
                    scrubGraph_.reset();
            }
        }
        if (!play && scrubGraph_)
            image = seekImage(scrubGraph_.get(), time, nullptr);
    }

    const bool usedProxy = !image.isNull();
    if (play) {
        if (!playingGraph_ && !proxyPaths.isEmpty() && scrubGraph_) {
            graph_.reset();
            startPlayback(scrubGraph_.get(), time, endTime, nullptr);
        }
        if (!playingGraph_) {
            scrubGraph_.reset();
            scrubPaths_.clear();
            GError *error = nullptr;
            if (!graph_)
                graph_.reset(er_media_new(project.get(), &error));
            if (!graph_ || !startPlayback(graph_.get(), time, endTime, &error)) {
                Q_EMIT completed(requestId, false, errorMessage(error, tr("Could not start playback.")));
                return;
            }
        }
        audioTransport_ = std::move(transport);
        playingRequest_ = requestId;
        playbackEnd_ = endTime;
        Q_EMIT completed(requestId, true, {});
        return;
    }

    GError *error = nullptr;
    if (!usedProxy && !graph_) {
        graph_.reset(er_media_new(project.get(), &error));
        if (!graph_) {
            Q_EMIT completed(requestId, false, errorMessage(error, tr("Could not open the preview.")));
            return;
        }
    }
    if (!usedProxy)
        image = seekImage(graph_.get(), time, &error);
    if (image.isNull()) {
        Q_EMIT completed(requestId, false, errorMessage(error, tr("Could not decode the preview frame.")));
        return;
    }
    Q_EMIT completed(requestId, false, {});
    Q_EMIT frameReady(requestId, std::move(image), time, usedProxy, false);
}

bool PreviewWorker::startPlayback(ErMedia *graph, double time, double end, GError **error)
{
    playbackWake_ = std::make_unique<PlaybackWake>(this, ++playbackEpoch_);
    if (!er_media_play_to_monitor(graph, time, end, previewWidth, previewHeight, monitorVolume_,
                                  playbackNotify, playbackWake_.get(), error)) {
        playbackWake_.reset();
        return false;
    }
    playingGraph_ = graph;
    return true;
}

void PreviewWorker::setMonitorVolume(double volume)
{
    monitorVolume_ = volume;
    if (playingGraph_)
        er_media_monitor_volume(playingGraph_, volume);
}

void PreviewWorker::playbackNotify(gpointer context, gboolean)
{
    auto &wake = *static_cast<PlaybackWake *>(context);
    if (wake.queued.exchange(true, std::memory_order_acq_rel))
        return;
    QMetaObject::invokeMethod(wake.worker, [worker = wake.worker, epoch = wake.epoch] {
        if (!worker->playbackWake_ || worker->playbackWake_->epoch != epoch)
            return;
        worker->playbackWake_->queued.store(false, std::memory_order_release);
        worker->drainPlayback();
    }, Qt::QueuedConnection);
}

void PreviewWorker::stopPlayback()
{
    deadlineTimer_->stop();
    if (playingGraph_)
        er_media_stop(std::exchange(playingGraph_, nullptr));
    audioTransport_.reset();
    playbackWake_.reset();
    renderedGraph_.reset();
    renderedPlayback_.reset();
}

void PreviewWorker::suspend()
{
    stopPlayback();
    graph_.reset();
    scrubGraph_.reset();
    scrubPaths_.clear();
    rejectedProxy_ = false;
}

void PreviewWorker::drainPlayback()
{
    if (!playingGraph_)
        return;
    if (er_media_color_failed(playingGraph_)) {
        stopPlayback();
        Q_EMIT playbackFailed(playingRequest_, tr("Could not decode the preview frame."));
        return;
    }
    const bool rendered = playingGraph_ == renderedGraph_.get();
    const bool proxy = rendered || playingGraph_ == scrubGraph_.get();
    gboolean ended = FALSE;
    do {
        double time = 0;
        int width = 0, height = 0;
        GBytes *pixels = er_media_playback_frame(playingGraph_, &time, &width, &height, &ended);
        if (!pixels)
            break;
        QImage image = rgbaPreviewImage(pixels, width, height);
        if (!image.isNull())
            Q_EMIT frameReady(playingRequest_, std::move(image), time, proxy, rendered);
    } while (!ended);
    if (ended) {
        stopPlayback();
        Q_EMIT playbackEnded(playingRequest_, playbackEnd_);
    } else if (const gint64 deadline = er_media_playback_deadline(playingGraph_); deadline > 0) {
        const gint64 milliseconds = (std::max<gint64>(0, deadline - g_get_monotonic_time()) + 999) / 1000;
        deadlineTimer_->start(int(std::min<gint64>(milliseconds, std::numeric_limits<int>::max())));
    }
}

void PreviewStore::setFrame(const QImage &image)
{
    const QMutexLocker lock(&mutex_);
    image_ = image;
}

QImage PreviewStore::frame() const
{
    const QMutexLocker lock(&mutex_);
    return image_;
}

void PreviewRegistry::insert(const QString &id, const std::shared_ptr<PreviewStore> &store)
{
    const QMutexLocker lock(&mutex_);
    stores_.insert(id, store);
}

void PreviewRegistry::remove(const QString &id)
{
    const QMutexLocker lock(&mutex_);
    stores_.remove(id);
}

QImage PreviewRegistry::frame(const QString &id) const
{
    std::shared_ptr<PreviewStore> store;
    {
        const QMutexLocker lock(&mutex_);
        store = stores_.value(id);
    }
    return store ? store->frame() : QImage{};
}

PreviewProvider::PreviewProvider(std::shared_ptr<PreviewStore> store)
    : QQuickImageProvider(QQuickImageProvider::Image), store_(std::move(store))
{
}

PreviewProvider::PreviewProvider(std::shared_ptr<PreviewRegistry> registry)
    : QQuickImageProvider(QQuickImageProvider::Image), registry_(std::move(registry))
{
}

QImage PreviewProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    QImage image = registry_ ? registry_->frame(id.section(u'/', 0, 0)) : store_->frame();
    if (size)
        *size = image.size();
    if (!image.isNull() && requestedSize.isValid() && !requestedSize.isEmpty() && requestedSize != image.size())
        return image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return image;
}
