#include "editor.hpp"
#include "editor_sessions.hpp"
#include "project.h"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>

namespace {

using namespace McpTest;
using namespace Qt::StringLiterals;

/* One-shot loopback file server for the download_media tool. */
class FileServer : public QTcpServer
{
public:
    explicit FileServer(const QByteArray &body) : body(body)
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
                requests += socket->readAll();
                if (!requests.contains("\r\n\r\n") || replied)
                    return;
                replied = true;
                const QByteArray reply = "HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: "
                    + QByteArray::number(this->body.size()) + "\r\nConnection: close\r\n\r\n" + this->body;
                socket->write(reply);
                socket->disconnectFromHost();
            });
        });
        listen(QHostAddress::LocalHost);
    }
    int port() const { return serverPort(); }
    QByteArray requests;
    QByteArray body;

private:
    bool replied = false;
};

/* Serves a web page instead of the file, for the mime check. */
class PageServer : public QTcpServer
{
public:
    PageServer()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket] {
                if (!socket->peek(4096).contains("\r\n\r\n"))
                    return;
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 5"
                              "\r\nConnection: close\r\n\r\nhello");
                socket->disconnectFromHost();
            });
        });
        listen(QHostAddress::LocalHost);
    }
    int port() const { return serverPort(); }
};

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

const auto DeleteClips = u"delete_clips"_s;
const auto DuplicateClip = u"duplicate_clip"_s;
const auto DetachAudio = u"detach_audio"_s;
const auto ReverseClip = u"reverse_clip"_s;
const auto FreezeFrame = u"freeze_frame"_s;
const auto SetAudio = u"set_audio"_s;
const auto SetTransition = u"set_transition"_s;
const auto AddTitle = u"add_title"_s;
const auto AddSolid = u"add_solid"_s;
const auto SetTitleStyle = u"set_title_style"_s;
const auto SetSolidColor = u"set_solid_color"_s;
const auto DeleteMarkers = u"delete_markers"_s;
const auto SetGrade = u"set_grade"_s;
const auto SetSpeedRamp = u"set_speed_ramp"_s;
const auto SetTransform = u"set_transform"_s;
const auto SetNote = u"note_media"_s;
const auto ListMedia = u"list_media"_s;
const auto DownloadMedia = u"download_media"_s;
const auto AddClip = u"add_clip"_s;
const auto ImportMedia = u"import_media"_s;
const auto SaveProject = u"save_project"_s;
const auto GetProject = u"get_project"_s;

QString toolText(const QJsonObject &response)
{
    const auto item = result(response).value(u"content"_s).toArray().at(0).toObject();
    return item.value(u"type"_s) == u"text"_s ? item.value(u"text"_s).toString() : QString{};
}

QJsonArray clips(const QJsonObject &response)
{
    const QJsonObject content = result(response);
    const auto structured = content.value(u"structuredContent"_s);
    if (structured.isArray())
        return structured.toArray();
    const auto items = content.value(u"content"_s).toArray();
    if (items.isEmpty())
        return {};
    return QJsonDocument::fromJson(items.first().toObject().value(u"text"_s).toString().toUtf8()).array();
}

QJsonArray projectClips(McpClient &client)
{
    const auto value = content(client.call(GetProject)).value(u"clips"_s);
    return value.toArray();
}

QJsonValue valueOfType(const QJsonObject &field)
{
    const auto type = field.value(u"type"_s).toString();
    if (type == u"string"_s)
        return u"fixture"_s;
    if (type == u"boolean"_s)
        return false;
    if (type == u"number"_s || type == u"integer"_s)
        return 0;
    if (type == u"array"_s)
        return QJsonArray{};
    return QJsonObject{};
}

bool verifyTransportContracts(McpClient &client, QProcess &bridge, EditorController &editor)
{
    int next = 100;
    const auto stdio = [&](const QString &method, const QJsonObject &params = {}) {
        const auto data = rpc(next++, method, params) + '\n';
        if (bridge.write(data) != data.size())
            return QJsonObject{};
        return readLine(bridge);
    };
    const auto listed = result(client.send(u"tools/list"_s));
    CHECK(listed == result(stdio(u"tools/list"_s)));
    const auto tools = listed.value(u"tools"_s).toArray();
    CHECK(tools.size() == 45);
    const auto before = content(client.call(GetProject));
    const auto undo = editor.undoSteps(), redo = editor.redoSteps();
    const auto rejects = [&](const QJsonObject &params) {
        const auto http = client.send(u"tools/call"_s, params);
        const auto viaStdio = stdio(u"tools/call"_s, params);
        if (toolError(http) && result(http) == result(viaStdio) &&
            toolText(http) == u"Tool arguments do not match its input schema."_s)
            return true;
        qCritical().noquote() << params << http << viaStdio;
        return false;
    };
    int fields = 0;
    for (const auto &tool : tools) {
        const auto definition = tool.toObject();
        const auto name = definition.value(u"name"_s).toString();
        const auto schema = definition.value(u"inputSchema"_s).toObject();
        const auto properties = schema.value(u"properties"_s).toObject();
        const auto required = schema.value(u"required"_s).toArray();
        CHECK(rejects({{u"name"_s, name}, {u"arguments"_s, QJsonArray{}}}));
        if (!required.isEmpty())
            CHECK(rejects(McpTest::tool(name)));
        QJsonObject placeholders;
        for (const auto &key : required)
            placeholders.insert(key.toString(), valueOfType(properties.value(key.toString()).toObject()));
        for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
            auto arguments = placeholders;
            arguments.insert(it.key(), QJsonValue(QJsonValue::Null));
            CHECK(rejects(McpTest::tool(name, arguments)));
            const auto field = it.value().toObject();
            if (field.value(u"type"_s) == u"array"_s) {
                const auto item = field.value(u"items"_s).toObject();
                arguments.insert(it.key(), QJsonArray{valueOfType(item), QJsonValue(QJsonValue::Null)});
                CHECK(rejects(McpTest::tool(name, arguments)));
            }
            ++fields;
        }
    }
    CHECK(content(client.call(GetProject)) == before && content(stdio(u"tools/call"_s, McpTest::tool(GetProject))) == before);
    CHECK(result(client.call(ListMedia)) == result(stdio(u"tools/call"_s, McpTest::tool(ListMedia))));
    CHECK(editor.undoSteps() == undo && editor.redoSteps() == redo);
    qInfo() << "MCP HTTP/stdio schemas match and rejected bad values in" << fields << "fields across" << tools.size() << "tools";
    return true;
}

