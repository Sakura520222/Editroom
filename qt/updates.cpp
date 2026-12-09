#include "updates.hpp"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

namespace {
constexpr qint64 maxChecksumBytes = 64 * 1024;
constexpr qint64 maxArchiveBytes = 2LL * 1024 * 1024 * 1024;
constexpr int maxRedirects = 5;
using KeyFile = std::unique_ptr<GKeyFile, decltype(&g_key_file_unref)>;

QString stagingDirectory()
{
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath(QStringLiteral("updates"));
}

bool loadSettings(GKeyFile *settings, const QString &path, QString &detail)
{
    const QFileInfo file(path);
    if (path.isEmpty() || (!file.exists() && !file.isSymLink()))
        return true;
    GError *rawError = nullptr;
    if (g_key_file_load_from_file(settings, path.toUtf8().constData(),
        GKeyFileFlags(G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS), &rawError))
        return true;
    const CoreError error(rawError);
    detail = coreFailure(error.get(), QObject::tr("The settings file could not be read."));
    return false;
}

bool validDigest(const QByteArray &digest)
{
    return digest.size() == 64 &&
        std::all_of(digest.cbegin(), digest.cend(), [](char byte) {
            return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
                   (byte >= 'A' && byte <= 'F');
        });
}

QByteArray archiveDigest(const QByteArray &manifest, const QByteArray &filename)
{
    QByteArray digest;
    for (QByteArray line : manifest.split('\n')) {
        if (line.endsWith('\r'))
            line.chop(1);
        if (line.size() < 66 || line.at(64) != ' ' || (line.at(65) != ' ' && line.at(65) != '*') ||
            line.sliced(66) != filename)
            continue;
        const QByteArray value = line.first(64);
        if (!digest.isEmpty() || !validDigest(value))
            return {};
        digest = value.toLower();
    }
    return digest;
}

bool secureUrl(const QUrl &url)
{
    return url.isValid() && url.scheme() == QStringLiteral("https") && url.port(443) == 443 &&
        url.userInfo().isEmpty() && !url.hasFragment();
}

bool releaseUrl(const QUrl &url)
{
    return secureUrl(url) && url.host() == QStringLiteral("github.com") &&
        url.path().contains(QStringLiteral("/releases/download/")) && !url.hasQuery();
}

bool assetRedirect(const QUrl &url)
{
    return secureUrl(url) && (url.host() == QStringLiteral("release-assets.githubusercontent.com") ||
        url.host() == QStringLiteral("objects.githubusercontent.com"));
}

QString archiveName(const ErWindowsUpdate &update)
{
    return QFileInfo(QUrl(QString::fromUtf8(update.download_url)).path()).fileName();
}
} // namespace

QtUpdates::QtUpdates(QString settingsFile, QObject *parent)
    : QtUpdates(std::move(settingsFile), stagingDirectory(), er_windows_update_available(),
        [](ErWindowsUpdateChannel channel, const QByteArray &skip, GCancellable *cancel) {
            ErWindowsUpdate *raw = nullptr;
            GError *rawError = nullptr;
            const bool checked = er_windows_update_check_for_edition(channel, ER_WINDOWS_UPDATE_QT,
                skip.isEmpty() ? nullptr : skip.constData(), cancel, &raw, &rawError);
            const CoreError error(rawError);
            QString detail;
            if (!checked)
                detail = coreFailure(error.get(), tr("The release response could not be read."));
            return CheckResult{Update(raw, er_windows_update_free), detail};
        }, new QNetworkAccessManager, parent)
{
}

QtUpdates::QtUpdates(QString settingsFile, QString stagingDirectory, bool supported, Check check,
                     QNetworkAccessManager *network, QObject *parent)
    : QObject(parent), m_settingsFile(std::move(settingsFile)), m_stagingDirectory(std::move(stagingDirectory)),
      m_supported(supported), m_check(std::move(check)), m_network(network)
{
    m_network->setParent(this);
    KeyFile settings(g_key_file_new(), g_key_file_unref);
    QString detail;
    if (loadSettings(settings.get(), m_settingsFile, detail))
        er_windows_update_preferences_read(&m_preferences, settings.get());
    else
        m_status = tr("Could not read update settings. %1").arg(detail);
    connect(&m_timer, &QTimer::timeout, this, &QtUpdates::automaticCheck);
    connect(&m_watcher, &QFutureWatcher<CheckResult>::finished, this, &QtUpdates::checkFinished);
}

