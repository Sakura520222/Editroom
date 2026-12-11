#include "mcp.hpp"
#include "editor.hpp"
#include "speech_library.hpp"

#include <QElapsedTimer>
#include <QDir>
#include <QFileInfo>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QStandardPaths>
#include <QThread>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {

class ThreadContext
{
public:
    explicit ThreadContext(GMainContext *context) : m_context(context)
    {
        g_main_context_push_thread_default(m_context);
    }

    ~ThreadContext()
    {
        g_main_context_pop_thread_default(m_context);
    }

    ThreadContext(const ThreadContext &) = delete;
    ThreadContext &operator=(const ThreadContext &) = delete;

private:
    GMainContext *m_context;
};

QString exportBase(QString name)
{
    name = name.trimmed().left(200);
    for (auto &c : name) {
        if (c.unicode() < 32 || c.unicode() == 127 || QStringView(u"/\\:*?\"<>|").contains(c))
            c = u'-';
    }
    while (!name.isEmpty() && (name.endsWith(u'.') || name.endsWith(u' ') || name.back().isHighSurrogate()))
        name.chop(1);
    while (name.toUtf8().size() > 200)
        name.chop(name.back().isLowSurrogate() ? 2 : 1);
    const QString stem = name.section(u'.', 0, 0).trimmed().toUpper();
    if (stem == QStringLiteral("CON") || stem == QStringLiteral("PRN") ||
        stem == QStringLiteral("AUX") || stem == QStringLiteral("NUL") ||
        stem == QStringLiteral("CONIN$") || stem == QStringLiteral("CONOUT$") ||
        ((stem.startsWith(QStringLiteral("COM")) || stem.startsWith(QStringLiteral("LPT"))) &&
         stem.size() == 4 && QStringView(u"123456789¹²³").contains(stem.back())))
        name.prepend(u'_');
    return name;
}

QString exportDirectory(const ErProject *project, const QString &projectPath)
{
    const QString configured = QString::fromUtf8(project->export_dir);
    if (QDir::isAbsolutePath(configured) && QFileInfo(configured).isDir())
        return QFileInfo(configured).absoluteFilePath();
    if (!projectPath.isEmpty() && QFileInfo(QFileInfo(projectPath).absolutePath()).isDir())
        return QFileInfo(projectPath).absolutePath();
    const QString movies = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    return !movies.isEmpty() && QDir().mkpath(movies) ? movies : QString{};
}

gboolean mcpError(GError **error, GIOErrorEnum code, const QString &message)
{
    g_set_error_literal(error, G_IO_ERROR, code, message.toUtf8().constData());
    return FALSE;
}

struct ImportResult {
    QPointer<EditorController> editor;
    std::unique_ptr<JsonNode, decltype(&json_node_unref)> result{nullptr, json_node_unref};
};

using ImportReply = std::shared_ptr<ImportResult>;

struct DownloadResult {
    QPointer<EditorController> editor;
    QString error;
    std::unique_ptr<JsonNode, decltype(&json_node_unref)> result{nullptr, json_node_unref};
};

struct DownloadJob {
    std::shared_ptr<DownloadResult> reply;
    QNetworkReply *network = nullptr;
    QByteArray body;
    QString url, name, sourcePage, licence, folder;
};

using DownloadReply = std::shared_ptr<DownloadJob>;

ErMcpExportState jobState(const QString &status)
{
    if (status == QStringLiteral("done"))
        return ER_MCP_EXPORT_DONE;
    if (status == QStringLiteral("failed"))
        return ER_MCP_EXPORT_FAILED;
    if (status == QStringLiteral("cancelled"))
        return ER_MCP_EXPORT_CANCELLED;
    if (status == QStringLiteral("waiting"))
        return ER_MCP_EXPORT_WAITING;
    return ER_MCP_EXPORT_RUNNING;
}

} // namespace

QtMcp::QtMcp(EditorController &editor)
    : QtMcp(&editor)
{
}

