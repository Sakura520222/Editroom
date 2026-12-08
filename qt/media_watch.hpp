#ifndef EDITROOM_QT_MEDIA_WATCH_HPP
#define EDITROOM_QT_MEDIA_WATCH_HPP

#include "core.hpp"

#include <QHash>
#include <QList>
#include <QObject>
#include <QStringList>

struct QtMediaChange {
    enum class Kind {
        FolderMoved, FolderMissing, FolderAvailable,
        AssetMoved, AssetReplacement, AssetChanged, AssetMissing, Added
    };

    Kind kind;
    quint64 sequence;
    QString assetId;
    QString oldPath;
    QString path;
    // Missing/folder changes and unreadable changed files have no probed media.
    std::shared_ptr<const ErAsset> media;
};

class QtMediaWatch final : public QObject {
    Q_OBJECT

public:
    explicit QtMediaWatch(QObject *parent = nullptr);
    ~QtMediaWatch() override;

    // The watched model is supplied by value, on the object's thread. Asset keys are library IDs.
    void setSources(const QStringList &folders, const QHash<QString, QString> &assets,
                    const QStringList &hidden = {});
    void setActive(bool active);
    void refresh();
    void clear();

    QList<QtMediaChange> pendingChanges() const;
    void acknowledge(const QList<QtMediaChange> &changes);

Q_SIGNALS:
    void changesReady(const QList<QtMediaChange> &changes);

private:
    struct State;
    std::unique_ptr<State> m_state;

    void startScan();
    void finishScan();
    void startProbes();
    void finishProbes();
    void publish();
};

#endif
