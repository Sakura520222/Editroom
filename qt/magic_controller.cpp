#include "magic_controller.hpp"

#include "agent_connect.hpp"
#include "editor.hpp"
#include "magic_references.hpp"
#include "mcp.hpp"
#include "preview.hpp"
#include "speech_library.hpp"

extern "C" {
#include "project_internal.h"
#include "track_edit.h"
}

#include <QDir>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <qt_windows.h>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace Qt::StringLiterals;

namespace {
constexpr qsizetype maxOutput = 16 * 1024 * 1024;
const auto codexDraftName = u"editroom_magic"_s;

QString providerName(MagicController::Provider provider)
{
    return provider == MagicController::ClaudeCode ? u"Claude Code"_s : u"Codex"_s;
}

bool providerAvailable(MagicController::Provider provider, const QByteArray &help)
{
    if (provider == MagicController::ClaudeCode)
        return help.contains("--strict-mcp-config") && help.contains("stream-json") &&
            help.contains("--no-session-persistence") && help.contains("--tools");
    return help.contains("--json") && help.contains("--ephemeral") && help.contains("--skip-git-repo-check");
}

QString quoted(const QString &text)
{
    const auto array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

QStringList runArguments(MagicController::Provider provider, const QString &url, const QString &model,
                         const QString &effort, const QStringList &codexServers)
{
    QStringList args;
    if (provider == MagicController::ClaudeCode) {
        const QJsonObject server{{u"type"_s, u"http"_s}, {u"url"_s, url}};
        const QJsonObject config{{u"mcpServers"_s, QJsonObject{{u"editroom"_s, server}}}};
        args = {u"-p"_s, u"--output-format"_s, u"stream-json"_s, u"--verbose"_s,
                u"--no-session-persistence"_s, u"--strict-mcp-config"_s, u"--mcp-config"_s,
                QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Compact)), u"--tools"_s, QString{}};
        if (!effort.isEmpty())
            args << u"--effort"_s << effort;
    } else {
        QString config = u"mcp_servers={%1={url=\"%2\",startup_timeout_sec=30,tool_timeout_sec=300}"_s.arg(codexDraftName, url);
        for (const auto &name : codexServers)
            config += u",%1={enabled=false}"_s.arg(quoted(name));
        config += u'}';
        args = {u"exec"_s, u"--json"_s, u"--ephemeral"_s, u"--skip-git-repo-check"_s,
                u"-c"_s, u"features.plugins=false"_s, u"-c"_s, config};
        if (!effort.isEmpty())
            args << u"-c"_s << u"model_reasoning_effort=\"%1\""_s.arg(effort);
    }
    if (!model.isEmpty())
        args << u"--model"_s << model;
    if (provider == MagicController::Codex)
        args << u"-"_s;
    return args;
}

HANDLE startJob(const QProcess &child)
{
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job)
        return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(child.processId()));
    const bool assigned = process &&
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        AssignProcessToJobObject(job, process);
    if (process)
        CloseHandle(process);
    if (!assigned) {
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

const auto brief = u"Use only the Editroom MCP tools for this edit. This URL is a private draft of the open project. "
    "Read get_project and list_media first. Inspect material with Editroom tools when needed. "
    "Make the requested edits with MCP tool calls. Leave unrelated clips alone and do not open or write project files directly. "
    "The person will preview the draft before deciding whether to apply it. Briefly summarize your changes.\n\n"
    "Editing request:\n"_s;

QByteArray appServerRequest(const QString &method, int id = -1, const QJsonObject &params = {})
{
    QJsonObject request{{u"jsonrpc"_s, u"2.0"_s}, {u"method"_s, method}};
    if (id >= 0)
        request.insert(u"id"_s, id);
    if (!params.isEmpty())
        request.insert(u"params"_s, params);
    return QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
}
} // namespace

