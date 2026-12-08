#include "scrub_cache.hpp"

#include <gio/gio.h>

extern "C" {
#include "scrub_proxy.h"
}

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <cstdlib>
#include <functional>

namespace {

void require(bool condition, const char *message)
{
    if (!condition)
        qFatal("%s", message);
}

bool waitFor(const std::function<bool()> &condition, int deadline = 12000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < deadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(8);
    }
    return condition();
}

void makeFixture(const QString &ffmpeg, const QString &source, const QString &path)
{
    QProcess writer;
    writer.start(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), source, QStringLiteral("-c:v"), QStringLiteral("mpeg4"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), QStringLiteral("-color_primaries"), QStringLiteral("bt709"),
        QStringLiteral("-colorspace"), QStringLiteral("bt709"), QStringLiteral("-color_trc"), QStringLiteral("bt709"), path});
    require(writer.waitForFinished(10000) && writer.exitStatus() == QProcess::NormalExit && writer.exitCode() == 0,
            qPrintable(QString::fromUtf8(writer.readAllStandardError())));
}

QByteArray checksum(const QString &path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Could not read input checksum");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    require(hash.addData(&file), "Could not hash the original media");
    return hash.result();
}

void checkProxy(const QString &source, const QString &proxy)
{
    require(QtScrubCache::matchesSource(source, proxy), "Proxy fingerprint and regular-file check failed");
    GError *error = nullptr;
    const bool valid = er_scrub_proxy_is_compatible(source.toUtf8().constData(), proxy.toUtf8().constData(), nullptr, &error);
    require(valid, error ? error->message : "Actual C proxy compatibility check failed");
    g_clear_error(&error);
}

QString readyProxy(QtScrubCache &cache, const QString &source)
{
    QString result;
    require(waitFor([&] { result = cache.request(source); return !result.isEmpty(); }), "Proxy never became ready");
    checkProxy(source, result);
    return result;
}

void checkReuseAndInvalidation(const QString &root, const QString &source, const QString &changed)
{
    const QByteArray original = checksum(source);
    const QDir directory(root);
    QString proxy;
    QDateTime written;
    {
        QtScrubCache cache(root);
        int notifications = 0;
        QObject::connect(&cache, &QtScrubCache::ready, &cache, [&](const QString &, const QString &) { ++notifications; });
        cache.setPlaybackActive(true);
        const QFileInfo info(source);
        const QString alias = QDir(info.absolutePath()).filePath(QStringLiteral("./") + info.fileName());
        require(cache.request(source).isEmpty() && cache.request(alias).isEmpty(), "Cold request blocked or returned a proxy");
        require(!waitFor([&] { return notifications != 0; }, 250), "Playback did not defer queued generation");
        cache.setPlaybackActive(false);
        proxy = readyProxy(cache, source);
        require(cache.request(alias) == proxy && notifications == 1, "Canonical aliases were not deduplicated");
        require(directory.entryList({QStringLiteral("*.mp4")}, QDir::Files).size() == 1, "Unexpected duplicate disk proxy");
        written = QFileInfo(proxy).lastModified();
    }
    require(checksum(source) == original, "Proxy generation changed the source file");

    QtScrubCache cache(root);
    int invalidations = 0;
    int completions = 0;
    QObject::connect(&cache, &QtScrubCache::invalidated, &cache, [&](const QString &) { ++invalidations; });
    QObject::connect(&cache, &QtScrubCache::ready, &cache, [&](const QString &, const QString &) { ++completions; });
    require(readyProxy(cache, source) == proxy && QFileInfo(proxy).lastModified() == written,
            "A restarted cache did not reuse its validated file");

    QFile bad(proxy);
    require(bad.open(QIODevice::WriteOnly | QIODevice::Truncate) && bad.write("broken") == 6,
            "Could not prepare a corrupt cache fixture");
    bad.close();
    require(waitFor([&] { return invalidations == 1 && completions == 2; }), "Corrupt proxy was not replaced");
    require(readyProxy(cache, source) == proxy, "Replacement should preserve the same source fingerprint");

    require(QFile::remove(source) && QFile::copy(changed, source), "Could not replace the source test fixture");
    require(!QtScrubCache::matchesSource(source, proxy), "Worker guard accepted the older source fingerprint");
    require(waitFor([&] { return invalidations == 2 && completions == 3; }), "Source overwrite did not invalidate cached frames");
    const QString refreshed = readyProxy(cache, source);
    require(refreshed != proxy, "Source metadata change had no effect on the persistent cache key");

    const QString moved = source + QStringLiteral(".moved.mp4");
    require(QFile::rename(source, moved), "Could not move source test fixture");
    require(!QtScrubCache::matchesSource(source, refreshed), "Worker guard accepted a missing source");
    require(waitFor([&] { return invalidations == 3; }), "Move did not invalidate the prior source path");
    cache.retainSources({moved});
    require(readyProxy(cache, moved) != refreshed, "Moved source reused the prior absolute path fingerprint");

    cache.setPlaybackActive(true);
    require(cache.request(changed).isEmpty(), "Unexpected prior proxy for the cancelled source");
    const int beforeCancel = completions;
    cache.retainSources({moved});
    cache.setPlaybackActive(false);
    require(!waitFor([&] { return completions != beforeCancel; }, 250), "Unretained pending request was not cancelled");
}

