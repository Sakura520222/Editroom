#include "scrub_cache.hpp"

#include <gio/gio.h>

extern "C" {
#include "scrub_proxy.h"
}

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QLockFile>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrentRun>

#include <algorithm>
#include <optional>
#include <utility>

namespace {

constexpr int sourceCheckInterval = 1200;
constexpr int cacheBusyDelay = 2000;

using Cancel = std::shared_ptr<GCancellable>;

struct FileStamp {
    QString canonical;
    qint64 size = -1;
    QDateTime modified;

    bool valid() const { return !canonical.isEmpty() && size > 0 && modified.isValid(); }
    bool operator==(const FileStamp &) const = default;
};

QString absolutePath(const QString &path)
{
    if (path.isEmpty() || path.contains(QChar::Null))
        return {};
    return QDir::cleanPath(QFileInfo(QDir::fromNativeSeparators(path)).absoluteFilePath());
}

QString pathKey(const QString &absolute)
{
#ifdef Q_OS_WIN
    return absolute.toCaseFolded();
#else
    return absolute;
#endif
}

QString cacheDirectory(const QString &directory)
{
    if (!directory.isEmpty())
        return absolutePath(directory);
    const QString location = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    return location.isEmpty() ? QString{} : QDir(location).filePath(QStringLiteral("scrub-proxies"));
}

FileStamp fileStamp(const QString &path)
{
    const QFileInfo info(path);
    if (!info.isFile())
        return {};
    return {info.canonicalFilePath(), info.size(), info.lastModified().toUTC()};
}

QString proxyName(const FileStamp &source)
{
    QByteArray fingerprint("editroom-scrub-proxy");
    fingerprint += '\0';
    fingerprint += QByteArray::number(ER_SCRUB_PROXY_CACHE_VERSION);
    fingerprint += '\0';
    fingerprint += pathKey(source.canonical).toUtf8();
    fingerprint += '\0';
    fingerprint += QByteArray::number(source.size);
    fingerprint += '\0';
    fingerprint += QByteArray::number(source.modified.toMSecsSinceEpoch());
    return QString::fromLatin1(QCryptographicHash::hash(fingerprint, QCryptographicHash::Sha256).toHex())
        + QStringLiteral(".mp4");
}

bool isWithin(const QString &file, const QString &folder)
{
    return !folder.isEmpty() && pathKey(file).startsWith(pathKey(folder) + u'/');
}

void recordUse(const QString &path)
{
    QFile file(path);
    if (file.open(QIODevice::ReadWrite))
        file.setFileTime(QDateTime::currentDateTimeUtc(), QFileDevice::FileAccessTime);
}

void removeAbandonedWrites(const QDir &directory, const QSet<QString> &protectedPaths)
{
    // The directory lock ensures a C writer cannot own one of these temporary files.
    static const QRegularExpression partial(QStringLiteral("^\\.editroom-scrub-[0-9A-Za-z]{6}$"));
    const auto files = directory.entryInfoList({QStringLiteral(".editroom-scrub-*")},
                                                QDir::Files | QDir::Hidden | QDir::NoSymLinks);
    for (const QFileInfo &file : files) {
        if (partial.match(file.fileName()).hasMatch() && !protectedPaths.contains(pathKey(file.absoluteFilePath())))
            QFile::remove(file.absoluteFilePath());
    }
}

bool prune(const QDir &directory, qint64 capacity, const QSet<QString> &protectedPaths)
{
    static const QRegularExpression proxyFile(QStringLiteral("^[0-9a-f]{64}\\.mp4$"));
    auto files = directory.entryInfoList({QStringLiteral("*.mp4")}, QDir::Files | QDir::NoSymLinks);
    files.removeIf([](const QFileInfo &file) { return !proxyFile.match(file.fileName()).hasMatch(); });
    qint64 total = 0;
    for (const QFileInfo &file : files)
        total += file.size();
    if (total <= capacity)
        return true;
    const auto used = [](const QFileInfo &file) { return std::max(file.lastRead(), file.lastModified()); };
    std::sort(files.begin(), files.end(), [&](const QFileInfo &first, const QFileInfo &second) {
        return used(first) == used(second) ? first.fileName() < second.fileName() : used(first) < used(second);
    });
    for (const QFileInfo &file : files) {
        if (total <= capacity)
            return true;
        if (!protectedPaths.contains(pathKey(file.absoluteFilePath())) && QFile::remove(file.absoluteFilePath()))
            total -= file.size();
    }
    return total <= capacity;
}

struct ScrubPool : QThreadPool {
    ScrubPool()
    {
        setMaxThreadCount(1);
        setThreadPriority(QThread::LowPriority);
    }
};

QThreadPool *scrubPool()
{
    static ScrubPool pool;
    return &pool;
}

struct Entry {
    QString path;
    QString source;
    QString proxy;
    FileStamp sourceStamp;
    FileStamp proxyStamp;
    quint64 id = 0;
    qint64 retryAt = 0;
    bool checked = false;
    bool queued = false;
};

struct Job {
    QString key;
    quint64 id;
    Cancel cancel;
};

struct JobResult {
    FileStamp sourceStamp;
    FileStamp proxyStamp;
    QString proxy;
    bool retry = false;
};

JobResult ensureProxy(const QString &source, const QString &root, qint64 capacity,
                      QSet<QString> protectedPaths, const Cancel &cancel)
{
    JobResult result;
    if (g_cancellable_is_cancelled(cancel.get()))
        return result;
    result.sourceStamp = fileStamp(source);
    if (!result.sourceStamp.valid() || !QDir().mkpath(root))
        return result;

    const QDir directory(root);
    if (isWithin(result.sourceStamp.canonical, directory.canonicalPath()))
        return result;
    QLockFile lock(directory.filePath(QStringLiteral("cache.lock")));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) {
        result.retry = lock.error() == QLockFile::LockFailedError;
        return result;
    }
    removeAbandonedWrites(directory, protectedPaths);