QtMcp::QtMcp(EditorController *editor)
    : m_editor(editor), m_speech(std::make_unique<SpeechLibrary>()),
      m_context(g_main_context_new(), g_main_context_unref)
{
    setEditor(editor);
    m_imagePool.setMaxThreadCount(2);
    m_imagePool.setThreadPriority(QThread::LowPriority);
    m_analysisPool.setMaxThreadCount(2);
    m_analysisPool.setThreadPriority(QThread::LowPriority);
    QObject::connect(&m_timer, &QTimer::timeout, &m_timer, [this] { pump(); });
}

QtMcp::~QtMcp()
{
    stop();
    m_timer.stop();
    pump();
    m_imagePool.waitForDone();
    m_analysisPool.waitForDone();
}

bool QtMcp::start(quint16 requestedPort, QString *error, const QByteArray &draftPath)
{
    if (error)
        error->clear();
    if (m_server) {
        if (!requestedPort || requestedPort == port())
            return true;
        if (error)
            *error = QObject::tr("Editroom MCP is already listening on a different port.");
        return false;
    }
    const ThreadContext scope(m_context.get());
    const ErMcpActions actions{readState, commitEdit, exportStart, exportJobs, exportCancel,
                              imageStart, imagePoll, imageFree, transcriptStart, transcriptPoll, transcriptFree,
                              searchMedia, timelineCommand, importStart, importPoll, importFree,
                              downloadStart, downloadPoll, downloadFree,
                              captionsStart, captionsPoll, captionsFree,
                              analysisStart, analysisPoll, analysisFree,
                              autoEditStart, autoEditPoll, autoEditFree, libraryStart, FALSE};
    GError *failure = nullptr;
    m_server = draftPath.isEmpty() ? er_mcp_start(requestedPort, &actions, this, &failure)
                                  : er_mcp_start_draft(draftPath.constData(), &actions, this, &failure);
    const CoreError ownedError(failure);
    if (!m_server) {
        if (error)
            *error = coreFailure(ownedError.get(), QObject::tr("Could not start the Editroom MCP listener."));
        return false;
    }
    m_timer.start(8);
    return true;
}

void QtMcp::stop()
{
    if (!m_server)
        return;
    const ThreadContext scope(m_context.get());
    er_mcp_stop(std::exchange(m_server, nullptr));
    // Cancelled socket tasks finish on this context even after the listener closes.
    m_timer.start(250);
}

quint16 QtMcp::port() const
{
    return er_mcp_port(m_server);
}

SpeechLibrary &QtMcp::speechLibrary() const { return *m_speech; }

void QtMcp::setEditor(EditorController *editor)
{
    m_editor = editor;
    if (editor)
        m_exports = editor->m_exports;
}

void QtMcp::pump()
{
    const ThreadContext scope(m_context.get());
    QElapsedTimer budget;
    budget.start();
    for (int iteration = 0; iteration < 16 && budget.elapsed() < 2; ++iteration) {
        if (!g_main_context_iteration(m_context.get(), FALSE))
            break;
    }
}

gboolean QtMcp::readState(gpointer self, ErMcpState *state)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!mcp.m_server || !mcp.m_editor)
        return FALSE;
    auto &editor = *mcp.m_editor;
    mcp.m_title = mcp.m_draftTitle.isEmpty() ? editor.title().toUtf8() : mcp.m_draftTitle;
    mcp.m_path = editor.m_projectPath.toUtf8();
    mcp.m_selection = editor.m_selectedClip.toUtf8();
    *state = ErMcpState{editor.m_project.get(), mcp.m_title.constData(),
                       mcp.m_path.isEmpty() ? nullptr : mcp.m_path.constData(),
                       mcp.m_selection.isEmpty() ? nullptr : mcp.m_selection.constData(),
                       editor.time(), editor.playing(), !editor.m_importing, &editor};
    return TRUE;
}

void QtMcp::commitEdit(gpointer self, const ErMcpState *state, ErProject *before, const char *)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    Project snapshot(before);
    if (mcp.m_editor && state->editor == mcp.m_editor)
        mcp.m_editor->commit(std::move(snapshot), QObject::tr("Timeline updated by an external agent"));
}

