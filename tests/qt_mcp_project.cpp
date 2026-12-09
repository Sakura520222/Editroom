#include "editor.hpp"
#include "editor_sessions.hpp"
#include "project.h"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QUrl>

namespace {

using namespace McpTest;
using namespace Qt::StringLiterals;

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

const auto ImportMedia = u"import_media"_s;
const auto AddClip = u"add_clip"_s;
const auto SaveProject = u"save_project"_s;
const auto History = u"history"_s;
const auto SetTrack = u"set_track"_s;
const auto ListMedia = u"list_media"_s;
const auto GetProject = u"get_project"_s;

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

QJsonArray addedClips(const QJsonObject &response)
{
    return content(response).value(u"added"_s).toArray();
}

// list_media answers with a JSON array in the text item, not structuredContent.
QJsonArray libraryList(const QJsonObject &response)
{
    const auto item = result(response).value(u"content"_s).toArray().at(0).toObject();
    if (toolError(response) || item.value(u"type"_s) != u"text"_s)
        return {};
    return QJsonDocument::fromJson(item.value(u"text"_s).toString().toUtf8()).array();
}

bool sameSpot(const QJsonObject &clip, const QString &track, double start, double end)
{
    return clip.value(u"track"_s).toString() == track
        && qFuzzyCompare(clip.value(u"start"_s).toDouble(), start)
        && qFuzzyCompare(clip.value(u"end"_s).toDouble(), end);
}

const ErClip *clipAt(const ErProject *project, const ErTrack *track, double start)
{
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
        if (clip->start == start && g_ascii_strcasecmp(clip->track_id, track->id) == 0)
            return clip;
    }
    return nullptr;
}

struct Media {
    QString red, blue, tone, photo, green, folder;
};

bool makeMedia(const QString &ffmpeg, const QTemporaryDir &directory, Media &media)
{
    auto generate = [&](const QString &path, const QString &color, const QString &length) {
        return run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                            u"color=c=%1:s=160x90:r=30:d=%2"_s.arg(color, length),
                            u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=f=440:r=48000:d=%2"_s.arg(length),
                            u"-c:v"_s, u"mpeg4"_s, u"-g"_s, u"90"_s, u"-bf"_s, u"0"_s,
                            u"-c:a"_s, u"aac"_s, path});
    };
    media.red = directory.filePath(u"red.mp4"_s);
    media.blue = directory.filePath(u"blue.mp4"_s);
    media.folder = directory.filePath(u"绿色素材"_s);
    media.green = QDir(media.folder).filePath(u"green.mp4"_s);
    media.tone = directory.filePath(u"tone.wav"_s);
    media.photo = directory.filePath(u"photo.png"_s);
    if (!QDir().mkpath(media.folder))
        return false;
    return generate(media.red, u"red"_s, u"3"_s) && generate(media.blue, u"blue"_s, u"3"_s)
        && generate(media.green, u"green"_s, u"2"_s)
        && run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                        u"sine=f=660:r=48000:d=2"_s, u"-c:a"_s, u"pcm_s16le"_s, media.tone})
        && run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
                        u"color=c=yellow:s=160x90:r=30:d=1"_s, u"-frames:v"_s, u"1"_s, media.photo});
}

bool verifySchema(McpClient &client)
{
    QJsonObject importTool, addTool, saveTool;
    for (const auto &item : result(client.send(u"tools/list"_s)).value(u"tools"_s).toArray()) {
        const auto definition = item.toObject();
        const auto name = definition.value(u"name"_s).toString();
        if (name == ImportMedia)
            importTool = definition;
        else if (name == AddClip)
            addTool = definition;
        else if (name == SaveProject)
            saveTool = definition;
    }
    const auto imports = importTool.value(u"inputSchema"_s).toObject();
    const auto add = addTool.value(u"inputSchema"_s).toObject();
    const auto save = saveTool.value(u"inputSchema"_s).toObject();
    CHECK(imports.value(u"required"_s).toArray().contains(u"paths"_s)
          && imports.value(u"properties"_s).toObject().value(u"paths"_s).toObject()
                 .value(u"items"_s).toObject().value(u"type"_s) == u"string"_s);
    CHECK(add.value(u"required"_s).toArray().contains(u"asset_id"_s)
          && add.value(u"properties"_s).toObject().value(u"duration"_s).toObject()
                 .value(u"type"_s) == u"number"_s
          && add.value(u"properties"_s).toObject().value(u"source_start"_s).toObject()
                 .value(u"type"_s) == u"number"_s);
    CHECK(save.value(u"additionalProperties"_s) == false && save.value(u"properties"_s).toObject().isEmpty());
    CHECK(!importTool.value(u"annotations"_s).toObject().value(u"readOnlyHint"_s).toBool()
          && !addTool.value(u"annotations"_s).toObject().value(u"readOnlyHint"_s).toBool()
          && !saveTool.value(u"annotations"_s).toObject().value(u"readOnlyHint"_s).toBool());
    CHECK(toolError(client.call(ImportMedia, {{u"paths"_s, QJsonArray{}}}))
          && toolError(client.call(AddClip)));
    return true;
}

