#include "editor.hpp"
#include "editor_sessions.hpp"
#include "media_analyzer.hpp"
#include "qt_analysis_fixture.hpp"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {
using namespace Qt::StringLiterals;
using namespace McpTest;
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return false; } } while (0)
const auto analyze = u"analyze_media"_s;

QJsonObject args(const QString &asset, double length = 2) { return {{u"asset_id"_s, asset}, {u"moment_length"_s, length}}; }

bool verifyBridge(const QString &program, const QUrl &endpoint, const QString &song, const QString &portrait,
                  const QJsonObject &music, const QJsonObject &photo)
{
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(endpoint.port())});
    CHECK(bridge.waitForStarted());
    const auto send = [&](const QByteArray &request) { return bridge.write(request + '\n') == request.size() + 1; };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && result(readLine(bridge)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/call"_s, tool(analyze, args(song)))));
    CHECK(send(rpc(3, u"tools/call"_s, tool(analyze, args(portrait, 1)))));
    CHECK(send(rpc(4, u"ping"_s)));
    QHash<int, QJsonObject> replies;
    for (int i = 0; i < 3; ++i) {
        const auto reply = readLine(bridge);
        CHECK(reply.contains(u"result"_s) && !toolError(reply));
        replies.insert(reply.value(u"id"_s).toInt(), reply);
    }
    CHECK(replies.contains(4) && content(replies.value(2)) == music && content(replies.value(3)) == photo);
    CHECK(send(rpc(5, u"tools/call"_s, tool(analyze, args(u"不存在"_s)))));
    CHECK(toolError(readLine(bridge)));
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitStatus() == QProcess::NormalExit && bridge.exitCode() == 0);
    return true;
}

bool verify(const QString &ffmpeg, const QString &program, const QString &portrait, const QTemporaryDir &directory)
{
    const auto sound = directory.filePath(u"132 拍 音乐.wav"_s), silent = directory.filePath(u"静音.wav"_s),
        picture = directory.filePath(u"黑色.png"_s), video = directory.filePath(u"采样.mp4"_s),
        room = directory.filePath(u"分析.room"_s);
    CHECK(AnalysisFixture::song(sound, 132) && AnalysisFixture::song(silent, 0));
    QImage black(320, 180, QImage::Format_RGB32);
    black.fill(Qt::black);
    CHECK(black.save(picture));
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-y"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
        u"testsrc2=size=192x108:rate=24:duration=4"_s, u"-c:v"_s, u"mpeg4"_s, video}));
    QStringList ids, names;
    Project project(er_project_new());
    for (const auto &path : {sound, portrait, picture, silent, video}) {
        Asset media(er_media_probe(path.toUtf8().constData(), nullptr));
        CHECK(media);
        const auto *asset = er_project_add_asset(project.get(), media.get(), nullptr);
        CHECK(asset);
        ids.append(QString::fromUtf8(asset->id)); names.append(QString::fromUtf8(asset->name));
    }
    CHECK(er_project_save(project.get(), room.toUtf8().constData(), nullptr));
    EditorSessions sessions(directory.filePath(u"profile"_s), false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(room)));
    auto *editor = sessions.active();
    editor->startMcp();
    CHECK(editor->mcpEnabled());
    const auto endpoint = editor->mcpEndpoint();
    McpClient client(endpoint);
    CHECK(client.initialize());
    bool advertised = false;
    for (const auto &value : result(client.send(u"tools/list"_s)).value(u"tools"_s).toArray()) {
        const auto tool = value.toObject();
        if (tool.value(u"name"_s) != analyze) continue;
        advertised = true;
        CHECK(tool.value(u"annotations"_s).toObject().value(u"readOnlyHint"_s).toBool());
        CHECK(tool.value(u"inputSchema"_s).toObject().value(u"required"_s).toArray().contains(u"asset_id"_s));
    }
    CHECK(advertised);
    const auto original = content(client.call(u"get_project"_s));
    const auto undo = editor->undoSteps(), redo = editor->redoSteps();
    auto *musicPost = client.post(analyze, args(ids[0].toUpper()));
    auto *facePost = client.post(analyze, args(names[1], 1));
    auto *videoPost = client.post(analyze, args(ids[4]));
    CHECK(client.send(u"ping"_s).contains(u"result"_s));
    CHECK(content(client.call(u"get_project"_s)) == original);
    const auto musicResponse = client.read(musicPost, 60000), photoResponse = client.read(facePost, 60000),
        videoResponse = client.read(videoPost, 60000);
    CHECK(!toolError(musicResponse) && !toolError(photoResponse) && !toolError(videoResponse));
    const auto music = content(musicResponse), photo = content(photoResponse), frames = content(videoResponse);
    CHECK(std::abs(music.value(u"bpm"_s).toDouble() - 132) < 1.5);
    CHECK(music.value(u"beat_count"_s).toInt() > 25 && !music.value(u"bar_starts"_s).toArray().isEmpty());
    CHECK(photo.value(u"has_faces"_s).toBool() && photo.value(u"best_moments"_s).toArray().size() == 1);
    CHECK(photo.value(u"best_moments"_s).toArray()[0].toObject().value(u"end"_s).toDouble() == 1);
    CHECK(frames.value(u"duration"_s).toDouble() == 4 && !frames.value(u"best_moments"_s).toArray().isEmpty());
    const auto plain = content(client.call(analyze, args(ids[2])));
    CHECK(!plain.value(u"has_faces"_s).toBool() && plain.value(u"average_brightness"_s).toDouble(-1) == 0);
    CHECK(toolError(client.call(analyze, args(ids[3]))));
    CHECK(toolError(client.call(analyze, args(u"unknown"_s))) && toolError(client.call(analyze)));
    CHECK(toolError(client.call(analyze, args(ids[0], 0))) && toolError(client.call(analyze, args(ids[2], -1))));
    CHECK(toolError(client.call(analyze, {{u"asset_id"_s, ids[0]}, {u"moment_length"_s, u"not a number"_s}})));
    CHECK(content(client.call(u"get_project"_s)) == original && !editor->dirty() &&
        editor->undoSteps() == undo && editor->redoSteps() == redo);
    CHECK(verifyBridge(program, endpoint, names[0], names[1], music, photo));

    // A completed background analysis owns its source/result rather than the
    // active tab. The cache write is a server-side barrier; an unrelated ping
    // (or QNetworkReply::isRunning) cannot establish HTTP dispatch ordering.
    const auto key = mediaAnalysisKey({video, ER_MEDIA_VIDEO, 4});
    const auto record = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation))
        .filePath(u"Analysis/"_s + QString::fromLatin1(key) + u".analysis.json"_s);
    CHECK(!key.isEmpty() && QFile::remove(record));
    auto *snapshot = client.post(analyze, args(ids[4], 1));
    CHECK(waitFor([&] { return QFileInfo::exists(record); }, 60000));
    sessions.newTab();
    CHECK(sessions.active() != editor);
    const auto snapshotResult = client.read(snapshot, 60000);
    CHECK(!toolError(snapshotResult) && content(snapshotResult).value(u"duration"_s).toDouble() == 4);
    sessions.selectTab(0);
    CHECK(sessions.active() == editor && content(client.call(u"get_project"_s)) == original);
    CHECK(client.end());
    qInfo() << "Real media analysis is read-only and consistent across HTTP and stdio.";
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"Editroom MCP analysis regression"_s);
    QCoreApplication::setApplicationName(u"Editroom MCP analysis regression"_s);
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir directory;
    if (app.arguments().size() != 4 || !directory.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    const auto args = app.arguments();
    return verify(args[1], args[2], args[3], directory) ? 0 : 1;
}