gboolean QtMcp::timelineCommand(gpointer self, const ErMcpState *state, const ErMcpCommand *command,
                               JsonNode **result, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!mcp.m_editor || state->editor != mcp.m_editor)
        return mcpError(error, G_IO_ERROR_FAILED, QObject::tr("The timeline is unavailable."));
    auto &editor = *mcp.m_editor;
    QString message;
    switch (command->kind) {
    case ER_MCP_CMD_PLAY:
        editor.setTimelinePlayback(true);
        break;
    case ER_MCP_CMD_PAUSE:
        editor.setTimelinePlayback(false);
        break;
    case ER_MCP_CMD_SEEK:
        if (!std::isfinite(command->time))
            return mcpError(error, G_IO_ERROR_INVALID_ARGUMENT, QObject::tr("Choose a finite playhead time."));
        editor.seek(std::clamp(command->time, 0.0, editor.duration()));
        break;
    case ER_MCP_CMD_UNDO:
    case ER_MCP_CMD_REDO: {
        const bool undo = command->kind == ER_MCP_CMD_UNDO;
        if (editor.m_importing)
            return mcpError(error, G_IO_ERROR_BUSY, QObject::tr("Wait for the current import to finish."));
        if (undo ? !editor.canUndo() : !editor.canRedo())
            return mcpError(error, G_IO_ERROR_FAILED,
                               undo ? QObject::tr("Nothing to undo.") : QObject::tr("Nothing to redo."));
        if (undo)
            editor.undo();
        else
            editor.redo();
        message = QObject::tr("Done. %1 clips on the timeline.").arg(editor.m_project->clips->len);
        break;
    }
    case ER_MCP_CMD_SAVE:
        if (editor.m_projectPath.isEmpty())
            return mcpError(error, G_IO_ERROR_NOT_FOUND,
                QObject::tr("This project has never been saved; ask the person to save it (File > Save)."));
        if (editor.m_importing)
            return mcpError(error, G_IO_ERROR_BUSY, QObject::tr("Wait for the current import to finish."));
        if (!editor.saveProject({}))
            return mcpError(error, G_IO_ERROR_FAILED, editor.status());
        message = QObject::tr("Saved.");
        break;
    default:
        return mcpError(error, G_IO_ERROR_INVALID_ARGUMENT, QObject::tr("Unknown timeline command."));
    }
    if (message.isEmpty())
        message = QObject::tr("Playhead at %1s, %2.").arg(QString::number(editor.time(), 'f', 3),
            editor.playing() ? QObject::tr("playing") : QObject::tr("paused"));
    *result = json_node_new(JSON_NODE_VALUE);
    json_node_set_string(*result, message.toUtf8().constData());
    return TRUE;
}

gpointer QtMcp::importStart(gpointer self, const ErMcpState *state, const char *const *paths, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!mcp.m_editor || state->editor != mcp.m_editor) {
        mcpError(error, G_IO_ERROR_FAILED, QObject::tr("The import project is unavailable."));
        return nullptr;
    }
    QStringList files;
    for (; *paths; ++paths)
        files.append(QFileInfo(QString::fromUtf8(*paths)).absoluteFilePath());

    auto reply = std::make_shared<ImportResult>();
    reply->editor = mcp.m_editor;
    auto complete = [weakReply = std::weak_ptr(reply)](const ErProject *project,
                                                      const std::vector<const ErAsset *> &assets,
                                                      qsizetype failed) {
        const auto pending = weakReply.lock();
        if (!pending)
            return;
        JsonArray *imported = json_array_new();
        for (const auto *asset : assets)
            json_array_add_object_element(imported, er_mcp_asset_json(project, asset));
        JsonObject *object = json_object_new();
        json_object_set_array_member(object, "imported", imported);
        json_object_set_int_member(object, "failed", failed);
        pending->result.reset(json_node_new(JSON_NODE_OBJECT));
        json_node_take_object(pending->result.get(), object);
    };
    if (files.isEmpty())
        complete(state->project, {}, 0);
    else
        mcp.m_editor->queueImport({std::move(files), std::move(complete)});
    return new ImportReply(std::move(reply));
}