QString directoryPlaceholder(const Media &media)
{
    return media.folder + u"/不存在.mp4"_s;
}

bool verifyImport(McpClient &client, EditorController &editor, const Media &media, QJsonArray &library)
{
    auto imported = client.call(ImportMedia, {{u"paths"_s, QJsonArray{media.red, media.blue, media.tone, media.photo}}});
    auto list = content(imported);
    CHECK(!toolError(imported) && list.value(u"imported"_s).toArray().size() == 4
          && list.value(u"failed"_s) == 0);
    int videos = 0, audios = 0, images = 0;
    for (const auto &item : list.value(u"imported"_s).toArray()) {
        const auto asset = item.toObject();
        const auto kind = asset.value(u"kind"_s).toString();
        videos += kind == u"video"_s;
        audios += kind == u"audio"_s;
        images += kind == u"image"_s;
        CHECK(!asset.value(u"id"_s).toString().isEmpty() && !asset.value(u"path"_s).toString().isEmpty());
    }
    CHECK(videos == 2 && audios == 1 && images == 1);
    CHECK(!editor.canUndo() && !editor.canRedo() && editor.dirty() && editor.importing() == false);

    library = libraryList(client.call(ListMedia));
    CHECK(library.size() == 4);

    auto missing = client.call(ImportMedia, {{u"paths"_s, QJsonArray{media.red, directoryPlaceholder(media)}}});
    CHECK(toolError(missing) && toolText(missing).startsWith(u"No file at "_s));
    CHECK(libraryList(client.call(ListMedia)).size() == 4);

    imported = client.call(ImportMedia, {{u"paths"_s, QJsonArray{media.folder}}});
    list = content(imported);
    CHECK(!toolError(imported) && list.value(u"imported"_s).toArray().size() == 1
          && list.value(u"failed"_s) == 0);
    const auto green = list.value(u"imported"_s).toArray().at(0).toObject();
    CHECK(!green.value(u"folder"_s).toString().isEmpty());
    library = libraryList(client.call(ListMedia));
    CHECK(library.size() == 5);
    return true;
}

QJsonObject libraryAsset(const QJsonArray &library, const QString &name)
{
    for (const auto &item : library) {
        const auto asset = item.toObject();
        if (asset.value(u"name"_s).toString() == name)
            return asset;
    }
    return {};
}

