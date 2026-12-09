#include "platform_open.hpp"
#include "editor_sessions.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QThread>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#elif defined(Q_OS_MACOS)
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {
constexpr qint64 maxRequest = 256 * 1024;
constexpr int connectTimeout = 7000;

bool projectPath(const QFileInfo &file)
{
    if (file.isDir())
        return false;
    const QString suffix = file.suffix().toLower();
    return suffix == QStringLiteral("room") || suffix == QStringLiteral("cutplay");
}

QString serverName(const QString &workspace)
{
    QString key = QDir(workspace).canonicalPath();
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    const QByteArray digest = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("editroom-qt-%1").arg(QString::fromLatin1(digest.first(32)));
}

bool sameUser(const QLocalSocket &socket)
{
#ifdef Q_OS_MACOS
    // Darwin ignores filesystem permissions on Unix-domain sockets.
    uid_t uid;
    gid_t gid;
    return getpeereid(static_cast<int>(socket.socketDescriptor()), &uid, &gid) == 0 && uid == geteuid();
#else
    Q_UNUSED(socket);
    return true;
#endif
}
}

bool openExternalFiles(EditorSessions &sessions, const QStringList &paths, bool atLaunch)
{
    QVariantList media;
    bool allProjectsOpened = true;
    for (const QString &path : paths) {
        const QFileInfo file(path);
        const auto url = QUrl::fromLocalFile(file.absoluteFilePath());
        if (!projectPath(file)) {
            media.append(url);
            continue;
        }
        if (!sessions.openFile(url)) {
            qWarning().noquote() << sessions.active()->status();
            allProjectsOpened = false;
        }
    }
    if (!media.isEmpty()) {
        auto *editor = sessions.active();
        if (atLaunch && (!editor->projectUrl().isEmpty() || editor->dirty() || editor->importing())) {
            sessions.newTab();
            editor = sessions.active();
        }
        editor->importMedia(media);
    }
    return allProjectsOpened;
}

PlatformOpen::PlatformOpen()
{
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, &PlatformOpen::acceptConnections);
    m_dispatch.setSingleShot(true);
    connect(&m_dispatch, &QTimer::timeout, this, &PlatformOpen::dispatchEvents);
}

PlatformOpen::Result PlatformOpen::start(const QString &workspace, const QStringList &files, QString *error)
{
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return Result::Error;
    };
    if (workspace.isEmpty() || !QDir().mkpath(workspace))
        return fail(tr("Could not open the Editroom workspace directory."));

    const QString name = serverName(workspace);
    m_lock = std::make_unique<QLockFile>(QDir(workspace).filePath(QStringLiteral("editor-instance.lock")));
    m_lock->setStaleLockTime(0);
    const QByteArray payload = QJsonDocument(QJsonArray::fromStringList(files)).toJson(QJsonDocument::Compact) + '\n';
    if (payload.size() > maxRequest)
        return fail(tr("Too many files were supplied in one request."));

    QLocalSocket peer;
    QElapsedTimer deadline;
    deadline.start();
    while (deadline.elapsed() < connectTimeout) {
        if (m_lock->tryLock(0)) {
            QLocalServer::removeServer(name);
            if (!m_server.listen(name))
                return fail(externalFailure(m_server.errorString(), tr("Could not start Editroom file forwarding.")));
            return Result::Primary;
        }
        if (m_lock->error() != QLockFile::LockFailedError)
            return fail(tr("Could not lock the Editroom workspace."));
        peer.connectToServer(name);
        if (peer.waitForConnected(100))
            break;
        peer.abort();
        QThread::msleep(30);
    }
    if (peer.state() != QLocalSocket::ConnectedState || !sameUser(peer))
        return fail(tr("The running Editroom could not receive the files."));
#ifdef Q_OS_WIN
    qint64 processId = 0;
    if (m_lock->getLockInfo(&processId, nullptr, nullptr) && processId > 0 && processId < MAXDWORD)
        AllowSetForegroundWindow(static_cast<DWORD>(processId));
#endif
    if (peer.write(payload) != payload.size())
        return fail(tr("Could not send the open request to Editroom."));
    while (!peer.canReadLine()) {
        const int remaining = connectTimeout - int(deadline.elapsed());
        if (remaining <= 0 || !peer.waitForReadyRead(remaining))
            return fail(tr("The running Editroom did not acknowledge the open request."));
    }
    return peer.readLine() == "OK\n" ? Result::Forwarded : fail(tr("Editroom rejected the open request."));
}

void PlatformOpen::acceptConnections()
{
    while (auto *socket = m_server.nextPendingConnection()) {
        if (!sameUser(*socket)) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        socket->setReadBufferSize(maxRequest + 1);
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { readRequest(socket); });
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        QTimer::singleShot(connectTimeout, socket, &QLocalSocket::abort);
        readRequest(socket);
    }
}

void PlatformOpen::readRequest(QLocalSocket *socket)
{
    if (socket->bytesAvailable() > maxRequest) {
        socket->abort();
        return;
    }
    if (!socket->canReadLine())
        return;

    const QJsonDocument request = QJsonDocument::fromJson(socket->readLine());
    if (!request.isArray()) {
        socket->abort();
        return;
    }
    QStringList paths;
    for (const QJsonValue &value : request.array()) {
        const QString path = value.toString();
        if (!QDir::isAbsolutePath(path) || path.contains(QChar::Null)) {
            socket->abort();
            return;
        }
        paths.append(path);
    }
    socket->write("OK\n");
    socket->disconnectFromServer();
    if (m_handler) {
        m_handler(paths, false);
    } else {
        m_forwardedFiles.append(paths);
        m_wasForwarded = true;
    }
}

void PlatformOpen::setHandler(Handler handler)
{
    m_handler = std::move(handler);
    m_dispatch.start(0);
}

bool PlatformOpen::deliverDrop(const QList<QUrl> &urls)
{
    QStringList paths;
    for (const QUrl &url : urls) {
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    }
    if (paths.isEmpty() || !m_handler)
        return false;
    m_handler(paths, false);
    return true;
}

bool PlatformOpen::eventFilter(QObject *, QEvent *event)
{
    if (event->type() != QEvent::FileOpen)
        return false;
    const auto *file = static_cast<QFileOpenEvent *>(event);
    if (file->url().isLocalFile()) {
        m_fileEvents.append(file->url().toLocalFile());
        if (m_handler)
            m_dispatch.start(0);
        return true;
    }
    return false;
}

void PlatformOpen::dispatchEvents()
{
    const bool atLaunch = std::exchange(m_launching, false);
    if (!m_fileEvents.isEmpty())
        m_handler(std::exchange(m_fileEvents, {}), atLaunch);
    if (std::exchange(m_wasForwarded, false))
        m_handler(std::exchange(m_forwardedFiles, {}), false);
}