gboolean QtMcp::importPoll(gpointer job, JsonNode **result, GError **error)
{
    auto &reply = **static_cast<ImportReply *>(job);
    if (reply.result) {
        *result = reply.result.release();
        return TRUE;
    }
    if (!reply.editor)
        return mcpError(error, G_IO_ERROR_CLOSED, QObject::tr("The original project is no longer open."));
    return FALSE;
}

void QtMcp::importFree(gpointer job)
{
    delete static_cast<ImportReply *>(job);
}

namespace {

using namespace Qt::StringLiterals;

QString downloadFolder(const QString &projectPath)
{
    const QDir project(QFileInfo(projectPath).absolutePath() + u"/Downloaded Music"_s);
    if (!projectPath.isEmpty() && (project.exists() || project.mkpath(u"."_s)))
        return project.absolutePath();
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + u"/Downloaded Music"_s;
}

QString cleanName(QString name)
{
    for (auto &c : name) {
        if (c.isSpace() || u"/\\:?%*|\"<>"_s.contains(c) || c.unicode() < 32 || c.unicode() == 127)
            c = u' ';
    }
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Music") : trimmed.left(80);
}

QString extensionFor(const QUrl &url, const QVariant &mime, const QString &suggested)
{
    static const QStringList audioTypes = {u"mp3"_s, u"m4a"_s, u"aac"_s, u"wav"_s,
        u"aif"_s, u"aiff"_s, u"caf"_s, u"flac"_s};
    const QString fromUrl = QFileInfo(url.path()).suffix().toLower();
    if (audioTypes.contains(fromUrl))
        return fromUrl;
    const QString fromSuggested = QFileInfo(suggested).suffix().toLower();
    if (audioTypes.contains(fromSuggested))
        return fromSuggested;
    const QString type = mime.toString().toLower();
    if (type == u"audio/mpeg"_s || type == u"audio/mp3"_s)
        return u"mp3"_s;
    if (type == u"audio/mp4"_s || type == u"audio/x-m4a"_s || type == u"audio/aac"_s)
        return u"m4a"_s;
    if (type == u"audio/wav"_s || type == u"audio/x-wav"_s || type == u"audio/wave"_s)
        return u"wav"_s;
    if (type == u"audio/aiff"_s || type == u"audio/x-aiff"_s)
        return u"aiff"_s;
    if (type == u"audio/flac"_s || type == u"audio/x-flac"_s)
        return u"flac"_s;
    return u"mp3"_s;
}

} // namespace

gpointer QtMcp::downloadStart(gpointer self, const ErMcpState *state, const ErMcpDownloadRequest *request,
                              GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    if (!mcp.m_editor || state->editor != mcp.m_editor) {
        mcpError(error, G_IO_ERROR_FAILED, QObject::tr("The download project is unavailable."));
        return nullptr;
    }
    auto job = std::make_shared<DownloadJob>();
    job->reply = std::make_shared<DownloadResult>();
    job->reply->editor = mcp.m_editor;
    job->url = QString::fromUtf8(request->url);
    job->name = request->name ? QString::fromUtf8(request->name) : QString();
    job->sourcePage = request->source_page ? QString::fromUtf8(request->source_page) : QString();
    job->licence = request->licence ? QString::fromUtf8(request->licence) : QString();
    job->folder = downloadFolder(mcp.m_editor->m_projectPath);
    QNetworkRequest fetch(job->url);
    fetch.setTransferTimeout(120000);
    fetch.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    fetch.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Editroom"));
    job->network = mcp.m_network.get(fetch);
    return new DownloadReply(std::move(job));
}

