#ifndef EDITROOM_QT_MEDIA_ANALYZER_HPP
#define EDITROOM_QT_MEDIA_ANALYZER_HPP

#include "core.hpp"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <optional>

struct AnalysisSource {
    QString path;
    ErMediaKind kind = ER_MEDIA_VIDEO;
    double duration = 0;

    bool operator==(const AnalysisSource &) const = default;
};

struct FrameMeasure {
    double time = 0, luma = 0, sharpness = 0, motion = 0, color = 0;
    int faces = 0;
};

struct ClipAnalysis {
    double duration = 0;
    QDateTime created;
    QList<FrameMeasure> samples;
};

struct MusicAnalysis {
    double duration = 0, bpm = 0;
    QList<double> beats, energy;
    int barPhase = 0;
};

struct MediaAnalysis {
    std::optional<ClipAnalysis> clip;
    std::optional<MusicAnalysis> music;
    QString error;
    QByteArray sourceKey;
    bool cached = false;
};

QByteArray mediaAnalysisKey(const AnalysisSource &source);
MediaAnalysis analyzeMedia(const AnalysisSource &source, const QString &cacheDirectory, GCancellable *cancel);
std::optional<MusicAnalysis> analyzeMusic(const QString &path, GCancellable *cancel, QString &error);
QList<double> analysisScores(const QList<FrameMeasure> &samples);
QJsonObject mediaAnalysisJson(const MediaAnalysis &analysis, double momentLength);

#endif
