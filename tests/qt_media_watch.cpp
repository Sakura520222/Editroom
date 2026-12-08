#include "media_watch.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <optional>

namespace {

using Kind = QtMediaChange::Kind;

void require(bool passed, const char *message)
{
    if (!passed)
        qFatal("%s", message);
}

bool waitFor(const std::function<bool()> &condition, int budget = 10000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!condition() && elapsed.elapsed() < budget) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    return condition();
}

void fixtureVideo(const QString &ffmpeg, const QString &output)
{
    QProcess writer;
    writer.start(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("testsrc2=s=320x180:r=24:d=1.25"), QStringLiteral("-c:v"),
        QStringLiteral("mpeg4"), output});
    require(writer.waitForFinished(10000) && writer.exitStatus() == QProcess::NormalExit && writer.exitCode() == 0,
            qPrintable(QString::fromUtf8(writer.readAllStandardError())));
}

std::optional<QtMediaChange> find(const QtMediaWatch &watcher, Kind kind, const QString &path)
{
    const auto report = watcher.pendingChanges();
    const auto found = std::find_if(report.cbegin(), report.cend(), [&](const QtMediaChange &change) {
        return change.kind == kind && QDir::fromNativeSeparators(change.path) == path;
    });
    return found == report.cend() ? std::nullopt : std::optional<QtMediaChange>(*found);
}

QtMediaChange await(QtMediaWatch &watcher, Kind kind, const QString &path)
{
    std::optional<QtMediaChange> found;
    const bool received = waitFor([&] { found = find(watcher, kind, path); return found.has_value(); });
    if (!received) {
        for (const auto &item : watcher.pendingChanges())
            qInfo() << "Pending" << int(item.kind) << item.assetId << item.oldPath << item.path;
    }
    require(received, qPrintable(QStringLiteral("Missing observed change %1: %2").arg(int(kind)).arg(path)));
    return *found;
}