gboolean QtMcp::downloadPoll(gpointer jobPointer, JsonNode **result, GError **error)
{
    auto &job = **static_cast<DownloadReply *>(jobPointer);
    auto &reply = *job.reply;
    if (reply.result) {
        *result = reply.result.release();
        return TRUE;
    }
    if (!reply.error.isEmpty())
        return mcpError(error, G_IO_ERROR_FAILED, reply.error);
    if (!reply.editor)
        return mcpError(error, G_IO_ERROR_CLOSED, QObject::tr("The original project is no longer open."));
    if (job.network) {
        job.body.append(job.network->readAll());
        if (job.body.size() > 200 * 1024 * 1024) {
            job.network->abort();
            return mcpError(error, G_IO_ERROR_INVALID_DATA,
                            QObject::tr("That file is over 200 MB, too big for a music track."));
        }
        if (!job.network->isFinished())
            return FALSE;
        QNetworkReply *network = std::exchange(job.network, nullptr);
        const QString fail = network->error() == QNetworkReply::NoError
            ? QString() : network->errorString();
        const int status = network->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QVariant mime = network->header(QNetworkRequest::ContentTypeHeader);
        const QString suggested = network->header(QNetworkRequest::KnownHeaders(QNetworkRequest::ContentDispositionHeader))
            .toString();
        const QUrl url = network->url();
        network->deleteLater();
        if (!fail.isEmpty())
            return mcpError(error, G_IO_ERROR_FAILED,
                            QObject::tr("Couldn't download it: %1.").arg(fail));
        if (status && !(status >= 200 && status < 300))
            return mcpError(error, G_IO_ERROR_FAILED,
                QObject::tr("The site answered %1; that link didn't give a file.").arg(status));
        const QString type = mime.toString().toLower();
        if (type.startsWith(u"text/"_s) || type.contains(u"html"_s) || type.contains(u"json"_s))
            return mcpError(error, G_IO_ERROR_INVALID_DATA,
                QObject::tr("That link is a web page, not an audio file. Find the direct link to the file "
                            "(it usually ends in .mp3 or .wav)."));
        if (job.body.isEmpty())
            return mcpError(error, G_IO_ERROR_INVALID_DATA, QObject::tr("The download was empty."));
        const QString extension = extensionFor(url, mime, suggested);
        QDir folder(job.folder);
        if (!folder.exists() && !folder.mkpath(u"."_s))
            return mcpError(error, G_IO_ERROR_FAILED, QObject::tr("Could not open the download folder."));
        QString base = cleanName(job.name);
        QString destination = folder.filePath(base + u'.' + extension);
        quint64 version = 2;
        while (QFileInfo::exists(destination))
            destination = folder.filePath(u"%1 %2.%3"_s.arg(base, QString::number(version++), extension));
        QFile saved(destination);
        if (!saved.open(QIODevice::WriteOnly) || saved.write(job.body) != job.body.size()) {
            saved.remove();
            return mcpError(error, G_IO_ERROR_FAILED, QObject::tr("Could not save the download."));
        }
        saved.close();
        Asset probe(er_media_probe(destination.toUtf8().constData(), nullptr));
        if (!probe || !probe->has_audio || !(probe->audio_duration > 1 || probe->duration > 1)) {
            QFile::remove(destination);
            return mcpError(error, G_IO_ERROR_INVALID_DATA,
                QObject::tr("That file isn't audio Editroom can play. Find the direct link to an .mp3 or .wav."));
        }
        const QString sourceNote = folder.filePath(u"Sources.txt"_s);
        const QString entry = u"%1\n  Downloaded: %2\n  File: %3\n  Found on: %4\n  Licence: %5\n\n\n"_s
            .arg(QFileInfo(destination).fileName(),
                 QDateTime::currentDateTime().toString(Qt::ISODate), job.url,
                 job.sourcePage.isEmpty() ? u"not given"_s : job.sourcePage,
                 job.licence.isEmpty() ? u"not given"_s : job.licence);
        QFile note(sourceNote);
        if (note.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)
            || note.open(QIODevice::WriteOnly | QIODevice::Text)) {
            note.write(entry.toUtf8());
            note.close();
        }
        auto &editor = *reply.editor;
        const QString destinationPath = QFileInfo(destination).absoluteFilePath();
        editor.queueImport({{destinationPath},
            [weakReply = std::weak_ptr(job.reply), destinationPath]
            (const ErProject *project, const std::vector<const ErAsset *> &added, qsizetype failed) {
                const auto pending = weakReply.lock();
                if (!pending)
                    return;
                if (added.empty() || failed) {
                    pending->error = QObject::tr("Downloaded it, but couldn't add it to the library.");
                    return;
                }
                JsonObject *payload = json_object_new();
                json_object_set_object_member(payload, "added",
                    er_mcp_asset_json(project, added.front()));
                json_object_set_string_member(payload, "saved_to", destinationPath.toUtf8().constData());
                json_object_set_string_member(payload, "note",
                    "In the library now; add it with add_clip.");
                pending->result.reset(json_node_new(JSON_NODE_OBJECT));
                json_node_take_object(pending->result.get(), payload);
            }});
        return FALSE;
    }
    return FALSE;
}

