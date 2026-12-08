#include "editor.hpp"
#include "editor_sessions.hpp"
#include "preview.hpp"
#include "qt_mcp_client.hpp"

#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>

namespace {

using namespace McpTest;
using namespace Qt::StringLiterals;

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

const auto Playback = u"playback"_s;
const auto History = u"history"_s;
const auto SetTrack = u"set_track"_s;
const auto SetSequence = u"set_sequence"_s;

QJsonObject action(const QString &value)
{
    return {{u"action"_s, value}};
}

QJsonObject seek(double time)
{
    return {{u"action"_s, u"seek"_s}, {u"time"_s, time}};
}

QString toolText(const QJsonObject &response)
{
    const auto item = result(response).value(u"content"_s).toArray().at(0).toObject();
    return item.value(u"type"_s) == u"text"_s ? item.value(u"text"_s).toString() : QString{};
}

bool replied(const QJsonObject &response, const QString &text)
{
    if (!toolError(response) && toolText(response) == text)
        return true;
    qCritical().noquote() << "Unexpected MCP reply" << response;
    return false;
}

bool verifySchema(const QJsonObject &response)
{
    QHash<QString, QJsonObject> inputs;
    for (const auto &item : result(response).value(u"tools"_s).toArray()) {
        const auto definition = item.toObject();
        inputs.insert(definition.value(u"name"_s).toString(), definition.value(u"inputSchema"_s).toObject());
    }
    const auto playback = inputs.value(Playback).value(u"properties"_s).toObject();
    const auto history = inputs.value(History).value(u"properties"_s).toObject();
    const auto track = inputs.value(SetTrack).value(u"properties"_s).toObject();
    const auto sequence = inputs.value(SetSequence).value(u"properties"_s).toObject();
    CHECK(playback.value(u"action"_s).toObject().value(u"enum"_s).toArray()
          .contains(u"seek"_s) && playback.value(u"time"_s).toObject().value(u"type"_s) == u"number"_s);
    CHECK(history.value(u"action"_s).toObject().value(u"enum"_s).toArray().contains(u"undo"_s));
    CHECK(inputs.value(SetTrack).value(u"required"_s).toArray().contains(u"track"_s) &&
          track.value(u"gain_db"_s).toObject().value(u"type"_s) == u"number"_s);
    CHECK(sequence.value(u"width"_s).toObject().value(u"type"_s) == u"integer"_s &&
          sequence.value(u"hdr"_s).toObject().value(u"type"_s) == u"boolean"_s);
    return true;
}

bool fixture(const QString &ffmpeg, const QTemporaryDir &directory, const QString &mainPath, const QString &otherPath)
{
    Project project(er_project_new());
    project->width = 160;
    project->height = 90;
    project->fps = 30;
    project->settings_locked = TRUE;
    const auto *video = static_cast<const ErTrack *>(project->video_tracks->pdata[0]);
    const auto *audio = static_cast<const ErTrack *>(project->audio_tracks->pdata[0]);
    for (const auto &color : {u"red"_s, u"blue"_s}) {
        const bool first = color == u"red"_s;
        const auto path = directory.filePath(color + u".mp4"_s);
        CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                           u"color=c=%1:s=160x90:r=30:d=3"_s.arg(color),
                           u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=f=440:r=48000:d=3"_s,
                           u"-c:v"_s, u"mpeg4"_s, u"-g"_s, u"90"_s, u"-bf"_s, u"0"_s,
                           u"-c:a"_s, u"aac"_s, path}));
        Asset source(er_media_probe(path.toUtf8().constData(), nullptr));
        CHECK(source && source->has_audio);
        const auto *asset = er_project_add_asset(project.get(), source.get(), nullptr);
        CHECK(asset && er_project_place(project.get(), asset->id, video->id, audio->id, first ? 0 : 3, nullptr));
    }
    CHECK(project->clips->len == 4 && er_project_save(project.get(), mainPath.toUtf8().constData(), nullptr));

    Project alternate(er_project_new());
    alternate->width = 160;
    alternate->height = 90;
    alternate->fps = 30;
    const ErColor green{0, 1, 0, 1};
    CHECK(er_project_add_solid(alternate.get(), 0, 3, &green, nullptr, nullptr));
    return er_project_save(alternate.get(), otherPath.toUtf8().constData(), nullptr);
}

