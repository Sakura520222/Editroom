#ifndef EDITROOM_QT_SOURCE_PREVIEW_HPP
#define EDITROOM_QT_SOURCE_PREVIEW_HPP

#include "core.hpp"

#include <QObject>
#include <QUrl>

class PreviewRegistry;
class PreviewStore;
class PreviewThread;
class PreviewWorker;

class QtSourcePreview final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY activeChanged FINAL)
    Q_PROPERTY(QString assetId READ assetId NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QString assetPath READ assetPath NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QString title READ title NOTIFY sourceChanged FINAL)
    Q_PROPERTY(bool playable READ playable NOTIFY sourceChanged FINAL)
    Q_PROPERTY(double duration READ duration NOTIFY sourceChanged FINAL)
    Q_PROPERTY(double fps READ fps NOTIFY sourceChanged FINAL)
    Q_PROPERTY(double time READ time NOTIFY timeChanged FINAL)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged FINAL)
    Q_PROPERTY(QUrl previewSource READ previewSource NOTIFY previewChanged FINAL)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged FINAL)

public:
    explicit QtSourcePreview(std::shared_ptr<PreviewThread> thread = {},
                             std::shared_ptr<PreviewRegistry> registry = {}, QObject *parent = nullptr);
    ~QtSourcePreview() override;

    bool active() const;
    QString assetId() const;
    QString assetPath() const;
    QString title() const;
    bool playable() const;
    double duration() const;
    double fps() const;
    double time() const;
    bool playing() const;
    QUrl previewSource() const;
    QString status() const;

    bool open(const ErAsset &asset);
    Q_INVOKABLE void close();
    Q_INVOKABLE void seek(double seconds);
    Q_INVOKABLE void togglePlayback();

Q_SIGNALS:
    // Stop the timeline on the shared preview thread before source playback takes ownership of audio.
    void aboutToOpen();
    void activeChanged();
    void sourceChanged();
    void timeChanged();
    void playingChanged();
    void previewChanged();
    void statusChanged();

private:
    void startWorker();
    void requestFrame();
    void submitPending();
    void setTime(double seconds);
    void setPlaying(bool playing);
    void setStatus(QString status);
    void clearFrame();

    const std::shared_ptr<PreviewThread> m_thread;
    const std::shared_ptr<PreviewRegistry> m_registry;
    const std::shared_ptr<PreviewStore> m_store;
    const QString m_previewId;
    PreviewWorker *m_worker = nullptr;
    ProjectSnapshot m_source;
    QString m_assetId;
    QString m_assetPath;
    QString m_title;
    QString m_status;
    double m_duration = 0;
    double m_time = 0;
    quint64 m_generation = 0;
    quint64 m_request = 0;
    quint64 m_inFlight = 0;
    quint64 m_frame = 0;
    bool m_pending = false;
    bool m_hasFrame = false;
    bool m_playing = false;
};

#endif
