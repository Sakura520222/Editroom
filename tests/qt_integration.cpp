#include "editor.hpp"
#include "editor_sessions.hpp"
#include "mcp.hpp"
#include "platform_open.hpp"
#include "preview.hpp"
#include "source_preview.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QColor>
#include <QFile>
#include <QFileOpenEvent>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <cmath>

namespace {
bool waitFor(const auto &ready, int milliseconds = 10000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        if (ready())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return ready();
}

bool run(const QString &program, const QStringList &arguments)
{
    QProcess process;
    process.start(program, arguments);
    if (process.waitForStarted() && process.waitForFinished(20000) &&
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
        return true;
    qCritical().noquote() << program << arguments << process.errorString()
                          << process.readAllStandardOutput() << process.readAllStandardError();
    return false;
}

int clipCount(const EditorController &editor)
{
    int count = 0;
    for (const QVariant &track : editor.tracks())
        count += track.toMap().value(QStringLiteral("clips")).toList().size();
    return count;
}

QVariantMap trackById(const EditorController &editor, const QString &id)
{
    for (const QVariant &value : editor.tracks()) {
        const QVariantMap track = value.toMap();
        if (track.value(QStringLiteral("id")).toString() == id)
            return track;
    }
    return {};
}

bool frameColor(PreviewProvider &preview, bool blue, const QString &id = QStringLiteral("frame"))
{
    QSize size;
    const QImage image = preview.requestImage(id, &size, {});
    if (image.isNull())
        return false;
    const QColor color = image.pixelColor(size.width() / 2, size.height() / 2);
    return blue ? color.blue() > 180 && color.red() < 70 : color.red() > 180 && color.blue() < 70;
}

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition << editor.status(); \
        return false; \
    } \
} while (false)

bool verifyMcp(EditorController &editor, EditorSessions *sessions = nullptr)
{
    std::unique_ptr<QtMcp> server;
    QUrl endpoint;
    if (sessions) {
        editor.startMcp();
        CHECK(editor.mcpEnabled());
        endpoint = editor.mcpEndpoint();
    } else {
        server = std::make_unique<QtMcp>(editor);
        CHECK(server->start(0, nullptr));
        endpoint = QUrl(QStringLiteral("http://127.0.0.1:%1/mcp").arg(server->port()));
    }
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QByteArray session;
    QJsonObject response;
    auto post = [&](const QByteArray &json, int expected) {
        if (!session.isEmpty())
            request.setRawHeader("Mcp-Session-Id", session);
        QNetworkReply *reply = network.post(request, json);
        if (!waitFor([&] { return reply->isFinished(); })) {
            reply->abort();
            reply->deleteLater();
            return false;
        }
        const bool ok = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == expected;
        if (reply->hasRawHeader("Mcp-Session-Id"))
            session = reply->rawHeader("Mcp-Session-Id");
        response = QJsonDocument::fromJson(reply->readAll()).object();
        reply->deleteLater();
        return ok;
    };
    CHECK(post(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"qt-integration","version":"1"}}})", 200));
    CHECK(!session.isEmpty());
    CHECK(post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", 202));
    const qsizetype before = editor.markers().size();
    CHECK(post(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"set_marker","arguments":{"time":0.8,"name":"MCP mark"}}})", 200));
    CHECK(!response.value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool());
    CHECK(editor.markers().size() == before + 1);
    editor.undo();
    CHECK(editor.markers().size() == before);
    editor.redo();
    CHECK(editor.markers().size() == before + 1);
    editor.undo();
    if (sessions) {
        const QByteArray initializedSession = session;
        sessions->selectTab(1);
        auto *other = sessions->active();
        CHECK(other != &editor && other->mcpEnabled() && other->markers().isEmpty());
        CHECK(post(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"set_marker","arguments":{"time":0.9,"name":"Other tab"}}})", 200));
        CHECK(!response.value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool());
        CHECK(session == initializedSession && other->markers().size() == 1 && editor.markers().size() == before);
        sessions->selectTab(0);
    }
    return true;
}

bool writeSessionProject(const QString &path, bool blue)
{
    Project project(er_project_new());
    project->width = 160;
    project->height = 90;
    const ErColor color = blue ? ErColor{0, 0, 1, 1} : ErColor{1, 0, 0, 1};
    return er_project_add_solid(project.get(), 0, 2, &color, nullptr, nullptr) &&
           er_project_save(project.get(), path.toUtf8().constData(), nullptr);
}