QImage image(const QJsonObject &response)
{
    const auto item = result(response).value(u"content"_s).toArray().at(0).toObject();
    if (toolError(response) || item.value(u"type"_s) != u"image"_s || item.value(u"mimeType"_s) != u"image/png"_s)
        return {};
    return QImage::fromData(QByteArray::fromBase64(item.value(u"data"_s).toString().toLatin1()), "PNG");
}

enum class Color { Red, Green, Blue, Black };

bool hasColor(const QImage &image, Color expected)
{
    if (image.isNull())
        return false;
    const QColor center = image.pixelColor(image.rect().center());
    switch (expected) {
    case Color::Red: return center.red() > 180 && center.green() < 75 && center.blue() < 75;
    case Color::Green: return center.green() > 180 && center.red() < 75 && center.blue() < 75;
    case Color::Blue: return center.blue() > 180 && center.red() < 75 && center.green() < 75;
    case Color::Black: return center.red() < 20 && center.green() < 20 && center.blue() < 20;
    }
    return false;
}

bool previewIs(const EditorController &editor, PreviewProvider &provider, Color color)
{
    return waitFor([&] {
        const auto preview = editor.previewSource();
        return !preview.isEmpty() && !editor.previewIsProxy() &&
               hasColor(provider.requestImage(preview.path().mid(1), nullptr, {}), color);
    });
}

bool verifyTransport(McpClient &client, EditorController &editor, PreviewProvider &provider)
{
    CHECK(replied(client.call(Playback, seek(-5)), u"Playhead at 0.000s, paused."_s));
    CHECK(editor.time() == 0 && !editor.playing() && previewIs(editor, provider, Color::Red));
    CHECK(replied(client.call(Playback, seek(0.5)), u"Playhead at 0.500s, paused."_s));
    CHECK(toolText(client.call(Playback, action(u"play"_s))).endsWith(u", playing."_s));
    CHECK(toolText(client.call(Playback, action(u"play"_s))).endsWith(u", playing."_s));
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0.5; }));
    CHECK(toolText(client.call(Playback, action(u"pause"_s))).endsWith(u", paused."_s));
    CHECK(!editor.playing() && editor.time() > 0.5);
    const double pausedAt = editor.time();
    CHECK(toolText(client.call(Playback, action(u"pause"_s))).endsWith(u", paused."_s) &&
          !editor.playing() && editor.time() == pausedAt);
    CHECK(toolError(client.call(Playback, action(u"seek"_s))) && editor.time() == pausedAt);

    const double beforeCut = 89.0 / 30.0;
    CHECK(replied(client.call(Playback, seek(beforeCut)), u"Playhead at 2.967s, paused."_s));
    CHECK(previewIs(editor, provider, Color::Red) && hasColor(image(client.call(u"get_frame"_s)), Color::Red));
    CHECK(toolText(client.call(Playback, action(u"play"_s))).endsWith(u", playing."_s));
    CHECK(replied(client.call(Playback, seek(3)), u"Playhead at 3.000s, paused."_s));
    CHECK(!editor.playing() && editor.time() == 3 && previewIs(editor, provider, Color::Blue));
    CHECK(hasColor(image(client.call(u"get_frame"_s)), Color::Blue) && !editor.dirty() && !editor.canUndo());
    return true;
}

QVariantMap track(const EditorController &editor, const QString &label)
{
    for (const auto &item : editor.tracks()) {
        const auto row = item.toMap();
        if (row.value(u"label"_s) == label)
            return row;
    }
    return {};
}