MagicController::MagicController(EditorController &editor, MagicOptions options)
    : QObject(&editor), editor_(&editor), options_(std::move(options))
{
    process_.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) { a->flags |= CREATE_NO_WINDOW; });
    deadline_.setSingleShot(true);
    poll_.setInterval(30);
    connect(&deadline_, &QTimer::timeout, this, [this] { fail(tr("The provider stopped responding. Draft discarded.")); });
    connect(&poll_, &QTimer::timeout, this, &MagicController::pollLocal);
    connect(&process_, &QProcess::started, this, [this] {
        processJob_ = startJob(process_);
        if (command_ == Command::Config) {
            const auto request = appServerRequest(u"initialize"_s, 1, {{u"clientInfo"_s, QJsonObject{
                {u"name"_s, u"editroom_magic"_s}, {u"title"_s, u"Editroom Magic"_s}, {u"version"_s, u"1"_s}}}});
            if (process_.write(request) != request.size())
                fail(tr("The provider configuration could not be read safely."));
            return;
        }
        if (command_ == Command::Run) {
            const auto route = provider_ == Codex ? u"Use the MCP server named %1.\n\n"_s.arg(codexDraftName) : QString{};
            auto request = route.toUtf8();
            if (!references_.isEmpty()) {
                request += "Resolved project references (metadata, use the IDs in Editroom MCP):\n";
                request += QJsonDocument(references_).toJson(QJsonDocument::Compact);
                request += "\n\n";
            }
            request += (brief + prompt_).toUtf8();
            if (process_.write(request) != request.size()) {
                fail(tr("The request could not be sent to the provider."));
                return;
            }
            recordPrompt();
        }
        process_.closeWriteChannel();
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, &MagicController::consume);
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        const auto data = process_.readAllStandardError();
        if (errors_.size() < 4096)
            errors_.append(data.left(4096 - errors_.size()));
    });
    connect(&process_, &QProcess::finished, this, &MagicController::finished);
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!stopping_ && error == QProcess::FailedToStart)
            fail(tr("The provider executable could not be started."));
    });
    connect(&editor, &EditorController::documentChanged, this, [this] {
        if (requestedEdit_ && !current())
            fail(tr("The original project changed. Draft discarded."));
    });
}

MagicController::~MagicController()
{
    stopWork();
    if (process_.state() != QProcess::NotRunning)
        process_.waitForFinished(1500);
}

QUrl MagicController::preview() const { return previewReserved_ ? draft_->previewSource() : QUrl{}; }
QImage MagicController::previewImage() const { return previewReserved_ ? draft_->m_preview->frame() : QImage{}; }
double MagicController::time() const { return previewReserved_ ? draft_->time() : 0; }
bool MagicController::playing() const { return previewReserved_ && draft_->playing(); }
bool MagicController::canUndo() const { return previewReserved_ && draft_->canUndo(); }
bool MagicController::canRedo() const { return previewReserved_ && draft_->canRedo(); }
bool MagicController::canApply() const { return previewReserved_ && draft_->m_revision != initialRevision_; }
double MagicController::duration() const { return draft_ ? draft_->duration() : 0; }
int MagicController::clipCount() const { return draft_ ? int(draft_->m_project->clips->len) : 0; }

QVariantList MagicController::history() const
{
    QVariantList result;
    if (!editor_)
        return result;
    auto *entries = er_project_magic_history(editor_->m_project.get());
    for (guint i = 0; entries && i < json_array_get_length(entries) && result.size() < 20; ++i) {
        auto *node = json_array_get_element(entries, i);
        if (!JSON_NODE_HOLDS_OBJECT(node))
            continue;
        auto *entry = json_node_get_object(node);
        auto *prompt = json_object_get_member(entry, "text");
        if (!prompt || json_node_get_value_type(prompt) != G_TYPE_STRING)
            continue;
        const auto text = QString::fromUtf8(json_node_get_string(prompt));
        if (!text.trimmed().isEmpty())
            result.append(QVariantMap{{u"text"_s, text}});
    }
    return result;
}

