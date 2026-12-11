#include "agent_connect.hpp"

#include "mcp.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <toml.hpp>

#include <optional>

using namespace Qt::StringLiterals;

namespace AgentConnect {
namespace {

const QString serverName = u"editroom"_s;
const QString ownership = u"editroom.windows.agent-connect.v1"_s;
const QString endpoint = u"http://127.0.0.1:%1/mcp"_s.arg(ER_MCP_PORT);

class Messages {
    Q_DECLARE_TR_FUNCTIONS(AgentConnect)
};

QString fileIn(const QString &directory, const QString &name)
{
    return QDir::isAbsolutePath(directory) ? QDir(directory).filePath(name) : QString{};
}

bool foundCli(const QString &name, const QString &fallback)
{
    return !QStandardPaths::findExecutable(name).isEmpty() ||
        (!fallback.isEmpty() && QFileInfo(fallback).isExecutable());
}

Client desktopClient(const QString &local, const QString &roaming)
{
    const QString relative = u"Claude/claude_desktop_config.json"_s;
    QStringList candidates{fileIn(local, relative), fileIn(roaming, relative)};
    const QDir packages(fileIn(local, u"Packages"_s));
    if (QDir::isAbsolutePath(local)) {
        for (const auto &family : packages.entryList({u"Claude_*"_s}, QDir::Dirs | QDir::NoDotAndDotDot))
            candidates.append(packages.filePath(family + u"/LocalCache/Roaming/"_s + relative));
    }
    candidates.removeAll(QString{});
    candidates.removeDuplicates();
    QStringList existing;
    for (const auto &candidate : candidates)
        if (QFileInfo(candidate).exists())
            existing.append(candidate);
    if (existing.size() == 1)
        return {Kind::ClaudeDesktop, existing.front()};
    if (existing.isEmpty()) {
        QStringList initialized;
        for (const auto &candidate : candidates)
            if (QFileInfo(candidate).absoluteDir().exists())
                initialized.append(candidate);
        if (initialized.size() == 1)
            return {Kind::ClaudeDesktop, initialized.front()};
    }
    return {Kind::ClaudeDesktop, {}, false, existing.size() > 1};
}

struct Contents {
    QByteArray bytes;
    bool exists = false;
    bool operator==(const Contents &) const = default;
};

std::optional<Contents> readFile(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink())
        return std::nullopt;
    if (!info.exists())
        return Contents{};
    QFile file(path);
    if (!info.isFile() || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return std::nullopt;
    return Contents{std::move(bytes), true};
}

QByteArray newline(const QByteArray &bytes)
{
    const auto at = bytes.indexOf('\n');
    return at > 0 && bytes[at - 1] == '\r' ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
}

// QJsonDocument validates JSON; offsets let us edit only members owned by Editroom.
struct Member {
    QString name;
    qsizetype leading, value, end;
    qsizetype before, after;
};

qsizetype skipSpace(const QByteArray &bytes, qsizetype at)
{
    while (at < bytes.size() && QByteArrayView(" \t\r\n").contains(bytes[at]))
        ++at;
    return at;
}

qsizetype stringEnd(const QByteArray &bytes, qsizetype at)
{
    for (++at; at < bytes.size(); ++at) {
        if (bytes[at] == '\\')
            ++at;
        else if (bytes[at] == '"')
            return at + 1;
    }
    return bytes.size();
}

qsizetype valueEnd(const QByteArray &bytes, qsizetype at)
{
    if (bytes[at] == '"')
        return stringEnd(bytes, at);
    if (bytes[at] != '{' && bytes[at] != '[') {
        while (at < bytes.size() && !QByteArrayView(" \t\r\n,]}").contains(bytes[at]))
            ++at;
        return at;
    }
    int depth = 1;
    for (++at; at < bytes.size() && depth; ) {
        const char c = bytes[at];
        if (c == '"') {
            at = stringEnd(bytes, at);
            continue;
        }
        depth += (c == '{' || c == '[') - (c == '}' || c == ']');
        ++at;
    }
    return at;
}

QList<Member> members(const QByteArray &bytes, qsizetype opening)
{
    QList<Member> result;
    qsizetype previous = -1;
    for (qsizetype at = opening + 1; ; ) {
        const auto key = skipSpace(bytes, at);
        if (bytes[key] == '}')
            break;
        const auto afterKey = stringEnd(bytes, key);
        const auto name = QJsonDocument::fromJson('[' + bytes.mid(key, afterKey - key) + ']').array().at(0).toString();
        const auto value = skipSpace(bytes, skipSpace(bytes, afterKey) + 1);
        const auto end = valueEnd(bytes, value);
        const auto delimiter = skipSpace(bytes, end);
        const auto comma = bytes[delimiter] == ',' ? delimiter : qsizetype(-1);
        result.append({name, at, value, end, previous, comma});
        if (comma < 0)
            break;
        previous = comma;
        at = comma + 1;
    }
    return result;
}

QList<Member> named(const QList<Member> &all, const QString &key)
{
    QList<Member> matches;
    for (const auto &member : all)
        if (member.name.compare(key, Qt::CaseInsensitive) == 0)
            matches.append(member);
    return matches;
}

void removeMember(QByteArray &bytes, const Member &item)
{
    const auto first = item.after < 0 && item.before >= 0 ? item.before : item.leading;
    const auto end = item.after >= 0 ? item.after + 1 : item.end;
    bytes.remove(first, end - first);
}

QJsonObject entryFor(Kind kind, const QString &executable, bool createdMap)
{
    const auto mark = createdMap ? ownership + u".map"_s : ownership;
    if (kind == Kind::ClaudeDesktop) {
        return {{u"command"_s, QDir::toNativeSeparators(executable)},
                {u"args"_s, QJsonArray{u"--mcp"_s, u"--mcp-port"_s, QString::number(ER_MCP_PORT)}},
                {u"env"_s, QJsonObject{{u"EDITROOM_MCP_REGISTRATION"_s, mark}}}};
    }
    return {{u"type"_s, u"http"_s}, {u"url"_s, endpoint},
            {u"headers"_s, QJsonObject{{u"X-Editroom-Registration"_s, mark}}}};
}

std::optional<bool> ownedJson(Kind kind, const QJsonObject &entry)
{
    const QString command = QDir::fromNativeSeparators(entry.value(u"command"_s).toString());
    if (kind == Kind::ClaudeDesktop && (!QDir::isAbsolutePath(command) ||
        QFileInfo(command).fileName().compare(u"editroom_qt.exe"_s, Qt::CaseInsensitive) != 0))
        return std::nullopt;
    for (const bool created : {false, true})
        if (entry == entryFor(kind, command, created))
            return created;
    return std::nullopt;
}

struct Edit {
    State state;
    QByteArray bytes;
};

Edit jsonEdit(Kind kind, const Contents &original, const QString &executable, std::optional<bool> enable)
{
    // Preserve existing UTF-8 BOMs, if any, and every unrelated byte.
    QByteArray bytes = original.exists ? original.bytes : QByteArrayLiteral("{}\n");
    const qsizetype bom = bytes.startsWith("\xef\xbb\xbf") ? 3 : 0;
    const auto root = QJsonDocument::fromJson(bytes.mid(bom));
    if (!root.isObject())
        return {State::Invalid, {}};
    const auto opening = skipSpace(bytes, bom);
    const auto fields = members(bytes, opening);
    const auto possible = named(fields, u"mcpServers"_s);
    if (possible.size() > 1 || (!possible.isEmpty() && possible.front().name != u"mcpServers"_s))
        return {State::Conflict, {}};
    const auto map = root.object().value(u"mcpServers"_s);
    if (!map.isUndefined() && !map.isObject())
        return {State::Conflict, {}};
    const auto serverFields = possible.isEmpty() ? QList<Member>{} : members(bytes, possible.front().value);
    const auto servers = named(serverFields, serverName);
    if (servers.isEmpty()) {
        if (enable.value_or(false)) {
            const auto serialized = QJsonDocument(entryFor(kind, executable, possible.isEmpty())).toJson(QJsonDocument::Compact);
            const auto insert = QByteArrayLiteral("\"editroom\": ") + serialized;
            if (possible.isEmpty())
                bytes.insert(opening + 1, QByteArrayLiteral("\"mcpServers\": {") + insert + '}' + (fields.isEmpty() ? "" : ","));
            else
                bytes.insert(possible.front().value + 1, insert + (serverFields.isEmpty() ? "" : ","));
        }
        return {State::Ready, bytes};
    }
    const auto existing = map.toObject().value(serverName).toObject();
    const auto owned = ownedJson(kind, existing);
    if (servers.size() != 1 || servers.front().name != serverName || !owned)
        return {State::Conflict, {}};
    const auto entry = servers.front();
    const auto wanted = entryFor(kind, executable, *owned);
    const auto state = existing == wanted ? State::Configured : State::Repair;
    if (enable && !*enable)
        removeMember(bytes, *owned && serverFields.size() == 1 ? possible.front() : entry);
    else if (enable && state == State::Repair)
        bytes.replace(entry.value, entry.end - entry.value, QJsonDocument(wanted).toJson(QJsonDocument::Compact));
    return {state, bytes};
}

QByteArray tomlBlock(const QByteArray &eol)
{
    QByteArray block = "\n# Begin Editroom MCP registration\n[mcp_servers.editroom]\nurl = \"" + endpoint.toUtf8()
        + "\"\nstartup_timeout_sec = 30\ntool_timeout_sec = 300\n# End Editroom MCP registration\n";
    return block.replace("\n", eol);
}

Edit tomlEdit(const Contents &original, std::optional<bool> enable)
{
    const auto &bytes = original.bytes;
    try {
        const auto parsed = toml::parse(std::string_view(bytes.constData(), size_t(bytes.size())));
        const auto *servers = parsed.get("mcp_servers");
        if (servers && !servers->is_table())
            return {State::Conflict, {}};
        const toml::node *entry = nullptr;
        if (servers) {
            for (const auto &[key, value] : *servers->as_table()) {
                const auto keyText = QString::fromUtf8(key.str().data(), qsizetype(key.str().size()));
                if (keyText.compare(serverName, Qt::CaseInsensitive) == 0) {
                    if (keyText != serverName || entry)
                        return {State::Conflict, {}};
                    entry = &value;
                }
            }
        }
        if (!entry) {
            if (servers && servers->as_table()->is_inline())
                return {State::Conflict, {}};
            if (!enable.value_or(false))
                return {State::Ready, bytes};
            return {State::Ready, bytes + tomlBlock(newline(bytes))};
        }
        const auto *table = entry->as_table();
        if (!table || table->size() != 3 || (*table)["url"].value_or("") != endpoint.toStdString() ||
            (*table)["startup_timeout_sec"].value_or(0) != 30 || (*table)["tool_timeout_sec"].value_or(0) != 300)
            return {State::Conflict, {}};
        for (const auto &eol : {QByteArrayLiteral("\n"), QByteArrayLiteral("\r\n")}) {
            const auto block = tomlBlock(eol);
            const auto from = bytes.indexOf(block);
            const auto header = block.indexOf("[mcp_servers.editroom]");
            if (from < 0 || bytes.indexOf(block, from + 1) >= 0 ||
                entry->source().begin.line != bytes.left(from + header).count('\n') + 1)
                continue;
            auto changed = bytes;
            if (enable && !*enable)
                changed.remove(from, block.size());
            return {State::Configured, changed};
        }
        return {State::Conflict, {}};
    } catch (const toml::parse_error &) {
        return {State::Invalid, {}};
    }
}

Edit plan(const Client &client, const Contents &contents, const QString &executable,
          std::optional<bool> enable = std::nullopt)
{
    return client.kind == Kind::Codex ? tomlEdit(contents, enable) : jsonEdit(client.kind, contents, executable, enable);
}

} // namespace

QList<Client> discover()
{
    const QString local = qEnvironmentVariable("LOCALAPPDATA"), roaming = qEnvironmentVariable("APPDATA");
    const QString user = QDir::homePath();
    QString claude = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    if (claude.isEmpty())
        claude = user;
    QString codex = qEnvironmentVariable("CODEX_HOME");
    if (codex.isEmpty())
        codex = fileIn(user, u".codex"_s);
    const QString claudeFile = fileIn(claude, u".claude.json"_s);
    const QString codexFile = fileIn(codex, u"config.toml"_s);
    return {desktopClient(local, roaming),
            {Kind::ClaudeCode, claudeFile, QFileInfo::exists(claudeFile) ||
                foundCli(u"claude.exe"_s, fileIn(user, u".local/bin/claude.exe"_s)) ||
                foundCli(u"claude.cmd"_s, fileIn(roaming, u"npm/claude.cmd"_s))},
            {Kind::Codex, codexFile, QFileInfo::exists(codexFile) ||
                foundCli(u"codex.exe"_s, fileIn(local, u"Programs/OpenAI/Codex/bin/codex.exe"_s))}};
}

QString nativeCli(Kind kind)
{
    const auto program = kind == Kind::ClaudeCode ? u"claude.exe"_s : u"codex.exe"_s;
    if (kind == Kind::ClaudeDesktop)
        return {};
    const auto path = QStandardPaths::findExecutable(program);
    if (!path.isEmpty())
        return path;
    const auto fallback = kind == Kind::ClaudeCode
        ? fileIn(QDir::homePath(), u".local/bin/claude.exe"_s)
        : fileIn(qEnvironmentVariable("LOCALAPPDATA"), u"Programs/OpenAI/Codex/bin/codex.exe"_s);
    return QFileInfo(fallback).isExecutable() ? fallback : QString{};
}

QString name(Kind kind)
{
    switch (kind) {
    case Kind::ClaudeDesktop: return u"Claude Desktop"_s;
    case Kind::ClaudeCode: return u"Claude Code"_s;
    case Kind::Codex: return u"Codex"_s;
    }
    return {};
}

State status(const Client &client, const QString &executable)
{
    if (client.ambiguous)
        return State::Conflict;
    if (!client.available || client.file.isEmpty())
        return State::Unavailable;
    const auto contents = readFile(client.file);
    return contents ? plan(client, *contents, executable).state : State::Invalid;
}

bool change(const Client &client, const QString &executable, quint16 activePort, bool enabled, QString &error)
{
    error.clear();
    const auto fail = [&](const QString &text) { error = text; return false; };
    if (client.ambiguous)
        return fail(Messages::tr("More than one Claude Desktop configuration was found."));
    if (!client.available || !QDir::isAbsolutePath(client.file))
        return fail(Messages::tr("The client configuration is unavailable."));
    if (enabled && activePort != ER_MCP_PORT)
        return fail(Messages::tr("Enable External Agents on the default MCP port before connecting a client."));
    if (enabled && client.kind == Kind::ClaudeDesktop &&
        (!QDir::isAbsolutePath(executable) || !QFileInfo(executable).isFile()))
        return fail(Messages::tr("The Editroom executable is unavailable."));
    const auto directory = QFileInfo(client.file).absolutePath();
    if (!enabled && !QDir(directory).exists())
        return true;
    if (!QDir().mkpath(directory))
        return fail(Messages::tr("The client configuration directory could not be created."));
    QLockFile lock(client.file + u".editroom.lock"_s);
    if (!lock.tryLock(0))
        return fail(Messages::tr("The client configuration is busy or cannot be locked."));
    const auto original = readFile(client.file);
    if (!original)
        return fail(Messages::tr("The client configuration could not be read safely."));
    const auto edit = plan(client, *original, executable, enabled);
    if (edit.state == State::Conflict)
        return fail(Messages::tr("This client has a conflicting Editroom entry or configuration format."));
    if (edit.state == State::Invalid)
        return fail(Messages::tr("The client configuration is invalid or unreadable."));
    if (edit.bytes == original->bytes || (!enabled && edit.state == State::Ready))
        return true;
    const auto after = plan(client, Contents{edit.bytes, true}, executable).state;
    if (after != (enabled ? State::Configured : State::Ready))
        return fail(Messages::tr("The client configuration cannot be changed without altering other settings."));
    QSaveFile file(client.file);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(edit.bytes) != edit.bytes.size())
        return fail(Messages::tr("The client configuration could not be written."));
    if (readFile(client.file) != original)
        return fail(Messages::tr("The client configuration changed. Refresh and try again."));
    if (!file.commit())
        return fail(Messages::tr("The client configuration could not be replaced."));
    return true;
}

} // namespace AgentConnect
