#ifndef EDITROOM_QT_AUDIO_SCRUB_HPP
#define EDITROOM_QT_AUDIO_SCRUB_HPP

#include "core.hpp"

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QString>

// One device for both windows sharing a preview thread. Normal MLT
// transport takes priority over the short scrub snippets.
class AudioScrubOutput final : public QObject
{
    Q_OBJECT

public:
    ~AudioScrubOutput() override;
    QString warm(const QObject *owner);
    bool play(const QObject *owner, const QByteArray &snippet);
    void stop(const QObject *owner, bool releaseDevice);

Q_SIGNALS:
    void transportReleased();

private:
    friend class PreviewAudioTransport;
    void beginTransport();
    void endTransport();
    QString open(const QObject *owner);
    void close();
    QMutex mutex_;
    quint32 device_ = 0;
    unsigned transports_ = 0;
    const QObject *owner_ = nullptr;
};

// Acquire on the GUI thread before posting a play request. The lease stays
// alive on the preview worker until the MLT consumer has stopped.
class PreviewAudioTransport final
{
public:
    explicit PreviewAudioTransport(AudioScrubOutput &output);
    ~PreviewAudioTransport();
    PreviewAudioTransport(const PreviewAudioTransport &) = delete;
    PreviewAudioTransport &operator=(const PreviewAudioTransport &) = delete;

private:
    AudioScrubOutput &output_;
};

QByteArray audioScrubSnippet(GBytes *pcm, double seconds);

#endif