void MagicController::recordPrompt()
{
    const auto prompt = prompt_.trimmed();
    if (prompt.isEmpty())
        return;
    std::unique_ptr<JsonArray, decltype(&json_array_unref)> entries(json_array_new(), json_array_unref);
    auto *entry = json_object_new();
    json_object_set_string_member(entry, "text", prompt.toUtf8().constData());
    json_object_set_string_member(entry, "tab", provider_ == Local ? "local" : provider_ == ClaudeCode ? "claude" : "chatgpt");
    json_object_set_double_member(entry, "date", QDateTime::currentMSecsSinceEpoch() / 1000.0 - 978307200);
    json_array_add_object_element(entries.get(), entry);
    auto *old = er_project_magic_history(editor_->m_project.get());
    for (guint i = 0; old && i < json_array_get_length(old) && json_array_get_length(entries.get()) < 20; ++i) {
        auto *node = json_array_get_element(old, i);
        auto *previous = JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : nullptr;
        auto *value = previous ? json_object_get_member(previous, "text") : nullptr;
        if (value && json_node_get_value_type(value) == G_TYPE_STRING &&
            QString::fromUtf8(json_node_get_string(value)) != prompt)
            json_array_add_element(entries.get(), json_node_copy(node));
    }
    editor_->updateMagicHistory(entries.get());
    Q_EMIT changed();
}

QStringList MagicController::referenceChoices(const QString &prefix) const
{
    return editor_ ? magicReferenceChoices(*editor_->m_project, prefix) : QStringList{};
}

bool MagicController::current() const
{
    return editor_ && origin_ == editor_->m_documentToken && generation_ == editor_->m_modelGeneration && !editor_->importing();
}

void MagicController::probe(int provider)
{
    if (phase_ == Checking || phase_ == Editing || phase_ == Review || provider < Local || provider > Codex)
        return;
    if (provider == Local) {
        phase_ = Idle;
        status_ = tr("Local Quick Edit uses the existing automatic recipe.");
        Q_EMIT changed();
    } else {
        beginProbe(Provider(provider), false);
    }
}

void MagicController::start(int provider, const QString &request, const QString &model, const QString &effort)
{
    if (!editor_ || process_.state() != QProcess::NotRunning || phase_ == Checking ||
        phase_ == Editing || phase_ == Review || provider < Local || provider > Codex)
        return;
    if (editor_->importing()) {
        fail(tr("Wait for the current import to finish."));
        return;
    }
    if (provider != Local && request.trimmed().isEmpty()) {
        fail(tr("Enter an editing request."));
        return;
    }
    static const QRegularExpression modelName(u"^[A-Za-z0-9][A-Za-z0-9._:/-]{0,127}$"_s);
    if ((!model.isEmpty() && !modelName.match(model).hasMatch()) ||
        (!effort.isEmpty() && !QStringList{u"low"_s, u"medium"_s, u"high"_s}.contains(effort))) {
        fail(tr("Choose a valid model name and reasoning effort."));
        return;
    }
    origin_ = editor_->m_documentToken;
    generation_ = editor_->m_modelGeneration;
    prompt_ = request;
    references_ = magicReferences(*editor_->m_project, prompt_, editor_->time(), editor_->selectedClipId());
    model_ = model;
    effort_ = effort;
    reply_.clear();
    if (provider == Local) {
        requestedEdit_ = true;
        provider_ = Local;
        beginDraft();
    } else {
        beginProbe(Provider(provider), true);
    }
}

