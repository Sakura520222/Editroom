#include "editor.hpp"
#include "editor_sessions.hpp"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QRegularExpression>
#include <QSemaphore>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QtEndian>

#include <cmath>
#include <memory>

namespace {

using namespace McpTest;

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

class ExportGate
{
public:
    ExportGate()
        : pool(QThreadPool::globalInstance()), limit(pool->maxThreadCount())
    {
        pool->setMaxThreadCount(1);
        pool->start([start = entered, block = releaseSignal] {
            start->release();
            block->acquire();
        });
    }

    ~ExportGate() { release(); }

    bool ready() { return entered->tryAcquire(1, 5000); }

    void release()
    {
        if (releaseSignal) {
            releaseSignal->release();
            releaseSignal.reset();
            pool->setMaxThreadCount(limit);
        }
    }

private:
    QThreadPool *pool;
    int limit;
    std::shared_ptr<QSemaphore> entered = std::make_shared<QSemaphore>();
    std::shared_ptr<QSemaphore> releaseSignal = std::make_shared<QSemaphore>();
};

bool fixture(const QString &ffmpeg, const QString &projectPath, int frequency, bool picture = false)
{
    const auto media = QFileInfo(projectPath).dir().filePath(QStringLiteral("测试 声音.wav"));
    CHECK(QDir().mkpath(QFileInfo(projectPath).absolutePath()));
    CHECK(run(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"),
                       QStringLiteral("lavfi"), QStringLiteral("-i"),
                       QStringLiteral("sine=frequency=%1:sample_rate=48000:duration=4").arg(frequency),
                       QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), media}));
    Asset audio(er_media_probe(media.toUtf8().constData(), nullptr));
    Project project(er_project_new());
    const auto *asset = audio ? er_project_add_asset(project.get(), audio.get(), nullptr) : nullptr;
    CHECK(asset && er_project_place_at_playhead(project.get(), asset->id, nullptr, 0, nullptr));
    if (picture) {
        project->width = 320;
        project->height = 180;
        const ErColor blue{0.1, 0.4, 0.8, 1.0};
        CHECK(er_project_add_solid(project.get(), 0, 1.0, &blue, nullptr, nullptr));
    }
    return er_project_save(project.get(), projectPath.toUtf8().constData(), nullptr);
}

QJsonObject exportArguments(const QString &name)
{
    return {{QStringLiteral("name"), name}, {QStringLiteral("format"), QStringLiteral("audio")}};
}

QJsonObject reported(const QJsonObject &response, const QString &path)
{
    const QJsonArray exports = content(response).value(QStringLiteral("exports")).toArray();
    for (const auto &item : exports) {
        const auto job = item.toObject();
        if (QDir::fromNativeSeparators(job.value(QStringLiteral("file")).toString()) == path)
            return job;
    }
    return {};
}

QVariantMap queueJob(QtExportQueue &queue, const QString &path)
{
    for (const auto &item : queue.jobs()) {
        const auto job = item.toMap();
        if (QDir::fromNativeSeparators(job.value(QStringLiteral("path")).toString()) == path)
            return job;
    }
    return {};
}

bool writeSentinel(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return false;
    return file.write(bytes) == bytes.size() && file.flush();
}

bool preserved(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.readAll() == bytes;
}

