#ifndef EDITROOM_QT_PREVIEW_HPP
#define EDITROOM_QT_PREVIEW_HPP

#include "core.hpp"

#include <QImage>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QQuickImageProvider>
#include <QThread>
#include <QTimer>
#include <memory>

class AudioScrubOutput;
class PreviewAudioTransport;
class RenderedTimelinePreview;

/* Takes ownership of the packed RGBA bytes. */
QImage rgbaPreviewImage(GBytes *bytes, int width, int height);

class PreviewThread final : public QThread
{
public:
    PreviewThread();
    ~PreviewThread() override;
    AudioScrubOutput &audioOutput() const;

private:
    std::unique_ptr<AudioScrubOutput> audioOutput_;
};

class PreviewWorker : public QObject
{
    Q_OBJECT

public:
    explicit PreviewWorker(QObject *parent = nullptr);
    ~PreviewWorker() override;

    // The controller queues submissions to the worker thread.
    void submit(ProjectSnapshot project, quint64 modelGeneration, quint64 requestId,
                double time, double end, std::shared_ptr<PreviewAudioTransport> transport,
                const QHash<QString, QString> &proxyPaths,
                std::shared_ptr<const RenderedTimelinePreview> rendered = {}, double volume = 1.0);
    void suspend();
    void setMonitorVolume(double volume);

Q_SIGNALS:
    void completed(quint64 requestId, bool started, QString error);
    void frameReady(quint64 requestId, QImage image, double time, bool proxy, bool rendered);
    void renderedPreviewRejected(quint64 requestId);
    void playbackEnded(quint64 requestId, double time);
    void playbackFailed(quint64 requestId, QString error);

private:
    struct PlaybackWake;
    bool startPlayback(ErMedia *graph, double time, double end, GError **error);
    void stopPlayback();
    void drainPlayback();
    static void playbackNotify(gpointer context, gboolean frameReady);

    std::shared_ptr<PreviewAudioTransport> audioTransport_;
    Media graph_;
    Media scrubGraph_;
    Media renderedGraph_;
    std::shared_ptr<const RenderedTimelinePreview> renderedPlayback_;
    ErMedia *playingGraph_ = nullptr;
    QHash<QString, QString> scrubPaths_;
    bool rejectedProxy_ = false;
    QTimer *deadlineTimer_;
    std::unique_ptr<PlaybackWake> playbackWake_;
    quint64 playbackEpoch_ = 0;
    quint64 modelGeneration_ = 0;
    quint64 playingRequest_ = 0;
    double playbackEnd_ = 0;
    double monitorVolume_ = 1;
};

class PreviewStore
{
public:
    void setFrame(const QImage &image);
    QImage frame() const;

private:
    mutable QMutex mutex_;
    QImage image_;
};

class PreviewRegistry
{
public:
    void insert(const QString &id, const std::shared_ptr<PreviewStore> &store);
    void remove(const QString &id);
    QImage frame(const QString &id) const;

private:
    mutable QMutex mutex_;
    QHash<QString, std::shared_ptr<PreviewStore>> stores_;
};

class PreviewProvider : public QQuickImageProvider
{
public:
    explicit PreviewProvider(std::shared_ptr<PreviewStore> store);
    explicit PreviewProvider(std::shared_ptr<PreviewRegistry> registry);
    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;

private:
    std::shared_ptr<PreviewStore> store_;
    std::shared_ptr<PreviewRegistry> registry_;
};

#endif
