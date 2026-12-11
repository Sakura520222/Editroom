#ifndef EDITROOM_QT_SPEECH_LIBRARY_HPP
#define EDITROOM_QT_SPEECH_LIBRARY_HPP

#include "transcript_cache.hpp"
#include "transcription.hpp"
#include "scene_library.hpp"

#include <functional>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QThreadPool>

struct SpeechRuntime {
    QString cli, model, language;
    static SpeechRuntime load();
    bool available() const;
    void save() const;
};

struct SpeechAsset {
    QString id, name, path;
    double duration = 0;
    bool hasAudio = false;
    bool hasVisual = false;
    std::optional<SceneEntry> scene;
};

class SpeechLibrary final : public QObject
{
public:
    struct Reply {
        std::optional<QJsonObject> result;
    };

    SpeechLibrary();
    ~SpeechLibrary() override;
    void setDirectory(const QString &directory);
    void setCache(QtTranscriptCache cache) { cache_ = std::move(cache); }
    QtTranscriptCache cache() const;
    std::shared_ptr<Reply> transcript(SpeechAsset asset, bool includeWords);
    std::shared_ptr<Reply> search(QList<SpeechAsset> assets, const QString &shows, const QString &said);
    std::shared_ptr<Reply> describe(QList<SpeechAsset> assets, QJsonArray library);

private:
    struct Request {
        std::shared_ptr<Reply> reply;
        SpeechAsset asset;
        bool includeWords;
    };
    struct Recording {
        TranscriptKey key;
        QList<Request> requests;
    };

    void startNext();
    void deliver(const Transcript *transcript, const QString &error, bool unsupportedLanguage = false);
    void recognized(const QString &path);
    std::shared_ptr<Reply> lookup(std::function<QJsonObject()> task);

    QtTranscriptCache cache_;
    QtTranscription worker_;
    QThreadPool pool_;
    QHash<QByteArray, std::shared_ptr<Recording>> records_;
    QList<std::shared_ptr<Recording>> pending_;
    std::shared_ptr<Recording> active_;
    int lookups_ = 0;
};

#endif