bool verifyAddClips(McpClient &client, EditorController &editor, const QJsonArray &library)
{
    const auto red = libraryAsset(library, u"red.mp4"_s).value(u"id"_s).toString();
    const auto blue = libraryAsset(library, u"blue.mp4"_s).value(u"id"_s).toString();
    const auto tone = libraryAsset(library, u"tone.wav"_s).value(u"id"_s).toString();
    const auto photo = libraryAsset(library, u"photo.png"_s).value(u"id"_s).toString();
    CHECK(!red.isEmpty() && !blue.isEmpty() && !tone.isEmpty() && !photo.isEmpty());

    auto reply = client.call(AddClip, {{u"asset_id"_s, red}});
    auto added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 2 && sameSpot(added.at(0).toObject(), u"V1"_s, 0, 3)
          && sameSpot(added.at(1).toObject(), u"A1"_s, 0, 3));
    CHECK(editor.canUndo() && editor.dirty());

    reply = client.call(AddClip, {{u"asset_id"_s, blue}});
    added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 2 && sameSpot(added.at(0).toObject(), u"V1"_s, 3, 6)
          && sameSpot(added.at(1).toObject(), u"A1"_s, 3, 6));

    reply = client.call(AddClip, {{u"asset_id"_s, tone}});
    added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 1 && sameSpot(added.at(0).toObject(), u"A1"_s, 6, 8));

    reply = client.call(AddClip, {{u"asset_id"_s, photo}, {u"duration"_s, 2}});
    added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 1 && sameSpot(added.at(0).toObject(), u"V1"_s, 6, 8));

    reply = client.call(AddClip, {{u"asset_id"_s, photo}});
    added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 1 && sameSpot(added.at(0).toObject(), u"V1"_s, 8, 13));

    reply = client.call(AddClip, {{u"asset_id"_s, tone}, {u"start"_s, 20}, {u"source_start"_s, 0.5},
                                  {u"duration"_s, 1}});
    added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 1 && sameSpot(added.at(0).toObject(), u"A1"_s, 20, 21));
    const auto clips = content(client.call(GetProject)).value(u"clips"_s).toArray();
    CHECK(clips.size() == 8);
    bool hasSpan = false;
    for (const auto &item : clips) {
        const auto clip = item.toObject();
        hasSpan |= clip.value(u"track"_s).toString() == u"A1"_s && clip.value(u"start"_s).toDouble() == 20
            && clip.value(u"source_start"_s).toDouble() == 0.5;
    }
    CHECK(hasSpan && editor.canUndo());

    // The UI and MCP share one undo stack.
    editor.undo();
    CHECK(content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 7 && editor.canRedo());
    editor.redo();
    CHECK(content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 8);
    CHECK(replied(client.call(History, {{u"action"_s, u"undo"_s}}), u"Done. 7 clips on the timeline."_s));
    CHECK(replied(client.call(History, {{u"action"_s, u"redo"_s}}), u"Done. 8 clips on the timeline."_s));

    CHECK(toolError(client.call(AddClip, {{u"asset_id"_s, tone}, {u"source_start"_s, 5}})));
    CHECK(toolError(client.call(AddClip, {{u"asset_id"_s, u"不存在的素材"_s}})));
    CHECK(toolError(client.call(AddClip, {{u"asset_id"_s, blue}, {u"track"_s, u"V9"_s}})));
    CHECK(toolError(client.call(AddClip, {{u"asset_id"_s, blue}, {u"track"_s, u"A1"_s}})));
    CHECK(content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 8);

    CHECK(!toolError(client.call(SetTrack, {{u"track"_s, u"V1"_s}, {u"locked"_s, true}})));
    auto locked = client.call(AddClip, {{u"asset_id"_s, blue}});
    CHECK(toolError(locked) && toolText(locked) == u"V1 is locked."_s);
    CHECK(!toolError(client.call(SetTrack, {{u"track"_s, u"V1"_s}, {u"locked"_s, false}})));
    reply = client.call(AddClip, {{u"asset_id"_s, blue}});
    added = addedClips(reply);
    CHECK(!toolError(reply) && added.size() == 2 && sameSpot(added.at(0).toObject(), u"V1"_s, 13, 16)
          && sameSpot(added.at(1).toObject(), u"A1"_s, 13, 16));
    CHECK(content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 10);
    return true;
}

bool verifySave(McpClient &client, EditorController &editor, const QString &mainPath)
{
    CHECK(replied(client.call(SaveProject), u"Saved."_s) && !editor.dirty());
    CHECK(toolError(client.call(SaveProject, {{u"extra"_s, 1}})));

    GError *failure = nullptr;
    Project saved(er_project_load(mainPath.toUtf8().constData(), &failure));
    if (!saved)
        qCritical().noquote() << (failure ? failure->message : "Could not load the saved project.");
    g_clear_error(&failure);
    CHECK(saved && saved->clips->len == 10 && saved->assets->len == 5);
    const auto *video = static_cast<const ErTrack *>(saved->video_tracks->pdata[0]);
    const auto *audio = static_cast<const ErTrack *>(saved->audio_tracks->pdata[0]);
    const ErClip *second = clipAt(saved.get(), video, 13);
    const ErClip *span = clipAt(saved.get(), audio, 20);
    CHECK(second && span && second->source_start == 0 && span->source_start == 0.5
          && second->linked_id && span->linked_id == nullptr);
    return true;
}