// list_media answers with a JSON array in the text item, not structuredContent.
QJsonArray libraryList(McpClient &client)
{
    const auto response = client.call(ListMedia);
    const auto item = result(response).value(u"content"_s).toArray().at(0).toObject();
    if (toolError(response) || item.value(u"type"_s) != u"text"_s)
        return {};
    return QJsonDocument::fromJson(item.value(u"text"_s).toString().toUtf8()).array();
}

QJsonObject clipAt(const QJsonArray &clips, const QString &track, double start)
{
    for (const auto &item : clips) {
        const auto clip = item.toObject();
        if (clip.value(u"track"_s).toString() == track && clip.value(u"start"_s).toDouble() == start)
            return clip;
    }
    return {};
}

QString clipId(const QJsonArray &clips, const QString &track, double start)
{
    return clipAt(clips, track, start).value(u"id"_s).toString();
}

const ErClip *savedClip(const ErProject *project, const QString &id)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
        if (id == clip->id)
            return clip;
    }
    return nullptr;
}

struct Media {
    QString red, blue, photo, lut, badLut, tone;
};

bool makeMedia(const QString &ffmpeg, const QTemporaryDir &directory, Media &media)
{
    auto generate = [&](const QString &path, const QString &color) {
        return run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                            u"color=c=%1:s=160x90:r=30:d=3"_s.arg(color),
                            u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=f=440:r=48000:d=3"_s,
                            u"-c:v"_s, u"mpeg4"_s, u"-g"_s, u"90"_s, u"-bf"_s, u"0"_s,
                            u"-c:a"_s, u"aac"_s, path});
    };
    media.red = directory.filePath(u"red.mp4"_s);
    media.blue = directory.filePath(u"blue.mp4"_s);
    media.photo = directory.filePath(u"photo.png"_s);
    media.tone = directory.filePath(u"tone.wav"_s);
    media.lut = directory.filePath(u"查色表.cube"_s);
    media.badLut = directory.filePath(u"坏表.cube"_s);
    QString cube = u"LUT_3D_SIZE 3\n"_s;
    for (int b = 0; b < 3; b++)
        for (int g = 0; g < 3; g++)
            for (int r = 0; r < 3; r++)
                cube += u"%1 %2 %3\n"_s.arg(r / 2.0, 0, 'f', 4).arg(g / 2.0, 0, 'f', 4).arg(b / 2.0, 0, 'f', 4);
    QFile good(media.lut);
    const bool wroteGood = good.open(QIODevice::WriteOnly | QIODevice::Text)
        && good.write(cube.toUtf8()) == cube.toUtf8().size();
    good.close();
    QFile bad(media.badLut);
    const bool wroteBad = bad.open(QIODevice::WriteOnly | QIODevice::Text)
        && bad.write(cube.toUtf8().left(40)) > 0;
    bad.close();
    return generate(media.red, u"red"_s) && generate(media.blue, u"blue"_s)
        && run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                        u"color=c=yellow:s=160x90:r=30:d=1"_s, u"-frames:v"_s, u"1"_s, media.photo})
        && run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                        u"sine=f=520:r=48000:d=2"_s, u"-c:a"_s, u"pcm_s16le"_s, media.tone})
        && wroteGood && wroteBad;
}

bool replied(const QJsonObject &response, const QString &text)
{
    if (!toolError(response) && toolText(response) == text)
        return true;
    qCritical().noquote() << "Unexpected MCP reply" << response;
    return false;
}

bool verifyTransitions(McpClient &client, const QString &projectPath, const QString &blueId)
{
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    GError *failure = nullptr;
    Project saved(er_project_load(projectPath.toUtf8().constData(), &failure));
    g_clear_error(&failure);
    CHECK(saved);
    const ErClip *clip = savedClip(saved.get(), blueId);
    CHECK(clip && clip->transition_in == ER_TRANSITION_DISSOLVE
          && clip->transition_duration == 0.5);
    CHECK(!toolError(client.call(SetTransition, {{u"clip_id"_s, blueId}, {u"kind"_s, u"none"_s}})));
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    Project cleared(er_project_load(projectPath.toUtf8().constData(), nullptr));
    const ErClip *reset = cleared ? savedClip(cleared.get(), blueId) : nullptr;
    CHECK(reset && reset->transition_in == ER_TRANSITION_NONE);
    return true;
}


