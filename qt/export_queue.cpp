#include "export_queue.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSignalBlocker>
#include <QUuid>
#include <QVariantMap>
#include <QtConcurrentRun>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr int maxScheduled = 16;
constexpr int maxFinished = 64;

QString destinationKey(const QString &absolute)
{
    QFileInfo current(absolute);
    QStringList tail;
    QString canonical = current.canonicalFilePath();
    while (canonical.isEmpty() && !current.fileName().isEmpty()) {
        tail.prepend(current.fileName());
        const QString parent = current.absolutePath();
        if (parent == current.absoluteFilePath())
            break;
        current.setFile(parent);
        canonical = current.canonicalFilePath();
    }
    QString path = canonical.isEmpty() ? absolute :
        QDir::cleanPath(canonical + u'/' + tail.join(u'/'));
    path = QDir::fromNativeSeparators(path);
#ifdef Q_OS_WIN
    if (path.startsWith(QStringLiteral("//?/UNC/"), Qt::CaseInsensitive))
        path = QStringLiteral("//") + path.mid(8);
    else if (path.startsWith(QStringLiteral("//?/")) && path.size() > 6 && path.at(5) == u':')
        path = path.mid(4);
#endif
    return path;
}

bool sameDestination(const QString &a, const QString &b)
{
#ifdef Q_OS_WIN
    return CompareStringOrdinal(reinterpret_cast<const wchar_t *>(a.utf16()), static_cast<int>(a.size()),
                                reinterpret_cast<const wchar_t *>(b.utf16()), static_cast<int>(b.size()),
                                TRUE) == CSTR_EQUAL;
#else
    return a == b;
#endif
}
} // namespace

QtExportQueue::QtExportQueue(QObject *parent)
    : QObject(parent)
{
    connect(&m_export, &QFutureWatcher<Result>::finished, this, &QtExportQueue::finishActive);
}

QtExportQueue::~QtExportQueue()
{
    const QSignalBlocker silence(this);
    shutdown();
}

bool QtExportQueue::finished(State state)
{
    return state == State::Done || state == State::Failed || state == State::Cancelled;
}

QString QtExportQueue::stateName(State state)
{
    switch (state) {
    case State::Waiting: return QStringLiteral("waiting");
    case State::Running: return QStringLiteral("running");
    case State::Cancelling: return QStringLiteral("cancelling");
    case State::Done: return QStringLiteral("done");
    case State::Failed: return QStringLiteral("failed");
    case State::Cancelled: return QStringLiteral("cancelled");
    }
    return {};
}

QtExportQueue::DestinationStamp QtExportQueue::stamp(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() ? DestinationStamp{true, info.size(), info.lastModified()}
                         : DestinationStamp{};
}

bool QtExportQueue::busy() const
{
    return !m_active.isEmpty() || pendingCount() != 0;
}

QString QtExportQueue::activeId() const
{
    return m_active;
}

int QtExportQueue::pendingCount() const
{
    return static_cast<int>(std::count_if(m_jobs.cbegin(), m_jobs.cend(), [](const Job &job) {
        return job.state == State::Waiting;
    }));
}

QVariantList QtExportQueue::jobs() const
{
    QVariantList result;
    result.reserve(static_cast<qsizetype>(m_jobs.size()));
    for (const Job &job : m_jobs) {
        QVariantMap entry{
            {QStringLiteral("id"), job.id},
            {QStringLiteral("name"), QFileInfo(job.path).fileName()},
            {QStringLiteral("path"), job.path},
            {QStringLiteral("format"), static_cast<int>(job.options.format)},
            {QStringLiteral("status"), stateName(job.state)},
            {QStringLiteral("message"), job.message},
        };
        if (job.id == m_active && m_progress)
            entry.insert(QStringLiteral("progress"), m_progress->load(std::memory_order_relaxed) / 10000.0);
        if (job.report.loudness_valid) {
            entry.insert(QStringLiteral("loudnessLufs"), job.report.loudness_lufs);
            entry.insert(QStringLiteral("truePeakDbtp"), job.report.true_peak_dbtp);
            entry.insert(QStringLiteral("targetLufs"), job.options.target_lufs);
        }
        result.append(entry);
    }
    return result;
}

bool QtExportQueue::destinationScheduled(const QString &path) const
{
    const QString key = destinationKey(path);
    return std::any_of(m_jobs.cbegin(), m_jobs.cend(), [&key](const Job &job) {
        return !finished(job.state) && sameDestination(job.destinationKey, key);
    });
}