void MagicController::beginProbe(Provider provider, bool edit)
{
    if (process_.state() != QProcess::NotRunning) {
        status_ = tr("Wait for the previous provider process to stop.");
        Q_EMIT changed();
        return;
    }
    requestedEdit_ = edit;
    provider_ = provider;
    const auto kind = provider == ClaudeCode ? AgentConnect::Kind::ClaudeCode : AgentConnect::Kind::Codex;
    program_ = provider == ClaudeCode ? options_.claude : options_.codex;
    if (program_.isEmpty())
        program_ = AgentConnect::nativeCli(kind);
    if (program_.isEmpty()) {
        fail(tr("The native %1 CLI was not found.").arg(providerName(provider)));
        return;
    }
    directory_ = std::make_unique<QTemporaryDir>(options_.workingDirectoryTemplate.isEmpty()
        ? QDir::temp().filePath(u"editroom-magic-XXXXXX"_s) : options_.workingDirectoryTemplate);
    if (!directory_->isValid()) {
        fail(tr("A temporary Magic working directory could not be created."));
        return;
    }
    phase_ = Checking;
    status_ = tr("Checking %1 capability and sign-in…").arg(providerName(provider));
    Q_EMIT changed();
    spawn(Command::Help, provider == ClaudeCode ? QStringList{u"--help"_s} : QStringList{u"exec"_s, u"--help"_s});
}

void MagicController::spawn(Command command, const QStringList &arguments)
{
    stopping_ = false;
    command_ = command;
    output_.clear();
    errors_.clear();
    process_.setWorkingDirectory(directory_->path());
    deadline_.start(command == Command::Run ? options_.idleTimeoutMs : 20000);
    process_.start(program_, arguments);
}

void MagicController::consume()
{
    const auto data = process_.readAllStandardOutput();
    if (stopping_)
        return;
    output_.append(data);
    if (output_.size() > maxOutput) {
        fail(tr("The provider sent an oversized response. Draft discarded."));
        return;
    }
    if (command_ != Command::Run && command_ != Command::Config)
        return;
    qsizetype end = 0;
    while ((end = output_.indexOf('\n')) >= 0) {
        const auto line = output_.left(end);
        output_.remove(0, end + 1);
        if (command_ == Command::Config)
            configLine(line);
        else
            consumeLine(line);
        if (stopping_)
            return;
    }
}

void MagicController::configLine(const QByteArray &line)
{
    const auto event = QJsonDocument::fromJson(line).object();
    const int id = event.value(u"id"_s).toInt(-1);
    if (id != 1 && id != 2)
        return;
    const auto result = event.value(u"result"_s);
    if (!result.isObject()) {
        fail(tr("The provider configuration could not be read safely."));
        return;
    }
    if (id == 1) {
        const auto request = appServerRequest(u"initialized"_s) +
            appServerRequest(u"config/read"_s, 2, {{u"includeLayers"_s, false}});
        if (process_.write(request) != request.size())
            fail(tr("The provider configuration could not be read safely."));
        return;
    }
    const auto config = result.toObject().value(u"config"_s);
    const auto servers = config.toObject().value(u"mcp_servers"_s);
    if (!config.isObject() || (!servers.isObject() && !servers.isUndefined() && !servers.isNull())) {
        fail(tr("The provider configuration could not be read safely."));
        return;
    }
    codexServers_ = servers.toObject().keys();
    if (codexServers_.contains(codexDraftName)) {
        fail(tr("Codex already has a server named editroom_magic. Draft not started."));
        return;
    }
    configReady_ = true;
    process_.closeWriteChannel();
}

void MagicController::consumeLine(const QByteArray &line)
{
    const auto event = QJsonDocument::fromJson(line).object();
    if (event.isEmpty())
        return;
    deadline_.start(options_.idleTimeoutMs);
    const auto type = event.value(u"type"_s).toString();
    if (provider_ == ClaudeCode) {
        if (type == u"result"_s) {
            terminal_ = true;
            terminalFailed_ |= event.value(u"is_error"_s).toBool() || event.value(u"subtype"_s) != u"success"_s;
            if (!terminalFailed_)
                reply_ = event.value(u"result"_s).toString().left(4000);
        } else if (type == u"assistant"_s) {
            status_ = tr("Claude Code is editing the draft…");
        }
    } else {
        if (type == u"turn.completed"_s) {
            terminal_ = true;
        } else if (type == u"turn.failed"_s) {
            terminal_ = terminalFailed_ = true;
        } else if (type == u"item.completed"_s) {
            const auto item = event.value(u"item"_s).toObject();
            if (item.value(u"type"_s) == u"agent_message"_s)
                reply_ = item.value(u"text"_s).toString().left(4000);
            if (item.value(u"type"_s) == u"mcp_tool_call"_s)
                status_ = tr("Codex is editing the draft…");
        }
    }
    Q_EMIT changed();
}