QtUpdates::~QtUpdates()
{
    if (m_cancellable)
        g_cancellable_cancel(m_cancellable.get());
    resetTransfer();
    er_windows_update_preferences_clear(&m_preferences);
}

bool QtUpdates::busy() const
{
    return m_checking || m_transfer != Transfer::None;
}

bool QtUpdates::canDownload() const
{
    if (!m_update || !m_stagedPath.isEmpty() || m_update->size < 4 || m_update->size > maxArchiveBytes)
        return false;
    const QString name = archiveName(*m_update);
    return name.size() <= 255 && name.endsWith(QStringLiteral("-windows-qt-x64.zip")) &&
        releaseUrl(QUrl(QString::fromUtf8(m_update->download_url))) &&
        (validDigest(QByteArray(m_update->sha256)) || releaseUrl(QUrl(QString::fromUtf8(m_update->checksums_url))));
}

QVariantMap QtUpdates::state() const
{
    const QString last = m_preferences.last_check > 0 ? QLocale().toString(
        QDateTime::fromSecsSinceEpoch(m_preferences.last_check), QLocale::ShortFormat) : QString{};
    const double progress = m_transfer == Transfer::Archive && m_update
        ? double(m_received) / double(m_update->size) : 0.0;
    return {
        {QStringLiteral("supported"), m_supported},
        {QStringLiteral("version"), QString::fromUtf8(er_windows_update_current_version())},
        {QStringLiteral("automatic"), bool(m_preferences.automatic)},
        {QStringLiteral("beta"), m_preferences.channel == ER_WINDOWS_UPDATE_BETA},
        {QStringLiteral("checking"), m_checking},
        {QStringLiteral("downloading"), m_transfer != Transfer::None},
        {QStringLiteral("busy"), busy()},
        {QStringLiteral("tag"), m_update ? QString::fromUtf8(m_update->tag) : QString{}},
        {QStringLiteral("notes"), m_update ? QString::fromUtf8(m_update->release_notes) : QString{}},
        {QStringLiteral("canDownload"), canDownload() && !busy()},
        {QStringLiteral("progress"), progress},
        {QStringLiteral("lastCheck"), last},
        {QStringLiteral("skipTag"), QString::fromUtf8(m_preferences.skip_tag)},
        {QStringLiteral("status"), m_status},
        {QStringLiteral("stagedPath"), m_stagedPath},
    };
}

bool QtUpdates::writeSettings()
{
    if (m_settingsFile.isEmpty() || !QDir().mkpath(QFileInfo(m_settingsFile).absolutePath())) {
        m_status = tr("Could not create the update settings folder.");
        return false;
    }
    QLockFile lock(m_settingsFile + QStringLiteral(".lock"));
    if (!lock.tryLock(0)) {
        m_status = tr("Could not open the update settings for writing.");
        return false;
    }
    KeyFile settings(g_key_file_new(), g_key_file_unref);
    QString detail;
    if (!loadSettings(settings.get(), m_settingsFile, detail)) {
        m_status = tr("Could not save update settings. %1").arg(detail);
        return false;
    }
    er_windows_update_preferences_write(&m_preferences, settings.get());
    gsize size = 0;
    g_autofree char *bytes = g_key_file_to_data(settings.get(), &size, nullptr);
    QSaveFile file(m_settingsFile);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(bytes, static_cast<qint64>(size)) != static_cast<qint64>(size) || !file.commit()) {
        m_status = externalFailure(file.errorString(), tr("Could not save update settings."));
        return false;
    }
    return true;
}

void QtUpdates::start()
{
    if (m_supported && !m_timer.isActive())
        m_timer.start(15000);
}

void QtUpdates::automaticCheck()
{
    if (er_windows_update_automatic_due(&m_preferences, QDateTime::currentSecsSinceEpoch()))
        check(false);
}

void QtUpdates::checkNow()
{
    check(true);
}

void QtUpdates::clearCandidate()
{
    m_update.reset();
    m_stagedPath.clear();
}

void QtUpdates::check(bool manual)
{
    if (!m_supported || busy() || (!manual && m_update))
        return;
    clearCandidate();
    m_manual = manual;
    m_checking = true;
    m_status = tr("Checking for updates…");
    m_preferences.last_check = QDateTime::currentSecsSinceEpoch();
    writeSettings();
    m_cancellable = std::shared_ptr<GCancellable>(g_cancellable_new(),
        [](GCancellable *cancel) { g_object_unref(cancel); });
    const QByteArray skipped(manual ? nullptr : m_preferences.skip_tag);
    m_watcher.setFuture(QtConcurrent::run([check = m_check, channel = m_preferences.channel,
                                          skipped, cancel = m_cancellable] {
        return check(channel, skipped, cancel.get());
    }));
    Q_EMIT stateChanged();
}

