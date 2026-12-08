#include "export_queue.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <QVariantMap>

#include <cstdio>
#include <cstdlib>
#include <utility>

namespace {
ProjectSnapshot makeSequence(double duration)
{
    Project project(er_project_new());
    project->width = 160;
    project->height = 90;
    GError *failure = nullptr;
    const ErColor red{0.75, 0.05, 0.12, 1.0};
    const ErClip *clip = er_project_add_solid(project.get(), 0, duration, &red, NULL, &failure);
    g_assert_no_error(failure);
    g_assert_nonnull(clip);
    return ProjectSnapshot(project.release(), ProjectDeleter{});
}

QString status(const QtExportQueue &queue, const QString &id)
{
    for (const auto &row : queue.jobs()) {
        const QVariantMap job = row.toMap();
        if (job.value(QStringLiteral("id")).toString() == id)
            return job.value(QStringLiteral("status")).toString();
    }
    return {};
}

void writeFixture(const QString &path, const QByteArray &content)
{
    QFile file(path);
    g_assert_true(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    g_assert_cmpint(file.write(content), ==, content.size());
}

QByteArray contents(const QString &path)
{
    QFile file(path);
    g_assert_true(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

void waitForIdle(const QtExportQueue &queue)
{
    QElapsedTimer timer;
    timer.start();
    while (queue.busy() && timer.elapsed() < 30000) {
        QCoreApplication::processEvents();
        QThread::msleep(12);
    }
    g_assert_false(queue.busy());
}

void checkExport(const QString &path, int width, int height)
{
    GError *failure = nullptr;
    Asset asset(er_media_probe(path.toUtf8().constData(), &failure));
    g_assert_no_error(failure);
    g_assert_nonnull(asset.get());
    g_assert_cmpint(asset->kind, ==, ER_MEDIA_VIDEO);
    g_assert_cmpint(asset->width, ==, width);
    g_assert_cmpint(asset->height, ==, height);
    g_assert_true(asset->duration >= 0.95 && asset->duration <= 1.05);
    g_assert_false(asset->has_audio);
}

void exerciseQueue(const QDir &directory)
{
    const QString activePath = directory.filePath(QStringLiteral("进行中.mp4"));
    const QString pendingPath = directory.filePath(QStringLiteral("尚未开始.mp4"));
    const QString firstPath = directory.filePath(QStringLiteral("剪辑.mp4"));
    const QString failurePath = directory.filePath(QStringLiteral("absent-parent/failed.fcpxml"));
    const QString changedPath = directory.filePath(QStringLiteral("changed.fcpxml"));
    const QString lastPath = directory.filePath(QStringLiteral("续跑.mp4"));
    const QByteArray activeBefore("keep the existing active destination");
    const QByteArray pendingBefore("keep the existing waiting destination");
    const QByteArray changedBefore("another program wrote this file");
    writeFixture(activePath, activeBefore);
    writeFixture(pendingPath, pendingBefore);

    ErExportOptions options{};
    options.format = ER_EXPORT_H264;
    options.quality = ER_EXPORT_HIGH;
    options.height = 90;
    options.shape = ER_EXPORT_SEQUENCE;
    options.include_audio = FALSE;
    ErExportOptions xml = options;
    xml.format = ER_EXPORT_FCPXML;

    QtExportQueue queue;
    QStringList results;
    int activeCount = 0;
    QObject::connect(&queue, &QtExportQueue::completed, &queue,
                     [&](const QString &id, const QString &state, const QString &message) {
        g_assert_false(message.isEmpty());
        if (state != QStringLiteral("cancelled"))
            results.append(id);
    });
    QObject::connect(&queue, &QtExportQueue::changed, &queue, [&] {
        activeCount = 0;
        for (const auto &row : queue.jobs()) {
            const QString state = row.toMap().value(QStringLiteral("status")).toString();
            if (state == QStringLiteral("running") || state == QStringLiteral("cancelling"))
                activeCount++;
        }
        g_assert_cmpint(activeCount, <=, 1);
    });

    QString error;
    const ProjectSnapshot shortClip = makeSequence(1);
    ErExportOptions large = options;
    large.height = 720;
    const QString interrupted = queue.enqueue(makeSequence(180), activePath, large, &error);
    g_assert_false(interrupted.isEmpty());
    g_assert_true(queue.activeId() == interrupted);
    g_assert_true(queue.busy());

    const QString relativeAlias = QDir::current().relativeFilePath(activePath);
    g_assert_true(queue.enqueue(shortClip, relativeAlias, options, &error).isEmpty());
    g_assert_false(error.isEmpty());
#ifdef Q_OS_WIN
    g_assert_true(queue.enqueue(shortClip, QDir::toNativeSeparators(activePath.toUpper()), options, &error).isEmpty());
    g_assert_false(error.isEmpty());
#endif
    const QString pending = queue.enqueue(shortClip, pendingPath, options, &error);
    g_assert_false(pending.isEmpty());
    g_assert_cmpint(shortClip.use_count(), ==, 2);
    g_assert_true(queue.cancel(pending));
    g_assert_cmpint(shortClip.use_count(), ==, 1);
    g_assert_true(status(queue, pending) == QStringLiteral("cancelled"));
    g_assert_true(contents(pendingPath) == pendingBefore);

    Project editInProgress(er_project_copy(shortClip.get()));
    const QString first = queue.enqueue(ProjectSnapshot(er_project_copy(editInProgress.get()), ProjectDeleter{}),
                                        firstPath, options, &error);
    editInProgress->width = 240;
    ErExportOptions differentResolution = options;
    differentResolution.height = 180;
    const QString failed = queue.enqueue(shortClip, failurePath, xml, &error);
    const QString changed = queue.enqueue(shortClip, changedPath, xml, &error);
    writeFixture(changedPath, changedBefore);
    const QString last = queue.enqueue(ProjectSnapshot(std::move(editInProgress)), lastPath, differentResolution, &error);
    g_assert_false(first.isEmpty() || failed.isEmpty() || changed.isEmpty() || last.isEmpty());
    g_assert_cmpint(queue.pendingCount(), ==, 4);
    g_assert_true(queue.cancelActive());
    g_assert_true(status(queue, interrupted) == QStringLiteral("cancelling"));

    waitForIdle(queue);
    g_assert_true(status(queue, interrupted) == QStringLiteral("cancelled"));
    g_assert_true(status(queue, first) == QStringLiteral("done"));
    g_assert_true(status(queue, failed) == QStringLiteral("failed"));
    g_assert_true(status(queue, changed) == QStringLiteral("failed"));
    g_assert_true(status(queue, last) == QStringLiteral("done"));
    g_assert_true(results == QStringList({first, failed, changed, last}));
    g_assert_true(contents(activePath) == activeBefore);
    g_assert_true(contents(pendingPath) == pendingBefore);
    g_assert_true(contents(changedPath) == changedBefore);
    g_assert_false(QFile::exists(failurePath));
    checkExport(firstPath, 160, 90);
    checkExport(lastPath, 480, 180);

    queue.clearFinished();
    g_assert_true(queue.jobs().isEmpty());
    const QString reuse = queue.enqueue(shortClip, firstPath, options, &error);
    g_assert_false(reuse.isEmpty());
    waitForIdle(queue);
    g_assert_true(status(queue, reuse) == QStringLiteral("done"));
}

void exerciseBound(const QDir &directory)
{
    QtExportQueue queue;
    ErExportOptions xml{};
    xml.format = ER_EXPORT_FCPXML;
    const auto clip = makeSequence(1);
    QString error;
    for (int i = 0; i < 16; i++) {
        const QString path = directory.filePath(QStringLiteral("queue-limit-%1.fcpxml").arg(i));
        g_assert_false(queue.enqueue(clip, path, xml, &error).isEmpty());
    }
    g_assert_cmpint(queue.pendingCount(), ==, 15);
    const QString extra = directory.filePath(QStringLiteral("queue-limit-extra.fcpxml"));
    g_assert_true(queue.enqueue(clip, extra, xml, &error).isEmpty());
    g_assert_false(error.isEmpty());
    queue.shutdown();
    g_assert_false(queue.busy());
    g_assert_false(QFile::exists(extra));
    for (int i = 1; i < 16; i++) {
        const auto file = directory.filePath(QStringLiteral("queue-limit-%1.fcpxml").arg(i));
        g_assert_false(QFile::exists(file));
    }
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    QTemporaryDir temporary;
    g_assert_true(temporary.isValid());
    const QString path = QDir(temporary.path()).filePath(QStringLiteral("输出 队列"));
    g_assert_true(QDir().mkpath(path));
    const QDir directory(path);
    exerciseQueue(directory);
    exerciseBound(directory);
    puts("Qt export queue finished real exports, guarded destinations, and continued after failures.");
    return EXIT_SUCCESS;
}