void MagicController::finished(int exitCode, QProcess::ExitStatus processStatus)
{
    if (processJob_) {
        CloseHandle(static_cast<HANDLE>(processJob_));
        processJob_ = nullptr;
    }
    deadline_.stop();
    if (stopping_) {
        directory_.reset();
        return;
    }
    consume();
    deadline_.stop();
    if (stopping_)
        return;
    if (command_ == Command::Help) {
        if (exitCode || processStatus != QProcess::NormalExit || !providerAvailable(provider_, output_)) {
            fail(tr("This provider does not support the required streaming CLI options."));
            return;
        }
        spawn(Command::Auth, provider_ == ClaudeCode ? QStringList{u"auth"_s, u"status"_s, u"--json"_s}
                                                     : QStringList{u"login"_s, u"status"_s});
        return;
    }
    if (command_ == Command::Auth) {
        const auto login = QJsonDocument::fromJson(output_).object().value(u"loggedIn"_s);
        const auto text = (output_ + errors_).toLower();
        const bool signedOut = provider_ == ClaudeCode ? login.isBool() && !login.toBool() : text.contains("not logged in");
        const bool signedIn = provider_ == ClaudeCode ? login.toBool() : text.contains("logged in") && !signedOut;
        if (processStatus != QProcess::NormalExit || exitCode || !signedIn) {
            fail(signedOut ? tr("Sign in to %1 outside Editroom, then try again.").arg(providerName(provider_))
                           : tr("Could not check the provider sign-in status."));
            return;
        }
        if (requestedEdit_ && provider_ == Codex) {
            codexServers_.clear();
            configReady_ = false;
            spawn(Command::Config, {u"app-server"_s, u"--listen"_s, u"stdio://"_s, u"-c"_s, u"features.plugins=false"_s});
        } else if (requestedEdit_) {
            beginDraft();
        } else {
            phase_ = Idle;
            directory_.reset();
            status_ = tr("%1 is available and signed in.").arg(providerName(provider_));
            Q_EMIT changed();
        }
        return;
    }
    if (command_ == Command::Config) {
        if (exitCode || processStatus != QProcess::NormalExit || !configReady_) {
            fail(tr("The provider configuration could not be read safely."));
            return;
        }
        beginDraft();
        return;
    }
    if (!output_.trimmed().isEmpty())
        consumeLine(output_);
    deadline_.stop();
    const auto error = errors_.toLower();
    if (exitCode || processStatus != QProcess::NormalExit || terminalFailed_ || !terminal_) {
        fail(error.contains("not logged in") || error.contains("not authenticated") || error.contains("please run /login")
            ? tr("The provider is signed out. Draft discarded.")
            : tr("The provider did not finish successfully. Draft discarded."));
        return;
    }
    review();
}

