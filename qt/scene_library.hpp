#ifndef EDITROOM_QT_SCENE_LIBRARY_HPP
#define EDITROOM_QT_SCENE_LIBRARY_HPP

#include "media_analyzer.hpp"

#include <QFutureWatcher>
#include <QHash>
#include <QJsonArray>
#include <QThreadPool>

struct SceneTag {
    QString name;
    QList<double> times;
    double confidence = 0;
};

struct SceneEntry {
    AnalysisSource source;
    QByteArray key;
    QList<SceneTag> tags;

    bool current() const;
};

QStringList sceneTerms(const QString &query);
bool sceneMatches(const QString &name, const SceneEntry *entry, const QStringList &terms, bool typing = false);
QJsonArray sceneMatchesJson(const SceneEntry *entry, const QStringList &terms);

class SceneLibrary final : public QObject {
    Q_OBJECT

public:
    SceneLibrary();
    ~SceneLibrary() override;
    void setActive(bool active);
    void setSources(QList<AnalysisSource> sources);
    void invalidate(const QStringList &paths);
    const SceneEntry *entry(const QString &path) const;
    quint64 revision() const;

Q_SIGNALS:
    void changed();

private:
    void startNext();
    void notifyChanged();

    const QString model_;
    const QString directory_;
    QList<AnalysisSource> sources_;
    QHash<QString, std::optional<SceneEntry>> entries_;
    bool active_ = true;
    quint64 revision_ = 0;
    AnalysisSource working_;
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancel_{nullptr, g_object_unref};
    QThreadPool pool_;
    QFutureWatcher<std::optional<SceneEntry>> watcher_;
};

// Runs on the scene library's worker thread. An empty list means frames were
// classified successfully and no supported object met the confidence threshold.
std::optional<QList<SceneTag>> detectScenes(const AnalysisSource &source, const QString &model, GCancellable *cancel);

#endif
