#include "editor.hpp"
#include "editor_sessions.hpp"
#include "magic_controller.hpp"
#include "magic_references.hpp"
#include "preview.hpp"
#include "qt_magic_fixture.hpp"
#include "qt_mcp_client.hpp"

extern "C" {
#include "media_library.h"
#include "project_internal.h"
}

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtEndian>

#include <bit>
#include <cmath>
#include <cstdio>

using namespace Qt::StringLiterals;
using namespace McpTest;

namespace {
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return false; } } while (false)

void emitEvent(const QByteArray &line, bool split = false)
{
    const qsizetype first = split ? line.size() / 2 : line.size();
    std::fwrite(line.data(), 1, size_t(first), stdout);
    std::fflush(stdout);
    if (split) {
        QThread::msleep(15);
        std::fwrite(line.data() + first, 1, size_t(line.size() - first), stdout);
    }
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

bool rejectsOtherPath(QUrl endpoint)
{
    QNetworkAccessManager manager;
    manager.setProxy(QNetworkProxy::NoProxy);
    endpoint.setPath(u"/mcp"_s);
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
    auto *reply = manager.post(request, rpc(1, u"initialize"_s, hello()));
    return waitFor([&] { return reply->isFinished(); }) && McpClient::statusOf(reply) == 404;
}

int fixture(const QStringList &args)
{
    const bool claude = args.contains(u"-p"_s);
    if (args.value(0) == u"app-server"_s) {
        char buffer[4096];
        while (std::fgets(buffer, sizeof(buffer), stdin)) {
            const auto request = QJsonDocument::fromJson(buffer).object();
            if (request.value(u"method"_s) == u"initialize"_s)
                emitEvent("{\"id\":1,\"result\":{\"userAgent\":\"fixture\"}}", true);
            if (request.value(u"method"_s) == u"config/read"_s)
                emitEvent("{\"id\":2,\"result\":{\"config\":{\"mcp_servers\":{\"editroom\":{},\"personal\":{}}}}}", true);
        }
        return 0;
    }
    if (args.contains(u"--help"_s)) {
        emitEvent("--strict-mcp-config stream-json --no-session-persistence --tools --json --ephemeral --skip-git-repo-check");
        return 0;
    }
    if (args.contains(u"status"_s)) {
        const bool signedOut = qEnvironmentVariableIsSet("EDITROOM_MAGIC_FIXTURE_SIGNED_OUT");
        if (args.contains(u"auth"_s))
            emitEvent(signedOut ? "{\"loggedIn\":false}" : "{\"loggedIn\":true}");
        else
            emitEvent(signedOut ? "Not logged in" : "Logged in using ChatGPT");
        return signedOut ? 1 : 0;
    }
    if (args.contains(u"--dangerously-skip-permissions"_s) || args.contains(u"--dangerously-bypass-approvals-and-sandbox"_s) ||
        args.contains(u"--ignore-user-config"_s) || args.contains(u"--sandbox"_s) || args.contains(u"--permission-mode"_s))
        return 21;
    const int modelIndex = args.indexOf(u"--model"_s);
    const QString behavior = modelIndex >= 0 ? args.value(modelIndex + 1) : QString{};
    if (claude && (!args.contains(u"--strict-mcp-config"_s) || !args.contains(u"--tools"_s) ||
        !args.value(args.indexOf(u"--tools"_s) + 1).isEmpty()))
        return 22;
    const auto combined = args.join(u' ');
    if (!claude && (!combined.contains(u"\"editroom\"={enabled=false}"_s) ||
                    !combined.contains(u"\"personal\"={enabled=false}"_s) ||
                    !combined.contains(u"mcp_servers={editroom_magic="_s)))
        return 34;
    const QRegularExpression url(u"http://127\\.0\\.0\\.1:[0-9]+/mcp/[0-9a-f-]{36}"_s);
    const QUrl endpoint(url.match(args.join(u' ')).captured());
    if (endpoint.host().isEmpty() || !rejectsOtherPath(endpoint) || !QDir::currentPath().contains(u"草稿"_s))
        return 23;
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
        return 24;
    const auto prompt = input.readAll();
    if (!QString::fromUtf8(prompt).contains(u"红色 试片"_s))
        return 24;
    if (claude ? !args.contains(u"medium"_s) : !args.contains(u"model_reasoning_effort=\"medium\""_s))
        return 25;
    emitEvent(claude ? "{\"type\":\"assistant\"}" : "{\"type\":\"turn.started\"}", true);
    McpClient client(endpoint);
    if (!client.initialize())
        return 26;
    const auto definition = result(client.send(u"tools/list"_s)).value(u"tools"_s).toArray();
    QStringList names;
    for (const auto &value : definition)
        names.append(value.toObject().value(u"name"_s).toString());
    for (const auto &restricted : {u"save_project"_s, u"note_media"_s, u"download_media"_s, u"import_media"_s,
                                   u"export"_s, u"auto_edit"_s, u"get_transcript"_s}) {
        if (names.contains(restricted) || !toolError(client.call(restricted)))
            return 27;
    }
    const auto before = content(client.call(u"get_project"_s));
    const auto items = result(client.call(u"list_media"_s)).value(u"content"_s).toArray();
    if (!before.contains(u"clips"_s) || !before.value(u"clips"_s).toArray().isEmpty() || items.isEmpty())
        return 28;
    const auto library = QJsonDocument::fromJson(items.first().toObject().value(u"text"_s).toString().toUtf8()).array();
    if (library.size() != 1)
        return 29;
    const auto id = library.first().toObject().value(u"id"_s).toString();
    if (behavior == u"fixture-success"_s) {
        const auto offset = prompt.indexOf("\n[");
        const auto end = prompt.indexOf("\n\n", offset + 1);
        const auto refs = QJsonDocument::fromJson(prompt.mid(offset + 1, end - offset - 1)).array();
        if (offset < 0 || refs.size() != 3 || refs[0].toObject().value(u"asset_id"_s) != id ||
            refs[1].toObject().value(u"seconds"_s).toDouble(-1) != 0 ||
            refs[2].toObject().value(u"seconds"_s).toDouble() != 1.5)
            return 36;
    }
    if (toolError(client.call(u"add_clip"_s, {{u"asset_id"_s, id}, {u"duration"_s, 1.0}})))
        return 30;
    const auto clip = content(client.call(u"get_project"_s)).value(u"clips"_s).toArray().first().toObject().value(u"id"_s);
    if (!toolError(client.call(u"set_grade"_s, {{u"clip_id"_s, clip}, {u"look"_s, u"C:/fixture.cube"_s}})))
        return 35;
    if (toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})) ||
        content(client.call(u"get_project"_s)).value(u"clips"_s).toArray().size() != 0 ||
        toolError(client.call(u"history"_s, {{u"action"_s, u"redo"_s}})) ||
        content(client.call(u"get_project"_s)).value(u"clips"_s).toArray().size() != 1)
        return 31;
    if (!client.end())
        return 32;
    if (behavior == u"fixture-hang"_s) {
        emitEvent(claude ? "{\"type\":\"assistant\"}" : "{\"type\":\"item.completed\",\"item\":{\"type\":\"mcp_tool_call\"}}", true);
        QThread::msleep(30000);
        return 33;
    }
    if (behavior == u"fixture-no-terminal"_s)
        return 0;
    if (behavior == u"fixture-failure"_s) {
        emitEvent(claude ? "{\"type\":\"result\",\"subtype\":\"error_during_execution\",\"is_error\":true}"
                         : "{\"type\":\"turn.failed\"}", true);
        return 1;
    }
    if (claude) {
        emitEvent("{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"Claude drafted one shot.\"}", true);
    } else {
        emitEvent("{\"type\":\"item.completed\",\"item\":{\"type\":\"agent_message\",\"text\":\"Codex drafted one shot.\"}}", true);
        emitEvent("{\"type\":\"turn.completed\"}");
    }
    return 0;
}