    const QString proxy = directory.filePath(proxyName(result.sourceStamp));
    const QString key = pathKey(proxy);
    const bool wasProtected = protectedPaths.contains(key);
    const QFileInfo diskProxy(proxy);
    if (diskProxy.isSymLink() || (diskProxy.exists() && !diskProxy.isFile()))
        return result;
    const QByteArray from = result.sourceStamp.canonical.toUtf8();
    const QByteArray to = proxy.toUtf8();
    bool generated = false;
    if (!diskProxy.isFile() || !er_scrub_proxy_is_compatible(from.constData(), to.constData(), cancel.get(), nullptr)) {
        if (g_cancellable_is_cancelled(cancel.get()))
            return result;
        if (diskProxy.exists() && (wasProtected || !QFile::remove(proxy)))
            return result;
        generated = er_scrub_proxy_generate(from.constData(), to.constData(), cancel.get(), nullptr);
        if (!generated)
            return result;
    }

    if (g_cancellable_is_cancelled(cancel.get()) || fileStamp(source) != result.sourceStamp) {
        if (generated)
            QFile::remove(proxy);
        result.retry = true;
        return result;
    }
    result.proxyStamp = fileStamp(proxy);
    protectedPaths.insert(key);
    if (!result.proxyStamp.valid() || result.proxyStamp.size > capacity || !prune(directory, capacity, protectedPaths)) {
        if (!wasProtected)
            QFile::remove(proxy);
        return result;
    }
    recordUse(proxy);
    result.proxy = proxy;
    return result;
}

struct Observation {
    QString key;
    quint64 id;
    QString path;
    FileStamp sourceStamp;
    QString proxy;
    FileStamp proxyStamp;
};

} // namespace

struct QtScrubCache::State {
    QString directory;
    qint64 capacity;
    QElapsedTimer clock;
    QTimer monitor;
    QHash<QString, Entry> entries;
    QQueue<QString> pending;
    std::optional<Job> active;
    QFutureWatcher<JobResult> worker;
    QFutureWatcher<QList<Observation>> audit;
    qint64 nextCheck = 0;
    quint64 serial = 0;
    bool playback = false;
    bool checking = false;
};

QtScrubCache::QtScrubCache(const QString &directory, QObject *parent, qint64 capacity)
    : QObject(parent), m_state(std::make_unique<State>())
{
    auto &state = *m_state;
    state.directory = cacheDirectory(directory);
    state.capacity = std::max<qint64>(0, capacity);
    state.clock.start();
    state.monitor.setInterval(sourceCheckInterval);
    connect(&state.monitor, &QTimer::timeout, this, &QtScrubCache::checkSources);
    connect(&state.worker, &QFutureWatcher<JobResult>::finished, this, &QtScrubCache::finishJob);
    connect(&state.audit, &QFutureWatcher<QList<Observation>>::finished, this, &QtScrubCache::finishCheck);
}

QtScrubCache::~QtScrubCache()
{
    clear();
}

QString QtScrubCache::request(const QString &source)
{
    const QString path = absolutePath(source);
    if (path.isEmpty() || m_state->directory.isEmpty() || m_state->capacity <= 0)
        return {};
    const QString key = pathKey(path);
    auto &entry = m_state->entries[key];
    entry.source = source;
    if (!entry.id) {
        entry.path = path;
        entry.id = ++m_state->serial;
    }
    if (!m_state->monitor.isActive())
        m_state->monitor.start();
    if (entry.proxy.isEmpty())
        enqueue(key);
    checkSources();
    return entry.proxy;
}

void QtScrubCache::retainSources(const QStringList &sources)
{
    QSet<QString> retained;
    for (const QString &source : sources)
        retained.insert(pathKey(absolutePath(source)));
    auto &state = *m_state;
    if (state.active && !retained.contains(state.active->key))
        g_cancellable_cancel(state.active->cancel.get());
    state.entries.removeIf([&](QHash<QString, Entry>::iterator entry) { return !retained.contains(entry.key()); });
    state.pending.removeIf([&](const QString &key) { return !retained.contains(key); });
    if (state.entries.isEmpty())
        state.monitor.stop();
}

