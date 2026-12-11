#include "agent_connect.hpp"
#include "editor.hpp"
#include "mcp.hpp"
#include "preview.hpp"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLockFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <cstdlib>

using namespace Qt::StringLiterals;
using namespace AgentConnect;
using namespace McpTest;

namespace {
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return false; } } while (false)

bool write(const QString &path, const QByteArray &bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray read(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

QJsonObject jsonServer(const QString &path)
{
    return QJsonDocument::fromJson(read(path)).object().value(u"mcpServers"_s).toObject().value(u"editroom"_s).toObject();
}

QProcessEnvironment cliEnvironment(const QString &directory)
{
    QProcessEnvironment env;
    for (const char *key : {"SYSTEMROOT", "WINDIR", "COMSPEC", "PATH", "PATHEXT", "PROGRAMDATA", "PROGRAMFILES",
                           "APPDATA", "LOCALAPPDATA", "CLAUDE_CONFIG_DIR", "CODEX_HOME"}) {
        if (qEnvironmentVariableIsSet(key))
            env.insert(QString::fromLatin1(key), qEnvironmentVariable(key));
    }
    env.insert(u"USERPROFILE"_s, QDir::toNativeSeparators(directory));
    env.insert(u"TEMP"_s, QDir::toNativeSeparators(directory));
    env.insert(u"TMP"_s, QDir::toNativeSeparators(directory));
    env.insert(u"CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC"_s, u"1"_s);
    return env;
}

bool checkCli(const QByteArray &variable, const QStringList &arguments, const QString &directory)
{
    const QString program = qEnvironmentVariable(variable.constData());
    if (program.isEmpty())
        return true;
    QProcess process;
    process.setProcessEnvironment(cliEnvironment(directory));
    process.setWorkingDirectory(directory);
    process.start(program, arguments);
    CHECK(waitFor([&] { return process.state() == QProcess::NotRunning; }, 30000));
    const auto output = process.readAllStandardOutput();
    CHECK(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0);
    CHECK(output.contains("http://127.0.0.1:47920/mcp"));
    if (variable == "EDITROOM_AGENT_TEST_CLAUDE") {
        bool connected = false;
        for (const auto &line : output.split('\n')) {
            if (line.trimmed().startsWith("Status:") && line.trimmed().endsWith(" Connected")) {
                qInfo().noquote() << line.trimmed();
                connected = true;
            }
        }
        CHECK(connected);
    }
    qInfo() << variable << "read the isolated Editroom user entry";
    return true;
}

bool checkCodexDiscovery(const QString &directory)
{
    const QString program = qEnvironmentVariable("EDITROOM_AGENT_TEST_CODEX");
    if (program.isEmpty())
        return true;
    QProcess process;
    process.setProcessEnvironment(cliEnvironment(directory));
    process.setWorkingDirectory(directory);
    process.start(program, {u"app-server"_s, u"--listen"_s, u"stdio://"_s});
    CHECK(process.waitForStarted());
    const auto send = [&](QByteArray line) { line += '\n'; return process.write(line) == line.size(); };
    const auto response = [&](int id) {
        QJsonObject reply;
        waitFor([&] {
            while (process.canReadLine()) {
                const auto line = QJsonDocument::fromJson(process.readLine()).object();
                if (line.value(u"id"_s).toInt(-1) == id) {
                    reply = line;
                    return true;
                }
            }
            return process.state() == QProcess::NotRunning;
        }, 30000);
        return reply;
    };
    CHECK(send(rpc(1, u"initialize"_s, {{u"clientInfo"_s, QJsonObject{
        {u"name"_s, u"editroom_agent_test"_s}, {u"title"_s, u"Editroom agent test"_s}, {u"version"_s, u"1"_s}}}})));
    CHECK(!result(response(1)).isEmpty());
    CHECK(send(rpc(-1, u"initialized"_s)));
    CHECK(send(rpc(2, u"mcpServerStatus/list"_s, {{u"serverName"_s, u"editroom"_s}, {u"detail"_s, u"toolsAndAuthOnly"_s}})));
    const auto status = response(2);
    bool found = false;
    for (const auto &value : result(status).value(u"data"_s).toArray()) {
        const auto server = value.toObject();
        if (server.value(u"name"_s) == u"editroom"_s)
            found = server.value(u"tools"_s).toObject().contains(u"get_project"_s);
    }
    if (!found)
        qCritical().noquote() << status << process.readAllStandardError();
    CHECK(found);
    process.closeWriteChannel();
    CHECK(waitFor([&] { return process.state() == QProcess::NotRunning; }));
    qInfo() << "Codex app-server discovered get_project over Editroom HTTP.";
    return true;
}

bool bridgeReadsProject(const QJsonObject &entry, const QJsonObject &expected)
{
    QStringList args;
    for (const auto &arg : entry.value(u"args"_s).toArray())
        args.append(arg.toString());
    QProcess process;
    process.start(entry.value(u"command"_s).toString(), args);
    CHECK(process.waitForStarted());
    const auto send = [&](QByteArray line) {
        line += '\n';
        return process.write(line) == line.size();
    };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && result(readLine(process)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/call"_s, tool(u"get_project"_s))));
    CHECK(content(readLine(process)) == expected);
    process.closeWriteChannel();
    CHECK(waitFor([&] { return process.state() == QProcess::NotRunning; }));
    CHECK(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0);
    return true;
}

bool verify(const QTemporaryDir &temp, const QString &app)
{
    const auto roaming = temp.filePath(u"漫游 用户"_s);
    const auto local = temp.filePath(u"本地 用户"_s);
    const auto claudeDir = temp.filePath(u"Claude 项目之外"_s);
    const auto codexDir = temp.filePath(u"Codex 全局"_s);
    CHECK(_wputenv_s(L"APPDATA", roaming.toStdWString().c_str()) == 0);
    CHECK(_wputenv_s(L"LOCALAPPDATA", local.toStdWString().c_str()) == 0);
    CHECK(_wputenv_s(L"CLAUDE_CONFIG_DIR", claudeDir.toStdWString().c_str()) == 0);
    CHECK(_wputenv_s(L"CODEX_HOME", codexDir.toStdWString().c_str()) == 0);
    CHECK(qEnvironmentVariable("APPDATA") == roaming && qEnvironmentVariable("LOCALAPPDATA") == local);
    CHECK(qEnvironmentVariable("CLAUDE_CONFIG_DIR") == claudeDir && qEnvironmentVariable("CODEX_HOME") == codexDir);
    const QString relative = u"/Claude/claude_desktop_config.json"_s;
    const QString desktop = local + relative;
    const QString claude = claudeDir + u"/.claude.json"_s;
    const QString codex = codexDir + u"/config.toml"_s;
    const QByteArray desktopOriginal = "{\r\n  \"mcpServers\": { \"personal\": {\"command\":\"personal.exe\", \"env\": {\"KEEP\":\"fixture\"}} },\r\n  \"preference\": [1, 2]\r\n}\r\n";
    const QByteArray claudeOriginal = "{\r\n  \"projects\": {\"C:/other\": {\"mcpServers\": {\"editroom\": {\"type\":\"http\",\"url\":\"http://127.0.0.1:9/mcp\"}}}},\r\n  \"unrelated\": { \"fixture\": true }\r\n}\r\n";
    const QByteArray codexOriginal = "# keep\r\n[projects.'C:/other']\r\ntrust_level = 'trusted'\r\n[mcp_servers.personal]\r\nurl = 'http://127.0.0.1:9/mcp'";
    CHECK(write(desktop, desktopOriginal) && write(claude, claudeOriginal) && write(codex, codexOriginal));
    const auto clients = discover();
    CHECK(clients.size() == 3 && clients[0].file == desktop && clients[1].file == claude && clients[2].file == codex);

    EditorController editor(std::make_shared<PreviewStore>());
    QTcpServer occupyingPort;
    CHECK(occupyingPort.listen(QHostAddress::LocalHost, ER_MCP_PORT));
    editor.startMcp();
    CHECK(editor.mcpEnabled() && editor.mcpEndpoint().port() != ER_MCP_PORT);
    CHECK(!editor.agentConnections().last().toMap().value(u"canConnect"_s).toBool());
    CHECK(!editor.configureAgent(u"Codex"_s, true).isEmpty() && read(codex) == codexOriginal);
    editor.setMcpEnabled(false);
    occupyingPort.close();
    editor.setMcpEnabled(true);
    CHECK(editor.mcpEndpoint().port() == ER_MCP_PORT);
    const auto initial = editor.agentConnections();
    CHECK(initial.size() == 3 && initial.first().toMap().value(u"canConnect"_s).toBool());
    QString error;
    const auto registerClient = [&](const Client &client) {
        return client.kind == Kind::ClaudeDesktop ? change(client, app, ER_MCP_PORT, true, error)
                                                  : editor.configureAgent(name(client.kind), true).isEmpty();
    };
    for (const auto &client : clients) {
        CHECK(registerClient(client));
        const auto bytes = read(client.file);
        CHECK(status(client, app) == State::Configured);
        CHECK(registerClient(client) && read(client.file) == bytes);
    }
    CHECK(editor.configureAgent(u"Claude Desktop"_s, false).isEmpty() && read(desktop) == desktopOriginal);
    CHECK(editor.configureAgent(u"Claude Code"_s, false).isEmpty() && read(claude) == claudeOriginal);
    CHECK(editor.configureAgent(u"Codex"_s, false).isEmpty() && read(codex) == codexOriginal);
    for (const auto &client : clients)
        CHECK(registerClient(client));
    CHECK(checkCli("EDITROOM_AGENT_TEST_CLAUDE", {u"mcp"_s, u"get"_s, u"editroom"_s}, temp.path()));
    CHECK(checkCli("EDITROOM_AGENT_TEST_CODEX", {u"mcp"_s, u"get"_s, u"editroom"_s, u"--json"_s}, temp.path()));
    CHECK(checkCodexDiscovery(temp.path()));
    const QUrl endpoint(jsonServer(claude).value(u"url"_s).toString());
    CHECK(endpoint == editor.mcpEndpoint() && read(codex).contains(endpoint.toString().toUtf8()));
    McpClient http(endpoint);
    CHECK(http.initialize());
    const auto project = content(http.call(u"get_project"_s));
    CHECK(project.contains(u"sequence"_s));
    // Relocation updates the exact owned entry. Run the real bridge from the new
    // path, with spaces and Unicode passed as an executable argument by Qt.
    const auto relocated = temp.filePath(u"新 便携包/bin/editroom_qt.exe"_s);
    const QDir relocatedBin = QFileInfo(relocated).absoluteDir();
    CHECK(QDir().mkpath(relocatedBin.path()) && QFile::copy(app, relocated));
    for (const auto &dll : QFileInfo(app).absoluteDir().entryInfoList({u"*.dll"_s}, QDir::Files))
        CHECK(QFile::copy(dll.absoluteFilePath(), relocatedBin.filePath(dll.fileName())));
    CHECK(status(clients[0], relocated) == State::Repair);
    CHECK(change(clients[0], relocated, ER_MCP_PORT, true, error));
    CHECK(bridgeReadsProject(jsonServer(desktop), project));
    CHECK(http.end());

    const auto beforeBusy = read(codex);
    QLockFile busy(codex + u".editroom.lock"_s);
    CHECK(busy.tryLock(0));
    CHECK(!change(clients[2], app, ER_MCP_PORT, false, error) && read(codex) == beforeBusy);
    busy.unlock();
    CHECK(editor.configureAgent(u"Claude Desktop"_s, false).isEmpty() && read(desktop) == desktopOriginal);
    // A client may add its own state while reading the registration. Preserve
    // that state and a server added alongside Editroom after registration.
    auto updatedClaude = QJsonDocument::fromJson(read(claude)).object();
    auto servers = updatedClaude.value(u"mcpServers"_s).toObject();
    servers.insert(u"other"_s, QJsonObject{{u"type"_s, u"http"_s}, {u"url"_s, u"http://127.0.0.1:9/mcp"_s}});
    updatedClaude.insert(u"mcpServers"_s, servers);
    CHECK(write(claude, QJsonDocument(updatedClaude).toJson()));
    servers.remove(u"editroom"_s);
    updatedClaude.insert(u"mcpServers"_s, servers);
    CHECK(editor.configureAgent(u"Claude Code"_s, false).isEmpty() &&
        QJsonDocument::fromJson(read(claude)).object() == updatedClaude);
    CHECK(editor.configureAgent(u"Codex"_s, false).isEmpty() && read(codex) == codexOriginal);
    CHECK(editor.configureAgent(u"Codex"_s, false).isEmpty() && read(codex) == codexOriginal);

    const QByteArray duplicate = "{\"mcpServers\":{\"editroom\":{},\"edit\\u0072oom\":{}}}";
    CHECK(write(desktop, duplicate));
    CHECK(status(clients[0], app) == State::Conflict && !change(clients[0], app, ER_MCP_PORT, false, error));
    CHECK(!change(clients[0], app, ER_MCP_PORT, true, error) && read(desktop) == duplicate);
    const QByteArray dotted = "mcp_servers.\"editroom\".url = 'https://example.invalid/mcp'\n";
    CHECK(write(codex, dotted));
    CHECK(status(clients[2], app) == State::Conflict && !change(clients[2], app, ER_MCP_PORT, true, error) && read(codex) == dotted);
    CHECK(write(claude, "{") && status(clients[1], app) == State::Invalid);
    CHECK(!change(clients[1], app, ER_MCP_PORT, true, error) && read(claude) == "{");
    CHECK(write(roaming + relative, "{}") && discover().first().ambiguous);
    CHECK(!editor.configureAgent(u"Claude Desktop"_s, true).isEmpty() && read(desktop) == duplicate);

    CHECK(write(codex, codexOriginal));
    editor.setMcpEnabled(false);
    CHECK(!editor.configureAgent(u"Codex"_s, true).isEmpty() && read(codex) == codexOriginal);
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(u"Editroom AgentConnect test"_s);
    QCoreApplication::setOrganizationName(u"Editroom AgentConnect test"_s);
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir temp(QDir::temp().filePath(u"editroom-agent-配置 路径-XXXXXX"_s));
    if (!temp.isValid() || app.arguments().size() != 2)
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.filePath(u"preferences"_s));
    return verify(temp, QFileInfo(app.arguments().at(1)).absoluteFilePath()) ? 0 : 1;
}