void MagicController::beginDraft()
{
    if (!current()) {
        fail(tr("The original project changed. Draft discarded."));
        return;
    }
    EditorServices services;
    services.previewThread = editor_->m_previewThread;
    draft_ = std::make_unique<EditorController>(std::make_shared<PreviewStore>(), nullptr, services);
    draft_->m_draftPreview = true;
    draft_->setForeground(false);
    draft_->replaceProject(Project(er_project_copy(editor_->m_project.get())), {});
    draft_->m_mcp->m_draftTitle = editor_->title().toUtf8();
    draft_->m_mcp->m_draftIndexSource = editor_;
    draft_->m_mcp->speechLibrary().setCache(editor_->m_mcp->speechLibrary().cache());
    draft_->setTime(editor_->time());
    initialRevision_ = draft_->m_revision;
    terminal_ = terminalFailed_ = false;
    phase_ = Editing;
    status_ = provider_ == Local ? tr("Preparing a local draft…") : tr("%1 is working on the draft…").arg(providerName(provider_));
    Q_EMIT changed();
    if (provider_ == Local) {
        if (!prompt_.trimmed().isEmpty()) {
            recordPrompt();
            prepareLocalTitle();
            return;
        }
        ErMcpState state{};
        state.editor = draft_.get();
        state.project = draft_->m_project.get();
        GError *error = nullptr;
        localJob_ = QtMcp::autoEditStart(draft_->m_mcp.get(), &state, &error);
        const CoreError owned(error);
        if (!localJob_) {
            fail(owned ? QString::fromUtf8(owned->message) : tr("The local draft could not be started."));
            return;
        }
        poll_.start();
        return;
    }
    const QByteArray path = QByteArrayLiteral("/mcp/") + QUuid::createUuid().toString(QUuid::WithoutBraces).toLatin1();
    QString listenerError;
    if (!draft_->m_mcp->start(0, &listenerError, path)) {
        fail(tr("The private Magic session could not be started."));
        return;
    }
    const auto endpoint = u"http://127.0.0.1:%1%2"_s.arg(draft_->m_mcp->port()).arg(QString::fromLatin1(path));
    spawn(Command::Run, runArguments(provider_, endpoint, model_, effort_, codexServers_));
}

void MagicController::prepareLocalTitle()
{
    // Explicit title requests use the Swift LocalTitle placement and fade rules.
    // Leave other requests for a provider that understands the whole instruction.
    static const QRegularExpression command(
        u"^(?:add (?:a )?title|添加标题)\\s*"
        u"(?:\"([^\"\\r\\n]{1,120})\"|“([^”\\r\\n]{1,120})”|'([^'\\r\\n]{1,120})'|‘([^’\\r\\n]{1,120})’)"
        u"\\s*(?:(?:at\\s+|在\\s*)(.+))?$"_s, QRegularExpression::CaseInsensitiveOption);
    const auto match = command.match(prompt_.trimmed());
    const auto unsupported = tr("Local accepts an empty request for Quick Edit or a quoted title for the current edit.");
    if (!match.hasMatch()) {
        fail(unsupported);
        return;
    }
    QString words;
    for (int i = 1; i <= 4 && words.isEmpty(); ++i)
        words = match.captured(i).trimmed();
    if (words.isEmpty()) {
        fail(unsupported);
        return;
    }
    Project result(er_project_copy(draft_->m_project.get()));
    double first = INFINITY, last = 0;
    for (guint i = 0; i < result->clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(result->clips->pdata[i]);
        const auto *asset = er_project_asset(result.get(), clip->asset_id);
        const auto *track = er_project_track(result.get(), clip->track_id);
        if (asset && track && track->kind == ER_VIDEO && asset->kind != ER_MEDIA_AUDIO) {
            first = std::min(first, clip->start);
            last = std::max(last, clip->start + clip->duration);
        }
    }
    if (last <= first) {
        fail(tr("Add video or photos to the timeline before adding a title."));
        return;
    }
    const auto where = match.captured(5).trimmed().toCaseFolded();
    const double length = draft_->frameTime(std::clamp((last - first) * 0.25, 1.0, 3.0));
    const double latest = std::max(first, last - length);
    double start = first;
    if (QStringList{u"the end"_s, u"end"_s, u"结尾"_s}.contains(where)) {
        start = latest;
    } else if (where == u"the playhead" || where == u"playhead" || where == u"播放头") {
        start = editor_->time();
    } else if (!where.isEmpty() && !QStringList{u"the start"_s, u"start"_s, u"开头"_s}.contains(where)) {
        const auto location = where.startsWith(u'@') ? where : u"@"_s + where;
        const auto resolved = magicReferences(*result, location, editor_->time(), {});
        const auto time = resolved.size() == 1 ? resolved.first().toObject() : QJsonObject{};
        if (time.value(u"reference"_s).toString().toCaseFolded() != location || !time.value(u"seconds"_s).isDouble()) {
            fail(unsupported);
            return;
        }
        start = time.value(u"seconds"_s).toDouble();
    }
    start = draft_->frameTime(std::clamp(start, first, latest));
    const ErTrack *track = nullptr;
    for (guint i = 1; !track && i < result->video_tracks->len; ++i) {
        const auto *candidate = static_cast<const ErTrack *>(result->video_tracks->pdata[i]);
        if (candidate->locked || candidate->hidden)
            continue;
        bool occupied = false;
        for (guint j = 0; !occupied && j < result->clips->len; ++j) {
            const auto *clip = static_cast<const ErClip *>(result->clips->pdata[j]);
            occupied = g_strcmp0(candidate->id, clip->track_id) == 0 && clip->start < start + length &&
                       clip->start + clip->duration > start;
        }
        if (!occupied)
            track = candidate;
    }
    GError *error = nullptr;
    if (!track)
        track = er_project_add_track(result.get(), ER_VIDEO, &error);
    auto title = words.toUtf8();
    ErTextStyle style = *er_text_style_default();
    style.string = title.data();
    style.size = 130;
    const auto *clip = track ? er_project_add_text(result.get(), start, length, &style, track->id, &error) : nullptr;
    if (!clip || !er_project_set_fade(result.get(), clip->id, 0.4, 0.5, ER_FADE_LINEAR, ER_FADE_LINEAR, &error)) {
        const CoreError owned(error);
        fail(coreFailure(owned.get(), tr("Could not add the title.")));
        return;
    }
    draft_->m_project.swap(result);
    draft_->commit(std::move(result), tr("Title added"));
    review();
    seek(start);
}

