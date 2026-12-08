#ifndef EDITROOM_QT_AUDIO_ANALYSIS_HPP
#define EDITROOM_QT_AUDIO_ANALYSIS_HPP

#include "core.hpp"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QVariantList>
#include <QVariantMap>

class QtAudioAnalysis final : public QObject
{
    Q_OBJECT

public:
    QtAudioAnalysis();
    ~QtAudioAnalysis() override;
    void setSources(const ErProject *project, bool active);
    void invalidate(const QStringList &paths);
    QVariantList waveform(const ErProject *project, const QString &id, double from, double to, int columns) const;
    QVariantMap meters() const;
    void measure(const ErProject *project, double time);
    void silence();

Q_SIGNALS:
    void waveformsChanged();
    void metersChanged();

private:
    struct Reading {
        double level = -60, peak = -60;
        qint64 holdUntil = 0;
        bool clipped = false;
        bool measure(double db, qint64 now);
        QVariantMap values() const;
    };
    void startNext();
    void finished();

    QSet<QString> paths_;
    QHash<QString, std::shared_ptr<GArray>> waves_;
    QFutureWatcher<std::shared_ptr<GArray>> job_;
    std::shared_ptr<GCancellable> cancel_;
    QString readingPath_;
    QHash<QString, Reading> tracks_;
    Reading left_, right_;
    QElapsedTimer clock_;
    bool activeMeters_ = false;
};

#endif