bool writeCrashedSession(const QString &directory, const QUrl &a, const QUrl &b)
{
    EditorSessions sessions(directory);
    sessions.restore();
    auto &editor = *sessions.active();
    sessions.setAutosaveEnabled(false);
    CHECK(sessions.openFile(a));
    sessions.active()->seek(0.25);
    sessions.active()->addMarker();
    CHECK(sessions.openFile(b));
    sessions.active()->seek(0.5);
    sessions.active()->addMarker();
    sessions.newTab();
    CHECK(!sessions.active()->autosaveEnabled());
    sessions.active()->addGeneratedClip(false);
    sessions.selectTab(1);
    CHECK(sessions.prepareQuit());
    QFile ready(QDir(directory).filePath(QStringLiteral("ready")));
    CHECK(ready.open(QIODevice::WriteOnly));
    ready.close();
    return QCoreApplication::exec() == 0;
}

bool verifySessions(const QString &app)
{
    QTemporaryDir directory;
    EditorSessions sessions({}, false);
    sessions.restore();
    auto &editor = *sessions.active();
    CHECK(directory.isValid());
    const QUrl a = QUrl::fromLocalFile(directory.filePath(QStringLiteral("原剪辑.room")));
    const QUrl b = QUrl::fromLocalFile(directory.filePath(QStringLiteral("另一个.cutplay")));
    CHECK(writeSessionProject(a.toLocalFile(), false) && writeSessionProject(b.toLocalFile(), true));
    CHECK(sessions.openFile(a) && sessions.tabs().size() == 1);
    QString solid;
    for (const QVariant &track : editor.tracks()) {
        const auto clips = track.toMap().value(QStringLiteral("clips")).toList();
        if (!clips.isEmpty()) {
            solid = clips.first().toMap().value(QStringLiteral("id")).toString();
            break;
        }
    }
    CHECK(!solid.isEmpty());
    editor.selectClip(solid);
    editor.seek(0.25);
    PreviewProvider preview(sessions.previews());
    auto hasPreview = [&](const EditorController &tab, bool blue) {
        return !tab.previewSource().isEmpty() &&
            frameColor(preview, blue, tab.previewSource().path().mid(1));
    };
    CHECK(waitFor([&] { return hasPreview(editor, false); }));
    editor.copySelection(false);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0.25; }));
    CHECK(sessions.openFile(b) && sessions.tabs().size() == 2);
    auto *other = sessions.active();
    CHECK(!editor.playing() && editor.previewSource().isEmpty() && other->exportQueue() == editor.exportQueue());
    const double stoppedAt = editor.time();
    CHECK(waitFor([&] { return hasPreview(*other, true); }));
    CHECK(other->selectedClipId().isEmpty() && !other->canUndo() && other->canPaste());
    other->seek(2.0);
    other->pasteAtPlayhead();
    CHECK(clipCount(*other) == 2 && clipCount(editor) == 1 && !editor.canUndo());
    CHECK(!sessions.saveActive(a) && !sessions.closeTab(1));
    other->undo();
    CHECK(!other->dirty() && other->canRedo());
    CHECK(sessions.openFile(a) && sessions.tabs().size() == 2 && sessions.active() == &editor);
    CHECK(editor.time() == stoppedAt && editor.selectedClipId() == solid);
    CHECK(waitFor([&] { return hasPreview(editor, false); }));
    CHECK(verifyMcp(editor, &sessions));
    CHECK(run(app, {QStringLiteral("--smoke-test"), a.toLocalFile(), b.toLocalFile()}));
    other->undo();
    editor.seek(0.25);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0.25; }));
    int activeChanges = 0;
    QObject::connect(&sessions, &EditorSessions::activeChanged, &editor, [&] { ++activeChanges; });
    CHECK(sessions.closeTab(1) && sessions.active() == &editor && sessions.tabs().size() == 1 &&
          editor.playing() && activeChanges == 0);
    editor.togglePlayback();

    const QString crash = directory.filePath(QStringLiteral("Crash profile"));
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--write-crash"), crash, a.toLocalFile(), b.toLocalFile()});
    CHECK(child.waitForStarted());
    const bool ready = waitFor([&] {
        return child.state() == QProcess::NotRunning || QFile::exists(QDir(crash).filePath(QStringLiteral("ready")));
    });
    if (ready && child.state() == QProcess::NotRunning)
        qCritical().noquote() << child.readAllStandardError();
    CHECK(ready && child.state() == QProcess::Running);
    child.kill();
    CHECK(child.waitForFinished(5000));
    EditorSessions recovered(crash);
    recovered.restore();
    CHECK(recovered.tabs().size() == 3 && recovered.currentIndex() == 1 &&
          recovered.active()->projectUrl() == b && recovered.active()->dirty() &&
          recovered.active()->markers().size() == 1);
    recovered.selectTab(0);
    CHECK(recovered.active()->projectUrl() == a && recovered.active()->dirty() &&
          recovered.active()->markers().size() == 1);
    recovered.selectTab(2);
    CHECK(recovered.active()->projectUrl().isEmpty() && recovered.active()->dirty() &&
          clipCount(*recovered.active()) == 1);
    CHECK(!recovered.closeTab(2) && recovered.closeTab(2, true) && recovered.tabs().size() == 2);
    qInfo() << "Project tabs, preview isolation, shared clipboard and MCP session, and three crash recoveries verified.";
    return true;
}