QString QtExportQueue::enqueue(ProjectSnapshot project, const QString &path, const ErExportOptions &options,
                              QString *error)
{
    if (error)
        error->clear();
    const auto reject = [&](const QString &message) {
        if (error)
            *error = message;
        return QString{};
    };
    if (m_stopping)
        return reject(tr("The export queue is closing."));
    if (!project || !project->clips->len)
        return reject(tr("The export has no clips."));
    if (path.isEmpty() || path.contains(QChar(u'\0')))
        return reject(tr("Choose a local export destination."));
    if (options.format < ER_EXPORT_H264 || options.format > ER_EXPORT_FCPXML)
        return reject(tr("The export format is unavailable."));
    if (pendingCount() + (!m_active.isEmpty() ? 1 : 0) >= maxScheduled)
        return reject(tr("The export queue is full. Wait for a job to finish or cancel one."));

    const QString absolute = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (destinationScheduled(absolute))
        return reject(tr("An export to %1 is already scheduled.").arg(QFileInfo(absolute).fileName()));
    const QFileInfo destination(absolute);
    if (options.exclusive_destination && (destination.exists() || destination.isSymLink()))
        return reject(tr("The export destination already exists."));
    const QString key = destinationKey(absolute);

    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_jobs.push_back({id, absolute, key, {}, State::Waiting, std::move(project), options, stamp(absolute)});
    startNext();
    Q_EMIT changed();
    return id;
}

bool QtExportQueue::cancel(const QString &id)
{
    const auto job = std::find_if(m_jobs.begin(), m_jobs.end(), [&id](const Job &item) { return item.id == id; });
    if (job == m_jobs.end())
        return false;
    if (job->state == State::Running && m_cancel) {
        job->state = State::Cancelling;
        g_cancellable_cancel(m_cancel.get());
        Q_EMIT changed();
        return true;
    }
    if (job->state != State::Waiting)
        return false;
    job->project.reset();
    job->state = State::Cancelled;
    const QString message = tr("Export cancelled");
    job->message = message;
    trimHistory();
    Q_EMIT changed();
    Q_EMIT completed(id, stateName(State::Cancelled), message);
    return true;
}

bool QtExportQueue::cancelActive()
{
    return !m_active.isEmpty() && cancel(m_active);
}

void QtExportQueue::clearFinished()
{
    if (std::erase_if(m_jobs, [](const Job &job) { return finished(job.state); }))
        Q_EMIT changed();
}

void QtExportQueue::startNext()
{
    if (m_stopping || !m_active.isEmpty())
        return;
    const auto job = std::find_if(m_jobs.begin(), m_jobs.end(), [](const Job &item) {
        return item.state == State::Waiting;
    });
    if (job == m_jobs.end())
        return;
    m_active = job->id;
    job->state = State::Running;
    m_cancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    m_progress = std::make_shared<std::atomic<int>>(0);
    m_export.setFuture(QtConcurrent::run(
        [snapshot = std::exchange(job->project, {}), path = job->path, key = job->destinationKey,
         options = job->options, destination = job->destination, cancel = m_cancel,
         progress = m_progress]() -> Result {
            if (g_cancellable_is_cancelled(cancel.get()))
                return {State::Cancelled, tr("Export cancelled")};
            if (stamp(path) != destination || !sameDestination(destinationKey(path), key))
                return {State::Failed, tr("The export destination changed after it was queued.")};
            GError *failure = nullptr;
            ErExportReport report{};
            const auto update = +[](double fraction, gpointer data) {
                static_cast<std::atomic<int> *>(data)->store(int(std::lround(fraction * 10000)),
                                                           std::memory_order_relaxed);
            };
            const bool exported = er_media_export_with_progress(snapshot.get(), path.toUtf8().constData(),
                &options, cancel.get(), update, progress.get(), &report, &failure);
            const CoreError error(failure);
            if (exported)
                return {State::Done, tr("Exported %1").arg(QFileInfo(path).fileName()), report};
            if (error && g_error_matches(error.get(), G_IO_ERROR, G_IO_ERROR_CANCELLED))
                return {State::Cancelled, tr("Export cancelled")};
            return {State::Failed, error ? QString::fromUtf8(error->message) : tr("Export failed.")};
        }));
}

void QtExportQueue::finishActive()
{
    if (m_active.isEmpty() || !m_export.isFinished())
        return;
    const QString id = std::exchange(m_active, {});
    const Result result = m_export.result();
    m_cancel.reset();
    m_progress.reset();
    for (Job &job : m_jobs) {
        if (job.id == id) {
            job.state = result.state;
            job.message = result.message;
            job.report = result.report;
            break;
        }
    }
    trimHistory();
    startNext();
    Q_EMIT changed();
    Q_EMIT completed(id, stateName(result.state), result.message);
}

void QtExportQueue::trimHistory()
{
    auto count = std::count_if(m_jobs.cbegin(), m_jobs.cend(), [](const Job &job) { return finished(job.state); });
    if (count <= maxFinished)
        return;
    std::erase_if(m_jobs, [&count](const Job &job) {
        if (count <= maxFinished || !finished(job.state))
            return false;
        --count;
        return true;
    });
}

void QtExportQueue::shutdown()
{
    if (m_stopping)
        return;
    m_stopping = true;
    bool removedWaiting = false;
    for (Job &job : m_jobs) {
        if (job.state == State::Waiting) {
            job.project.reset();
            job.state = State::Cancelled;
            job.message = tr("Export cancelled");
            removedWaiting = true;
        }
    }
    if (m_cancel) {
        g_cancellable_cancel(m_cancel.get());
        m_export.waitForFinished();
        finishActive();
    } else if (removedWaiting) {
        trimHistory();
        Q_EMIT changed();
    }
}