void QtUpdates::checkFinished()
{
    const CheckResult found = m_watcher.result();
    m_cancellable.reset();
    m_checking = false;
    m_update = found.update;
    if (!found.error.isEmpty())
        m_status = tr("Update check failed. %1").arg(found.error);
    else if (m_update)
        m_status = canDownload() ? QString{} : tr("A verifiable Windows Qt archive is unavailable for this release.");
    else
        m_status = m_manual ? tr("No update is available.") : QString{};
    Q_EMIT stateChanged();
    if (m_update)
        Q_EMIT updateFound();
}

void QtUpdates::setAutomatic(bool enabled)
{
    if (!m_supported || busy() || enabled == bool(m_preferences.automatic))
        return;
    const gboolean previous = std::exchange(m_preferences.automatic, gboolean(enabled));
    if (!writeSettings())
        m_preferences.automatic = previous;
    else
        m_status.clear();
    Q_EMIT stateChanged();
}

void QtUpdates::setIncludeBetas(bool enabled)
{
    const auto channel = enabled ? ER_WINDOWS_UPDATE_BETA : ER_WINDOWS_UPDATE_STABLE;
    if (!m_supported || busy() || channel == m_preferences.channel)
        return;
    const auto previous = std::exchange(m_preferences.channel, channel);
    if (writeSettings()) {
        clearCandidate();
        m_status.clear();
    } else {
        m_preferences.channel = previous;
    }
    Q_EMIT stateChanged();
}

void QtUpdates::skip()
{
    if (busy() || !m_update)
        return;
    char *previous = std::exchange(m_preferences.skip_tag, g_strdup(m_update->tag));
    if (writeSettings()) {
        g_free(previous);
        clearCandidate();
        m_status = tr("This version will be skipped during automatic checks.");
    } else {
        g_free(m_preferences.skip_tag);
        m_preferences.skip_tag = previous;
    }
    Q_EMIT stateChanged();
}

void QtUpdates::remindLater()
{
    if (busy() || !m_update)
        return;
    const auto previous = std::exchange(m_preferences.remind_after,
        gint64(QDateTime::currentSecsSinceEpoch() + 24 * 60 * 60));
    if (writeSettings()) {
        clearCandidate();
        m_status = tr("Editroom will check again tomorrow.");
    } else {
        m_preferences.remind_after = previous;
    }
    Q_EMIT stateChanged();
}

void QtUpdates::download()
{
    if (busy() || !canDownload())
        return;
    m_status = tr("Downloading update…");
    m_expectedDigest = QByteArray(m_update->sha256).toLower();
    if (validDigest(m_expectedDigest)) {
        beginArchive();
    } else {
        m_transfer = Transfer::Checksums;
        m_status = tr("Reading the release checksum…");
        request(QUrl(QString::fromUtf8(m_update->checksums_url)));
        Q_EMIT stateChanged();
    }
}

void QtUpdates::beginArchive()
{
    if (m_stagingDirectory.isEmpty() || !QDir().mkpath(m_stagingDirectory)) {
        failDownload(tr("Could not create the update download folder."));
        return;
    }
    m_directory = std::make_unique<QTemporaryDir>(QDir(m_stagingDirectory).filePath(QStringLiteral("download-XXXXXX")));
    if (!m_directory->isValid()) {
        failDownload(tr("Could not create a private download folder."));
        return;
    }
    m_file = std::make_unique<QSaveFile>(m_directory->filePath(archiveName(*m_update)));
    m_file->setDirectWriteFallback(false);
    if (!m_file->open(QIODevice::WriteOnly)) {
        failDownload(externalFailure(m_file->errorString(), tr("Could not open the update archive for writing.")));
        return;
    }
    m_transfer = Transfer::Archive;
    m_received = 0;
    m_redirects = 0;
    m_status = tr("Downloading update…");
    request(QUrl(QString::fromUtf8(m_update->download_url)));
    Q_EMIT stateChanged();
}

