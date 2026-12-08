#ifndef EDITROOM_QT_UPDATES_HPP
#define EDITROOM_QT_UPDATES_HPP

#include "core.hpp"

#include <QByteArray>
#include <QCryptographicHash>
#include <QFutureWatcher>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;
class QTemporaryDir;
class QtUpdatesTest;

class QtUpdates final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap state READ state NOTIFY stateChanged)

public:
    explicit QtUpdates(QString settingsFile, QObject *parent = nullptr);
    ~QtUpdates() override;

    QVariantMap state() const;
    void start();
    Q_INVOKABLE void checkNow();
    Q_INVOKABLE void setAutomatic(bool enabled);
    Q_INVOKABLE void setIncludeBetas(bool enabled);
    Q_INVOKABLE void skip();
    Q_INVOKABLE void remindLater();
    Q_INVOKABLE void download();
    Q_INVOKABLE void cancelDownload();
    Q_INVOKABLE void showDownload();

Q_SIGNALS:
    void stateChanged();
    void updateFound();

private:
    friend class QtUpdatesTest;
    using Update = std::shared_ptr<ErWindowsUpdate>;
    struct CheckResult {
        Update update;
        QString error;
    };
    using Check = std::function<CheckResult(ErWindowsUpdateChannel, const QByteArray &, GCancellable *)>;
    enum class Transfer { None, Checksums, Archive };

    QtUpdates(QString settingsFile, QString stagingDirectory, bool supported, Check check,
              QNetworkAccessManager *network, QObject *parent);
    bool writeSettings();
    bool busy() const;
    bool canDownload() const;
    void clearCandidate();
    void check(bool manual);
    void automaticCheck();
    void checkFinished();
    void request(const QUrl &url);
    void beginArchive();
    void readReply();
    void replyFinished();
    void resetTransfer();
    void failDownload(const QString &message);

    QString m_settingsFile;
    QString m_stagingDirectory;
    bool m_supported;
    Check m_check;
    ErWindowsUpdatePreferences m_preferences{};
    QFutureWatcher<CheckResult> m_watcher;
    std::shared_ptr<GCancellable> m_cancellable;
    QTimer m_timer;
    bool m_checking = false;
    bool m_manual = false;
    Update m_update;
    QString m_status;
    QString m_stagedPath;

    QNetworkAccessManager *m_network;
    QNetworkReply *m_reply = nullptr;
    std::unique_ptr<QTemporaryDir> m_directory;
    std::unique_ptr<QSaveFile> m_file;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    QByteArray m_checksumBody;
    QByteArray m_expectedDigest;
    QByteArray m_zipHeader;
    Transfer m_transfer = Transfer::None;
    qint64 m_received = 0;
    int m_redirects = 0;
};

#endif