bool verify(const QTemporaryDir &directory, const QString &program)
{
    const auto photo = directory.filePath(u"红色 素材.png"_s);
    QImage pixels(160, 90, QImage::Format_RGB32);
    pixels.fill(Qt::red);
    CHECK(pixels.save(photo));
    Project sample(er_project_new());
    Asset asset(er_media_probe(photo.toUtf8().constData(), nullptr));
    CHECK(asset && er_project_add_asset(sample.get(), asset.get(), nullptr));
    const auto path = directory.filePath(u"原始 工程.room"_s);
    CHECK(er_project_save(sample.get(), path.toUtf8().constData(), nullptr));
    QFile savedFile(path);
    CHECK(savedFile.open(QIODevice::ReadOnly));
    const auto savedBytes = savedFile.readAll();
    savedFile.close();

    EditorController editor(std::make_shared<PreviewStore>());
    EditorController other(std::make_shared<PreviewStore>());
    CHECK(editor.openProject(QUrl::fromLocalFile(path)) && other.openProject(QUrl::fromLocalFile(path)));
    const MagicOptions options{program, program, directory.filePath(u"草稿 会话-XXXXXX"_s), 1800};
    MagicController magic(editor, options);
    MagicController parallel(other, options);
    const QString prompt = u"使用这个红色 试片，@media:红色 素材.png 从 @playhead 移到 @00:00:01:15"_s;
    const auto begin = [&](MagicController &m, MagicController::Provider kind, const QString &model) {
        m.start(kind, prompt, model, u"medium"_s);
    };
    const auto reviewing = [&](MagicController &m) {
        return waitFor([&] { return m.phase() == MagicController::Failed ||
            (m.phase() == MagicController::Review && !m.preview().isEmpty()); }, 15000) && m.phase() == MagicController::Review;
    };
    begin(magic, MagicController::ClaudeCode, u"fixture-success"_s);
    begin(parallel, MagicController::Codex, u"fixture-success"_s);
    CHECK(reviewing(magic) && reviewing(parallel));
    CHECK(magic.reply().contains(u"Claude"_s) && parallel.reply().contains(u"Codex"_s));
    CHECK(editor.duration() == 0 && other.duration() == 0 && editor.dirty() && !editor.canUndo());
    CHECK(magic.history().size() == 1 && parallel.history().size() == 1);
    CHECK(magic.clipCount() == 1 && parallel.clipCount() == 1);
    const auto image = magic.previewImage();
    CHECK(!image.isNull() && image.pixelColor(image.width() / 2, image.height() / 2).red() > 200);
    CHECK(magic.apply() && editor.undoSteps() == 1 && editor.duration() > 0 && other.duration() == 0);
    editor.undo();
    CHECK(editor.duration() == 0 && editor.dirty() && editor.canRedo() && magic.history().size() == 1);
    parallel.cancel();
    CHECK(other.duration() == 0 && other.undoSteps() == 0);

    for (const auto &failure : {u"fixture-failure"_s, u"fixture-no-terminal"_s, u"fixture-hang"_s}) {
        begin(magic, MagicController::Codex, failure);
        CHECK(waitFor([&] { return magic.phase() == MagicController::Failed; }, 15000));
        CHECK(editor.duration() == 0 && editor.undoSteps() == 0 && editor.canRedo() && magic.clipCount() == 0);
        if (failure == u"fixture-hang"_s)
            CHECK(magic.status().contains(u"stopped responding"_s));
    }
    qputenv("EDITROOM_MAGIC_FIXTURE_SIGNED_OUT", "1");
    CHECK(waitFor([&] {
        if (magic.phase() == MagicController::Failed && magic.status().contains(u"Sign in"_s))
            return true;
        magic.probe(MagicController::ClaudeCode);
        return false;
    }, 6000));
    magic.probe(MagicController::Codex);
    CHECK(waitFor([&] { return magic.phase() == MagicController::Failed && magic.status().contains(u"Codex"_s); }, 6000));
    qunsetenv("EDITROOM_MAGIC_FIXTURE_SIGNED_OUT");

    begin(magic, MagicController::ClaudeCode, u"fixture-hang"_s);
    CHECK(waitFor([&] { return magic.phase() == MagicController::Editing && magic.clipCount() == 1; }));
    magic.cancel();
    CHECK(magic.phase() == MagicController::Idle && editor.duration() == 0 && editor.dirty() && magic.history().size() == 1);

    // Use a second controller to make stale-document behavior independent of the
    // just-cancelled process's shutdown timing.
    begin(parallel, MagicController::Codex, u"fixture-success"_s);
    CHECK(reviewing(parallel));
    CHECK(other.setSequenceProfile(640, 360, 24, false));
    CHECK(parallel.phase() == MagicController::Failed && !parallel.apply() && other.duration() == 0 && other.undoSteps() == 1);
    CHECK(savedFile.open(QIODevice::ReadOnly) && savedFile.readAll() == savedBytes);
    const auto savedCopy = directory.filePath(u"历史回读.cutplay"_s);
    CHECK(editor.saveProject(QUrl::fromLocalFile(savedCopy)) && !editor.dirty());
    EditorController reopened(std::make_shared<PreviewStore>());
    CHECK(reopened.openProject(QUrl::fromLocalFile(savedCopy)) && !reopened.dirty());
    CHECK(reopened.magic()->history() == magic.history());
    Project history(er_project_load(savedCopy.toUtf8().constData(), nullptr));
    CHECK(history);
    auto *entries = er_project_magic_history(history.get());
    CHECK(entries && json_array_get_length(entries) == 1);
    auto *entry = json_array_get_object_element(entries, 0);
    CHECK(QByteArray(json_object_get_string_member(entry, "tab")) == "claude");
    CHECK(json_object_get_double_member(entry, "date") > 800000000);
    CHECK(other.openProject(QUrl::fromLocalFile(path)) && parallel.history().isEmpty());

    MagicController local(editor, options);
    local.start(MagicController::Local, {}, {}, {});
    local.cancel();
    CHECK(local.phase() == MagicController::Idle && !editor.dirty() && editor.duration() == 0);
    local.start(MagicController::Local, {}, {}, {});
    CHECK(reviewing(local) && !editor.dirty() && editor.duration() == 0);
    CHECK(local.apply() && editor.undoSteps() == 1 && editor.duration() > 0);
    editor.undo();
    CHECK(!editor.dirty() && magic.history().size() == 1);
    qInfo() << "Private MCP drafts verified for Claude, Codex and local Quick Edit.";
    return true;
}