bool verifyEdits(McpClient &client, EditorController &editor, PreviewProvider &provider)
{
    auto reply = client.call(History, action(u"undo"_s));
    CHECK(toolError(reply) && toolText(reply) == u"Nothing to undo."_s);

    const auto original = track(editor, u"A1"_s);
    CHECK(!original.isEmpty());
    const QJsonObject patch{{u"track"_s, u"A1"_s}, {u"muted"_s, true}, {u"solo"_s, true},
                            {u"locked"_s, true}, {u"gain_db"_s, -9}};
    reply = client.call(SetTrack, patch);
    const auto applied = content(reply);
    auto expectedTrack = original;
    expectedTrack.insert(u"muted"_s, true);
    expectedTrack.insert(u"solo"_s, true);
    expectedTrack.insert(u"locked"_s, true);
    expectedTrack.insert(u"gainDb"_s, -9.0);
    CHECK(!toolError(reply) && applied.value(u"track"_s) == u"A1"_s &&
          applied.value(u"muted"_s) == true && applied.value(u"solo"_s) == true &&
          applied.value(u"locked"_s) == true && applied.value(u"gain_db"_s) == -9);
    CHECK(track(editor, u"A1"_s) == expectedTrack && editor.canUndo() && editor.dirty());
    CHECK(!toolError(client.call(SetTrack, patch)));
    editor.undo();
    CHECK(track(editor, u"A1"_s) == original && !editor.canUndo() && editor.canRedo() && !editor.dirty());

    CHECK(toolError(client.call(SetTrack, {{u"track"_s, u"A1"_s}, {u"muted"_s, true}, {u"gain_db"_s, u"bad"_s}})));
    CHECK(track(editor, u"A1"_s) == original && !editor.canUndo() && editor.canRedo() && !editor.dirty());
    CHECK(replied(client.call(History, action(u"redo"_s)), u"Done. 4 clips on the timeline."_s));
    CHECK(track(editor, u"A1"_s) == expectedTrack);
    reply = client.call(History, action(u"redo"_s));
    CHECK(toolError(reply) && toolText(reply) == u"Nothing to redo."_s);

    const auto video = track(editor, u"V1"_s);
    const auto videoId = video.value(u"id"_s).toString();
    CHECK(!videoId.isEmpty());
    editor.setTrackFlag(videoId, u"hidden"_s, true);
    CHECK(track(editor, u"V1"_s).value(u"hidden"_s).toBool() && previewIs(editor, provider, Color::Black));
    CHECK(replied(client.call(History, action(u"undo"_s)), u"Done. 4 clips on the timeline."_s));
    CHECK(track(editor, u"V1"_s) == video && track(editor, u"A1"_s) == expectedTrack &&
          previewIs(editor, provider, Color::Blue));

    const QJsonObject sequence{{u"width"_s, 320}, {u"height"_s, 240}, {u"fps"_s, 24.9}, {u"hdr"_s, true}};
    auto expectedSequence = sequence;
    expectedSequence.insert(u"fps"_s, 25);
    reply = client.call(SetSequence, sequence);
    CHECK(!toolError(reply) && content(reply) == expectedSequence && !editor.canRedo());
    CHECK(editor.frameWidth() == 320 && editor.frameHeight() == 240 && editor.fps() == 25 && editor.hdrEnabled());
    CHECK(content(client.call(u"get_project"_s)).value(u"sequence"_s).toObject().value(u"hdr"_s) == true);
    CHECK(content(client.call(SetSequence, sequence)) == expectedSequence);
    CHECK(content(client.call(SetSequence)) == expectedSequence);
    CHECK(replied(client.call(History, action(u"undo"_s)), u"Done. 4 clips on the timeline."_s));
    CHECK(editor.frameWidth() == 160 && editor.frameHeight() == 90 && editor.fps() == 30 && !editor.hdrEnabled());
    CHECK(track(editor, u"A1"_s) == expectedTrack && editor.canRedo());

    auto invalidSequence = sequence;
    invalidSequence.insert(u"width"_s, 321);
    CHECK(toolError(client.call(SetSequence, invalidSequence)) && editor.canRedo());
    CHECK(editor.frameWidth() == 160 && editor.frameHeight() == 90 && editor.fps() == 30 && !editor.hdrEnabled());
    editor.redo();
    CHECK(editor.frameWidth() == 320 && editor.frameHeight() == 240 && editor.fps() == 25 && editor.hdrEnabled());
    CHECK(track(editor, u"A1"_s) == expectedTrack && !editor.canRedo());
    return true;
}

