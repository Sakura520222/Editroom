#include "workspace.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QUuid>
#include <QtConcurrentRun>

#include <algorithm>
#include <utility>

extern "C" {
#include "recovery_files.h"
}

namespace {
constexpr int idleMilliseconds = 2000;
constexpr int recentLimit = 12;
const auto lastProjectKey = QStringLiteral("workspace/lastProject");
const auto recentProjectsKey = QStringLiteral("workspace/recentProjects");
const auto autosaveKey = QStringLiteral("workspace/autosave");

QString normalizedPath(const QString &path)
{
    if (path.isEmpty())
        return {};
    const QFileInfo info(path);
    const QString canonicalPath = info.canonicalFilePath();
    return QDir::cleanPath(canonicalPath.isEmpty() ? info.absoluteFilePath() : canonicalPath);
}

QString pathKey(const QString &path)
{
    const QString normalized = normalizedPath(path);
#ifdef Q_OS_WIN
    return normalized.toCaseFolded();
#else
    return normalized;
#endif
}

bool projectFile(const QString &path)
{
    if (path.isEmpty() || !QDir::isAbsolutePath(path))
        return false;
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QStringLiteral("room") || suffix == QStringLiteral("cutplay");
}

QString ownedRecoveryFile(const QString &directory, const QString &id)
{
    if (directory.isEmpty())
        return {};
    std::unique_ptr<char, decltype(&g_free)> path(
        er_recovery_path(directory.toUtf8().constData(), id.toUtf8().constData()), g_free);
    return path ? QString::fromUtf8(path.get()) : QString{};
}

QString detail(const CoreError &error, const QString &fallback)
{
    return error ? QString::fromUtf8(error->message) : fallback;
}
} // namespace

QtWorkspaceRecovery::QtWorkspaceRecovery(QString directory, QObject *parent)
    : QObject(parent), m_directory(directory.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        : QDir(std::move(directory)).absolutePath())
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &QtWorkspaceRecovery::startWrite);
    connect(&m_write, &QFutureWatcher<WriteResult>::finished, this, &QtWorkspaceRecovery::takeWriteResult);
    if (!m_directory.isEmpty()) {
        const QSettings settings(settingsFile(), QSettings::IniFormat);
        m_autosave = settings.value(autosaveKey, true).toBool();
    }
}

QtWorkspaceRecovery::~QtWorkspaceRecovery()
{
    const QSignalBlocker silence(this);
    flush();
}

QString QtWorkspaceRecovery::settingsFile() const
{
    return QDir(m_directory).filePath(QStringLiteral("workspace.ini"));
}

QString QtWorkspaceRecovery::recoveryDirectory() const
{
    return m_directory.isEmpty() ? QString{} : QDir(m_directory).filePath(QStringLiteral("Recovery"));
}

QString QtWorkspaceRecovery::recoveryFile()
{
    if (m_recoveryFile.isEmpty())
        m_recoveryFile = ownedRecoveryFile(recoveryDirectory(), m_slot.toString(QUuid::WithoutBraces));
    return m_recoveryFile;
}

QtWorkspaceRecovery::FileStamp QtWorkspaceRecovery::fileStamp(const QString &path)
{
    if (path.isEmpty())
        return {};
    const QFileInfo info(path);
    return info.isFile() ? FileStamp{info.lastModified().toUTC(), info.size()} : FileStamp{};
}

