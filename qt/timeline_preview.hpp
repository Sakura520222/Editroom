#ifndef EDITROOM_QT_TIMELINE_PREVIEW_HPP
#define EDITROOM_QT_TIMELINE_PREVIEW_HPP

#include "core.hpp"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QTemporaryDir>

class RenderedTimelinePreview;

struct TimelinePreviewResult {
    std::shared_ptr<const RenderedTimelinePreview> preview;
    QString error;
};

class RenderedTimelinePreview final
{
public:
    static TimelinePreviewResult render(ProjectSnapshot project, const QHash<QString, QString> &proxies,
                                        double firstTime, double lastTime, GCancellable *cancel,
                                        std::shared_ptr<const RenderedTimelinePreview> previous = {});
    const ErProject *project() const;
    bool covers(double start, double end) const;
    bool sourcesCurrent(GCancellable *cancel = nullptr) const;

private:
    struct Input {
        QString path;
        QString identity;
        qint64 size = -1;
        quint64 seconds = 0;
        quint32 micros = 0;
        bool operator==(const Input &) const = default;
    };

    struct Segment {
        std::shared_ptr<QTemporaryDir> directory;
        Input file;
        QByteArray fingerprint;
        quint64 first = 0;
        quint64 end = 0;
    };

    static Input stamp(const QString &path, GCancellable *cancel);

    QByteArray sceneKey_;
    QList<Input> inputs_;
    QHash<QString, Input> proxyInputs_;
    QList<Segment> segments_;
    Project project_;
    quint64 firstFrame_ = 0;
    quint64 endFrame_ = 0;
};

#endif