void QtScrubCache::invalidate(const QString &source)
{
    auto &state = *m_state;
    const QString key = pathKey(absolutePath(source));
    auto entry = state.entries.find(key);
    if (entry == state.entries.end())
        return;
    if (state.active && state.active->key == key && state.active->id == entry->id)
        g_cancellable_cancel(state.active->cancel.get());
    const bool hadProxy = !entry->proxy.isEmpty();
    const QString original = entry->source;
    entry->id = ++state.serial;
    entry->proxy.clear();
    entry->sourceStamp = {};
    entry->proxyStamp = {};
    entry->checked = false;
    entry->retryAt = 0;
    enqueue(key);
    if (hadProxy)
        Q_EMIT invalidated(original);
}

void QtScrubCache::setPlaybackActive(bool active)
{
    auto &state = *m_state;
    if (state.playback == active)
        return;
    state.playback = active;
    if (active && state.active)
        g_cancellable_cancel(state.active->cancel.get());
    if (!active)
        startNext();
}

void QtScrubCache::clear()
{
    retainSources({});
}

bool QtScrubCache::matchesSource(const QString &source, const QString &proxy)
{
    const FileStamp stamp = fileStamp(source);
    const QFileInfo candidate(proxy);
    return stamp.valid() && candidate.fileName() == proxyName(stamp) && candidate.isFile() &&
           !candidate.isSymLink() && candidate.isReadable() && candidate.size() > 0;
}

void QtScrubCache::enqueue(const QString &key)
{
    auto &state = *m_state;
    auto entry = state.entries.find(key);
    if (entry == state.entries.end() || !entry->proxy.isEmpty() || entry->queued ||
        (entry->checked && (!entry->retryAt || state.clock.elapsed() < entry->retryAt)) ||
        (state.active && state.active->key == key && state.active->id == entry->id))
        return;
    entry->queued = true;
    state.pending.enqueue(key);
    startNext();
}

void QtScrubCache::startNext()
{
    auto &state = *m_state;
    if (state.playback || state.active || state.pending.isEmpty())
        return;
    const QString key = state.pending.dequeue();
    auto &entry = state.entries[key];
    entry.queued = false;
    entry.checked = false;
    entry.retryAt = 0;
    state.active = Job{key, entry.id, Cancel(g_cancellable_new(), g_object_unref)};
    QSet<QString> protectedPaths;
    for (const Entry &retained : std::as_const(state.entries)) {
        protectedPaths.insert(pathKey(retained.path));
        if (retained.sourceStamp.valid())
            protectedPaths.insert(pathKey(retained.sourceStamp.canonical));
        if (!retained.proxy.isEmpty())
            protectedPaths.insert(pathKey(retained.proxy));
    }
    state.worker.setFuture(QtConcurrent::run(scrubPool(), ensureProxy, entry.path, state.directory, state.capacity,
                                             protectedPaths, state.active->cancel));
}

void QtScrubCache::finishJob()
{
    auto &state = *m_state;
    if (!state.active)
        return;
    const Job job = *state.active;
    state.active.reset();
    const JobResult result = state.worker.result();
    auto entry = state.entries.find(job.key);
    if (entry != state.entries.end() && entry->id == job.id) {
        if (g_cancellable_is_cancelled(job.cancel.get())) {
            enqueue(job.key);
        } else {
            entry->sourceStamp = result.sourceStamp;
            entry->proxyStamp = result.proxyStamp;
            entry->proxy = result.proxy;
            entry->checked = true;
            entry->retryAt = result.retry ? state.clock.elapsed() + cacheBusyDelay : 0;
            if (!result.proxy.isEmpty()) {
                const QString source = entry->source;
                Q_EMIT ready(source, result.proxy);
            }
        }
    }
    startNext();
}

void QtScrubCache::checkSources()
{
    auto &state = *m_state;
    const qint64 now = state.clock.elapsed();
    if (state.checking || now < state.nextCheck)
        return;
    QList<Observation> observations;
    for (auto it = state.entries.cbegin(); it != state.entries.cend(); ++it) {
        if (it->checked)
            observations.append({it.key(), it->id, it->path, it->sourceStamp, it->proxy, it->proxyStamp});
    }
    if (observations.isEmpty())
        return;
    state.checking = true;
    state.nextCheck = now + sourceCheckInterval;
    state.audit.setFuture(QtConcurrent::run([observations = std::move(observations)]() mutable {
        observations.removeIf([](const Observation &watch) {
            return fileStamp(watch.path) == watch.sourceStamp &&
                   (watch.proxy.isEmpty() || fileStamp(watch.proxy) == watch.proxyStamp);
        });
        return observations;
    }));
}

void QtScrubCache::finishCheck()
{
    auto &state = *m_state;
    const auto changed = state.audit.result();
    state.checking = false;
    for (const auto &watch : changed) {
        auto entry = state.entries.constFind(watch.key);
        if (entry != state.entries.cend() && entry->id == watch.id && entry->checked && entry->proxy == watch.proxy)
            invalidate(entry->source);
    }
    const qint64 now = state.clock.elapsed();
    const auto keys = state.entries.keys();
    for (const QString &key : keys) {
        const auto &entry = state.entries[key];
        if (entry.retryAt && now >= entry.retryAt)
            enqueue(key);
    }
}
