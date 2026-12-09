#include "editor.hpp"
#include "preview.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <cmath>

namespace {
bool waitFor(const auto &ready, int timeout = 12000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeout) {
        if (ready())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(10);
    }
    return ready();
}

bool encode(const QString &ffmpeg, const QString &path, const QString &duration, bool video)
{
    QStringList args = {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("sine=440:r=48000")};
    if (video) {
        args.append({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
            QStringLiteral("color=red:s=160x90:r=30"),
            QStringLiteral("-c:v"), QStringLiteral("mpeg4"), QStringLiteral("-c:a"), QStringLiteral("aac")});
    }
    args.append({QStringLiteral("-t"), duration, path});
    QProcess process;
    process.start(ffmpeg, args);
    if (process.waitForStarted() && process.waitForFinished(20000) && process.exitCode() == 0)
        return true;
    qCritical().noquote() << process.errorString() << process.readAllStandardError();
    return false;
}

QString normalized(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

QVariantMap byName(const EditorController &editor, const QString &name)
{
    for (const QVariant &value : editor.assets()) {
        const auto asset = value.toMap();
        if (asset.value(QStringLiteral("name")).toString().contains(name))
            return asset;
    }
    return {};
}

QVariantMap byId(const EditorController &editor, const QString &id)
{
    for (const QVariant &value : editor.assets()) {
        const auto asset = value.toMap();
        if (asset.value(QStringLiteral("id")).toString() == id)
            return asset;
    }
    return {};
}

bool onFile(const EditorController &editor, const QString &id, const QString &path)
{
    return normalized(byId(editor, id).value(QStringLiteral("path")).toString()) == normalized(path);
}

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << __LINE__ << #condition << editor.status() << editor.assets() << editor.mediaFolders(); \
        return false; \
    } \
} while (false)

bool historyBoundary(const QString &source, const QString &second, const QString &folder, const QString &shortVideo)
{
    EditorController editor(std::make_shared<PreviewStore>());
    editor.setForeground(false);
    editor.importMedia({QUrl::fromLocalFile(folder)});
    CHECK(waitFor([&] { return !editor.importing(); }));
    const auto first = byName(editor, QStringLiteral("原素材")).value(QStringLiteral("id")).toString();
    CHECK(!first.isEmpty() && !editor.canUndo() && !editor.canRedo() && editor.dirty());
    editor.selectAsset(first);
    editor.placeSelected();
    editor.undo();
    CHECK(editor.duration() == 0 && editor.canRedo());
    editor.importMedia({QUrl::fromLocalFile(second)});
    CHECK(waitFor([&] { return !editor.importing(); }));
    const auto imported = byName(editor, QStringLiteral("声音")).value(QStringLiteral("id")).toString();
    CHECK(!imported.isEmpty() && editor.canRedo());
    editor.redo();
    CHECK(editor.mediaUses(first) == 1 && !byId(editor, imported).isEmpty());
    editor.removeMedia({}, folder);
    CHECK(editor.duration() == 0 && editor.assets().size() == 1);
    // Import on top of deletion, then undo restores the deleted folder and linked A/V.
    editor.importMedia({QUrl::fromLocalFile(source)});
    CHECK(waitFor([&] { return !editor.importing(); }));
    const auto reimported = byName(editor, QStringLiteral("原素材")).value(QStringLiteral("id")).toString();
    editor.undo();
    CHECK(editor.mediaUses(first) == 1 && !byId(editor, imported).isEmpty() &&
          !byId(editor, reimported).isEmpty() && editor.mediaFolders().size() == 1);
    editor.redo();
    CHECK(editor.duration() == 0 && byId(editor, first).isEmpty() &&
          !byId(editor, reimported).isEmpty() && !byId(editor, imported).isEmpty());
    editor.undo();
    // A real timeline edit after undo discards redo, unlike an import.
    CHECK(editor.setSequenceProfile(1280, 720, 30, false));
    CHECK(!editor.canRedo());
    editor.relinkMedia(first, QUrl::fromLocalFile(second));
    CHECK(waitFor([&] { return !editor.importing(); }));
    CHECK(editor.canUndo() && onFile(editor, first, source)); // Failed relink keeps history.
    QTemporaryDir reload;
    const auto reloadPath = reload.filePath(QStringLiteral("reload.mp4"));
    CHECK(QFile::copy(source, reloadPath));
    EditorController reloader(std::make_shared<PreviewStore>());
    reloader.setForeground(false);
    reloader.importMedia({QUrl::fromLocalFile(reloadPath)});
    CHECK(waitFor([&] { return !reloader.importing(); }));
    const auto reloadId = reloader.assets().first().toMap().value(QStringLiteral("id")).toString();
    reloader.selectAsset(reloadId);
    reloader.placeSelected();
    CHECK(QFile::remove(reloadPath) && QFile::copy(shortVideo, reloadPath));
    reloader.reloadMedia(reloadId);
    CHECK(waitFor([&] { return !reloader.importing(); }));
    CHECK(std::abs(reloader.duration() - 1.2) < 0.06 && reloader.undoSteps() == 2);
    reloader.undo();
    CHECK(std::abs(reloader.duration() - 3) < 0.05 &&
          std::abs(byId(reloader, reloadId).value(QStringLiteral("duration")).toDouble() - 1.2) < 0.06);
    reloader.redo();
    CHECK(std::abs(reloader.duration() - 1.2) < 0.06);
    reloader.relinkMedia(reloadId, QUrl::fromLocalFile(reloadPath));
    CHECK(waitFor([&] { return !reloader.importing(); }));
    CHECK(!reloader.canUndo() && !reloader.canRedo()); // Same-path Locate clears stale snapshots too.
    return true;
}