QStringList QtWorkspaceRecovery::recoveryCopies(QString &warning) const
{
    if (m_directory.isEmpty())
        return {};
    const QString directory = recoveryDirectory();
    GError *failure = nullptr;
    const std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> candidates(
        er_recovery_unowned(directory.toUtf8().constData(), &failure), g_ptr_array_unref);
    const CoreError error(failure);
    if (!candidates) {
        warning = detail(error, tr("Could not scan project recovery copies."));
        return {};
    }
    QFileInfoList ordered;
    ordered.reserve(candidates->len);
    for (guint i = 0; i < candidates->len; ++i)
        ordered.append(QFileInfo(QString::fromUtf8(static_cast<const char *>(candidates->pdata[i]))));
    std::sort(ordered.begin(), ordered.end(), [](const QFileInfo &first, const QFileInfo &second) {
        return first.lastModified() == second.lastModified() ? first.fileName() < second.fileName()
            : first.lastModified() > second.lastModified();
    });
    QStringList paths;
    paths.reserve(ordered.size());
    for (const QFileInfo &candidate : ordered)
        paths.append(candidate.absoluteFilePath());
    return paths;
}

WorkspaceDocument QtWorkspaceRecovery::restoreCopy(const QString &source, const QStringList &occupiedPaths,
                                                  const std::optional<QString> &expectedOrigin)
{
    const QDateTime modified = QFileInfo(source).lastModified();
    char *origin = nullptr;
    GError *failure = nullptr;
    Project project(er_project_load_recovery(source.toUtf8().constData(), &origin, &failure));
    const CoreError loadError(failure);
    const std::unique_ptr<char, decltype(&g_free)> original(origin, g_free);
    if (!project)
        return {{}, {}, QFileInfo::exists(source)
            ? detail(loadError, tr("Could not open a project recovery copy.")) : QString{}};

    const QString diskProject = original ? normalizedPath(QString::fromUtf8(original.get())) : QString{};
    const FileStamp stamp = fileStamp(diskProject);
    const QString key = pathKey(diskProject);
    const bool alreadyOpen = std::any_of(occupiedPaths.cbegin(), occupiedPaths.cend(),
        [&](const QString &path) { return pathKey(path) == key; });
    const bool usableOrigin = projectFile(diskProject) && stamp.modified.isValid()
        && stamp.modified <= modified && !alreadyOpen && (!expectedOrigin || pathKey(*expectedOrigin) == key);

    failure = nullptr;
    const QByteArray slot = m_slot.toString(QUuid::WithoutBraces).toUtf8();
    const QString directory = recoveryDirectory();
    const std::unique_ptr<char, decltype(&g_free)> claimed(
        er_recovery_claim_as(directory.toUtf8().constData(), source.toUtf8().constData(), slot.constData(), &failure),
        g_free);
    const CoreError claimError(failure);
    if (!claimed)
        return {{}, {}, QFileInfo::exists(source)
            ? detail(claimError, tr("Could not claim a project recovery copy.")) : QString{}};
    m_recoveryFile = ownedRecoveryFile(directory, QString::fromUtf8(claimed.get()));
    m_origin = usableOrigin ? diskProject : QString{};
    m_stamp = usableOrigin ? stamp : FileStamp{};
    return {std::move(project), m_origin,
        !diskProject.isEmpty() && !usableOrigin
            ? tr("Recovered edits as a separate project. Save them with a new name.")
            : tr("Recovered unsaved edits."), true};
}

WorkspaceDocument QtWorkspaceRecovery::restoreLast(QString warning)
{
    const QSettings settings(settingsFile(), QSettings::IniFormat);
    const QString previous = settings.value(lastProjectKey).toString();
    if (projectFile(previous) && QFileInfo(previous).isFile()) {
        GError *failure = nullptr;
        Project project(er_project_load(previous.toUtf8().constData(), &failure));
        const CoreError loadError(failure);
        if (project) {
            m_origin = normalizedPath(previous);
            m_stamp = fileStamp(m_origin);
            return { std::move(project), m_origin, warning.isEmpty() ? tr("Reopened the last project.") : warning, false };
        }
        if (warning.isEmpty())
            warning = detail(loadError, tr("Could not reopen the last project."));
    }
    return { {}, {}, warning, false };
}