bool verify(const QString &ffmpeg, const QString &program, const QTemporaryDir &directory)
{
    Media media;
    CHECK(makeMedia(ffmpeg, directory, media));
    const auto mainPath = directory.filePath(u"剪辑测试.room"_s);
    Project empty(er_project_new());
    CHECK(er_project_save(empty.get(), mainPath.toUtf8().constData(), nullptr));

    EditorSessions sessions(directory.filePath(u"profile"_s), false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(mainPath)));
    auto *editor = sessions.active();
    editor->startMcp();
    const QUrl endpoint = editor->mcpEndpoint();
    CHECK(editor->mcpEnabled());
    McpClient client(endpoint);
    CHECK(client.initialize());

    auto imported = client.call(ImportMedia, {{u"paths"_s, QJsonArray{media.red, media.blue, media.photo}}});
    const auto assets = content(imported).value(u"imported"_s).toArray();
    CHECK(!toolError(imported) && assets.size() == 3);
    const auto redAsset = assets.at(0).toObject().value(u"id"_s).toString();
    auto added = content(client.call(AddClip, {{u"asset_id"_s, assets.at(0).toObject().value(u"id"_s).toString()}})).value(u"added"_s).toArray();
    CHECK(added.size() == 2);
    added = content(client.call(AddClip, {{u"asset_id"_s, assets.at(1).toObject().value(u"id"_s).toString()}})).value(u"added"_s).toArray();
    CHECK(added.size() == 2);
    added = content(client.call(AddClip, {{u"asset_id"_s, assets.at(2).toObject().value(u"id"_s).toString()}})).value(u"added"_s).toArray();
    CHECK(added.size() == 1);
    const auto layout = projectClips(client);
    CHECK(layout.size() == 5);
    const auto redVideo = clipId(layout, u"V1"_s, 0);
    const auto redAudio = clipId(layout, u"A1"_s, 0);
    const auto blueVideo = clipId(layout, u"V1"_s, 3);
    const auto photoClip = clipId(layout, u"V1"_s, 6);
    CHECK(!redVideo.isEmpty() && !redAudio.isEmpty() && !blueVideo.isEmpty() && !photoClip.isEmpty());
    CHECK(clipAt(layout, u"V1"_s, 0).value(u"linked_to"_s).toString() == redAudio);

    CHECK(!toolError(client.call(u"add_track"_s, {{u"kind"_s, u"video"_s}})));
    const auto extra = content(client.call(AddClip, {{u"asset_id"_s, assets.at(2).toObject().value(u"id"_s)},
                                                      {u"track"_s, u"V2"_s}})).value(u"added"_s).toArray();
    CHECK(extra.size() == 1);
    const auto lockedPhoto = extra.first().toObject().value(u"id"_s).toString();
    CHECK(!toolError(client.call(u"set_track"_s, {{u"track"_s, u"V2"_s}, {u"locked"_s, true}})));
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    const auto beforeGrade = editor->undoSteps();
    const auto lockedBatch = client.call(SetGrade, {{u"clip_ids"_s, QJsonArray{redVideo, lockedPhoto}},
                                                    {u"exposure"_s, 1.0}});
    CHECK(toolError(lockedBatch) && editor->undoSteps() == beforeGrade && !editor->dirty());
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    const Project unchanged(er_project_load(mainPath.toUtf8().constData(), nullptr));
    CHECK(unchanged && savedClip(unchanged.get(), redVideo) && !savedClip(unchanged.get(), redVideo)->grade);
    for (int i = 0; i < 3; ++i)
        editor->undo();
    CHECK(projectClips(client) == layout);

    const auto noRange = client.call(u"set_in_out"_s);
    CHECK(toolError(noRange) && toolText(noRange) == u"Give in and/or out, or clear: true."_s);
    const auto inverted = client.call(u"set_in_out"_s, {{u"in"_s, 2.02}, {u"out"_s, 2.03}});
    CHECK(toolError(inverted) && toolText(inverted) == u"out has to be after in."_s);
    CHECK(content(client.call(GetProject)).value(u"in_out"_s).isNull());

    // Transitions: adjacent cut takes dissolve and none, wrong spot and kind refuse.
    auto transition = client.call(SetTransition, {{u"clip_id"_s, blueVideo}, {u"kind"_s, u"dissolve"_s}});
    CHECK(!toolError(transition) && clips(transition).size() == 1
          && clips(transition).at(0).toObject().value(u"id"_s).toString() == blueVideo);
    CHECK(clips(transition).first().toObject().value(u"transition_in"_s).toObject().value(u"duration"_s) == 0.5);
    CHECK(editor->canUndo() && editor->dirty());
    CHECK(verifyTransitions(client, mainPath, blueVideo));
    CHECK(toolError(client.call(SetTransition, {{u"clip_id"_s, redVideo}, {u"kind"_s, u"dissolve"_s}})));
    auto badKind = client.call(SetTransition, {{u"clip_id"_s, blueVideo}, {u"kind"_s, u"starWipe"_s}});
    CHECK(toolError(badKind) && toolText(badKind) == u"kind is dissolve, dipToBlack, wipe or none."_s);
    CHECK(projectClips(client).size() == 5);

    // Delete: linked groups go together, ripple closes the gap, undo restores.
    auto deleted = client.call(DeleteClips, {{u"clip_ids"_s, QJsonArray{blueVideo}}});
    CHECK(!toolError(deleted) && content(deleted).value(u"deleted"_s) == 2);
    CHECK(projectClips(client).size() == 3 && editor->canRedo() == false);
    editor->undo();
    CHECK(projectClips(client).size() == 5 && editor->canRedo());
    editor->redo();
    CHECK(projectClips(client).size() == 3);
    auto missingDelete = client.call(DeleteClips, {{u"clip_ids"_s, QJsonArray{u"不存在的片段"_s}}});
    CHECK(toolError(missingDelete) && toolText(missingDelete).contains(u"No clip with id"_s));
    CHECK(toolError(client.call(DeleteClips, {{u"clip_ids"_s, QJsonArray{}}})));
    auto rippled = client.call(DeleteClips, {{u"clip_ids"_s, QJsonArray{redVideo}}, {u"ripple"_s, true}});
    CHECK(!toolError(rippled) && content(rippled).value(u"deleted"_s) == 2);
    // The transition's make_room kept 0.5s of blue, so the photo starts at 5.5 and ripples to 2.5.
    const auto afterRipple = projectClips(client);
    CHECK(afterRipple.size() == 1 && clipAt(afterRipple, u"V1"_s, 2.5).value(u"id"_s).toString() == photoClip);
    editor->undo();
    CHECK(projectClips(client).size() == 3 && clipAt(projectClips(client), u"V1"_s, 5.5).value(u"id"_s).toString() == photoClip);

    // Duplicate: linked copies land at the default end or an explicit spot.
    auto duplicated = client.call(DuplicateClip, {{u"clip_id"_s, redVideo}});
    auto copies = clips(duplicated);
    CHECK(!toolError(duplicated) && copies.size() == 2
          && copies.at(0).toObject().value(u"track"_s).toString() == u"V1"_s
          && copies.at(0).toObject().value(u"start"_s).toDouble() == 3
          && copies.at(1).toObject().value(u"track"_s).toString() == u"A1"_s);
    CHECK(projectClips(client).size() == 5);
    CHECK(clips(client.call(DuplicateClip, {{u"clip_id"_s, redVideo}, {u"start"_s, 12}})).size() == 2);
    CHECK(projectClips(client).size() == 7);
    CHECK(clips(client.call(DuplicateClip, {{u"clip_id"_s, photoClip}, {u"start"_s, 20}})).size() == 1);
    CHECK(projectClips(client).size() == 8);
    CHECK(toolError(client.call(DuplicateClip, {{u"clip_id"_s, u"不存在的片段"_s}})));

    // Detach: the linked pair edits independently afterwards.
    auto detached = client.call(DetachAudio, {{u"clip_id"_s, redVideo}});
    CHECK(!toolError(detached) && clips(detached).size() == 2);
    const auto unlinked = projectClips(client);
    CHECK(clipAt(unlinked, u"V1"_s, 0).value(u"linked_to"_s).isUndefined()
          && clipAt(unlinked, u"A1"_s, 0).value(u"linked_to"_s).isUndefined());
    auto nothingLinked = client.call(DetachAudio, {{u"clip_id"_s, redVideo}});
    CHECK(toolError(nothingLinked) && toolText(nothingLinked) == u"That clip isn't linked to anything."_s);
    editor->undo();
    CHECK(clipAt(projectClips(client), u"V1"_s, 0).value(u"linked_to"_s).toString() == redAudio);

    // Reverse: toggles the linked group; photos refuse.
    auto reversed = client.call(ReverseClip, {{u"clip_id"_s, redVideo}});
    CHECK(!toolError(reversed) && clips(reversed).size() == 2
          && clips(reversed).at(0).toObject().value(u"reversed"_s) == true);
    auto forwards = client.call(ReverseClip, {{u"clip_id"_s, redVideo}});
    CHECK(!toolError(forwards) && clips(forwards).at(0).toObject().value(u"reversed"_s).isUndefined());
    auto photoReverse = client.call(ReverseClip, {{u"clip_id"_s, photoClip}});
    CHECK(toolError(photoReverse) && toolText(photoReverse) == u"Only video and sound from a file can be reversed."_s);

    // Freeze: splits the group, moves the rest along, and answers errors like Swift.
    auto frozen = client.call(FreezeFrame, {{u"clip_id"_s, redVideo}});
    auto freezeClips = clips(frozen);
    CHECK(!toolError(frozen) && freezeClips.size() == 1
          && freezeClips.at(0).toObject().value(u"freeze_frame"_s) == true
          && freezeClips.at(0).toObject().value(u"start"_s).toDouble() == 1.5
          && freezeClips.at(0).toObject().value(u"duration"_s).toDouble() == 2);
    CHECK(projectClips(client).size() == 11);
    auto badAt = client.call(FreezeFrame, {{u"clip_id"_s, redVideo}, {u"at"_s, 0}});
    CHECK(toolError(badAt) && toolText(badAt).startsWith(u"at has to be inside the clip (0"_s));
    auto audioFreeze = client.call(FreezeFrame, {{u"clip_id"_s, redAudio}});
    CHECK(toolError(audioFreeze) && toolText(audioFreeze) == u"Freeze frames are made from a video clip."_s);

    // Audio: gain clamps to -60…12 and fades clamp to the clip length.
    auto audio = client.call(SetAudio, {{u"clip_id"_s, redAudio}, {u"gain_db"_s, -6}, {u"fade_in"_s, 0.5}});
    CHECK(!toolError(audio) && clips(audio).size() == 1
          && clips(audio).at(0).toObject().value(u"gain_db"_s).toDouble() == -6
          && clips(audio).at(0).toObject().value(u"fade_in"_s).toDouble() == 0.5);
    auto clamped = client.call(SetAudio, {{u"clip_id"_s, redAudio}, {u"gain_db"_s, 100}});
    CHECK(!toolError(clamped) && clips(clamped).at(0).toObject().value(u"gain_db"_s).toDouble() == 12);
    auto noAudio = client.call(SetAudio, {{u"clip_id"_s, redAudio}});
    CHECK(toolError(noAudio) && toolText(noAudio) == u"Give gain_db, fade_in or fade_out."_s);
    editor->undo();
    CHECK(clipAt(projectClips(client), u"A1"_s, 0).value(u"gain_db"_s).toDouble() == -6);

    // Titles and solids pick free lanes; their styles round-trip through save.
    auto title = client.call(AddTitle, {{u"text"_s, u"你好 标题"_s}});
    auto titleAdded = content(title).value(u"added"_s).toObject();
    CHECK(!toolError(title) && titleAdded.value(u"track"_s).toString() == u"V2"_s
          && titleAdded.value(u"start"_s).toDouble() == 0 && titleAdded.value(u"end"_s).toDouble() == 3);
    const auto titleId = titleAdded.value(u"id"_s).toString();
    auto styled = client.call(SetTitleStyle, {{u"clip_id"_s, titleId}, {u"text"_s, u"改词"_s},
                                              {u"size"_s, 96}, {u"color"_s, u"#FF4A1C"_s}});
    CHECK(!toolError(styled) && clips(styled).size() == 1
          && clips(styled).at(0).toObject().value(u"text"_s).toString() == u"改词"_s);
    CHECK(clips(styled).first().toObject().value(u"style"_s).toObject().value(u"color"_s) == u"#FF4A1C"_s);
    CHECK(toolError(client.call(AddTitle, {{u"text"_s, u"   "_s}})));
    CHECK(toolError(client.call(SetTitleStyle, {{u"clip_id"_s, redVideo}, {u"size"_s, 40}})));

    auto solid = client.call(AddSolid, {{u"color"_s, u"#1A1A1A"_s}, {u"start"_s, 0}, {u"duration"_s, 2}});
    auto solidClips = clips(solid);
    CHECK(!toolError(solid) && solidClips.size() == 1
          && solidClips.at(0).toObject().value(u"track"_s).toString() == u"V3"_s
          && solidClips.at(0).toObject().value(u"start"_s).toDouble() == 0
          && solidClips.at(0).toObject().value(u"duration"_s).toDouble() == 2);
    CHECK(solidClips.first().toObject().value(u"color"_s) == u"#1A1A1A"_s);
    const auto solidId = solidClips.at(0).toObject().value(u"id"_s).toString();
    CHECK(!toolError(client.call(SetSolidColor, {{u"clip_id"_s, solidId}, {u"color"_s, u"#204080"_s}})));
    CHECK(toolError(client.call(SetSolidColor, {{u"clip_id"_s, redVideo}, {u"color"_s, u"#204080"_s}})));
    auto badColor = client.call(SetSolidColor, {{u"clip_id"_s, solidId}, {u"color"_s, u"zzz"_s}});
    CHECK(toolError(badColor) && toolText(badColor) == u"Colors are hex, like #FF4A1C."_s);
    auto noColor = client.call(AddSolid);
    CHECK(!toolError(noColor) && clips(noColor).size() == 1);

    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    GError *styleFailure = nullptr;
    Project styledProject(er_project_load(mainPath.toUtf8().constData(), &styleFailure));
    g_clear_error(&styleFailure);
    CHECK(styledProject);
    const ErClip *savedTitle = savedClip(styledProject.get(), titleId);
    CHECK(savedTitle && savedTitle->kind == ER_CLIP_TEXT
          && g_strcmp0(savedTitle->text.string, "改词") == 0 && savedTitle->text.size == 96
          && qRound(savedTitle->text.color.r * 255) == 255 && qRound(savedTitle->text.color.g * 255) == 74
          && qRound(savedTitle->text.color.b * 255) == 28);
    const ErClip *savedSolid = savedClip(styledProject.get(), solidId);
    CHECK(savedSolid && savedSolid->kind == ER_CLIP_SOLID
          && qRound(savedSolid->color.r * 255) == 32 && qRound(savedSolid->color.g * 255) == 64
          && qRound(savedSolid->color.b * 255) == 128);

    // Markers: individual ids, all at once, or a refusal without either.
    auto marker = content(client.call(u"set_marker"_s, {{u"time"_s, 2.5}, {u"name"_s, u"检查点"_s}}));
    const auto markerId = marker.value(u"id"_s).toString();
    CHECK(!markerId.isEmpty());
    const int markerHistory = editor->undoSteps();
    CHECK(toolError(client.call(DeleteMarkers, {{u"marker_ids"_s, QJsonArray{markerId, 7}}})));
    CHECK(editor->undoSteps() == markerHistory && content(client.call(GetProject)).value(u"markers"_s).toArray().size() == 1);
    auto noneGiven = client.call(DeleteMarkers);
    CHECK(toolError(noneGiven) && toolText(noneGiven) == u"Give marker_ids, or all: true."_s);
    auto oneGone = client.call(DeleteMarkers, {{u"marker_ids"_s, QJsonArray{markerId}}});
    CHECK(!toolError(oneGone) && content(oneGone).value(u"markers_left"_s) == 0);
    CHECK(!toolError(client.call(u"set_marker"_s, {{u"time"_s, 1}})));
    CHECK(!toolError(client.call(u"set_marker"_s, {{u"time"_s, 2}})));
    auto allGone = client.call(DeleteMarkers, {{u"all"_s, true}});
    CHECK(!toolError(allGone) && content(allGone).value(u"markers_left"_s) == 0);
    CHECK(toolError(client.call(DeleteMarkers, {{u"all"_s, true}})));

    // Looks: the built-in list, applying one, a .cube by path, and clearing back to neutral.
    auto looks = client.call(u"list_looks"_s);
    auto lookNames = clips(looks);
    CHECK(!toolError(looks) && lookNames.size() == 9 && lookNames.contains(u"Warm film"_s));
    auto graded = client.call(SetGrade, {{u"clip_id"_s, redVideo}, {u"exposure"_s, 0.5}, {u"saturation"_s, 20}});
    if (toolError(graded))
        qCritical().noquote() << "grade reply" << result(graded);
    CHECK(!toolError(graded) && clips(graded).size() == 1);
    CHECK(clips(graded).first().toObject().value(u"grade"_s).toObject().value(u"exposure"_s) == 0.5);
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    GError *gradeFailure = nullptr;
    Project gradedProject(er_project_load(mainPath.toUtf8().constData(), &gradeFailure));
    g_clear_error(&gradeFailure);
    CHECK(gradedProject);
    const ErClip *gradedClip = savedClip(gradedProject.get(), redVideo);
    CHECK(gradedClip && gradedClip->grade && gradedClip->grade->exposure == 0.5
          && gradedClip->grade->saturation == 20 && gradedClip->grade->look == nullptr);
    const auto builtIn = client.call(SetGrade, {{u"clip_id"_s, redVideo}, {u"look"_s, u"Warm film"_s}});
    CHECK(!toolError(builtIn) && clips(builtIn).first().toObject().value(u"grade"_s).toObject().value(u"look"_s) == u"Warm film"_s);
    const auto fromFile = client.call(SetGrade, {{u"clip_id"_s, redVideo}, {u"look"_s, media.lut}});
    CHECK(!toolError(fromFile) && clips(fromFile).first().toObject().value(u"grade"_s).toObject().value(u"look_file"_s) == media.lut);
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    const Project looked(er_project_load(mainPath.toUtf8().constData(), nullptr));
    const ErClip *withLook = looked ? savedClip(looked.get(), redVideo) : nullptr;
    CHECK(withLook && withLook->grade && QString::fromUtf8(withLook->grade->look) == media.lut);
    auto badCube = client.call(SetGrade, {{u"clip_id"_s, redVideo}, {u"look"_s, media.badLut}});
    CHECK(toolError(badCube) && toolText(badCube).contains(u"isn't a 3D .cube LUT"_s));
    auto unknownLook = client.call(SetGrade, {{u"clip_id"_s, redVideo}, {u"look"_s, u"不存在风格"_s}});
    CHECK(toolError(unknownLook) && toolText(unknownLook).contains(u"list_looks has the built-in ones"_s));
    auto audioGrade = client.call(SetGrade, {{u"clip_id"_s, redAudio}, {u"exposure"_s, 0.5}});
    CHECK(toolError(audioGrade) && toolText(audioGrade).endsWith(u"is sound; it has no color."_s));
    auto noGrade = client.call(SetGrade, {{u"clip_id"_s, redVideo}});
    CHECK(toolError(noGrade) && toolText(noGrade) == u"Nothing to change: give clip_ids and at least one setting."_s);
    const auto noSelector = client.call(SetGrade, {{u"exposure"_s, 0.5}});
    CHECK(toolError(noSelector) && toolText(noSelector) == toolText(noGrade));
    CHECK(!toolError(client.call(SetGrade, {{u"clip_ids"_s, QJsonArray{redVideo}},
                                            {u"look"_s, u"none"_s}, {u"exposure"_s, 0}, {u"saturation"_s, 0}})));
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    Project clearedGrade(er_project_load(mainPath.toUtf8().constData(), nullptr));
    const ErClip *resetClip = clearedGrade ? savedClip(clearedGrade.get(), redVideo) : nullptr;
    CHECK(resetClip && resetClip->grade == nullptr);

    // Speed ramp: eases into 4x from the middle and ramps into the cut.
    auto ramp = client.call(SetSpeedRamp, {{u"clip_id"_s, redVideo}, {u"speed"_s, 4}, {u"from"_s, 0.75}});
    auto rampClips = clips(ramp);
    CHECK(!toolError(ramp) && rampClips.size() == 2
          && rampClips.at(0).toObject().value(u"speed"_s).toDouble() == 4
          && rampClips.at(1).toObject().value(u"speed"_s).toDouble() == 4);
    CHECK(rampClips.first().toObject().value(u"speed_ramp"_s).toObject().value(u"end_speed"_s) == 4);
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    Project ramped(er_project_load(mainPath.toUtf8().constData(), nullptr));
    const ErClip *rampedClip = ramped ? savedClip(ramped.get(), redVideo) : nullptr;
    // With `to` left out the fast run reaches the source's end, so the exit speed is the middle speed.
    CHECK(rampedClip && rampedClip->has_ramp && rampedClip->speed == 4
          && rampedClip->ramp.start_speed == 1 && rampedClip->ramp.end_speed == 4);
    auto rampOff = client.call(SetSpeedRamp, {{u"clip_id"_s, redVideo}, {u"remove"_s, true}});
    CHECK(!toolError(rampOff) && clips(rampOff).size() == 2);
    CHECK(toolError(client.call(SetSpeedRamp, {{u"clip_id"_s, redVideo}})));
    auto noRampSpeed = client.call(SetSpeedRamp, {{u"clip_id"_s, redVideo}, {u"from"_s, 0.5}});
    CHECK(toolError(noRampSpeed) && toolText(noRampSpeed) == u"speed is needed (or remove: true)."_s);
    CHECK(toolError(client.call(SetSpeedRamp, {{u"clip_id"_s, redVideo}, {u"speed"_s, 2}})));
    auto photoRamp = client.call(SetSpeedRamp, {{u"clip_id"_s, photoClip}, {u"speed"_s, 2}, {u"from"_s, 0.5}});
    CHECK(toolError(photoRamp) && toolText(photoRamp) == u"Only video and sound clips have a speed."_s);

    // Transform: focus framing, a timed zoom, axis moves, and reset; sounds and titles refuse.
    auto framed = client.call(SetTransform, {{u"clip_id"_s, redVideo}, {u"scale"_s, 2}, {u"focus_x"_s, 0.25}});
    CHECK(!toolError(framed) && clips(framed).size() == 1);
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    GError *frameFailure = nullptr;
    Project framedProject(er_project_load(mainPath.toUtf8().constData(), &frameFailure));
    g_clear_error(&frameFailure);
    CHECK(framedProject);
    const ErClip *framedClip = savedClip(framedProject.get(), redVideo);
    CHECK(framedClip && framedClip->has_transform && framedClip->transform.scale == 2
          && framedClip->transform.x == 0.5);
    auto zoomed = client.call(SetTransform, {{u"clip_id"_s, redVideo}, {u"zoom"_s, u"in"_s},
                                             {u"zoom_seconds"_s, 0.2}});
    CHECK(!toolError(zoomed));
    const auto zoom = clips(zoomed).first().toObject().value(u"transform"_s).toObject().value(u"zoom"_s).toObject();
    const QJsonArray expectedZoom{0, 0.2};
    CHECK(zoom.value(u"mode"_s) == u"in"_s && zoom.value(u"in"_s).toArray() == expectedZoom);
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    Project zoomProject(er_project_load(mainPath.toUtf8().constData(), nullptr));
    const ErClip *zoomClip = zoomProject ? savedClip(zoomProject.get(), redVideo) : nullptr;
    CHECK(zoomClip && zoomClip->transform.zoom.mode == ER_MOTION_IN
          && zoomClip->transform.zoom.p2 == 0.2 && zoomClip->transform.zoom.from == 1);
    auto reset = client.call(SetTransform, {{u"clip_id"_s, redVideo}, {u"reset"_s, true}});
    CHECK(!toolError(reset));
    CHECK(replied(client.call(SaveProject), u"Saved."_s));
    Project resetProject(er_project_load(mainPath.toUtf8().constData(), nullptr));
    const ErClip *undecorated = resetProject ? savedClip(resetProject.get(), redVideo) : nullptr;
    CHECK(undecorated && undecorated->has_transform == FALSE);
    auto badZoom = client.call(SetTransform, {{u"clip_id"_s, redVideo}, {u"zoom"_s, u"sideways"_s}});
    CHECK(toolError(badZoom) && toolText(badZoom) == u"zoom is in, in_out, out or off."_s);
    auto soundMove = client.call(SetTransform, {{u"clip_id"_s, redAudio}, {u"scale"_s, 2}});
    CHECK(toolError(soundMove) && toolText(soundMove) == u"Sound has no picture to move."_s);
    auto titleMove = client.call(SetTransform, {{u"clip_id"_s, titleId}, {u"scale"_s, 2}});
    CHECK(toolError(titleMove) && toolText(titleMove) == u"Titles are placed with set_title_style."_s);

    // Notes live beside the library item and come back through list_media.
    auto noted = client.call(SetNote, {{u"asset_id"_s, redAsset},
                                       {u"notes"_s, u" 0-1s 红场与提示音；特写留到 2s。 "_s}});
    qCritical().noquote() << "note reply" << result(noted);
    CHECK(!toolError(noted) && content(noted).value(u"saved"_s) == true);
    bool sawNote = false;
    for (const auto &item : libraryList(client)) {
        const auto asset = item.toObject();
        if (asset.value(u"name"_s).toString() == u"red.mp4"_s
            && asset.value(u"notes"_s).toString().startsWith(u"0-1s"_s))
            sawNote = true;
        else if (asset.value(u"name"_s).toString() == u"red.mp4"_s)
            qCritical().noquote() << "red entry" << asset;
    }
    CHECK(sawNote);
    auto emptyNote = client.call(SetNote, {{u"asset_id"_s, redAsset}, {u"notes"_s, u"   "_s}});
    CHECK(toolError(emptyNote) && toolText(emptyNote) == u"Give notes: what's in it, with times."_s);
    CHECK(toolError(client.call(SetNote, {{u"asset_id"_s, u"不存在的素材"_s}, {u"notes"_s, u"无关"_s}})));

    // Downloads: a loopback file lands in Downloaded Music, joins the library and keeps its licence.
    QFile audioFile(media.tone);
    const bool audioOpened = audioFile.open(QIODevice::ReadOnly);
    FileServer files(audioOpened ? audioFile.readAll() : QByteArray());
    CHECK(audioOpened && files.isListening());
    auto downloaded = client.call(DownloadMedia,
        {{u"url"_s, u"http://127.0.0.1:%1/tone.wav"_s.arg(files.port())},
         {u"name"_s, u"Test/Tone: 网络音乐"_s}, {u"source_page"_s, u"http://example.org/tone"_s},
         {u"licence"_s, u"CC0 公共领域"_s}});
    auto payload = content(downloaded);
    CHECK(!toolError(downloaded) && payload.value(u"added"_s).toObject().value(u"kind"_s) == u"audio"_s
          && payload.value(u"note"_s).toString() == u"In the library now; add it with add_clip."_s);
    const auto savedTo = payload.value(u"saved_to"_s).toString();
    CHECK(QFileInfo::exists(savedTo) && savedTo.contains(u"Downloaded Music"_s)
          && QFileInfo(savedTo).suffix() == u"wav"_s);
    QFile sources(QFileInfo(savedTo).dir().filePath(u"Sources.txt"_s));
    const QString sourcesText = sources.open(QIODevice::ReadOnly)
        ? QString::fromUtf8(sources.readAll()) : QString();
    CHECK(sourcesText.contains(u"CC0 公共领域"_s) && sourcesText.contains(u"/tone.wav"_s));
    bool sawDownload = false;
    for (const auto &item : libraryList(client)) {
        const auto asset = item.toObject();
        if (asset.value(u"kind"_s).toString() == u"audio"_s
            && !asset.value(u"name"_s).toString().startsWith(u"Test Tone"_s))
            qCritical().noquote() << "library audio entry" << asset;
        sawDownload |= asset.value(u"kind"_s).toString() == u"audio"_s
            && asset.value(u"name"_s).toString().startsWith(u"Test Tone"_s);
    }
    CHECK(sawDownload);
    auto plainHttp = client.call(DownloadMedia, {{u"url"_s, u"http://10.0.0.5/tone.wav"_s},
        {u"source_page"_s, u""_s}, {u"licence"_s, u""_s}});
    CHECK(toolError(plainHttp) && toolText(plainHttp) == u"Use an https link to the audio file."_s);
    PageServer page;
    auto pageFetch = client.call(DownloadMedia, {{u"url"_s, u"http://127.0.0.1:%1/x.wav"_s.arg(page.port())},
        {u"source_page"_s, u""_s}, {u"licence"_s, u""_s}});
    CHECK(toolError(pageFetch) && toolText(pageFetch).contains(u"web page, not an audio file"_s));

    // The stdio bridge drives the same edits against the active tab.
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(endpoint.port())});
    CHECK(bridge.waitForStarted());
    const auto send = [&](QByteArray request) {
        request.append('\n');
        return bridge.write(request) == request.size();
    };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && result(readLine(bridge)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(verifyTransportContracts(client, bridge, *editor));
    const auto frozenId = freezeClips.at(0).toObject().value(u"id"_s).toString();
    CHECK(send(rpc(2, u"tools/call"_s, tool(DeleteClips, {{u"clip_ids"_s, QJsonArray{frozenId}}}))));
    CHECK(content(readLine(bridge)).value(u"deleted"_s) == 1);
    CHECK(send(rpc(3, u"tools/call"_s, tool(SaveProject))) && replied(readLine(bridge), u"Saved."_s));
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitStatus() == QProcess::NormalExit && bridge.exitCode() == 0);
    GError *failure = nullptr;
    Project saved(er_project_load(mainPath.toUtf8().constData(), &failure));
    if (!saved)
        qCritical().noquote() << (failure ? failure->message : "Could not load the bridged project.");
    g_clear_error(&failure);
    CHECK(saved && saved->clips->len == 13 && savedClip(saved.get(), frozenId) == nullptr);

    CHECK(client.end());
    qInfo() << "MCP edit tools (delete, duplicate, detach, reverse, freeze, audio, transition, "
               "titles, solids and markers) verified.";
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"Editroom MCP edit regression"_s);
    QCoreApplication::setApplicationName(u"Editroom MCP edit regression"_s);
    QTemporaryDir directory;
    if (argc != 3 || !directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    const auto arguments = app.arguments();
    return verify(arguments.at(1), arguments.at(2), directory) ? 0 : 1;
}