bool verifyPlaybackSwitching(const QString &project, const QString &otherProject)
{
    EditorSessions sessions({}, false);
    sessions.restore();
    auto &editor = *sessions.active();
    CHECK(QFile::copy(project, otherProject));
    CHECK(sessions.openFile(QUrl::fromLocalFile(project)) &&
          sessions.openFile(QUrl::fromLocalFile(otherProject)));
    auto *other = sessions.active();
    for (int i = 0; i < 12; ++i) {
        sessions.selectTab(i % 2);
        auto *active = sessions.active();
        active->seek(0.1);
        active->togglePlayback();
        CHECK(waitFor([&] { return active->playing() && active->time() > 0.13; }, 3000));
        CHECK(!(editor.playing() && other->playing()));
    }
    for (int i = 0; i < 32; ++i) {
        sessions.selectTab(i % 2);
        sessions.active()->seek(0.1);
        sessions.active()->togglePlayback();
    }
    CHECK(waitFor([&] { return other->playing() && other->time() > 0.13; }, 3000));
    other->togglePlayback();
    qInfo() << "Repeated playback handoff between projects verified with real audio.";
    return true;
}

bool verifySourceSession(const QString &project, const QString &otherProject)
{
    EditorSessions sessions({}, false);
    sessions.restore();
    auto &editor = *sessions.active();
    CHECK(QFile::copy(project, otherProject));
    CHECK(sessions.openFile(QUrl::fromLocalFile(project)));
    QString clip;
    for (const QVariant &row : editor.tracks()) {
        const auto clips = row.toMap().value(QStringLiteral("clips")).toList();
        if (!clips.isEmpty()) {
            clip = clips.first().toMap().value(QStringLiteral("id")).toString();
            break;
        }
    }
    CHECK(!clip.isEmpty() && !editor.assets().isEmpty());
    const QString asset = editor.assets().first().toMap().value(QStringLiteral("id")).toString();
    editor.selectClip(clip);
    editor.seek(0.25);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0.25; }));
    const double timelineTime = editor.time();
    auto *source = editor.sourcePreview();
    CHECK(source && editor.openSourcePreview(asset) && source->active() && !editor.playing());
    CHECK(waitFor([&] { return !source->previewSource().isEmpty(); }));
    source->seek(0.6);
    source->togglePlayback();
    CHECK(waitFor([&] { return source->playing() && source->time() > 0.6; }));
    CHECK(editor.time() == timelineTime && editor.selectedClipId() == clip);
    source->close();
    CHECK(!source->active() && !source->playing() && editor.time() == timelineTime &&
          editor.selectedClipId() == clip);
    CHECK(editor.openSourcePreview(asset));
    source->togglePlayback();
    CHECK(waitFor([&] { return source->playing() && source->time() > 0.1; }));
    CHECK(sessions.openFile(QUrl::fromLocalFile(otherProject)) && !source->active());
    auto *other = sessions.active();
    other->togglePlayback();
    CHECK(waitFor([&] { return other->playing() && other->time() > 0.1; }));
    CHECK(editor.time() == timelineTime && editor.selectedClipId() == clip && !source->playing());
    other->togglePlayback();
    qInfo() << "Source preview preserves timeline position/selection and hands playback off across tabs.";
    return true;
}