bool capturePlayback(const QString &filename, double volume)
{
    EditorController editor(std::make_shared<PreviewStore>());
    CHECK(editor.openProject(QUrl::fromLocalFile(filename)));
    auto &magic = *editor.magic();
    magic.start(MagicController::Local, {}, {}, {});
    CHECK(waitFor([&] { return !magic.preview().isEmpty(); }));
    magic.setVolume(volume);
    magic.togglePlayback();
    CHECK(waitFor([&] { return magic.playing() && magic.time() >= 0.4; }));
    const auto before = magic.preview();
    magic.togglePlayback();
    CHECK(waitFor([&] { return !magic.playing() && magic.preview() != before; }));
    return true;
}

bool verifyPlayback(const QTemporaryDir &directory)
{
    const auto media = directory.filePath(u"混合 视频 with audio.mp4"_s);
    CHECK(makeMagicAudioVideo(media));
    Asset source(er_media_probe(media.toUtf8().constData(), nullptr));
    CHECK(source && source->has_audio);
    Project library(er_project_new());
    CHECK(er_project_add_asset(library.get(), source.get(), nullptr));
    const auto filename = directory.filePath(u"实际音画.room"_s);
    CHECK(er_project_save(library.get(), filename.toUtf8().constData(), nullptr));

    EditorSessions sessions({}, false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(filename)));
    const int originalTab = sessions.currentIndex();
    auto &editor = *sessions.active();
    auto &magic = *editor.magic();
    magic.start(MagicController::Local, {}, {}, {});
    CHECK(waitFor([&] { return magic.phase() == MagicController::Phase::Review && !magic.preview().isEmpty(); }));
    CHECK(magic.duration() >= 1 && magic.canUndo() && editor.duration() == 0);
    magic.undo();
    CHECK(magic.duration() == 0 && !magic.canApply() && magic.canRedo() && !magic.playing() && !magic.apply());
    magic.redo();
    CHECK(magic.canApply() && waitFor([&] { return !magic.preview().isEmpty(); }));
    const auto initialFrame = magic.previewImage();
    magic.seek(0.4);
    CHECK(waitFor([&] { return magic.time() > 0.35 && !magic.previewImage().isNull() && magic.previewImage() != initialFrame; }));

    const auto play = [&] {
        magic.seek(0);
        magic.togglePlayback();
        return waitFor([&] { return magic.playing() && magic.time() >= 0.15; });
    };
    const auto stop = [&] {
        const auto before = magic.preview();
        magic.togglePlayback();
        return waitFor([&] { return !magic.playing() && magic.preview() != before; });
    };
    const auto peak = [&](double volume) {
        const auto output = directory.filePath(u"magic-volume-%1.raw"_s.arg(volume));
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(u"SDL_AUDIODRIVER"_s, u"disk"_s);
        environment.insert(u"SDL_AUDIO_DISK_OUTPUT_FILE"_s, output);
        environment.insert(u"SDL_DISKAUDIOFILE"_s, output);
        QProcess capture;
        capture.setProcessEnvironment(environment);
        capture.start(QCoreApplication::applicationFilePath(), {u"--capture-playback"_s, filename, QString::number(volume)});
        if (!capture.waitForFinished(20000) || capture.exitCode() != 0) {
            qWarning().noquote() << capture.readAllStandardError();
            return 0.0f;
        }
        QFile pcm(output);
        if (!pcm.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << output << pcm.errorString() << capture.readAllStandardError();
            return 0.0f;
        }
        const auto bytes = pcm.readAll();
        float value = 0;
        for (qsizetype i = 0; i + 4 <= bytes.size(); i += 4) {
            const auto sample = std::bit_cast<float>(qFromLittleEndian<quint32>(bytes.constData() + i));
            if (std::isfinite(sample))
                value = std::max(value, std::abs(sample));
        }
        return value;
    };
    const auto full = peak(1), quarter = peak(0.25);
    qInfo() << "Magic PCM peaks" << full << quarter;
    CHECK(full > 0.02 && quarter / full > 0.20 && quarter / full < 0.30);
    const int cycles = std::max(3, qEnvironmentVariableIntValue("EDITROOM_MAGIC_PLAY_CYCLES"));
    for (int i = 0; i < cycles; ++i) {
        CHECK(play() && stop());
        qInfo() << "MAGIC_PLAY_STOP_CYCLE" << i + 1;
    }
    CHECK(play());
    const auto beforeReconnect = magic.time();
    magic.reopenAudio();
    CHECK(waitFor([&] { return magic.playing() && magic.time() > beforeReconnect + 0.12; }));
    sessions.newTab();
    CHECK(magic.phase() == MagicController::Phase::Idle && magic.preview().isEmpty() && !magic.playing());
    CHECK(sessions.active() != &editor && !sessions.active()->playing() && sessions.active()->magic()->history().isEmpty());
    const auto mediaUrl = QUrl::fromLocalFile(media);
    auto &other = *sessions.active();
    other.importMedia({mediaUrl});
    CHECK(waitFor([&] { return !other.importing() && other.assets().size() == 1; }));
    other.selectAsset(other.assets().first().toMap().value(u"id"_s).toString());
    other.placeSelected();
    other.togglePlayback();
    CHECK(waitFor([&] { return other.playing() && other.time() > 0.12; }));
    sessions.selectTab(originalTab);
    CHECK(!other.playing() && editor.duration() == 0 && editor.undoSteps() == 0);
    CHECK(sessions.active() == &editor);
    magic.start(MagicController::Local, {}, {}, {});
    CHECK(waitFor([&] { return magic.phase() == MagicController::Phase::Review && !magic.preview().isEmpty(); }));
    CHECK(play() && magic.apply() && editor.undoSteps() == 1);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0.12; }));
    editor.undo();
    CHECK(!editor.playing() && editor.duration() == 0 && !editor.dirty());
    qInfo() << "Magic real A/V, monitor gain, default output reconnect, tab/apply device handoff verified.";
    return true;
}

