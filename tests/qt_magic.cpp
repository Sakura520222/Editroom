#include "editor.hpp"
#include "magic_controller.hpp"
#include "preview.hpp"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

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
    if (!input.open(stdin, QIODevice::ReadOnly) || !QString::fromUtf8(input.readAll()).contains(u"红色 试片"_s))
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
    const QString prompt = u"使用这个红色 试片"_s;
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
    CHECK(editor.duration() == 0 && other.duration() == 0 && !editor.dirty() && !editor.canUndo());
    CHECK(magic.clipCount() == 1 && parallel.clipCount() == 1);
    const auto image = QImage::fromData(QByteArray::fromBase64(magic.preview().section(u',', 1).toLatin1()));
    CHECK(!image.isNull() && image.pixelColor(image.width() / 2, image.height() / 2).red() > 200);
    CHECK(magic.apply() && editor.undoSteps() == 1 && editor.duration() > 0 && other.duration() == 0);
    editor.undo();
    CHECK(editor.duration() == 0 && !editor.dirty() && editor.canRedo());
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
    CHECK(magic.phase() == MagicController::Idle && editor.duration() == 0 && !editor.dirty());

    // Use a second controller to make stale-document behavior independent of the
    // just-cancelled process's shutdown timing.
    begin(parallel, MagicController::Codex, u"fixture-success"_s);
    CHECK(reviewing(parallel));
    CHECK(other.setSequenceProfile(640, 360, 24, false));
    CHECK(parallel.phase() == MagicController::Failed && !parallel.apply() && other.duration() == 0 && other.undoSteps() == 1);
    CHECK(savedFile.open(QIODevice::ReadOnly) && savedFile.readAll() == savedBytes);

    MagicController local(editor, options);
    local.start(MagicController::Local, {}, {}, {});
    local.cancel();
    CHECK(local.phase() == MagicController::Idle && !editor.dirty() && editor.duration() == 0);
    local.start(MagicController::Local, {}, {}, {});
    CHECK(reviewing(local) && !editor.dirty() && editor.duration() == 0);
    CHECK(local.apply() && editor.undoSteps() == 1 && editor.duration() > 0);
    qInfo() << "Private MCP drafts verified for Claude, Codex and local Quick Edit.";
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    if (app.arguments().size() > 1)
        return fixture(app.arguments().mid(1));
    QCoreApplication::setOrganizationName(u"Editroom Magic regression"_s);
    QCoreApplication::setApplicationName(u"Editroom Magic regression"_s);
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir directory;
    if (!directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    return verify(directory, app.applicationFilePath()) ? 0 : 1;
}