bool verifyBridge(const QString &program, const QUrl &endpoint, const QJsonArray &library,
                  const QString &projectPath)
{
    const auto green = libraryAsset(library, u"green.mp4"_s).value(u"id"_s).toString();
    CHECK(!green.isEmpty());
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(endpoint.port())});
    CHECK(bridge.waitForStarted());
    qInfo() << "phase: bridge started";
    const auto send = [&](QByteArray request) {
        request.append('\n');
        return bridge.write(request) == request.size();
    };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && result(readLine(bridge)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    bool hasProjectTools = false;
    CHECK(send(rpc(2, u"tools/list"_s)));
    for (const auto &item : result(readLine(bridge)).value(u"tools"_s).toArray())
        hasProjectTools |= item.toObject().value(u"name"_s).toString() == AddClip;
    CHECK(hasProjectTools);
    CHECK(send(rpc(3, u"tools/call"_s, tool(AddClip, {{u"asset_id"_s, green}}))));
    const auto added = content(readLine(bridge)).value(u"added"_s).toArray();
    CHECK(added.size() == 2 && sameSpot(added.at(0).toObject(), u"V1"_s, 16, 18)
          && sameSpot(added.at(1).toObject(), u"A1"_s, 16, 18));
    CHECK(send(rpc(4, u"tools/call"_s, tool(SaveProject))) && replied(readLine(bridge), u"Saved."_s));
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitStatus() == QProcess::NormalExit && bridge.exitCode() == 0);

    GError *failure = nullptr;
    Project saved(er_project_load(projectPath.toUtf8().constData(), &failure));
    if (!saved)
        qCritical().noquote() << (failure ? failure->message : "Could not load the bridged project.");
    g_clear_error(&failure);
    CHECK(saved && saved->clips->len == 12);
    return true;
}

bool verify(const QString &ffmpeg, const QString &program, const QTemporaryDir &directory)
{
    Media media;
    if (!makeMedia(ffmpeg, directory, media))
        return false;
    const auto mainPath = directory.filePath(u"工程测试.room"_s);
    Project empty(er_project_new());
    CHECK(er_project_save(empty.get(), mainPath.toUtf8().constData(), nullptr));

    EditorSessions sessions(directory.filePath(u"profile"_s), false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(mainPath)));
    auto *editor = sessions.active();
    editor->startMcp();
    const QUrl endpoint = editor->mcpEndpoint();
    CHECK(editor->mcpEnabled() && endpoint.host() == u"127.0.0.1"_s && endpoint.port() > 0);
    McpClient client(endpoint);
    CHECK(client.initialize() && verifySchema(client));

    QJsonArray library;
    CHECK(verifyImport(client, *editor, media, library) && verifyAddClips(client, *editor, library)
          && verifySave(client, *editor, mainPath));
    CHECK(editor->canUndo() && editor->canRedo() == false);

    // A fresh tab loads the saved bytes from disk under a new name and keeps editing.
    const auto copyPath = directory.filePath(u"副本项目.room"_s);
    CHECK(QFile::copy(mainPath, copyPath));
    CHECK(sessions.openFile(QUrl::fromLocalFile(copyPath)));
    auto *reopened = sessions.active();
    CHECK(reopened != editor && sessions.tabs().size() == 2);
    CHECK(content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 10
          && !reopened->dirty());
    CHECK(verifyBridge(program, endpoint, library, copyPath));
    CHECK(content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 12 && !reopened->dirty());

    sessions.selectTab(0);
    CHECK(sessions.active() == editor
          && content(client.call(GetProject)).value(u"clips"_s).toArray().size() == 10);

    // A project that has never been saved refuses MCP saves, like Swift's.
    sessions.selectTab(1);
    reopened->newProject();
    auto neverSaved = client.call(SaveProject);
    CHECK(toolError(neverSaved) && toolText(neverSaved).contains(u"never been saved"_s));
    CHECK(client.end());
    qInfo() << "MCP import, add_clip placement, shared undo history and save/reopen round trip verified.";
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"Editroom MCP project regression"_s);
    QCoreApplication::setApplicationName(u"Editroom MCP project regression"_s);
    QTemporaryDir directory;
    if (argc != 3 || !directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    const auto arguments = app.arguments();
    return verify(arguments.at(1), arguments.at(2), directory) ? 0 : 1;
}