void checkMetadata(const QtMediaChange &change)
{
    require(change.media && change.media->kind == ER_MEDIA_VIDEO && change.media->width == 320 &&
            change.media->height == 180 && change.media->duration > 1.0, "Watch report did not contain real media metadata");
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    require(app.arguments().size() == 2, "Pass the FFmpeg executable path");
    QTemporaryDir temporary;
    require(temporary.isValid(), "No isolated workspace");
    const QDir root(temporary.path());
    require(root.mkpath(QStringLiteral("连接/子目录/新目录")) && root.mkpath(QStringLiteral("外部")), "Could not create Unicode folders");
    const QString linked = root.filePath(QStringLiteral("连接"));
    const QString nested = root.filePath(QStringLiteral("连接/子目录"));
    const QString original = root.filePath(QStringLiteral("外部/素材 Ω.mp4"));
    const QString spare = root.filePath(QStringLiteral("新文件.mp4"));
    const QString stored = root.filePath(QStringLiteral("连接/子目录/已导入.mp4"));
    const QString hidden = root.filePath(QStringLiteral("连接/子目录/忽略.mp4"));
    const QString initial = root.filePath(QStringLiteral("连接/最初发现.mp4"));
    const QString sameStem = root.filePath(QStringLiteral("外部/替换目标.mp4"));
    fixtureVideo(app.arguments()[1], original);
    for (const QString &copy : {spare, stored, hidden, initial, sameStem})
        require(QFile::copy(original, copy), "Could not copy the real video fixture");
    const QDateTime fixed = QDateTime::fromString(QStringLiteral("2023-11-14T22:13:20Z"), Qt::ISODate);
    for (const QString &path : {original, spare}) {
        QFile file(path);
        require(file.open(QIODevice::ReadWrite) && file.setFileTime(fixed, QFileDevice::FileModificationTime),
                "Could not hold file size and modification time constant for replacement");
    }

    QHash<QString, QString> assets{{QStringLiteral("nested"), stored}, {QStringLiteral("original"), original},
                                  {QStringLiteral("sameStem"), sameStem}};
    QtMediaWatch watcher;
    int reports = 0;
    QObject::connect(&watcher, &QtMediaWatch::changesReady, &watcher, [&](const auto &) {
        require(QThread::currentThread() == watcher.thread(), "Watch report emitted outside owner thread");
        ++reports;
    });
    watcher.setSources({linked}, assets, {hidden});
    const auto initialReport = await(watcher, Kind::Added, initial);
    checkMetadata(initialReport);
    require(!find(watcher, Kind::Added, hidden), "Explicitly hidden media was reported for import");
    watcher.acknowledge({initialReport});

    watcher.setActive(false);
    const QString replaced = root.filePath(QStringLiteral("已替换的原文件.mp4"));
    require(QFile::rename(original, replaced) && QFile::rename(spare, original), "Could not replace existing video");
    require(QFileInfo(original).size() == QFileInfo(replaced).size() && QFileInfo(original).lastModified() == fixed,
            "Replacement fixture changed the non-identity stamp fields");
    require(!waitFor([&] { return find(watcher, Kind::AssetChanged, original).has_value(); }, 300),
            "Inactive watcher processed disk changes");
    watcher.setActive(true);
    const auto change = await(watcher, Kind::AssetChanged, original);
    checkMetadata(change);
    watcher.refresh();
    watcher.setActive(false);
    watcher.setActive(true);
    const auto deferred = find(watcher, Kind::AssetChanged, original);
    require(deferred && deferred->sequence == change.sequence,
            "An unacknowledged disk change vanished when the owner deferred it");
    watcher.acknowledge({change});

    const QString renamed = root.filePath(QStringLiteral("外部/名字改过.mp4"));
    require(QFile::rename(original, renamed), "Could not rename an actively watched file");
    const auto moved = await(watcher, Kind::AssetMoved, renamed);
    checkMetadata(moved);
    require(moved.assetId == QStringLiteral("original") && moved.oldPath == original, "Native rename lost its source identity");
    assets[QStringLiteral("original")] = renamed;
    watcher.setSources({linked}, assets, {hidden});
    assets[QStringLiteral("original")] = original;
    watcher.setSources({linked}, assets, {hidden});
    await(watcher, Kind::AssetMissing, original);
    require(!find(watcher, Kind::AssetMoved, renamed), "Undo replayed an already applied file rename");
    {
        QFile target(renamed);
        require(target.open(QIODevice::ReadWrite) && target.setFileTime(fixed.addSecs(20), QFileDevice::FileModificationTime),
                "Could not modify the recovered target on disk after Undo");
    }
    checkMetadata(await(watcher, Kind::AssetMoved, renamed));
    assets[QStringLiteral("original")] = renamed;
    watcher.setSources({linked}, assets, {hidden});

    require(QFile::remove(sameStem), "Could not remove old-format media");
    const QString anotherFormat = root.filePath(QStringLiteral("外部/替换目标.mov"));
    require(QFile::copy(renamed, anotherFormat), "Could not create same-stem replacement");
    const auto adoption = await(watcher, Kind::AssetReplacement, anotherFormat);
    checkMetadata(adoption);
    require(adoption.assetId == QStringLiteral("sameStem"), "Same-stem replacement assigned to wrong asset");
    watcher.acknowledge({adoption});
    assets[adoption.assetId] = anotherFormat;
    watcher.setSources({linked}, assets, {hidden});
    assets[adoption.assetId] = sameStem;
    watcher.setSources({linked}, assets, {hidden});
    await(watcher, Kind::AssetMissing, sameStem);
    require(!find(watcher, Kind::AssetReplacement, anotherFormat), "Undo replayed an acknowledged same-stem replacement");
    assets[adoption.assetId] = anotherFormat;
    watcher.setSources({linked}, assets, {hidden});

    const QString added = QDir(nested).filePath(QStringLiteral("新目录/后写进来的.mp4"));
    QFile partial(added);
    require(partial.open(QIODevice::WriteOnly) && partial.write("not complete") > 0, "Could not create partial fixture");
    partial.close();
    require(!waitFor([&] { return find(watcher, Kind::Added, added).has_value(); }, 200), "Unsettled file was offered");
    require(QFile::remove(added) && QFile::copy(renamed, added), "Could not complete the nested video");
    checkMetadata(await(watcher, Kind::Added, added));
    assets.insert(QStringLiteral("discovered"), added);
    watcher.setSources({linked}, assets, {hidden});

    QDir parent = root;
    require(parent.rename(QStringLiteral("连接"), QStringLiteral("已移名")), "Could not move linked folder on disk");
    const QString afterMove = root.filePath(QStringLiteral("已移名"));
    const auto folder = await(watcher, Kind::FolderMoved, afterMove);
    require(folder.oldPath == linked && !find(watcher, Kind::AssetMissing, stored), "Folder rename did not suppress child relinks");
    assets[QStringLiteral("nested")] = afterMove + stored.mid(linked.size());
    assets[QStringLiteral("discovered")] = afterMove + added.mid(linked.size());
    watcher.setSources({afterMove}, assets, {afterMove + hidden.mid(linked.size())});

    require(QFile::remove(renamed), "Could not delete the watched standalone source");
    const auto missing = await(watcher, Kind::AssetMissing, renamed);
    require(missing.assetId == QStringLiteral("original") && !missing.media, "Missing asset lost the watched ID");
    watcher.acknowledge({missing});
    require(QFile::copy(anotherFormat, renamed), "Could not restore the source to its old path");
    checkMetadata(await(watcher, Kind::AssetChanged, renamed));
    watcher.clear();
    require(watcher.pendingChanges().isEmpty() && reports >= 6, "Document cleanup left reports from an old document");
    qInfo("Windows/Qt media watch observed real contents, Unicode moves, replacement and missing assets.");
    return EXIT_SUCCESS;
}
