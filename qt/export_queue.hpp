#ifndef EDITROOM_QT_EXPORT_QUEUE_HPP
#define EDITROOM_QT_EXPORT_QUEUE_HPP

#include "core.hpp"

#include <QDateTime>
#include <QFutureWatcher>
#include <QObject>
#include <QVariantList>

#include <atomic>
#include <vector>

class QtExportQueue final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed FINAL)
    Q_PROPERTY(QString activeId READ activeId NOTIFY changed FINAL)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY changed FINAL)
    Q_PROPERTY(QVariantList jobs READ jobs NOTIFY changed FINAL)

public:
    explicit QtExportQueue(QObject *parent = nullptr);
    ~QtExportQueue() override;

    bool busy() const;
    QString activeId() const;
    int pendingCount() const;
    QVariantList jobs() const;
    bool destinationScheduled(const QString &path) const;

    /* A caller supplies a detached snapshot at the time the export is queued. */
    QString enqueue(ProjectSnapshot project, const QString &path, const ErExportOptions &options,
                    QString *error = nullptr);
    Q_INVOKABLE bool cancel(const QString &id);
    Q_INVOKABLE bool cancelActive();
    Q_INVOKABLE void clearFinished();
    void shutdown();

Q_SIGNALS:
    void changed();
    void completed(const QString &id, const QString &status, const QString &message);

private:
    enum class State { Waiting, Running, Cancelling, Done, Failed, Cancelled };

    struct DestinationStamp {
        bool exists = false;
        qint64 size = -1;
        QDateTime modified;
        bool operator==(const DestinationStamp &) const = default;
    };

    struct Job {
        QString id, path, destinationKey, message;
        State state;
        ProjectSnapshot project;
        ErExportOptions options;
        DestinationStamp destination;
        ErExportReport report{};
    };

    struct Result {
        State state;
        QString message;
        ErExportReport report{};
    };

    static bool finished(State state);
    static QString stateName(State state);
    static DestinationStamp stamp(const QString &path);
    void startNext();
    void finishActive();
    void trimHistory();

    std::vector<Job> m_jobs;
    QString m_active;
    std::shared_ptr<GCancellable> m_cancel;
    std::shared_ptr<std::atomic<int>> m_progress;
    QFutureWatcher<Result> m_export;
    bool m_stopping = false;
};

#endif