bool verifyExternalFiles(const QString &project, const QString &source, const QString &app)
{
    EditorSessions sessions({}, false);
    sessions.restore();
    auto &editor = *sessions.active();
    QTemporaryDir workspace;
    CHECK(workspace.isValid());
    const QString forward = workspace.filePath(QStringLiteral("外部文件 甲.mp4"));
    const QString queued = workspace.filePath(QStringLiteral("外部文件 乙.mp4"));
    const QString queuedNext = workspace.filePath(QStringLiteral("外部文件 丙.mp4"));
    CHECK(QFile::copy(source, forward) && QFile::copy(source, queued) && QFile::copy(source, queuedNext));

    PlatformOpen receiver;
    QString error;
    CHECK(receiver.start(workspace.path(), {}, &error) == PlatformOpen::Result::Primary);
    auto *application = QCoreApplication::instance();
    application->installEventFilter(&receiver);
    QFileOpenEvent mediaEvent(source);
    QFileOpenEvent projectEvent(project);
    CHECK(QCoreApplication::sendEvent(application, &mediaEvent));
    CHECK(QCoreApplication::sendEvent(application, &projectEvent));
    int requests = 0;
    bool launch = false;
    bool opened = false;
    receiver.setHandler([&](const QStringList &paths, bool atLaunch) {
        opened = openExternalFiles(sessions, paths, atLaunch);
        launch = atLaunch;
        ++requests;
    });
    CHECK(waitFor([&] { return requests == 1 && !sessions.active()->importing(); }));
    CHECK(opened && launch && sessions.tabs().size() == 2 &&
          editor.projectUrl() == QUrl::fromLocalFile(project) &&
          sessions.active()->projectUrl().isEmpty() && sessions.active()->assets().size() == 1);

    QProcess secondary;
    secondary.start(QCoreApplication::applicationFilePath(),
        {QStringLiteral("--forward-files"), workspace.path(), forward, project});
    CHECK(secondary.waitForStarted());
    CHECK(waitFor([&] { return secondary.state() == QProcess::NotRunning; }));
    if (secondary.exitCode() != 0)
        qCritical().noquote() << secondary.readAllStandardError();
    CHECK(secondary.exitStatus() == QProcess::NormalExit && secondary.exitCode() == 0);
    CHECK(waitFor([&] { return requests == 2 && !editor.importing(); }));
    CHECK(opened && !launch && sessions.tabs().size() == 2 &&
          sessions.active() == &editor && editor.assets().size() == 2);

    QFileOpenEvent atRuntime(queued);
    CHECK(QCoreApplication::sendEvent(application, &atRuntime));
    CHECK(waitFor([&] { return requests == 3 && !editor.importing(); }));
    CHECK(!launch && sessions.active() == &editor && editor.assets().size() == 3);
    const QString queuedAgain = workspace.filePath(QStringLiteral("外部文件 丁.mp4"));
    CHECK(QFile::copy(source, queuedAgain));
    CHECK(!receiver.deliverDrop({QUrl(QStringLiteral("https://example.invalid/video.mp4"))}));
    CHECK(receiver.deliverDrop({QUrl::fromLocalFile(queuedNext)}) && editor.importing());
    CHECK(receiver.deliverDrop({QUrl::fromLocalFile(queuedAgain)}) && editor.importing());
    CHECK(waitFor([&] { return !editor.importing(); }) && editor.assets().size() == 5);
    const QString abandoned = workspace.filePath(QStringLiteral("Abandoned owner"));
    const QString initialized = workspace.filePath(QStringLiteral("owner-ready"));
    QProcess owner;
    owner.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--own-file-channel"), abandoned, initialized});
    CHECK(owner.waitForStarted());
    CHECK(waitFor([&] { return QFile::exists(initialized); }));
    owner.kill();
    CHECK(owner.waitForFinished(5000));
    PlatformOpen replacement;
    CHECK(replacement.start(abandoned, {}, &error) == PlatformOpen::Result::Primary);
    CHECK(run(app, {QStringLiteral("--smoke-test"), source, project}));
    qInfo() << "Startup/runtime file routing, Unicode forwarding, queued imports and dead-owner takeover verified.";
    return true;
}

bool verifyWorkspaceController()
{
    QTemporaryDir settings;
    const auto preview = std::make_shared<PreviewStore>();
    EditorController editor(preview);
    CHECK(settings.isValid());
    const QString project = settings.filePath(QStringLiteral("工作区.room"));
    {
        EditorController writing(preview);
        writing.enableWorkspace(settings.path(), false);
        CHECK(writing.saveProject(QUrl::fromLocalFile(project)));
        writing.addMarker();
        CHECK(writing.dirty());
        CHECK(waitFor([&] { return !writing.dirty(); }));
        CHECK(writing.recentProjects().contains(project));
    }
    editor.enableWorkspace(settings.path());
    CHECK(editor.projectUrl() == QUrl::fromLocalFile(project));
    CHECK(editor.markers().size() == 1 && !editor.dirty());
    editor.clearRecentProjects();
    CHECK(editor.recentProjects().isEmpty());
    return true;
}

