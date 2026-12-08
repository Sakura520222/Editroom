#ifndef EDITROOM_QT_WORKSPACE_HPP
#define EDITROOM_QT_WORKSPACE_HPP

#include "core.hpp"

#include <QDateTime>
#include <QFutureWatcher>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QUuid>

#include <optional>

struct WorkspaceDocument {
    Project project;
    QString path;
    QString message;
    bool dirty = false;
};

class QtWorkspaceRecovery final : public QObject {
    Q_OBJECT

public:
    explicit QtWorkspaceRecovery(QString directory = {}, QObject *parent = nullptr);
    ~QtWorkspaceRecovery() override;

    WorkspaceDocument restore(bool reopenLast = true, const QStringList &occupiedPaths = {});
    void recordOpened(const QString &path);
    void recordSaved(const QString &path);
    void schedule(const ErProject &project, const QString &path, quint64 revision);
    void waitForWrite();
    void clearRecovery();
    bool flush(QString *error = nullptr);

    bool autosaveEnabled() const;
    void setAutosaveEnabled(bool enabled);
    QStringList recentProjects() const;
    void clearRecentProjects();

Q_SIGNALS:
    void autosaved(quint64 revision, const QString &path);
    void problem(const QString &message);
    void recentProjectsChanged();
    void autosaveEnabledChanged();

private:
    friend class EditorSessions;

    struct FileStamp {
        QDateTime modified;
        qint64 size = -1;
        bool operator==(const FileStamp &other) const = default;
    };
    struct Pending {
        ProjectSnapshot project;
        QString origin;
        quint64 revision;
    };
    struct WriteResult {
        QString origin;
        quint64 revision;
        FileStamp stamp;
        QString warning;
        bool savedOrigin = false;
        bool ok = false;
    };

    static FileStamp fileStamp(const QString &path);
    static WriteResult writeSnapshot(const Pending &pending, const QString &recoveryFile,
                                     const FileStamp &expectedOrigin, bool autosave);
    QString settingsFile() const;
    QString recoveryDirectory() const;
    QString recoveryFile();
    QStringList recoveryCopies(QString &warning) const;
    WorkspaceDocument restoreCopy(const QString &source, const QStringList &occupiedPaths,
                                  const std::optional<QString> &expectedOrigin = {});
    WorkspaceDocument restoreLast(QString warning = {});
    void eraseRecovery();
    void startWrite();
    void takeWriteResult();
    void applyWriteResult(const WriteResult &result);

    QString m_directory;
    QUuid m_slot = QUuid::createUuid();
    QString m_recoveryFile;
    QString m_origin;
    QString m_lastError;
    FileStamp m_stamp;
    QTimer m_timer;
    QFutureWatcher<WriteResult> m_write;
    std::optional<Pending> m_pending;
    bool m_autosave = true;
    bool m_writing = false;
};

#endif