bool verifyBridge(const QString &program, const QUrl &endpoint, EditorController &editor, PreviewProvider &provider)
{
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(endpoint.port())});
    CHECK(bridge.waitForStarted());
    const auto send = [&](QByteArray request) {
        request.append('\n');
        return bridge.write(request) == request.size();
    };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && result(readLine(bridge)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/list"_s)) && verifySchema(readLine(bridge)));
    CHECK(send(rpc(3, u"tools/call"_s, tool(Playback, seek(1.5)))) &&
          replied(readLine(bridge), u"Playhead at 1.500s, paused."_s));
    CHECK(editor.time() == 1.5 && !editor.playing() && previewIs(editor, provider, Color::Green));
    CHECK(send(rpc(4, u"tools/call"_s, tool(SetSequence, {{u"fps"_s, 50}}))) &&
          content(readLine(bridge)).value(u"fps"_s) == 50 && editor.fps() == 50);
    CHECK(send(rpc(5, u"tools/call"_s, tool(History, action(u"undo"_s)))) &&
          replied(readLine(bridge), u"Done. 1 clips on the timeline."_s) && editor.fps() == 30 && !editor.canUndo());
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitStatus() == QProcess::NormalExit && bridge.exitCode() == 0);
    return true;
}

bool verify(const QString &ffmpeg, const QString &program, const QTemporaryDir &directory)
{
    const auto mainPath = directory.filePath(u"原片测试.room"_s);
    const auto otherPath = directory.filePath(u"其他项目.room"_s);
    CHECK(fixture(ffmpeg, directory, mainPath, otherPath));
    EditorSessions sessions(directory.filePath(u"profile"_s), false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(mainPath)));
    auto *editor = sessions.active();
    PreviewProvider provider(sessions.previews());
    editor->startMcp();
    const QUrl endpoint = editor->mcpEndpoint();
    CHECK(editor->mcpEnabled() && endpoint.host() == u"127.0.0.1"_s && endpoint.port() > 0);
    McpClient client(endpoint);
    CHECK(client.initialize() && verifySchema(client.send(u"tools/list"_s)));
    CHECK(verifyTransport(client, *editor, provider) && verifyEdits(client, *editor, provider));

    const double inactiveTime = editor->time();
    CHECK(sessions.openFile(QUrl::fromLocalFile(otherPath)));
    auto *other = sessions.active();
    CHECK(other != editor && sessions.tabs().size() == 2 && other->mcpEnabled());
    const auto emptyHistory = client.call(History, action(u"undo"_s));
    CHECK(toolError(emptyHistory) && toolText(emptyHistory) == u"Nothing to undo."_s && !other->dirty());
    CHECK(verifyBridge(program, endpoint, *other, provider));
    CHECK(editor->time() == inactiveTime && editor->fps() == 25 && editor->hdrEnabled() && editor->canUndo());

    sessions.selectTab(0);
    CHECK(sessions.active() == editor && other->time() == 1.5 && !other->playing() && other->canRedo());
    CHECK(replied(client.call(Playback, seek(0.5)), u"Playhead at 0.520s, paused."_s));
    CHECK(other->time() == 1.5 && other->fps() == 30 && other->canRedo());
    CHECK(client.end());
    qInfo() << "MCP HTTP and stdio timeline transport, original cut frames, track transaction and tab history verified.";
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"Editroom MCP timeline regression"_s);
    QCoreApplication::setApplicationName(u"Editroom MCP timeline regression"_s);
    QTemporaryDir directory;
    if (argc != 3 || !directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    const auto arguments = app.arguments();
    return verify(arguments.at(1), arguments.at(2), directory) ? 0 : 1;
}
