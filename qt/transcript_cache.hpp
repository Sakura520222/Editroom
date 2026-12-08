#ifndef EDITROOM_QT_TRANSCRIPT_CACHE_HPP
#define EDITROOM_QT_TRANSCRIPT_CACHE_HPP

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>

struct TranscriptWord {
    double start;
    double end;
    QString text;
};

struct Transcript {
    QString language;
    QList<TranscriptWord> words;
};

struct TranscriptKey {
    QString source, cli, model, language;
    QByteArray digest;

    bool current() const;
};

std::optional<TranscriptKey> transcriptKey(const QString &source, const QString &cli,
                                           const QString &model, const QString &language);

class QtTranscriptCache {
public:
    explicit QtTranscriptCache(QString directory = {});

    static std::optional<Transcript> readRecognition(const QString &path, QString *error = nullptr);
    std::optional<Transcript> lookup(const TranscriptKey &key) const;
    bool store(const TranscriptKey &key, const Transcript &transcript) const;

private:
    QString m_directory;
};

QJsonObject transcriptResult(const Transcript &transcript, const QString &assetId, const QString &name,
                             double duration, bool includeWords);
QJsonArray transcriptSearch(const Transcript &transcript, const QString &phrase);

#endif