void checkPruning(const QString &root, const QString &first, const QString &second)
{
    QString kept;
    {
        QtScrubCache cache(root);
        kept = readyProxy(cache, first);
    }
    const qint64 size = QFileInfo(kept).size();
    const qint64 capacity = size * 2 + 256;
    const QDir folder(root);
    const QString old = folder.filePath(QString(64, u'a') + QStringLiteral(".mp4"));
    require(QFile::copy(kept, old), "Could not seed an unretained cache fixture");
    const QString unrelated = folder.filePath(QStringLiteral("do-not-delete.mp4"));
    require(QFile::copy(kept, unrelated), "Could not seed the unrelated-file fixture");
    const QString abandoned = folder.filePath(QStringLiteral(".editroom-scrub-Abc123"));
    require(QFile::copy(kept, abandoned), "Could not seed a crashed writer fixture");

    QtScrubCache cache(root, nullptr, capacity);
    require(readyProxy(cache, first) == kept, "Active proxy unexpectedly missed on reload");
    require(!QFileInfo::exists(abandoned), "Cache did not remove a crashed writer's partial file");
    const QString additional = readyProxy(cache, second);
    require(QFileInfo::exists(kept) && QFileInfo::exists(additional) && !QFileInfo::exists(old),
            "Quota did not evict only the unretained proxy");
    require(QFileInfo(kept).size() + QFileInfo(additional).size() <= capacity && QFileInfo::exists(unrelated),
            "Cache quota or unrelated file protection failed");
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    require(app.arguments().size() == 2, "Pass the FFmpeg executable path");
    QTemporaryDir temporary;
    require(temporary.isValid(), "Could not create temporary proxy cache workspace");
    const QString first = temporary.filePath(QStringLiteral("素材 A.mp4"));
    const QString changed = temporary.filePath(QStringLiteral("素材 B.mp4"));
    const QString clone = temporary.filePath(QStringLiteral("素材 C.mp4"));
    const QString ffmpeg = app.arguments()[1];
    makeFixture(ffmpeg, QStringLiteral("testsrc2=s=640x360:r=30:d=1.5"), first);
    makeFixture(ffmpeg, QStringLiteral("color=red:s=640x360:r=30:d=1.5"), changed);
    require(QFile::copy(first, clone), "Could not prepare the repeated media fixture");
    checkPruning(temporary.filePath(QStringLiteral("bounded cache")), first, clone);
    checkReuseAndInvalidation(temporary.filePath(QStringLiteral("persistent cache")), first, changed);
    qInfo("Qt proxy cache persistence, invalidation, cancellation and capacity passed.");
    return EXIT_SUCCESS;
}