bool verifyWav(const QString &ffmpeg, const QString &path, double seconds, int frequency,
               const QJsonObject &measured = {})
{
    QByteArray samples;
    CHECK(run(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-i"), path,
                       QStringLiteral("-ac"), QStringLiteral("1"), QStringLiteral("-ar"),
                       QStringLiteral("48000"), QStringLiteral("-f"), QStringLiteral("s16le"),
                       QStringLiteral("-")}, &samples));
    const qsizetype count = samples.size() / 2;
    CHECK(std::abs(count / 48000.0 - seconds) < 0.035);
    constexpr int edge = 2400;
    int crossings = 0;
    for (qsizetype index = edge; index + edge < count; ++index) {
        const auto before = qFromLittleEndian<qint16>(samples.constData() + 2 * (index - 1));
        const auto after = qFromLittleEndian<qint16>(samples.constData() + 2 * index);
        crossings += before <= 0 && after > 0;
    }
    CHECK(std::abs(crossings * 48000.0 / (count - 2 * edge) - frequency) < 5.0);
    if (!measured.isEmpty()) {
        QByteArray diagnostics;
        CHECK(run(ffmpeg, {QStringLiteral("-nostdin"), QStringLiteral("-i"), path,
                           QStringLiteral("-af"), QStringLiteral("ebur128=peak=true:framelog=verbose"),
                           QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")}, nullptr, &diagnostics));
        const auto summary = QString::fromUtf8(diagnostics).section(QStringLiteral("Summary:"), -1);
        const auto integrated = QRegularExpression(QStringLiteral("I:\\s*(-?\\d+\\.\\d+) LUFS")).match(summary);
        const auto peak = QRegularExpression(QStringLiteral("Peak:\\s*(-?\\d+\\.\\d+) dBFS")).match(summary);
        CHECK(integrated.hasMatch() && peak.hasMatch());
        const double lufs = integrated.captured(1).toDouble();
        const double peakDb = peak.captured(1).toDouble();
        CHECK(std::abs(lufs + 16.0) < 0.65 && peakDb <= -0.9);
        CHECK(std::abs(lufs - measured.value(QStringLiteral("loudness_lufs")).toDouble()) <= 0.25);
        CHECK(std::abs(peakDb - measured.value(QStringLiteral("true_peak_dbtp")).toDouble()) <= 0.3);
        qInfo().noquote() << "Independent decoded range WAV:" << count << "mono frames,"
                          << integrated.captured(1) << "LUFS," << peak.captured(1) << "dBTP";
    }
    return true;
}

bool verifyVideo(McpClient &client, const QString &ffmpeg, const QDir &directory)
{
    const auto inOut = client.call(QStringLiteral("set_in_out"),
                                   {{QStringLiteral("in"), 0.0}, {QStringLiteral("out"), 1.0}});
    CHECK(!result(inOut).isEmpty() && !toolError(inOut));
    const QJsonObject arguments = {
        {QStringLiteral("name"), QStringLiteral("CON")},
        {QStringLiteral("format"), QStringLiteral("video")},
        {QStringLiteral("shape"), QStringLiteral("vertical")},
        {QStringLiteral("height"), 180},
        {QStringLiteral("codec"), QStringLiteral("hevc")},
        {QStringLiteral("quality"), QStringLiteral("web")},
        {QStringLiteral("include_audio"), false},
        {QStringLiteral("range_only"), true},
        {QStringLiteral("wait"), true},
    };
    const auto response = client.read(client.post(QStringLiteral("export"), arguments), 20000);
    const auto output = content(response);
    CHECK(!toolError(response) && output.value(QStringLiteral("status")) == QStringLiteral("done"));
    const auto path = QDir::fromNativeSeparators(output.value(QStringLiteral("file")).toString());
    CHECK(path == directory.filePath(QStringLiteral("_CON.mp4")));
    Asset video(er_media_probe(path.toUtf8().constData(), nullptr));
    CHECK(video && video->kind == ER_MEDIA_VIDEO && !video->has_audio);
    CHECK(video->width == 180 && video->height == 320 && std::abs(video->duration - 1.0) < 0.05);
    CHECK(output.value(QStringLiteral("size")) == QStringLiteral("%1×%2").arg(video->width).arg(video->height));
    QByteArray diagnostics;
    CHECK(run(ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-i"), path,
                       QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-frames:v"), QStringLiteral("1"),
                       QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")}, nullptr, &diagnostics));
    CHECK(diagnostics.contains("Video: hevc") && !diagnostics.contains("Audio:"));
    qInfo() << "Decoded silent vertical HEVC" << video->width << "×" << video->height
            << "with safe name" << QFileInfo(path).fileName();
    return true;
}

bool checkSchema(McpClient &client, bool &canCancel)
{
    const auto methods = result(client.send(QStringLiteral("tools/list"))).value(QStringLiteral("tools")).toArray();
    QJsonObject properties;
    bool status = false;
    for (const auto &value : methods) {
        const auto method = value.toObject();
        const auto name = method.value(QStringLiteral("name")).toString();
        if (name == QStringLiteral("export"))
            properties = method.value(QStringLiteral("inputSchema")).toObject()
                             .value(QStringLiteral("properties")).toObject();
        else if (name == QStringLiteral("export_status"))
            status = true;
        else if (name == QStringLiteral("cancel_export"))
            canCancel = true;
    }
    CHECK(status && !properties.isEmpty());
    const auto format = properties.value(QStringLiteral("format")).toObject().value(QStringLiteral("enum")).toArray();
    CHECK(format.contains(QStringLiteral("video")) && format.contains(QStringLiteral("audio")));
    CHECK(properties.value(QStringLiteral("wait")).toObject().value(QStringLiteral("type")) ==
          QStringLiteral("boolean"));
    CHECK(properties.contains(QStringLiteral("range_only")) && properties.contains(QStringLiteral("reframe_y")) &&
          properties.contains(QStringLiteral("loudness")) && properties.contains(QStringLiteral("include_audio")));
    const QJsonObject invalid[] = {
        {{QStringLiteral("format"), QStringLiteral("wav")}},
        {{QStringLiteral("shape"), QStringLiteral("wide")}},
        {{QStringLiteral("height"), 143}},
        {{QStringLiteral("format"), QStringLiteral("audio")}, {QStringLiteral("loudness"), -41}},
        {{QStringLiteral("wait"), QStringLiteral("true")}},
        {{QStringLiteral("format"), QStringLiteral("audio")}, {QStringLiteral("range_only"), true}},
    };
    for (const auto &arguments : invalid) {
        const auto response = client.call(QStringLiteral("export"), arguments);
        if (!toolError(response)) {
            qCritical().noquote() << "Expected rejected export" << arguments << response;
            return false;
        }
    }
    return true;
}

bool verifyAbandoned(const QUrl &endpoint, QtExportQueue &queue, const QString &path)
{
    McpClient client(endpoint);
    CHECK(client.initialize());
    auto arguments = exportArguments(QFileInfo(path).completeBaseName());
    arguments.insert(QStringLiteral("wait"), true);
    QNetworkReply *waiter = client.post(QStringLiteral("export"), arguments);
    CHECK(waitFor([&] { return !queueJob(queue, path).isEmpty() || waiter->isFinished(); }));
    CHECK(!waiter->isFinished() && client.end());
    CHECK(waitFor([&] { return waiter->isFinished(); }));
    CHECK(McpClient::statusOf(waiter) != 200 && !queueJob(queue, path).isEmpty());
    QNetworkReply *expired = client.post(QStringLiteral("export_status"));
    CHECK(waitFor([&] { return expired->isFinished(); }));
    CHECK(McpClient::statusOf(expired) == 404);
    return true;
}

bool verifyCancel(McpClient &client, QtExportQueue &queue, const QString &path)
{
    const auto start = content(client.call(QStringLiteral("export"),
                                           exportArguments(QFileInfo(path).completeBaseName())));
    const auto id = start.value(QStringLiteral("id")).toString();
    CHECK(!id.isEmpty() && queueJob(queue, path).value(QStringLiteral("status")) == QStringLiteral("waiting"));
    const auto cancelled = content(client.call(QStringLiteral("cancel_export"),
                                               {{QStringLiteral("id"), id}}));
    CHECK(cancelled.value(QStringLiteral("cancel_requested")).toBool());
    CHECK(queueJob(queue, path).value(QStringLiteral("status")) == QStringLiteral("cancelled"));
    return true;
}

bool stdioConcurrent(QProcess &process, const QString &app, const QUrl &endpoint,
                     QtExportQueue &queue, const QString &path)
{
    process.start(app, {QStringLiteral("--mcp"), QStringLiteral("--mcp-port"), QString::number(endpoint.port())});
    CHECK(process.waitForStarted());
    const auto write = [&](const QByteArray &request) { return process.write(request + '\n') == request.size() + 1; };
    CHECK(write(rpc(501, QStringLiteral("initialize"), hello())));
    CHECK(result(readLine(process)).contains(QStringLiteral("protocolVersion")));
    CHECK(write(rpc(-1, QStringLiteral("notifications/initialized"))));

    auto arguments = exportArguments(QFileInfo(path).completeBaseName());
    arguments.insert(QStringLiteral("wait"), true);
    QElapsedTimer waiting;
    waiting.start();
    CHECK(write(rpc(502, QStringLiteral("tools/call"), tool(QStringLiteral("export"), arguments))));
    CHECK(waitFor([&] { return !queueJob(queue, path).isEmpty(); }));
    CHECK(write(rpc(503, QStringLiteral("ping"))));
    CHECK(write(rpc(504, QStringLiteral("tools/call"), tool(QStringLiteral("get_project")))));

    // The earlier waiter must stay pending while the same stdin remains usable
    // for both the bridge's local RPC and one forwarded to the GUI server.
    QSet<int> immediate;
    for (int i = 0; i < 2; ++i) {
        const auto reply = readLine(process);
        CHECK(reply.value(QStringLiteral("result")).isObject() && !toolError(reply));
        immediate.insert(reply.value(QStringLiteral("id")).toInt());
    }
    CHECK(immediate == QSet<int>({503, 504}));
    CHECK(waitFor([&] { return waiting.elapsed() >= 4250 || process.canReadLine(); }, 6000));
    CHECK(!process.canReadLine() && process.state() == QProcess::Running);
    return true;
}

bool verify(const QString &ffmpeg, const QString &app, const QTemporaryDir &workspace)
{
    const auto firstProject = workspace.filePath(QStringLiteral("工程 A/音频 A.room"));
    const auto secondProject = workspace.filePath(QStringLiteral("工程 B/音频 B.room"));
    CHECK(fixture(ffmpeg, firstProject, 440, true) && fixture(ffmpeg, secondProject, 660));
    const auto firstDir = QFileInfo(firstProject).dir();
    const auto secondDir = QFileInfo(secondProject).dir();
    const auto existing = firstDir.filePath(QStringLiteral("默认导出.wav"));
    const auto first = firstDir.filePath(QStringLiteral("默认导出 2.wav"));
    const auto second = secondDir.filePath(QStringLiteral("选区 响度.wav"));
    const auto gui = firstDir.filePath(QStringLiteral("GUI 同一队列.wav"));
    const auto later = firstDir.filePath(QStringLiteral("排队后创建.wav"));
    const auto abandoned = firstDir.filePath(QStringLiteral("断开等待.wav"));
    const auto bridgeWav = firstDir.filePath(QStringLiteral("桥接等待.wav"));
    const auto cancelled = firstDir.filePath(QStringLiteral("取消等待.wav"));
    const QByteArray firstSentinel("pre-existing WAV name");
    const QByteArray laterSentinel("created after MCP accepted the export");
    CHECK(writeSentinel(existing, firstSentinel));

    EditorSessions sessions(workspace.filePath(QStringLiteral("profile")), false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(firstProject)));
    EditorController *origin = sessions.active();
    CHECK(sessions.openFile(QUrl::fromLocalFile(secondProject)));
    QPointer<EditorController> other(sessions.active());
    CHECK(other && other != origin && sessions.tabs().size() == 2);
    QtExportQueue &queue = *origin->exportQueue();
    CHECK(other->exportQueue() == &queue);
    sessions.selectTab(0);
    CHECK(sessions.active() == origin);

    origin->startMcp();
    CHECK(origin->mcpEnabled());
    const QUrl endpoint = origin->mcpEndpoint();
    CHECK(endpoint.host() == QStringLiteral("127.0.0.1") && endpoint.port() > 0);
    McpClient http(endpoint);
    CHECK(http.initialize());
    bool canCancel = false;
    CHECK(checkSchema(http, canCancel) && queue.jobs().isEmpty());

    ExportGate gate;
    CHECK(gate.ready());
    origin->exportProject(QUrl::fromLocalFile(gui), ER_EXPORT_WAV);
    CHECK(queue.activeId() == queueJob(queue, gui).value(QStringLiteral("id")).toString() && queue.busy());
    const auto response = http.call(QStringLiteral("export"), exportArguments(QFileInfo(existing).completeBaseName()));
    const auto started = content(response);
    CHECK(!toolError(response) && started.value(QStringLiteral("status")) == QStringLiteral("started"));
    CHECK(QDir::fromNativeSeparators(started.value(QStringLiteral("file")).toString()) == first &&
          started.value(QStringLiteral("size")) == QStringLiteral("audio") && !QFileInfo::exists(first));
    CHECK(queueJob(queue, first).value(QStringLiteral("status")) == QStringLiteral("waiting"));

    sessions.selectTab(1);
    CHECK(sessions.active() == other && other->mcpEnabled());
    const auto inOut = http.call(QStringLiteral("set_in_out"),
                                 {{QStringLiteral("in"), 1.0}, {QStringLiteral("out"), 2.0}});
    CHECK(!result(inOut).isEmpty() && !toolError(inOut) && other->hasRange());
    auto arguments = exportArguments(QFileInfo(second).completeBaseName());
    arguments.insert(QStringLiteral("wait"), true);
    arguments.insert(QStringLiteral("range_only"), true);
    arguments.insert(QStringLiteral("loudness"), -16.0);
    QNetworkReply *waiting = http.post(QStringLiteral("export"), arguments);
    CHECK(waitFor([&] { return !queueJob(queue, second).isEmpty() || waiting->isFinished(); }));
    CHECK(!waiting->isFinished());
    const auto status = http.call(QStringLiteral("export_status"));
    CHECK(reported(status, gui).value(QStringLiteral("status")) == QStringLiteral("running"));
    CHECK(reported(status, first).value(QStringLiteral("status")) == QStringLiteral("waiting"));
    CHECK(reported(status, second).value(QStringLiteral("status")) == QStringLiteral("waiting") &&
          !waiting->isFinished());
    sessions.selectTab(0);
    CHECK(sessions.closeTab(1, true) && sessions.tabs().size() == 1 && sessions.active() == origin);
    CHECK(!other && !waiting->isFinished());

    const auto accepted = content(http.call(QStringLiteral("export"), exportArguments(QFileInfo(later).completeBaseName())));
    CHECK(accepted.value(QStringLiteral("status")) == QStringLiteral("started") && !QFileInfo::exists(later));
    CHECK(writeSentinel(later, laterSentinel));
    CHECK(verifyAbandoned(endpoint, queue, abandoned));
    if (canCancel)
        CHECK(verifyCancel(http, queue, cancelled));

    QProcess bridge;
    CHECK(stdioConcurrent(bridge, app, endpoint, queue, bridgeWav));
    gate.release();
    const auto completionResponse = http.read(waiting, 20000);
    const auto complete = content(completionResponse);
    if (complete.value(QStringLiteral("status")) != QStringLiteral("done"))
        qCritical().noquote() << "Export completion:" << completionResponse;
    CHECK(complete.value(QStringLiteral("status")) == QStringLiteral("done") &&
          QDir::fromNativeSeparators(complete.value(QStringLiteral("file")).toString()) == second);
    CHECK(complete.value(QStringLiteral("loudness_lufs")).isDouble() &&
          std::abs(complete.value(QStringLiteral("loudness_lufs")).toDouble() + 16.0) < 0.65);
    CHECK(complete.value(QStringLiteral("true_peak_dbtp")).isDouble() &&
          complete.value(QStringLiteral("true_peak_dbtp")).toDouble() <= -0.9);
    const auto fromBridge = readLine(bridge);
    CHECK(fromBridge.value(QStringLiteral("id")).toInt() == 502 &&
          content(fromBridge).value(QStringLiteral("status")) == QStringLiteral("done"));
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitStatus() == QProcess::NormalExit && bridge.exitCode() == 0);
    CHECK(waitFor([&] { return !queue.busy(); }));
    const auto finished = http.call(QStringLiteral("export_status"));
    for (const auto &path : {gui, first, second, abandoned, bridgeWav})
        CHECK(reported(finished, path).value(QStringLiteral("status")) == QStringLiteral("done"));
    const auto rangeStatus = reported(finished, second);
    CHECK(rangeStatus.value(QStringLiteral("loudness_lufs")) == complete.value(QStringLiteral("loudness_lufs")) &&
          rangeStatus.value(QStringLiteral("true_peak_dbtp")) == complete.value(QStringLiteral("true_peak_dbtp")));
    CHECK(reported(finished, later).value(QStringLiteral("status")).toString().startsWith(QStringLiteral("failed")));
    if (canCancel)
        CHECK(reported(finished, cancelled).value(QStringLiteral("status")) == QStringLiteral("cancelled") &&
              !QFileInfo::exists(cancelled));
    CHECK(preserved(existing, firstSentinel) && preserved(later, laterSentinel));
    CHECK(verifyWav(ffmpeg, first, 4.0, 440) && verifyWav(ffmpeg, second, 1.0, 660, complete));
    CHECK(verifyVideo(http, ffmpeg, firstDir));
    CHECK(http.end());
    qInfo() << "MCP export, parallel status, two project snapshots, shared GUI queue, disconnected waiter,"
               " stdio concurrency and destination preservation verified.";
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("Editroom MCP export regression"));
    QCoreApplication::setApplicationName(QStringLiteral("Editroom MCP export regression"));
    QTemporaryDir workspace;
    if (argc != 3 || !workspace.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, workspace.filePath(QStringLiteral("settings")));
    const auto arguments = app.arguments();
    return verify(arguments.at(1), arguments.at(2), workspace) ? 0 : 1;
}