bool verifyClipProperties(EditorController &editor)
{
    const QString clip = editor.selectedClipId();
    const auto initial = editor.clipProperties(clip);
    const QVariantMap ramp{
        {QStringLiteral("enabled"), true}, {QStringLiteral("startSpeed"), 0.5},
        {QStringLiteral("endSpeed"), 1.75}, {QStringLiteral("points"), QVariantList{0.0, 0.3, 0.7, 1.0}}
    };
    const QVariantMap invalid{
        {QStringLiteral("fadeIn"), 0.15}, {QStringLiteral("transition"), int(ER_TRANSITION_DISSOLVE)},
        {QStringLiteral("transitionDuration"), 0.3}
    };
    CHECK(!editor.applyClipProperties(clip, invalid));
    CHECK(editor.clipProperties(clip) == initial);
    CHECK(editor.applyClipProperties(clip, {{QStringLiteral("fadeIn"), 0.15}, {QStringLiteral("speed"), 1.25},
                                           {QStringLiteral("ramp"), ramp}, {QStringLiteral("fadeInCurve"), int(ER_FADE_SMOOTH)}}));
    const auto retimed = editor.clipProperties(clip);
    CHECK(retimed.value(QStringLiteral("fadeIn")).toDouble() == 0.15);
    CHECK(retimed.value(QStringLiteral("speed")).toDouble() == 1.25);
    CHECK(retimed.value(QStringLiteral("ramp")).toMap().value(QStringLiteral("enabled")).toBool());
    editor.undo();
    CHECK(editor.clipProperties(clip) == initial);

    const QVariantMap motion{{QStringLiteral("mode"), int(ER_MOTION_IN_OUT)}, {QStringLiteral("from"), 1.0},
                              {QStringLiteral("p1"), 0.2}, {QStringLiteral("p2"), 0.6}};
    const QVariantMap transform{{QStringLiteral("scale"), 0.6}, {QStringLiteral("x"), 0.15},
                                 {QStringLiteral("y"), -0.05}, {QStringLiteral("zoom"), motion}};
    CHECK(editor.applyClipProperties(clip, {{QStringLiteral("transform"), transform}}));
    const auto positioned = editor.clipProperties(clip).value(QStringLiteral("transform")).toMap();
    CHECK(positioned.value(QStringLiteral("scale")).toDouble() == 0.6);
    CHECK(positioned.value(QStringLiteral("x")).toDouble() == 0.15);
    CHECK(positioned.value(QStringLiteral("zoom")).toMap().value(QStringLiteral("mode")).toInt() == ER_MOTION_IN_OUT);
    CHECK(editor.applyClipProperties(clip, {{QStringLiteral("transform"), QVariantMap{{QStringLiteral("reset"), true}}}}));
    CHECK(editor.clipProperties(clip) == initial);
    editor.undo();
    editor.undo();
    CHECK(editor.clipProperties(clip) == initial);

    const QVariantMap grade{
        {QStringLiteral("look"), QStringLiteral("Golden hour")},
        {QStringLiteral("lookIntensity"), 0.75}, {QStringLiteral("exposure"), 0.25},
        {QStringLiteral("midtones"), QVariantMap{{QStringLiteral("level"), 8.0}, {QStringLiteral("x"), 0.2}}}
    };
    const QVariantMap effects{{QStringLiteral("mask"), QVariantMap{
        {QStringLiteral("enabled"), true}, {QStringLiteral("width"), 0.55},
        {QStringLiteral("outside"), true}, {QStringLiteral("feather"), 18.0}}}};
    CHECK(editor.applyClipProperties(clip, {{QStringLiteral("grade"), grade}, {QStringLiteral("effects"), effects}}));
    const QVariantMap colored = editor.clipProperties(clip);
    CHECK(colored.value(QStringLiteral("grade")).toMap().value(QStringLiteral("look")).toString() == QStringLiteral("Golden hour"));
    CHECK(colored.value(QStringLiteral("effects")).toMap().value(QStringLiteral("mask")).toMap()
              .value(QStringLiteral("width")).toDouble() == 0.55);
    editor.undo();
    CHECK(editor.clipProperties(clip) == initial);

    const int before = clipCount(editor);
    editor.addGeneratedClip(true);
    CHECK(clipCount(editor) == before + 1);
    const QString title = editor.selectedClipId();
    const QVariantMap style{{QStringLiteral("text"), QStringLiteral("片头")}, {QStringLiteral("bold"), true},
                            {QStringLiteral("color"), QColor("#fbecd0")}};
    CHECK(editor.applyClipProperties(title, {{QStringLiteral("style"), style}}));
    CHECK(editor.clipProperties(title).value(QStringLiteral("style")).toMap().value(QStringLiteral("text")).toString()
          == QStringLiteral("片头"));
    editor.undo();
    editor.undo();
    CHECK(clipCount(editor) == before);
    editor.selectClip(clip);
    return true;
}

