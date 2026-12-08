#ifndef EDITROOM_QT_PLATFORM_OPEN_HPP
#define EDITROOM_QT_PLATFORM_OPEN_HPP

#include <QLocalServer>
#include <QLockFile>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <memory>

class EditorSessions;
class QLocalSocket;

// Startup media belongs in an empty tab. A later open request imports into the active tab.
bool openExternalFiles(EditorSessions &sessions, const QStringList &paths, bool atLaunch);

class PlatformOpen final : public QObject {
    Q_OBJECT

public:
    enum class Result { Primary, Forwarded, Error };
    using Handler = std::function<void(const QStringList &, bool atLaunch)>;

    PlatformOpen();
    Result start(const QString &workspace, const QStringList &files, QString *error);
    void setHandler(Handler handler);
    Q_INVOKABLE bool deliverDrop(const QList<QUrl> &urls);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void acceptConnections();
    void readRequest(QLocalSocket *socket);
    void dispatchEvents();

    std::unique_ptr<QLockFile> m_lock;
    QLocalServer m_server;
    QTimer m_dispatch;
    Handler m_handler;
    QStringList m_fileEvents;
    QStringList m_forwardedFiles;
    bool m_wasForwarded = false;
    bool m_launching = true;
};

#endif