void MagicController::pollLocal()
{
    if (!current()) {
        fail(tr("The original project changed. Draft discarded."));
        return;
    }
    GError *error = nullptr;
    JsonNode *output = nullptr;
    const bool ready = QtMcp::autoEditPoll(localJob_, &output, &error);
    const CoreError owned(error);
    if (output)
        json_node_unref(output);
    if (owned) {
        fail(QString::fromUtf8(owned->message));
    } else if (ready) {
        QtMcp::autoEditFree(std::exchange(localJob_, nullptr));
        poll_.stop();
        review();
    }
}

void MagicController::review()
{
    draft_->m_mcp->stop();
    directory_.reset();
    if (!current()) {
        fail(tr("The original project changed. Draft discarded."));
        return;
    }
    if (draft_->m_revision == initialRevision_) {
        stopWork();
        phase_ = Idle;
        status_ = tr("The edit did not change the project.");
        Q_EMIT changed();
        return;
    }
    phase_ = Review;
    status_ = tr("Review the draft before applying it.");
    previewReserved_ = true;
    editor_->setPreviewReserved(true);
    if (const auto registry = editor_->m_previewRegistry.lock())
        registry->insert(draft_->m_previewId, draft_->m_preview);
    connect(draft_.get(), &EditorController::previewChanged, this, &MagicController::previewChanged);
    connect(draft_.get(), &EditorController::timeChanged, this, &MagicController::previewChanged);
    connect(draft_.get(), &EditorController::playingChanged, this, &MagicController::previewChanged);
    connect(draft_.get(), &EditorController::documentChanged, this, &MagicController::changed);
    connect(draft_.get(), &EditorController::previewFailed, this, [this](const QString &error) {
        previewError_ = error;
        Q_EMIT previewChanged();
    });
    draft_->m_monitorVolume = volume_;
    draft_->setTime(0);
    draft_->setForeground(true);
    Q_EMIT changed();
    Q_EMIT previewChanged();
}