WorkspaceDocument QtWorkspaceRecovery::restore(bool reopenLast, const QStringList &occupiedPaths)
{
    if (m_directory.isEmpty())
        return {};
    QString warning;
    const QStringList copies = recoveryCopies(warning);
    for (const QString &copy : copies) {
        WorkspaceDocument document = restoreCopy(copy, occupiedPaths);
        if (document.project)
            return document;
        if (warning.isEmpty())
            warning = document.message;
    }
    return reopenLast ? restoreLast(std::move(warning)) : WorkspaceDocument{{}, {}, warning};
}

void QtWorkspaceRecovery::recordOpened(const QString &path)
{
    clearRecovery();
    m_origin = normalizedPath(path);
    m_stamp = fileStamp(m_origin);
    if (m_directory.isEmpty())
        return;

    QSettings settings(settingsFile(), QSettings::IniFormat);
    if (m_origin.isEmpty()) {
        settings.remove(lastProjectKey);
        settings.sync();
    } else {
        settings.setValue(lastProjectKey, m_origin);
        const QStringList old = settings.value(recentProjectsKey).toStringList();
        QStringList paths;
        paths.reserve(recentLimit);
        const QString key = pathKey(m_origin);
        paths.append(m_origin);
        for (const QString &recent : old) {
            if (paths.size() >= recentLimit)
                break;
            if (pathKey(recent) != key)
                paths.append(recent);
        }
        settings.setValue(recentProjectsKey, paths);
        settings.sync();
        if (paths != old)
            Q_EMIT recentProjectsChanged();
    }
    if (settings.status() != QSettings::NoError)
        Q_EMIT problem(tr("Could not remember the current project."));
}

void QtWorkspaceRecovery::recordSaved(const QString &path)
{
    recordOpened(path);
}

bool QtWorkspaceRecovery::autosaveEnabled() const
{
    return m_autosave;
}

void QtWorkspaceRecovery::setAutosaveEnabled(bool enabled)
{
    if (m_autosave == enabled)
        return;
    waitForWrite();
    m_autosave = enabled;
    if (!m_directory.isEmpty()) {
        QSettings settings(settingsFile(), QSettings::IniFormat);
        settings.setValue(autosaveKey, enabled);
        settings.sync();
        if (settings.status() != QSettings::NoError)
            Q_EMIT problem(tr("Could not save the autosave setting."));
    }
    Q_EMIT autosaveEnabledChanged();
}

QStringList QtWorkspaceRecovery::recentProjects() const
{
    if (m_directory.isEmpty())
        return {};
    const QSettings settings(settingsFile(), QSettings::IniFormat);
    return settings.value(recentProjectsKey).toStringList();
}

void QtWorkspaceRecovery::clearRecentProjects()
{
    if (m_directory.isEmpty())
        return;
    QSettings settings(settingsFile(), QSettings::IniFormat);
    if (!settings.contains(recentProjectsKey))
        return;
    settings.remove(recentProjectsKey);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        Q_EMIT problem(tr("Could not clear recent projects."));
    Q_EMIT recentProjectsChanged();
}

void QtWorkspaceRecovery::schedule(const ErProject &project, const QString &path, quint64 revision)
{
    m_pending = Pending{ProjectSnapshot(er_project_copy(&project), ProjectDeleter{}), path, revision};
    m_timer.start(idleMilliseconds);
}