bool verify(const QString &ffmpeg)
{
    QTemporaryDir temp;
    EditorController editor(std::make_shared<PreviewStore>());
    CHECK(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("项目/连结素材"));
    const QString child = QDir(root).filePath(QStringLiteral("子目录"));
    CHECK(QDir().mkpath(child));
    const QString original = QDir(child).filePath(QStringLiteral("原素材.mp4"));
    const QString sibling = QDir(child).filePath(QStringLiteral("配套素材.mp4"));
    const QString ignored = QDir(child).filePath(QStringLiteral("排除素材.mp4"));
    const QString added = QDir(child).filePath(QStringLiteral("新增加.mp4"));
    const QString shortVideo = temp.filePath(QStringLiteral("较短视频.mp4"));
    const QString differentKind = temp.filePath(QStringLiteral("声音.wav"));
    CHECK(encode(ffmpeg, original, QStringLiteral("3"), true));
    CHECK(QFile::copy(original, sibling) && QFile::copy(original, ignored));
    CHECK(encode(ffmpeg, shortVideo, QStringLiteral("1.2"), true));
    CHECK(encode(ffmpeg, differentKind, QStringLiteral("1"), false));
    CHECK(historyBoundary(original, differentKind, root, shortVideo));
    editor.importMedia({QUrl::fromLocalFile(root)});
    CHECK(waitFor([&] { return !editor.importing() && editor.assets().size() == 3; }));
    CHECK(editor.mediaEntries({}, {}).size() == 1 &&
          editor.mediaEntries(root, {}).value(0).toMap().value(QStringLiteral("path")).toString() == child &&
          editor.mediaEntries(child, {}).size() == 3 &&
          editor.mediaEntries({}, QStringLiteral("配套")).size() == 1);

    const QString mainId = byName(editor, QStringLiteral("原素材")).value(QStringLiteral("id")).toString();
    const QString siblingId = byName(editor, QStringLiteral("配套素材")).value(QStringLiteral("id")).toString();
    const QString hiddenId = byName(editor, QStringLiteral("排除素材")).value(QStringLiteral("id")).toString();
    CHECK(!mainId.isEmpty() && !siblingId.isEmpty() && !hiddenId.isEmpty());
    editor.selectAsset(mainId);
    editor.placeSelected();
    CHECK(editor.mediaUses(mainId) == 1 && std::abs(editor.duration() - 3.0) < 0.05 &&
          editor.mediaForClip(editor.selectedClipId()).value(QStringLiteral("id")).toString() == mainId);
    editor.removeMedia(hiddenId);
    CHECK(editor.assets().size() == 2 && QFile::exists(ignored));
    CHECK(QFile::copy(original, added));
    editor.refreshMedia();
    CHECK(waitFor([&] { return editor.assets().size() == 3 && !byName(editor, QStringLiteral("新增加")).isEmpty(); }));
    CHECK(byId(editor, hiddenId).isEmpty() && editor.selectedAssetId() == mainId);
    editor.undo();
    CHECK(editor.assets().size() == 4 && !byId(editor, hiddenId).isEmpty() && QFile::exists(added));
    editor.refreshMedia();
    waitFor([] { return false; }, 800);
    CHECK(editor.assets().size() == 4);
    editor.redo();
    CHECK(editor.assets().size() == 3);

    editor.relinkMedia(mainId, QUrl::fromLocalFile(differentKind));
    CHECK(waitFor([&] { return !editor.importing(); }));
    CHECK(onFile(editor, mainId, original) && std::abs(editor.duration() - 3.0) < 0.05);
    editor.relinkMedia(mainId, QUrl::fromLocalFile(shortVideo));
    CHECK(waitFor([&] { return !editor.importing() && onFile(editor, mainId, shortVideo); }));
    CHECK(std::abs(editor.duration() - 1.2) < 0.06 && editor.mediaUses(mainId) == 1);
    editor.undo();
    CHECK(onFile(editor, mainId, shortVideo) && !editor.canUndo() && !editor.canRedo());
    editor.redo();
    CHECK(onFile(editor, mainId, shortVideo));
    // Restore the long source explicitly; relink itself cannot be undone.
    editor.relinkMedia(mainId, QUrl::fromLocalFile(original));
    CHECK(waitFor([&] { return !editor.importing() && onFile(editor, mainId, original); }));
    editor.removeSelected();
    editor.selectAsset(mainId);
    editor.seek(0);
    editor.placeSelected();
    CHECK(std::abs(editor.duration() - 3.0) < 0.05);

    // Renaming unplaced media while the linked A/V pair plays cannot interrupt the transport.
    editor.refreshMedia();
    waitFor([] { return false; }, 600);
    editor.seek(0);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0.1; }));
    const QString rename = QDir(child).filePath(QStringLiteral("配套改名.mp4"));
    CHECK(QFile::rename(sibling, rename));
    editor.refreshMedia();
    CHECK(waitFor([&] { return editor.time() >= 1.7; }) && editor.playing() && onFile(editor, siblingId, sibling));
    editor.togglePlayback();
    CHECK(waitFor([&] { return onFile(editor, siblingId, rename); }));
    editor.undo();
    CHECK(onFile(editor, siblingId, rename));
    editor.refreshMedia();
    waitFor([] { return false; }, 800);
    CHECK(onFile(editor, siblingId, rename));
    editor.redo();
    CHECK(onFile(editor, siblingId, rename));

    // Relocate outside the observed parent to drive the explicit folder picker path.
    editor.setForeground(false);
    const QString newParent = temp.filePath(QStringLiteral("移动目标"));
    CHECK(QDir().mkpath(newParent));
    const QString destination = QDir(newParent).filePath(QStringLiteral("素材新位置"));
    CHECK(waitFor([&] { return QDir().rename(root, destination); }));
    editor.setForeground(true);
    CHECK(waitFor([&] {
        return editor.mediaFolders().value(0).toMap().value(QStringLiteral("offline")).toBool() &&
            byId(editor, mainId).value(QStringLiteral("offline")).toBool();
    }));
    const QString newOriginal = QDir(destination).filePath(QStringLiteral("子目录/原素材.mp4"));
    editor.relinkMediaFolder(root, QUrl::fromLocalFile(destination));
    CHECK(waitFor([&] { return !editor.importing() && onFile(editor, mainId, newOriginal); }));
    CHECK(editor.mediaFolders().value(0).toMap().value(QStringLiteral("path")).toString() == destination &&
          editor.mediaUses(mainId) == 1 && byName(editor, QStringLiteral("排除素材")).isEmpty());
    editor.undo();
    CHECK(onFile(editor, mainId, newOriginal));
    editor.redo();
    CHECK(onFile(editor, mainId, newOriginal));
    const QString saved = temp.filePath(QStringLiteral("工程搬移.room"));
    CHECK(editor.saveProject(QUrl::fromLocalFile(saved)));
    Project loaded(er_project_load(saved.toUtf8().constData(), nullptr));
    CHECK(loaded && er_project_path_hidden(loaded.get(),
        QDir(destination).filePath(QStringLiteral("子目录/排除素材.mp4")).toUtf8().constData()));

    const QString unusedFolder = QDir(newParent).filePath(QStringLiteral("未上时间线"));
    const QString movedFolder = QDir(newParent).filePath(QStringLiteral("同级改名"));
    CHECK(QDir().mkpath(unusedFolder));
    const QString unused = QDir(unusedFolder).filePath(QStringLiteral("待使用.mp4"));
    CHECK(QFile::copy(shortVideo, unused));
    editor.importMedia({QUrl::fromLocalFile(unusedFolder)});
    CHECK(waitFor([&] { return !editor.importing() && !byName(editor, QStringLiteral("待使用")).isEmpty(); }));
    const QString unusedId = byName(editor, QStringLiteral("待使用")).value(QStringLiteral("id")).toString();
    editor.refreshMedia();
    waitFor([] { return false; }, 600);
    CHECK(QDir().rename(unusedFolder, movedFolder));
    editor.refreshMedia();
    CHECK(waitFor([&] { return onFile(editor, unusedId, QDir(movedFolder).filePath(QStringLiteral("待使用.mp4"))); }));
    CHECK(QFile::exists(QDir(movedFolder).filePath(QStringLiteral("待使用.mp4"))));
    qInfo() << "Folder navigation, exclusions, async relink, playback deferral, offline recovery, and undo verified.";
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QStringList args = app.arguments();
    return args.size() == 2 && verify(args[1]) ? EXIT_SUCCESS : EXIT_FAILURE;
}