void QtMcp::downloadFree(gpointer jobPointer)
{
    auto &job = *static_cast<DownloadReply *>(jobPointer);
    if (job->network) {
        job->network->abort();
        job->network->deleteLater();
    }
    delete static_cast<DownloadReply *>(jobPointer);
}

gboolean QtMcp::exportStart(gpointer self, const ErMcpState *state, const ErMcpExportRequest *request,
                           ErMcpExportStarted *started, GError **error)
{
    auto &mcp = *static_cast<QtMcp *>(self);
    const auto exports = mcp.m_exports.lock();
    if (!exports || !mcp.m_editor || state->editor != mcp.m_editor)
        return mcpError(error, G_IO_ERROR_FAILED, QObject::tr("The export project is unavailable."));
    auto &editor = *mcp.m_editor;
    const auto folder = exportDirectory(state->project, editor.m_projectPath);
    if (folder.isEmpty())
        return mcpError(error, G_IO_ERROR_NOT_FOUND, QObject::tr("Could not open an export folder."));
    QString base = exportBase(request->name ? QString::fromUtf8(request->name)
                               : state->project->export_name ? QString::fromUtf8(state->project->export_name)
                                                            : editor.title());
    if (base.isEmpty())
        base = exportBase(editor.title());
    if (base.isEmpty())
        base = QStringLiteral("Editroom");
    const bool audioOnly = request->options.format == ER_EXPORT_WAV;
    const QString suffix = audioOnly ? QStringLiteral(".wav") : QStringLiteral(".mp4");
    const QDir directory(folder);
    QString path = directory.filePath(base + suffix);
    quint64 version = 2;
    while (QFileInfo(path).exists() || QFileInfo(path).isSymLink() || exports->destinationScheduled(path))
        path = directory.filePath(base + u' ' + QString::number(version++) + suffix);

    ErExportOptions options = request->options;
    options.exclusive_destination = true;
    ErExportLayout layout{};
    QString message;
    const QString id = editor.enqueueExport(path, options, request->range_only, &layout, &message);
    if (id.isEmpty())
        return mcpError(error, G_IO_ERROR_FAILED, message);
    started->id = g_strdup(id.toUtf8().constData());
    started->file = g_strdup(QFileInfo(path).absoluteFilePath().toUtf8().constData());
    started->width = layout.width;
    started->height = layout.height;
    return TRUE;
}

void QtMcp::exportJobs(gpointer self, ErMcpExportVisit visit, gpointer data)
{
    const auto exports = static_cast<QtMcp *>(self)->m_exports.lock();
    if (!exports)
        return;
    for (const QVariant &entry : exports->jobs()) {
        const auto values = entry.toMap();
        const auto id = values.value(QStringLiteral("id")).toString().toUtf8();
        const auto path = values.value(QStringLiteral("path")).toString().toUtf8();
        const auto message = values.value(QStringLiteral("message")).toString().toUtf8();
        const auto progress = values.value(QStringLiteral("progress"));
        const auto lufs = values.value(QStringLiteral("loudnessLufs"));
        const ErMcpExportJob job{id.constData(), path.constData(), message.constData(),
            jobState(values.value(QStringLiteral("status")).toString()), progress.isValid(), progress.toDouble(),
            lufs.isValid(), lufs.toDouble(), values.value(QStringLiteral("truePeakDbtp")).toDouble(),
            values.value(QStringLiteral("targetLufs")).toDouble()};
        visit(&job, data);
    }
}

gboolean QtMcp::exportCancel(gpointer self, const char *id, GError **error)
{
    const auto exports = static_cast<QtMcp *>(self)->m_exports.lock();
    if (exports && exports->cancel(QString::fromUtf8(id)))
        return TRUE;
    return mcpError(error, G_IO_ERROR_FAILED, QObject::tr("This export is no longer waiting or running."));
}