QtWorkspaceRecovery::WriteResult QtWorkspaceRecovery::writeSnapshot(const Pending &pending, const QString &recoveryFile,
                                                                   const FileStamp &expectedOrigin, bool autosave)
{
    WriteResult result{pending.origin, pending.revision, {}, {}, false, false};
    const QByteArray origin = pending.origin.toUtf8();
    const bool hasCache = !recoveryFile.isEmpty() && QDir().mkpath(QFileInfo(recoveryFile).absolutePath());
    QString skipped;
    if (autosave && projectFile(pending.origin)) {
        std::unique_ptr<QLockFile> lock;
        bool maySave = expectedOrigin.modified.isValid();
        if (maySave && hasCache) {
            const QByteArray key = QCryptographicHash::hash(pathKey(pending.origin).toUtf8(), QCryptographicHash::Sha256).toHex();
            const QDir folder(QFileInfo(recoveryFile).absolutePath());
            lock = std::make_unique<QLockFile>(folder.filePath(QStringLiteral("%1.lock").arg(QString::fromLatin1(key))));
            maySave = lock->tryLock(0);
        }
        if (maySave && fileStamp(pending.origin) == expectedOrigin) {
            GError *failure = nullptr;
            if (er_project_save(pending.project.get(), origin.constData(), &failure)) {
                result.stamp = fileStamp(pending.origin);
                result.savedOrigin = true;
                result.ok = true;
                return result;
            }
            const CoreError error(failure);
            skipped = detail(error, tr("Could not autosave the original project."));
        } else {
            skipped = tr("The original project changed or is in use.");
        }
    }

    if (!hasCache) {
        result.warning = tr("Could not create the project recovery directory.");
        return result;
    }
    GError *failure = nullptr;
    result.ok = er_project_save_recovery(pending.project.get(), recoveryFile.toUtf8().constData(),
                                         origin.isEmpty() ? nullptr : origin.constData(), &failure);
    const CoreError error(failure);
    if (!result.ok)
        result.warning = detail(error, tr("Could not save a project recovery copy."));
    else if (!skipped.isEmpty())
        result.warning = tr("%1 Edits were saved to a recovery copy.").arg(skipped);
    return result;
}

void QtWorkspaceRecovery::startWrite()
{
    if (m_writing || !m_pending)
        return;
    Pending pending = std::move(*m_pending);
    m_pending.reset();
    const QString file = recoveryFile();
    const FileStamp stamp = pathKey(pending.origin) == pathKey(m_origin) ? m_stamp : FileStamp{};
    m_writing = true;
    m_write.setFuture(QtConcurrent::run([pending = std::move(pending), file, stamp, autosave = m_autosave] {
        return writeSnapshot(pending, file, stamp, autosave);
    }));
}

void QtWorkspaceRecovery::takeWriteResult()
{
    if (!m_writing || !m_write.isFinished())
        return;
    const WriteResult result = m_write.result();
    m_writing = false;
    applyWriteResult(result);
    if (m_pending && !m_timer.isActive())
        m_timer.start(0);
}

void QtWorkspaceRecovery::waitForWrite()
{
    if (m_writing) {
        m_write.waitForFinished();
        takeWriteResult();
    }
}

void QtWorkspaceRecovery::applyWriteResult(const WriteResult &result)
{
    m_lastError = result.ok ? QString{} : result.warning;
    if (!result.warning.isEmpty())
        Q_EMIT problem(result.warning);
    if (result.savedOrigin) {
        m_stamp = result.stamp;
        eraseRecovery();
        Q_EMIT autosaved(result.revision, result.origin);
    }
}

void QtWorkspaceRecovery::eraseRecovery()
{
    if (m_recoveryFile.isEmpty())
        return;
    if (QFile::exists(m_recoveryFile) && !QFile::remove(m_recoveryFile))
        Q_EMIT problem(tr("Could not remove a superseded project recovery copy."));
    else
        m_recoveryFile.clear();
}

void QtWorkspaceRecovery::clearRecovery()
{
    m_timer.stop();
    m_pending.reset();
    waitForWrite();
    eraseRecovery();
    m_lastError.clear();
}

bool QtWorkspaceRecovery::flush(QString *error)
{
    m_timer.stop();
    waitForWrite();
    m_timer.stop();
    if (m_pending) {
        Pending pending = std::move(*m_pending);
        m_pending.reset();
        const FileStamp stamp = pathKey(pending.origin) == pathKey(m_origin) ? m_stamp : FileStamp{};
        applyWriteResult(writeSnapshot(pending, recoveryFile(), stamp, m_autosave));
    }
    if (error)
        *error = m_lastError;
    return m_lastError.isEmpty();
}