bool verifyReferences(const QTemporaryDir &directory)
{
    const auto folder = directory.filePath(u"现场 素材"_s);
    CHECK(QDir().mkpath(folder + u"/子目录"_s));
    Project project(er_project_new());
    CHECK(er_project_link_folder(project.get(), folder.toUtf8().constData(), nullptr));
    auto add = [&](const QString &path) {
        const auto full = (folder + u'/' + path).toUtf8();
        const auto name = QFileInfo(path).fileName().toUtf8();
        ErAsset input{};
        input.path = const_cast<char *>(full.constData());
        input.name = const_cast<char *>(name.constData());
        input.kind = ER_MEDIA_VIDEO;
        input.has_audio = true;
        input.duration = 8;
        input.width = 160;
        input.height = 90;
        input.fps = 30;
        return er_project_add_asset(project.get(), &input, nullptr);
    };
    const auto *asset = add(u"名字 名片.mov"_s);
    const auto *nested = add(u"子目录/名字.mov"_s);
    CHECK(asset && nested);
    const auto *video = static_cast<const ErTrack *>(project->video_tracks->pdata[0]);
    const auto *audio = static_cast<const ErTrack *>(project->audio_tracks->pdata[0]);
    const auto *clip = er_project_place(project.get(), asset->id, video->id, audio->id, 1, nullptr);
    CHECK(clip);
    const auto *marker = er_project_add_marker(project.get(), 2.5);
    CHECK(marker && er_project_update_marker(project.get(), marker->id, 2.5, "起点", ER_MARKER_WHITE));
    er_project_set_range_edge(project.get(), true, 2);
    er_project_set_range_edge(project.get(), false, 6);
    const auto choices = magicReferenceChoices(*project, u"@FOLDER:"_s);
    CHECK(choices.contains(u"@folder:现场 素材"_s) && choices.contains(u"@folder:现场 素材:only"_s) &&
          choices.contains(u"@folder:子目录"_s));
    const auto found = magicReferences(*project, u"mail@名字.mov @名字 名片 @名字非法 @clip:名字 名片.mov "
        u"@folder:现场 素材 @folder:现场 素材:only @selected @in-out @marker:起点 @00:00:03:15 from 2s to 5s"_s,
        2, QString::fromUtf8(clip->id));
    CHECK(found.size() == 9);
    CHECK(found[0].toObject().value(u"asset_id"_s).toString() == QString::fromUtf8(asset->id));
    CHECK(found[1].toObject().value(u"clip_id"_s).toString() == QString::fromUtf8(clip->id));
    CHECK(found[2].toObject().value(u"asset_ids"_s).toArray().size() == 2);
    CHECK(found[3].toObject().value(u"asset_ids"_s).toArray().size() == 1);
    CHECK(found[4].toObject().value(u"clips"_s).toArray().size() == 2);
    CHECK(found[5].toObject().value(u"start"_s).toDouble() == 2 && found[5].toObject().value(u"end"_s).toDouble() == 6);
    CHECK(found[6].toObject().value(u"seconds"_s).toDouble() == 2.5);
    CHECK(found[7].toObject().value(u"seconds"_s).toDouble() == 3.5);
    CHECK(found[8].toObject().value(u"start"_s).toDouble() == 2 && found[8].toObject().value(u"end"_s).toDouble() == 5);
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const auto arguments = app.arguments().mid(1);
    const bool capture = arguments.size() == 3 && arguments.first() == u"--capture-playback"_s;
    if (!capture && !arguments.isEmpty())
        return fixture(arguments);
    QCoreApplication::setOrganizationName(u"Editroom Magic regression"_s);
    QCoreApplication::setApplicationName(u"Editroom Magic regression"_s);
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir directory;
    if (!directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    if (capture)
        return capturePlayback(arguments[1], arguments[2].toDouble()) ? 0 : 1;
    return verifyReferences(directory) && verify(directory, app.applicationFilePath()) && verifyPlayback(directory) ? 0 : 1;
}