bool verifyTimelineCommands(EditorController &editor)
{
    const QString original = editor.selectedClipId();
    const double length = editor.duration();
    QString video, audio;
    for (const QVariant &value : editor.tracks()) {
        const QVariantMap track = value.toMap();
        if (track.value(QStringLiteral("clips")).toList().isEmpty())
            continue;
        (track.value(QStringLiteral("kind")).toString() == QStringLiteral("video") ? video : audio) =
            track.value(QStringLiteral("id")).toString();
    }
    CHECK(!video.isEmpty() && !audio.isEmpty());
    const auto before = editor.tracks();
    editor.placeSelected();
    CHECK(clipCount(editor) == 4);
    CHECK(trackById(editor, video).value(QStringLiteral("clips")).toList().size() == 1);
    CHECK(trackById(editor, audio).value(QStringLiteral("clips")).toList().size() == 1);
    editor.placeSelected();
    CHECK(clipCount(editor) == 6 && editor.tracks().size() == before.size() + 2);
    editor.undo();
    editor.undo();
    CHECK(editor.tracks() == before);
    editor.selectClip(original);
    editor.copySelection(false);
    CHECK(editor.canPaste());
    editor.setTrackFlag(video, QStringLiteral("locked"), true);
    editor.copySelection(true);
    CHECK(clipCount(editor) == 2 && trackById(editor, video).value(QStringLiteral("locked")).toBool());
    editor.undo();
    editor.setTrackFlag(audio, QStringLiteral("muted"), true);
    editor.setTrackFlag(audio, QStringLiteral("solo"), true);
    editor.setTrackGain(audio, -6.0);
    const auto edited = trackById(editor, audio);
    CHECK(edited.value(QStringLiteral("muted")).toBool() && edited.value(QStringLiteral("solo")).toBool() &&
          edited.value(QStringLiteral("gainDb")).toDouble() == -6.0);
    editor.undo();
    editor.undo();
    editor.undo();
    editor.moveTrack(video, true);
    CHECK(editor.tracks().first().toMap().value(QStringLiteral("id")).toString() == video);
    editor.undo();
    editor.detachAudio();
    CHECK(trackById(editor, audio).value(QStringLiteral("clips")).toList().first().toMap()
              .value(QStringLiteral("linkId")).toString().isEmpty());
    editor.undo();
    editor.seek(0.4);
    editor.rippleTrim(true);
    CHECK(std::abs(editor.duration() - (length - 0.4)) < 0.001);
    editor.undo();
    editor.seek(0.6);
    editor.rippleTrim(false);
    CHECK(std::abs(editor.duration() - 0.6) < 0.001);
    editor.undo();
    editor.seek(length);
    editor.placeSelected();
    CHECK(clipCount(editor) == 4);
    editor.selectClip(original);
    editor.rippleDelete();
    CHECK(clipCount(editor) == 2 && std::abs(editor.duration() - length) < 0.001);
    editor.undo();
    editor.undo();
    editor.selectClip(original);
    editor.copySelection(true);
    CHECK(clipCount(editor) == 0 && editor.canPaste());
    editor.pasteAtPlayhead();
    CHECK(clipCount(editor) == 2);
    editor.undo();
    editor.undo();
    editor.selectClip(original);
    editor.seek(0);
    CHECK(editor.tracks() == before);
    return true;
}

bool verifySubtitles(EditorController &editor, const QString &source)
{
    QFile file(source);
    CHECK(file.open(QIODevice::WriteOnly));
    CHECK(file.write("1\n00:00:00,250 --> 00:00:01,500\nFirst imported cue\n\n") > 0);
    file.close();
    const QString clip = editor.selectedClipId();
    editor.importCaptionSource(QUrl::fromLocalFile(source), clip, false);
    const auto panel = editor.captionPanel(clip);
    const QString asset = panel.value(QStringLiteral("assetId")).toString();
    CHECK(!asset.isEmpty() && panel.value(QStringLiteral("enabled")).toBool());
    CHECK(editor.captionTimeline().size() == 1);
    editor.editCaptionCue(asset, 0.25, QStringLiteral("字幕改写"));
    CHECK(editor.captionTimeline().first().toMap().value(QStringLiteral("text")).toString() == QStringLiteral("字幕改写"));
    editor.editCaptionStyle({{QStringLiteral("hidden"), true}});
    CHECK(editor.captionTimeline().isEmpty());
    editor.undo();
    CHECK(editor.captionTimeline().size() == 1);
    editor.removeCaptionTrack();
    CHECK(editor.captionTimeline().isEmpty());
    editor.undo();
    editor.undo();
    CHECK(editor.captionTimeline().first().toMap().value(QStringLiteral("text")).toString() == QStringLiteral("First imported cue"));
    editor.undo();
    CHECK(editor.captionTimeline().isEmpty());
    return true;
}