void QtUpdates::request(const QUrl &url)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setRawHeader("Accept-Encoding", "identity");
    request.setRawHeader("User-Agent", "Editroom-Qt-Updater");
    request.setTransferTimeout(30000);
    m_reply = m_network->get(request);
    m_reply->setReadBufferSize(128 * 1024);
    connect(m_reply, &QNetworkReply::readyRead, this, &QtUpdates::readReply);
    connect(m_reply, &QNetworkReply::finished, this, &QtUpdates::replyFinished);
}

void QtUpdates::readReply()
{
    if (!m_reply)
        return;
    const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 0)
        return;
    if (status != 200) {
        m_reply->readAll();
        return;
    }
    const qint64 limit = m_transfer == Transfer::Checksums
        ? maxChecksumBytes : static_cast<qint64>(m_update->size);
    while (m_reply->bytesAvailable()) {
        const QByteArray bytes = m_reply->read(64 * 1024);
        if (bytes.isEmpty())
            break;
        if (bytes.size() > limit - m_received) {
            failDownload(tr("The download is larger than the expected file."));
            return;
        }
        m_received += bytes.size();
        if (m_transfer == Transfer::Checksums) {
            m_checksumBody += bytes;
        } else {
            if (m_zipHeader.size() < 4)
                m_zipHeader += bytes.first(std::min(qsizetype(4) - m_zipHeader.size(), bytes.size()));
            if (m_file->write(bytes) != bytes.size()) {
                failDownload(externalFailure(m_file->errorString(), tr("Could not write the update archive.")));
                return;
            }
            m_hash.addData(bytes);
        }
    }
    Q_EMIT stateChanged();
}

void QtUpdates::replyFinished()
{
    QNetworkReply *reply = m_reply;
    if (!reply)
        return;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QUrl target = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    if (status >= 300 && status < 400 && !target.isEmpty()) {
        const QUrl next = reply->url().resolved(target);
        if (m_redirects >= maxRedirects || !assetRedirect(next)) {
            failDownload(tr("The release redirected to an unexpected download location."));
            return;
        }
        ++m_redirects;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->deleteLater();
        request(next);
        return;
    }
    if (reply->error() != QNetworkReply::NoError || status != 200) {
        const QString summary = status ? tr("Update download failed. %1").arg(tr("HTTP %1").arg(status))
                                       : tr("Update download failed.");
        failDownload(externalFailure(reply->errorString(), summary));
        return;
    }
    readReply();
    if (m_reply != reply)
        return;
    m_reply = nullptr;
    reply->disconnect(this);
    reply->deleteLater();
    if (m_transfer == Transfer::Checksums) {
        m_expectedDigest = archiveDigest(m_checksumBody, archiveName(*m_update).toUtf8());
        m_checksumBody.clear();
        if (m_expectedDigest.isEmpty()) {
            failDownload(tr("The release checksum file does not identify this archive."));
            return;
        }
        beginArchive();
        return;
    }
    if (m_received != static_cast<qint64>(m_update->size) ||
        m_zipHeader != QByteArrayLiteral("PK\x03\x04") || m_hash.result().toHex() != m_expectedDigest) {
        failDownload(tr("The archive failed its size, ZIP or SHA-256 verification."));
        return;
    }
    if (!m_file->commit()) {
        failDownload(externalFailure(m_file->errorString(), tr("Could not save the verified archive.")));
        return;
    }
    m_stagedPath = m_file->fileName();
    m_directory->setAutoRemove(false);
    resetTransfer();
    m_status = tr("Verified update saved. Open the download folder to use it.");
    Q_EMIT stateChanged();
}

void QtUpdates::resetTransfer()
{
    if (QNetworkReply *reply = std::exchange(m_reply, nullptr)) {
        reply->disconnect(this);
        if (!reply->isFinished())
            reply->abort();
        reply->deleteLater();
    }
    m_file.reset();
    m_directory.reset();
    m_hash.reset();
    m_checksumBody.clear();
    m_expectedDigest.clear();
    m_zipHeader.clear();
    m_received = 0;
    m_redirects = 0;
    m_transfer = Transfer::None;
}

void QtUpdates::failDownload(const QString &message)
{
    resetTransfer();
    m_status = message;
    Q_EMIT stateChanged();
}

void QtUpdates::cancelDownload()
{
    if (m_transfer != Transfer::None)
        failDownload(tr("Download canceled."));
}

void QtUpdates::showDownload()
{
    const QFileInfo archive(m_stagedPath);
    if (!archive.isFile() || !QDesktopServices::openUrl(QUrl::fromLocalFile(archive.absolutePath()))) {
        m_status = tr("Could not open the update download folder.");
        Q_EMIT stateChanged();
    }
}
