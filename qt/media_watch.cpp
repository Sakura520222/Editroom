#include "media_watch.hpp"

extern "C" {
#include "media_library.h"
}

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QMimeDatabase>
#include <QSet>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrentRun>

#include <algorithm>
#include <optional>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <sys/stat.h>
#endif

namespace {

constexpr int eventDelay = 160;
constexpr int settleDelay = 600;
#ifdef Q_OS_WIN
// Qt's Windows directory watcher can prevent a watched directory from being renamed.
constexpr bool nativeWatches = false;
constexpr int fallbackInterval = 1400;
#else
constexpr bool nativeWatches = true;
constexpr int fallbackInterval = 3600;
#endif
constexpr qsizetype probeBatch = 24;

using Kind = QtMediaChange::Kind;
using Cancel = std::shared_ptr<GCancellable>;

struct FileStamp {
    QByteArray identity;
    qint64 size = -1;
    qint64 modified = 0;

    bool exists() const { return size >= 0; }
    bool operator==(const FileStamp &) const = default;
};

QString localPath(const QString &path)
{
    if (path.isEmpty() || path.contains(QChar::Null))
        return {};
    const QString native = QDir::fromNativeSeparators(path);
#ifdef Q_OS_WIN
    if (!(native.startsWith(QStringLiteral("//")) ||
          (native.size() >= 3 && native[0].isLetter() && native[1] == u':' && native[2] == u'/')))
        return {};
#else
    if (!native.startsWith(u'/'))
        return {};
#endif
    return QDir::cleanPath(native);
}

QString pathKey(const QString &path)
{
#ifdef Q_OS_WIN
    return localPath(path).toCaseFolded();
#else
    return localPath(path);
#endif
}

QString folderKey(const QString &path) { return QStringLiteral("folder:") + pathKey(path); }
QString assetKey(const QString &id) { return QStringLiteral("asset:") + id; }
QString discoveryKey(const QString &path) { return QStringLiteral("new:") + pathKey(path); }

bool containsPath(const QString &root, const QString &path)
{
    return !root.isEmpty() && (root == path || path.startsWith(root.endsWith(u'/') ? root : root + u'/'));
}

bool inPaths(const QSet<QString> &roots, const QString &path)
{
    return std::any_of(roots.cbegin(), roots.cend(), [&](const QString &root) { return containsPath(root, path); });
}

FileStamp fileStamp(const QString &path, bool directory)
{
    const QString canonical = localPath(path);
    if (canonical.isEmpty())
        return {};
#ifdef Q_OS_WIN
    QString native = QDir::toNativeSeparators(canonical);
    if (native.size() >= 248 && !native.startsWith(QStringLiteral("\\\\?\\"))) {
        native = native.startsWith(QStringLiteral("\\\\")) ? QStringLiteral("\\\\?\\UNC\\") + native.mid(2)
                                                           : QStringLiteral("\\\\?\\") + native;
    }
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info{};
        const bool read = GetFileInformationByHandle(handle, &info);
        FILE_ID_INFO extended{};
        const bool hasExtended = GetFileInformationByHandleEx(handle, FileIdInfo, &extended, sizeof(extended));
        CloseHandle(handle);
        if (read && bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory) {
            QByteArray identity;
            if (hasExtended) {
                identity = QByteArray::number(extended.VolumeSerialNumber) + ':'
                    + QByteArray(reinterpret_cast<const char *>(extended.FileId.Identifier), sizeof(extended.FileId.Identifier));
            } else if (info.nFileIndexHigh || info.nFileIndexLow) {
                identity = QByteArray::number(info.dwVolumeSerialNumber) + ':'
                    + QByteArray::number((quint64(info.nFileIndexHigh) << 32) | info.nFileIndexLow);
            }
            const auto bytes = (quint64(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
            const auto time = (quint64(info.ftLastWriteTime.dwHighDateTime) << 32) | info.ftLastWriteTime.dwLowDateTime;
            return {identity, directory ? 0 : qint64(bytes), directory ? 0 : qint64(time)};
        }
    }
#else
    struct stat info{};
    if (::stat(QFile::encodeName(canonical).constData(), &info) == 0 &&
        (directory ? S_ISDIR(info.st_mode) : S_ISREG(info.st_mode))) {
#ifdef Q_OS_MACOS
        const timespec date = info.st_mtimespec;
#else
        const timespec date = info.st_mtim;
#endif
        return {QByteArray::number(quint64(info.st_dev)) + ':' + QByteArray::number(quint64(info.st_ino)),
            directory ? 0 : qint64(info.st_size), directory ? 0 : qint64(date.tv_sec) * 1000000000 + date.tv_nsec};
    }
#endif
    const QFileInfo fallback(canonical);
    if (!(directory ? fallback.isDir() : fallback.isFile()))
        return {};
    return {{}, directory ? 0 : fallback.size(), directory ? 0 : fallback.lastModified().toMSecsSinceEpoch()};
}

struct Sources {
    QStringList folders;
    QHash<QString, QString> assets;
    QStringList hidden;
    bool operator==(const Sources &) const = default;
};

struct Observation {
    QString key;
    Kind kind;
    QString assetId;
    QString oldPath;
    QString path;
    FileStamp stamp;
    bool operator==(const Observation &) const = default;
};

QString moveKey(const QString &key, const QString &old)
{
    return key + u'\n' + pathKey(old);
}

bool isMove(Kind kind)
{
    return kind == Kind::FolderMoved || kind == Kind::AssetMoved || kind == Kind::AssetReplacement;
}

bool consumedMove(const QHash<QString, Observation> &consumed, const Observation &observation)
{
    const auto previous = consumed.constFind(moveKey(observation.key, observation.oldPath));
    return previous != consumed.cend() && pathKey(previous->path) == pathKey(observation.path) &&
           previous->stamp == observation.stamp;
}

struct History {
    FileStamp known;
    std::optional<Observation> accepted;
    std::optional<Observation> current;
    std::optional<QtMediaChange> offer;
    qint64 stableSince = 0;
    bool probed = false;
};

struct ScanResult {
    QList<Observation> entries;
    QSet<QString> watches;
};

QString existingParent(QString path)
{
    while (!path.isEmpty()) {
        const QString parent = QFileInfo(path).absolutePath();
        if (QFileInfo(parent).isDir())
            return parent;
        if (path == parent)
            break;
        path = parent;
    }
    return {};
}

QFileInfoList siblings(const QString &path, QDir::Filters type)
{
    if (path.isEmpty())
        return {};
    return QDir(QFileInfo(path).absolutePath()).entryInfoList(type | QDir::NoDotAndDotDot | QDir::NoSymLinks);
}

bool looksLikeMedia(const QFileInfo &info)
{
    const auto mime = QMimeDatabase().mimeTypeForFile(info, QMimeDatabase::MatchExtension).name();
    return mime.startsWith(QStringLiteral("image/")) || mime.startsWith(QStringLiteral("audio/")) ||
           mime.startsWith(QStringLiteral("video/"));
}

QString uniqueIdentity(const QByteArray &identity, const QHash<QString, QString> &paths, bool directory,
                       const Cancel &cancel)
{
    if (identity.isEmpty())
        return {};
    QString result;
    for (const QString &candidate : paths) {
        if (g_cancellable_is_cancelled(cancel.get()))
            return {};
        if (fileStamp(candidate, directory).identity != identity)
            continue;
        if (!result.isEmpty())
            return {};
        result = candidate;
    }
    return result;
}

ScanResult readDisk(const Sources &sources, const QHash<QString, FileStamp> &known,
                    const QHash<QString, Observation> &consumed, const Cancel &cancel)
{
    ScanResult result;
    QSet<QString> hidden;
    QSet<QString> knownFiles;
    QHash<QString, QString> discovered;
    QHash<QString, QString> directories;
    QSet<QString> movingFolders;
    QSet<QString> replacementTargets;
    for (const QString &path : sources.hidden)
        hidden.insert(pathKey(path));
    for (const QString &path : sources.assets)
        knownFiles.insert(pathKey(path));

    const bool lookForMovedRoot = std::any_of(sources.folders.cbegin(), sources.folders.cend(), [&](const QString &folder) {
        return !known.value(folderKey(folder)).identity.isEmpty() && !QFileInfo(localPath(folder)).isDir();
    });

    for (const QString &linked : sources.folders) {
        const QString root = localPath(linked);
        if (nativeWatches)
            result.watches.insert(existingParent(root));
        if (g_cancellable_is_cancelled(cancel.get()))
            return {};
        if (!QFileInfo(root).isDir())
            continue;
        if (nativeWatches)
            result.watches.insert(root);
        directories.insert(pathKey(root), root);
        const std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> files(
            er_media_folder_files(root.toUtf8().constData(), cancel.get(), nullptr), g_ptr_array_unref);
        if (files) {
            for (guint i = 0; i < files->len; ++i) {
                const QString path = localPath(QString::fromUtf8(static_cast<const char *>(files->pdata[i])));
                if (!path.isEmpty() && !inPaths(hidden, pathKey(path)))
                    discovered.insert(pathKey(path), path);
            }
        }
        if (nativeWatches || lookForMovedRoot) {
            QDirIterator children(root, QDir::Dirs | QDir::NoSymLinks | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
            while (children.hasNext() && !g_cancellable_is_cancelled(cancel.get())) {
                const QString path = children.next();
                if (!inPaths(hidden, pathKey(path))) {
                    if (nativeWatches)
                        result.watches.insert(path);
                    directories.insert(pathKey(path), path);
                }
            }
        }
    }

    for (const QString &linked : sources.folders) {
        const QString root = localPath(linked);
        const QString key = folderKey(linked);
        const FileStamp stamp = fileStamp(root, true);
        if (g_cancellable_is_cancelled(cancel.get()))
            return {};
        if (stamp.exists()) {
            result.entries.append({key, Kind::FolderAvailable, {}, linked, linked, stamp});
            continue;
        }
        QString moved;
        if (!known.value(key).identity.isEmpty()) {
            auto candidates = directories;
            for (const QFileInfo &sibling : siblings(root, QDir::Dirs)) {
                const QString path = sibling.absoluteFilePath();
                if (!inPaths(hidden, pathKey(path)))
                    candidates.insert(pathKey(path), path);
            }
            moved = uniqueIdentity(known.value(key).identity, candidates, true, cancel);
        }
        if (moved.isEmpty()) {
            result.entries.append({key, Kind::FolderMissing, {}, linked, linked, {}});
            continue;
        }
        const Observation observation{key, Kind::FolderMoved, {}, linked, moved, fileStamp(moved, true)};
        replacementTargets.insert(pathKey(moved));
        if (consumedMove(consumed, observation)) {
            result.entries.append({key, Kind::FolderMissing, {}, linked, linked, {}});
        } else {
            movingFolders.insert(pathKey(linked));
            if (nativeWatches)
                result.watches.insert(moved);
            result.entries.append(observation);
        }
    }

    for (auto it = sources.assets.cbegin(); it != sources.assets.cend(); ++it) {
        if (g_cancellable_is_cancelled(cancel.get()))
            return {};
        const QString &old = it.value();
        if (inPaths(movingFolders, pathKey(old)))
            continue;
        const QString key = assetKey(it.key());
        const QString path = localPath(old);
        if (nativeWatches)
            result.watches.insert(existingParent(path));
        const FileStamp stamp = fileStamp(path, false);
        if (stamp.exists()) {
            if (nativeWatches)
                result.watches.insert(path);
            result.entries.append({key, Kind::AssetChanged, it.key(), old, old, stamp});
            continue;
        }

        QHash<QString, QString> candidates;
        QStringList sameStem;
        const QString oldName = QFileInfo(path).completeBaseName();
        for (const QFileInfo &sibling : siblings(path, QDir::Files)) {
            const QString next = sibling.absoluteFilePath();
            const QString nextKey = pathKey(next);
            if (!knownFiles.contains(nextKey) && !inPaths(hidden, nextKey) && !inPaths(replacementTargets, nextKey)) {
                candidates.insert(nextKey, next);
                if (pathKey(sibling.absolutePath() + u'/' + sibling.completeBaseName()) ==
                    pathKey(sibling.absolutePath() + u'/' + oldName) && (discovered.contains(nextKey) || looksLikeMedia(sibling)))
                    sameStem.append(next);
            }
        }
        const QByteArray identity = known.value(key).identity;
        if (!identity.isEmpty()) {
            for (auto file = discovered.cbegin(); file != discovered.cend(); ++file) {
                if (!knownFiles.contains(file.key()) && !inPaths(replacementTargets, file.key()))
                    candidates.insert(file.key(), file.value());
            }
        }
        QString next = uniqueIdentity(identity, candidates, false, cancel);
        Kind kind = Kind::AssetMoved;
        if (next.isEmpty() && sameStem.size() == 1) {
            next = sameStem.first();
            kind = Kind::AssetReplacement;
        }
        if (next.isEmpty()) {
            result.entries.append({key, Kind::AssetMissing, it.key(), old, old, {}});
            continue;
        }
        if (nativeWatches)
            result.watches.insert(next);
        const Observation observation{key, kind, it.key(), old, next, fileStamp(next, false)};
        if (consumedMove(consumed, observation)) {
            replacementTargets.insert(pathKey(next));
            result.entries.append({key, Kind::AssetMissing, it.key(), old, old, {}});
        } else {
            result.entries.append(observation);
        }
    }

    QHash<QString, qsizetype> contenders;
    for (const Observation &item : std::as_const(result.entries)) {
        if (item.kind == Kind::AssetMoved || item.kind == Kind::AssetReplacement)
            ++contenders[pathKey(item.path)];
    }
    for (Observation &item : result.entries) {
        if (item.kind != Kind::AssetMoved && item.kind != Kind::AssetReplacement)
            continue;
        const QString target = pathKey(item.path);
        if (contenders.value(target) == 1 && !inPaths(replacementTargets, target)) {
            replacementTargets.insert(target);
        } else {
            item.kind = Kind::AssetMissing;
            item.path = item.oldPath;
            item.stamp = {};
        }
    }

    for (auto it = discovered.cbegin(); it != discovered.cend(); ++it) {
        if (g_cancellable_is_cancelled(cancel.get()))
            return {};
        if (knownFiles.contains(it.key()) || inPaths(replacementTargets, it.key()))
            continue;
        const FileStamp stamp = fileStamp(it.value(), false);
        if (stamp.exists())
            result.entries.append({discoveryKey(it.value()), Kind::Added, {}, {}, it.value(), stamp});
    }
    result.watches.remove(QString{});
    return result;
}

struct ProbeResult {
    Observation observation;
    std::shared_ptr<const ErAsset> media;
    bool stable;
};

QList<ProbeResult> probeMedia(const QList<Observation> &observations, const Cancel &cancel)
{
    QList<ProbeResult> results;
    for (const auto &observation : observations) {
        if (g_cancellable_is_cancelled(cancel.get()))
            break;
        const QString path = localPath(observation.path);
        if (fileStamp(path, false) != observation.stamp) {
            results.append({observation, {}, false});
            continue;
        }
        std::shared_ptr<const ErAsset> media(er_media_probe(path.toUtf8().constData(), nullptr), AssetDeleter{});
        results.append({observation, std::move(media), fileStamp(path, false) == observation.stamp});
    }
    return results;
}

bool needsProbe(Kind kind)
{
    return kind == Kind::AssetMoved || kind == Kind::AssetReplacement || kind == Kind::AssetChanged || kind == Kind::Added;
}

class WatchThread final : public QThread {
public:
    ~WatchThread() override { quit(); wait(); }
};

QThread *watchThread()
{
    static WatchThread thread;
    thread.start(QThread::LowPriority);
    return &thread;
}

struct WatchPool : QThreadPool {
    WatchPool() { setMaxThreadCount(2); setThreadPriority(QThread::LowPriority); }
};

QThreadPool *watchPool()
{
    static WatchPool pool;
    return &pool;
}

void setWatches(QFileSystemWatcher *watcher, const QSet<QString> &paths)
{
    QMetaObject::invokeMethod(watcher, [watcher, paths] {
        const QStringList list = watcher->files() + watcher->directories();
        const QSet<QString> existing(list.cbegin(), list.cend());
        const auto obsolete = existing - paths;
        const auto added = paths - existing;
        if (!obsolete.isEmpty())
            watcher->removePaths(obsolete.values());
        if (!added.isEmpty())
            watcher->addPaths(added.values());
    }, Qt::QueuedConnection);
}

} // namespace

struct QtMediaWatch::State {
    Sources sources;
    QHash<QString, History> history;
    QHash<QString, Observation> consumed;
    QFileSystemWatcher *watcher = nullptr;
    QTimer retry;
    QTimer fallback;
    QElapsedTimer clock;
    QFutureWatcher<ScanResult> scan;
    QFutureWatcher<QList<ProbeResult>> probes;
    Cancel scanCancel;
    Cancel probeCancel;
    quint64 sequence = 0;
    bool active = true;
    bool publishPending = false;
    bool scanAgain = false;
};

QtMediaWatch::QtMediaWatch(QObject *parent) : QObject(parent), m_state(std::make_unique<State>())
{
    auto &state = *m_state;
    state.clock.start();
    state.retry.setSingleShot(true);
    state.fallback.setInterval(fallbackInterval);
    connect(&state.retry, &QTimer::timeout, this, &QtMediaWatch::startScan);
    connect(&state.fallback, &QTimer::timeout, this, &QtMediaWatch::refresh);
    connect(&state.scan, &QFutureWatcher<ScanResult>::finished, this, &QtMediaWatch::finishScan);
    connect(&state.probes, &QFutureWatcher<QList<ProbeResult>>::finished, this, &QtMediaWatch::finishProbes);
}

QtMediaWatch::~QtMediaWatch()
{
    auto &state = *m_state;
    if (state.scanCancel)
        g_cancellable_cancel(state.scanCancel.get());
    if (state.probeCancel)
        g_cancellable_cancel(state.probeCancel.get());
    if (state.watcher)
        state.watcher->deleteLater();
}

void QtMediaWatch::setSources(const QStringList &folders, const QHash<QString, QString> &assets,
                              const QStringList &hidden)
{
    auto &state = *m_state;
    Sources next{folders, assets, hidden};
    next.folders.removeDuplicates();
    next.hidden.removeDuplicates();
    std::sort(next.folders.begin(), next.folders.end());
    std::sort(next.hidden.begin(), next.hidden.end());
    if (next == state.sources)
        return;

    QSet<QString> nextUnchanged;
    QSet<QString> roots;
    QSet<QString> knownFiles;
    QSet<QString> exclusions;
    for (const QString &folder : next.folders) {
        roots.insert(pathKey(folder));
        nextUnchanged.insert(folderKey(folder));
    }
    for (auto it = next.assets.cbegin(); it != next.assets.cend(); ++it) {
        knownFiles.insert(pathKey(it.value()));
        if (state.sources.assets.value(it.key()) == it.value())
            nextUnchanged.insert(assetKey(it.key()));
    }
    for (const QString &path : next.hidden)
        exclusions.insert(pathKey(path));
    bool offersChanged = false;
    for (auto it = state.history.begin(); it != state.history.end();) {
        bool retain = nextUnchanged.contains(it.key());
        if (it->current && it->current->kind == Kind::Added) {
            const QString path = pathKey(it->current->path);
            retain = inPaths(roots, path) && !knownFiles.contains(path) && !inPaths(exclusions, path);
        }
        if (retain) {
            if (!it->offer)
                it->probed = false;
            ++it;
        } else {
            if (it->offer && it->current && isMove(it->offer->kind)) {
                const auto &change = *it->offer;
                const bool applied = change.kind == Kind::FolderMoved
                    ? roots.contains(pathKey(change.path)) && !roots.contains(pathKey(change.oldPath))
                    : pathKey(next.assets.value(change.assetId)) == pathKey(change.path);
                if (applied)
                    state.consumed.insert(moveKey(it.key(), change.oldPath), *it->current);
            }
            offersChanged |= it->offer.has_value();
            it = state.history.erase(it);
        }
    }
    state.sources = std::move(next);
    if (state.scanCancel)
        g_cancellable_cancel(state.scanCancel.get());
    if (state.probeCancel)
        g_cancellable_cancel(state.probeCancel.get());
    if (state.sources.folders.isEmpty() && state.sources.assets.isEmpty()) {
        state.fallback.stop();
        state.retry.stop();
        if (state.watcher)
            setWatches(state.watcher, {});
    } else {
        refresh();
    }
    if (offersChanged)
        publish();
}

void QtMediaWatch::setActive(bool active)
{
    auto &state = *m_state;
    if (state.active == active)
        return;
    state.active = active;
    if (active) {
        refresh();
        return;
    }
    state.retry.stop();
    state.fallback.stop();
    if (state.watcher)
        setWatches(state.watcher, {});
    if (state.scanCancel)
        g_cancellable_cancel(state.scanCancel.get());
    if (state.probeCancel)
        g_cancellable_cancel(state.probeCancel.get());
    for (History &history : state.history) {
        if (!history.offer)
            history.probed = false;
    }
}

void QtMediaWatch::refresh()
{
    auto &state = *m_state;
    if (state.active && (!state.sources.folders.isEmpty() || !state.sources.assets.isEmpty()))
        state.retry.start(0);
}

void QtMediaWatch::clear()
{
    setSources({}, {}, {});
    m_state->consumed.clear();
}

QList<QtMediaChange> QtMediaWatch::pendingChanges() const
{
    QList<QtMediaChange> changes;
    for (const History &history : std::as_const(m_state->history)) {
        if (history.offer)
            changes.append(*history.offer);
    }
    std::sort(changes.begin(), changes.end(), [](const QtMediaChange &first, const QtMediaChange &second) {
        return first.sequence < second.sequence;
    });
    return changes;
}

void QtMediaWatch::acknowledge(const QList<QtMediaChange> &changes)
{
    QSet<quint64> acknowledged;
    for (const auto &change : changes)
        acknowledged.insert(change.sequence);
    bool changed = false;
    auto &state = *m_state;
    for (auto it = state.history.begin(); it != state.history.end(); ++it) {
        if (it->offer && acknowledged.contains(it->offer->sequence)) {
            if (it->current && isMove(it->offer->kind))
                state.consumed.insert(moveKey(it.key(), it->offer->oldPath), *it->current);
            it->accepted = it->current;
            it->offer.reset();
            changed = true;
        }
    }
    if (changed)
        publish();
}

void QtMediaWatch::startScan()
{
    auto &state = *m_state;
    if (!state.active || (state.sources.folders.isEmpty() && state.sources.assets.isEmpty()))
        return;
    if (state.scanCancel) {
        state.scanAgain = true;
        return;
    }
    state.scanAgain = false;
    if (nativeWatches && !state.watcher) {
        state.watcher = new QFileSystemWatcher;
        state.watcher->moveToThread(watchThread());
        const auto changed = [this] {
            if (m_state->active)
                m_state->retry.start(eventDelay);
        };
        connect(state.watcher, &QFileSystemWatcher::fileChanged, this, changed, Qt::QueuedConnection);
        connect(state.watcher, &QFileSystemWatcher::directoryChanged, this, changed, Qt::QueuedConnection);
    }
    if (!state.fallback.isActive())
        state.fallback.start();
    QHash<QString, FileStamp> known;
    for (auto it = state.history.cbegin(); it != state.history.cend(); ++it) {
        if (!it->known.identity.isEmpty())
            known.insert(it.key(), it->known);
    }
    const auto includeConsumed = [&](const QString &key, const QString &path) {
        const auto move = state.consumed.constFind(moveKey(key, path));
        if (!known.contains(key) && move != state.consumed.cend())
            known.insert(key, move->stamp);
    };
    for (const QString &folder : state.sources.folders)
        includeConsumed(folderKey(folder), folder);
    for (auto it = state.sources.assets.cbegin(); it != state.sources.assets.cend(); ++it)
        includeConsumed(assetKey(it.key()), it.value());
    state.scanCancel = Cancel(g_cancellable_new(), g_object_unref);
    state.scan.setFuture(QtConcurrent::run(watchPool(), readDisk, state.sources, known, state.consumed, state.scanCancel));
}

void QtMediaWatch::finishScan()
{
    auto &state = *m_state;
    if (g_cancellable_is_cancelled(state.scanCancel.get()) || !state.active) {
        state.scanCancel.reset();
        refresh();
        return;
    }
    state.scanCancel.reset();
    ScanResult result = state.scan.result();
    if (state.watcher)
        setWatches(state.watcher, result.watches);

    QSet<QString> seen;
    bool offersChanged = false;
    qint64 next = settleDelay;
    bool settling = false;
    const qint64 now = state.clock.elapsed();
    for (Observation &observation : result.entries) {
        seen.insert(observation.key);
        auto &history = state.history[observation.key];
        const bool baseline = observation.kind == Kind::AssetChanged || observation.kind == Kind::FolderAvailable;
        if (baseline) {
            state.consumed.remove(moveKey(observation.key, observation.oldPath));
            history.known = observation.stamp;
            if (!history.current && !history.accepted)
                history.accepted = observation;
        }
        if (history.current != observation) {
            history.current = observation;
            history.stableSince = now;
            history.probed = false;
            offersChanged |= history.offer.has_value();
            history.offer.reset();
        }
        if (history.accepted == observation || history.offer)
            continue;
        const qint64 remaining = settleDelay - (now - history.stableSince);
        if (remaining > 0) {
            settling = true;
            next = std::min(next, remaining);
            continue;
        }
        if (!needsProbe(observation.kind)) {
            history.offer = QtMediaChange{observation.kind, ++state.sequence, observation.assetId,
                                        observation.oldPath, observation.path, {}};
            offersChanged = true;
        }
    }
    for (auto it = state.history.begin(); it != state.history.end();) {
        if (seen.contains(it.key())) {
            ++it;
            continue;
        }
        offersChanged |= it->offer.has_value();
        if (it->current && it->current->kind == Kind::Added) {
            it = state.history.erase(it);
        } else {
            it->current.reset();
            it->offer.reset();
            it->probed = false;
            ++it;
        }
    }
    if (state.scanAgain)
        refresh();
    else if (settling)
        state.retry.start(int(next));
    if (offersChanged)
        publish();
    startProbes();
}

void QtMediaWatch::startProbes()
{
    auto &state = *m_state;
    if (!state.active || state.probeCancel)
        return;
    QList<Observation> targets;
    const qint64 now = state.clock.elapsed();
    for (History &history : state.history) {
        if (!history.current || history.accepted == history.current || history.offer || history.probed ||
            !needsProbe(history.current->kind) || now - history.stableSince < settleDelay)
            continue;
        history.probed = true;
        targets.append(*history.current);
        if (targets.size() == probeBatch)
            break;
    }
    if (targets.isEmpty())
        return;
    state.probeCancel = Cancel(g_cancellable_new(), g_object_unref);
    state.probes.setFuture(QtConcurrent::run(watchPool(), probeMedia, targets, state.probeCancel));
}

void QtMediaWatch::finishProbes()
{
    auto &state = *m_state;
    const bool ignore = g_cancellable_is_cancelled(state.probeCancel.get()) || !state.active;
    state.probeCancel.reset();
    if (!ignore) {
        const auto results = state.probes.result();
        for (const auto &result : results) {
            const auto &item = result.observation;
            auto it = state.history.find(item.key);
            if (it == state.history.end() || it->current != item)
                continue;
            if (!result.stable) {
                it->probed = false;
                it->stableSince = state.clock.elapsed();
                refresh();
                continue;
            }
            if (!result.media && item.kind == Kind::Added)
                continue;
            const bool missing = !result.media && item.kind != Kind::AssetChanged;
            it->offer = QtMediaChange{missing ? Kind::AssetMissing : item.kind, ++state.sequence,
                item.assetId, item.oldPath, missing ? item.oldPath : item.path, result.media};
            publish();
        }
    }
    startProbes();
}

void QtMediaWatch::publish()
{
    if (m_state->publishPending)
        return;
    m_state->publishPending = true;
    QMetaObject::invokeMethod(this, [this] {
        m_state->publishPending = false;
        Q_EMIT changesReady(pendingChanges());
    }, Qt::QueuedConnection);
}