void MagicController::stopWork()
{
    stopping_ = true;
    requestedEdit_ = false;
    deadline_.stop();
    poll_.stop();
    if (draft_)
        draft_->m_mcp->stop();
    if (localJob_)
        QtMcp::autoEditFree(std::exchange(localJob_, nullptr));
    if (processJob_) {
        CloseHandle(static_cast<HANDLE>(processJob_));
        processJob_ = nullptr;
    }
    if (process_.state() != QProcess::NotRunning)
        process_.kill();
    if (std::exchange(previewReserved_, false)) {
        draft_->disconnect(this);
        draft_->setForeground(false);
        if (editor_) {
            if (const auto registry = editor_->m_previewRegistry.lock())
                registry->remove(draft_->m_previewId);
            editor_->setPreviewReserved(false);
        }
    }
    draft_.reset();
    previewError_.clear();
    // Notify after the caller leaves Review, when the draft no longer exists.
    QMetaObject::invokeMethod(this, &MagicController::previewChanged, Qt::QueuedConnection);
    if (process_.state() == QProcess::NotRunning)
        directory_.reset();
}

void MagicController::fail(const QString &message)
{
    stopWork();
    phase_ = Failed;
    reply_.clear();
    status_ = message;
    Q_EMIT changed();
}

void MagicController::cancel()
{
    if (phase_ == Idle)
        return;
    stopWork();
    phase_ = Idle;
    reply_.clear();
    status_ = tr("Magic stopped. No edits were applied.");
    Q_EMIT changed();
}

void MagicController::seek(double seconds)
{
    if (previewReserved_ && duration() > 0 && std::isfinite(seconds)) {
        previewError_.clear();
        draft_->seek(std::clamp(seconds, 0.0, std::max(0.0, duration() - 1.0 / draft_->fps())));
    }
}

void MagicController::togglePlayback()
{
    if (previewReserved_ && duration() > 0) {
        previewError_.clear();
        if (!playing() && time() >= duration() - 1.0 / draft_->fps())
            seek(0);
        draft_->togglePlayback();
    }
}

void MagicController::setVolume(double volume)
{
    if (!std::isfinite(volume))
        return;
    volume_ = std::clamp(volume, 0.0, 1.0);
    if (previewReserved_) {
        draft_->m_monitorVolume = volume_;
        if (auto *worker = draft_->m_previewWorker)
            QMetaObject::invokeMethod(worker, [worker, volume = volume_] { worker->setMonitorVolume(volume); },
                                      Qt::QueuedConnection);
    }
    Q_EMIT volumeChanged();
}

void MagicController::reopenAudio()
{
    if (playing())
        draft_->requestPreview();
}

void MagicController::undo()
{
    if (canUndo())
        draft_->undo();
}

void MagicController::redo()
{
    if (canRedo())
        draft_->redo();
}

bool MagicController::apply()
{
    if (!canApply())
        return false;
    if (!current()) {
        fail(tr("The original project changed. Draft discarded."));
        return false;
    }
    Project result(er_project_copy(draft_->m_project.get()));
    er_project_set_magic_history(result.get(), er_project_magic_history(editor_->m_project.get()));
    for (guint i = 0; i < result->clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(result->clips->pdata[i]);
        const auto *track = er_project_track(result.get(), clip->track_id);
        if (!track || !er_project_valid_clip(result.get(), clip, er_project_asset(result.get(), clip->asset_id), track->kind)) {
            fail(tr("The draft has invalid clips. No edits were applied."));
            return false;
        }
    }
    stopWork();
    editor_->setTimelinePlayback(false);
    editor_->m_project.swap(result);
    editor_->commit(std::move(result), tr("Magic draft applied"));
    phase_ = Idle;
    status_ = tr("Magic draft applied as one edit.");
    Q_EMIT changed();
    return true;
}