bool verifyEditor(const QString &ffmpeg, const QString &app)
{
    const QTemporaryDir workspace;
    const auto store = std::make_shared<PreviewStore>();
    PreviewProvider preview(store);
    EditorController editor(store);
    CHECK(workspace.isValid());
    const QString source = workspace.filePath(QStringLiteral("画面与声音.mp4"));
    const QString project = workspace.filePath(QStringLiteral("剪辑.room"));
    const QString legacy = workspace.filePath(QStringLiteral("剪辑.cutplay"));
    const QString output = workspace.filePath(QStringLiteral("成片.mp4"));
    CHECK(run(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("color=red:s=160x90:r=30:d=2,drawbox=c=blue:t=fill:enable=gte(t\\,1)"),
        QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("sine=frequency=440:sample_rate=48000:duration=2"), QStringLiteral("-c:v"), QStringLiteral("mpeg4"),
        QStringLiteral("-g"), QStringLiteral("60"), QStringLiteral("-sc_threshold"), QStringLiteral("0"),
        QStringLiteral("-c:a"), QStringLiteral("aac"), source}));

    editor.importMedia({QUrl::fromLocalFile(source)});
    CHECK(waitFor([&] { return !editor.importing(); }));
    CHECK(editor.assets().size() == 1 && !editor.selectedAssetId().isEmpty() && editor.dirty());
    editor.placeSelected();
    CHECK(clipCount(editor) == 2 && editor.duration() >= 1.99 && !editor.selectedClipId().isEmpty());
    CHECK(verifyTimelineCommands(editor));
    CHECK(verifyClipProperties(editor));
    CHECK(verifySubtitles(editor, workspace.filePath(QStringLiteral("字幕.srt"))));
    CHECK(waitFor([&] { return frameColor(preview, false); }));
    editor.seek(1.5);
    CHECK(waitFor([&] { return frameColor(preview, true); }));
    editor.seek(0.3);
    CHECK(waitFor([&] { return frameColor(preview, false); }));
    editor.seek(0.5);
    editor.splitSelected();
    CHECK(clipCount(editor) == 4 && editor.canUndo());
    editor.undo();
    CHECK(clipCount(editor) == 2 && editor.canRedo());
    editor.redo();
    CHECK(clipCount(editor) == 4);
    editor.addMarker();
    CHECK(editor.markers().size() == 1);
    CHECK(editor.saveProject(QUrl::fromLocalFile(project)) && !editor.dirty());
    CHECK(!editor.saveProject(QUrl::fromLocalFile(source)));
    CHECK(editor.saveProject(QUrl::fromLocalFile(legacy)) && !editor.dirty());
    CHECK(editor.openProject(QUrl::fromLocalFile(legacy)) && clipCount(editor) == 4 && editor.markers().size() == 1);
    editor.exportProject(QUrl::fromLocalFile(legacy), ER_EXPORT_H264, true);
    CHECK(!editor.exporting() && editor.openProject(QUrl::fromLocalFile(legacy)));
    qInfo() << "Project round trip verified.";
    CHECK(verifyMcp(editor));
    qInfo() << "MCP edit and local history verified.";

    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() >= 0.2; }));
    editor.togglePlayback();
    CHECK(!editor.playing());
    editor.exportProject(QUrl::fromLocalFile(output), ER_EXPORT_H264, true);
    CHECK(waitFor([&] { return !editor.exporting(); }, 20000));
    Asset encoded(er_media_probe(output.toUtf8().constData(), nullptr));
    CHECK(encoded && encoded->has_audio && std::abs(encoded->duration - 2.0) < 0.05);
    CHECK(run(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-i"), output,
        QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-map"), QStringLiteral("0:a:0"),
        QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")}));
    CHECK(run(app, {QStringLiteral("--smoke-test"), project}));
    qInfo() << "Playback, full export and QML startup verified.";

    editor.seek(0.4);
    editor.setRangePoint(true);
    editor.seek(0.8);
    editor.setRangePoint(false);
    CHECK(editor.hasRange());
    const QString range = workspace.filePath(QStringLiteral("范围.mp4"));
    editor.exportProject(QUrl::fromLocalFile(range), ER_EXPORT_H264, true, true);
    CHECK(waitFor([&] { return !editor.exporting(); }, 20000));
    Asset cropped(er_media_probe(range.toUtf8().constData(), nullptr));
    CHECK(cropped && cropped->has_audio && std::abs(cropped->duration - 0.4) < 0.05);
    qInfo() << "Range export verified.";
    CHECK(verifyPlaybackSwitching(project, workspace.filePath(QStringLiteral("切换播放.room"))));
    CHECK(verifySourceSession(project, workspace.filePath(QStringLiteral("素材监看.room"))));
    CHECK(verifyExternalFiles(project, source, app));

    const QVariantMap portrait{
        {QStringLiteral("format"), int(ER_EXPORT_HEVC)}, {QStringLiteral("includeAudio"), false},
        {QStringLiteral("shape"), int(ER_EXPORT_PORTRAIT)}, {QStringLiteral("height"), 80},
        {QStringLiteral("centerX"), 0.1}, {QStringLiteral("centerY"), 0.5},
    };
    const auto layout = editor.exportLayout(portrait);
    CHECK(layout.value(QStringLiteral("width")).toInt() == 80 &&
          layout.value(QStringLiteral("height")).toInt() == 100 &&
          layout.value(QStringLiteral("left")).toDouble() == 0.0);
    const QString reframed = workspace.filePath(QStringLiteral("竖版.mp4"));
    editor.exportWithSettings(QUrl::fromLocalFile(reframed), portrait);
    CHECK(waitFor([&] { return !editor.exporting(); }, 20000));
    Asset portraitVideo(er_media_probe(reframed.toUtf8().constData(), nullptr));
    CHECK(portraitVideo && portraitVideo->width == 80 && portraitVideo->height == 100 && !portraitVideo->has_audio);

    editor.newProject();
    editor.pasteAtPlayhead();
    CHECK(editor.assets().size() == 1 && clipCount(editor) == 2 && editor.dirty());
    editor.newProject();
    const QTemporaryDir relocated;
    CHECK(relocated.isValid());
    const QString relocatedSource = relocated.filePath(QStringLiteral("画面与声音.mp4"));
    const QString relocatedProject = relocated.filePath(QStringLiteral("转移.room"));
    CHECK(waitFor([&] { return QFile::rename(source, relocatedSource); }));
    CHECK(QFile::copy(project, relocatedProject));
    CHECK(editor.openProject(QUrl::fromLocalFile(relocatedProject)) && clipCount(editor) == 4);
    CHECK(waitFor([&] { return frameColor(preview, false); }));
    editor.newProject();
    CHECK(waitFor([&] { return QFile::remove(relocatedSource); }));
    qInfo() << "Verified Qt import, linked edits and history, MCP edits, project relocation, decoded seeks,"
               " playback, full and range export, and QML project startup.";
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    QTemporaryDir settings;
    if (!settings.isValid())
        return EXIT_FAILURE;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QCoreApplication::setOrganizationName(QStringLiteral("EditroomTest"));
    if (arguments.size() >= 3 && arguments[1] == QStringLiteral("--forward-files")) {
        PlatformOpen client;
        QString error;
        if (client.start(arguments[2], arguments.mid(3), &error) == PlatformOpen::Result::Forwarded)
            return EXIT_SUCCESS;
        qCritical().noquote() << error;
        return EXIT_FAILURE;
    }
    if (arguments.size() == 4 && arguments[1] == QStringLiteral("--own-file-channel")) {
        PlatformOpen receiver;
        if (receiver.start(arguments[2], {}, nullptr) != PlatformOpen::Result::Primary)
            return EXIT_FAILURE;
        QFile ready(arguments[3]);
        if (!ready.open(QIODevice::WriteOnly))
            return EXIT_FAILURE;
        ready.close();
        return app.exec();
    }
    if (arguments.size() == 5 && arguments[1] == QStringLiteral("--write-crash"))
        return writeCrashedSession(arguments[2], QUrl::fromLocalFile(arguments[3]), QUrl::fromLocalFile(arguments[4]))
            ? EXIT_SUCCESS : EXIT_FAILURE;
    if (arguments.size() != 3)
        return EXIT_FAILURE;
    return verifyEditor(arguments[1], arguments[2]) && verifyWorkspaceController() && verifySessions(arguments[2])
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
