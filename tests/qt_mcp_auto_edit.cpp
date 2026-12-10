#include "auto_edit.hpp"
#include "editor.hpp"
#include "mcp.hpp"
#include "preview.hpp"
#include "qt_analysis_fixture.hpp"
#include "qt_mcp_client.hpp"

extern "C" {
#include "project_internal.h"
}

#include <QDir>
#include <QGuiApplication>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

using namespace Qt::StringLiterals;
using namespace McpTest;
#define CHECK(x) do { if (!(x)) { qCritical() << "Auto edit line" << __LINE__ << #x; return false; } } while (false)

namespace {
QString text(const QJsonObject &response)
{
    const auto c = result(response).value(u"content"_s).toArray();
    return c.isEmpty() ? QString{} : c.first().toObject().value(u"text"_s).toString();
}
QJsonObject project(McpClient &client) { return content(client.call(u"get_project"_s)); }
QJsonArray pictures(const QJsonObject &p)
{
    QJsonArray result;
    for (auto c : p.value(u"clips"_s).toArray()) {
        const auto kind = c.toObject().value(u"kind"_s).toString();
        if (kind == u"video"_s || kind == u"image"_s) result.append(c);
    }
    return result;
}
bool valid(const ErProject &p)
{
    for (guint i = 0; i < p.clips->len; ++i) {
        const auto *c = static_cast<const ErClip *>(p.clips->pdata[i]);
        const auto *t = er_project_track(&p, c->track_id);
        CHECK(t && er_project_valid_clip(&p, c, er_project_asset(&p, c->asset_id), t->kind));
        CHECK(std::abs(c->start * p.fps - std::round(c->start * p.fps)) < 1e-6);
        CHECK(std::abs(c->duration * p.fps - std::round(c->duration * p.fps)) < 1e-6);
    }
    return true;
}

bool planner(const Project &library, const QStringList &ids)
{
    QHash<QString, ClipAnalysis> analyses;
    for (int i = 0; i < 2; ++i) {
        ClipAnalysis a;
        a.duration = 16;
        for (int j = 0; j < 32; ++j) a.samples.append({0.25 + j * 0.5, 0.25, 10, 0.01, 0.4, 0});
        analyses.insert(ids[i], a);
    }
    ClipAnalysis photo;
    photo.duration = 1;
    photo.samples.append({0, 0.45, 10, 0, 0.4, 1});
    analyses.insert(ids[2], photo);
    auto plain = planAutoEdit(Project(er_project_copy(library.get())), analyses, {}, {}, nullptr);
    CHECK(plain.error.isEmpty() && plain.changed && !plain.improving && valid(*plain.project));
    CHECK(er_project_duration(plain.project.get()) >= 12 && er_project_duration(plain.project.get()) <= 42);
    CHECK(plain.project->video_tracks->len >= 2 && plain.project->audio_tracks->len >= 2);
    bool exposure = false;
    for (guint i = 0; i < plain.project->clips->len; ++i) {
        const auto *c = static_cast<const ErClip *>(plain.project->clips->pdata[i]);
        if (c->grade) { CHECK(c->grade->look_intensity == 1); exposure |= c->grade->exposure >= 0.2; }
    }
    CHECK(exposure);
    MusicAnalysis music;
    music.duration = 24; music.bpm = 120;
    for (int i = 0; i < 47; ++i) { music.beats.append(0.3 + i * 0.5); music.energy.append(1); }
    auto beat = planAutoEdit(Project(er_project_copy(library.get())), analyses, ids[3], music, nullptr);
    CHECK(beat.error.isEmpty() && beat.changed && valid(*beat.project));
    CHECK(beat.project->audio_tracks->len >= 3);
    int shots = 0;
    for (guint i = 0; i < beat.project->clips->len; ++i) {
        const auto *c = static_cast<const ErClip *>(beat.project->clips->pdata[i]);
        const auto *t = er_project_track(beat.project.get(), c->track_id);
        if (t->kind != ER_VIDEO) continue;
        CHECK(std::abs(c->start / 0.5 - std::round(c->start / 0.5)) < 1e-6);
        CHECK(std::abs(c->duration / 0.5 - std::round(c->duration / 0.5)) < 1e-6);
        ++shots;
    }
    CHECK(shots >= 3);
    // Duplicate spans collapse, existing clip identities and complex retimes survive.
    auto edit = Project(er_project_copy(library.get()));
    const auto *v = static_cast<const ErTrack *>(edit->video_tracks->pdata[0]);
    const auto *a = static_cast<const ErTrack *>(edit->audio_tracks->pdata[0]);
    const auto *first = er_project_place_span(edit.get(), ids[0].toUtf8().constData(), v->id, a->id, 2, 0, 6, nullptr);
    CHECK(first);
    const auto firstId = QString::fromUtf8(first->id);
    CHECK(er_project_place_span(edit.get(), ids[0].toUtf8().constData(), v->id, a->id, 8, 0, 6, nullptr));
    const auto *last = er_project_place_span(edit.get(), ids[1].toUtf8().constData(), v->id, a->id, 14, 0, 2, nullptr);
    CHECK(last);
    auto fixed = planAutoEdit(std::move(edit), analyses, {}, {}, nullptr);
    CHECK(fixed.improving && fixed.changed && valid(*fixed.project) && fixed.project->clips->len == 4);
    const auto *kept = er_project_clip(fixed.project.get(), firstId.toUtf8().constData());
    CHECK(kept && kept->start == 2 && kept->duration == 3.6);
    static_cast<ErTrack *>(fixed.project->video_tracks->pdata[0])->locked = TRUE;
    auto locked = planAutoEdit(Project(er_project_copy(fixed.project.get())), analyses, {}, {}, nullptr);
    CHECK(!locked.changed && locked.error.isEmpty());
    auto cancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    g_cancellable_cancel(cancel.get());
    auto cancelled = planAutoEdit(Project(er_project_copy(library.get())), analyses, {}, {}, cancel.get());
    CHECK(!cancelled.changed && !cancelled.error.isEmpty() && cancelled.project->clips->len == 0);
    return true;
}

bool verify(const QString &ffmpeg, const QString &program, QTemporaryDir &directory)
{
    const auto red = directory.filePath(u"红 视频.mp4"_s), blue = directory.filePath(u"蓝 视频.mp4"_s),
        photo = directory.filePath(u"照片.png"_s), song = directory.filePath(u"120 拍.wav"_s),
        room = directory.filePath(u"自动剪辑.room"_s);
    for (const auto &[path, color] : {QPair(red, u"red"_s), QPair(blue, u"blue"_s)})
        CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
            u"color=c=%1:s=160x90:r=30:d=16"_s.arg(color), u"-f"_s, u"lavfi"_s, u"-i"_s,
            u"sine=f=440:r=48000:d=16"_s, u"-c:v"_s, u"mpeg4"_s, u"-q:v"_s, u"1"_s,
            u"-c:a"_s, u"aac"_s, u"-shortest"_s, path}));
    QImage image(160, 90, QImage::Format_RGB32); image.fill(Qt::green);
    CHECK(image.save(photo) && AnalysisFixture::song(song, 120, 24));
    Project library(er_project_new());
    library->width = 320; library->height = 180; library->fps = 30;
    QStringList ids;
    for (const auto &path : {red, blue, photo, song}) {
        Asset source(er_media_probe(path.toUtf8().constData(), nullptr));
        const auto *a = source ? er_project_add_asset(library.get(), source.get(), nullptr) : nullptr;
        CHECK(a); ids.append(QString::fromUtf8(a->id));
    }
    CHECK(planner(library, ids));
    CHECK(er_project_save(library.get(), room.toUtf8().constData(), nullptr));
    auto store = std::make_shared<PreviewStore>();
    EditorController editor(store);
    CHECK(editor.openProject(QUrl::fromLocalFile(room)));
    auto server = std::make_unique<QtMcp>(editor);
    CHECK(server->start(0, nullptr));
    McpClient client(QUrl(u"http://127.0.0.1:%1/mcp"_s.arg(server->port())));
    CHECK(client.initialize());
    bool advertised = false;
    for (auto item : result(client.send(u"tools/list"_s)).value(u"tools"_s).toArray()) {
        const auto t = item.toObject();
        if (t.value(u"name"_s) != u"auto_edit"_s) continue;
        advertised = true;
        CHECK(!t.value(u"annotations"_s).toObject().value(u"readOnlyHint"_s).toBool(true));
        CHECK(t.value(u"inputSchema"_s).toObject().value(u"properties"_s).toObject().isEmpty());
    }
    CHECK(advertised);
    const auto before = project(client);
    auto *pending = client.post(u"auto_edit"_s);
    CHECK(client.send(u"ping"_s).contains(u"result"_s));
    const auto response = client.read(pending, 60000);
    CHECK(!toolError(response) && content(response).value(u"changed"_s).toBool() && content(response).value(u"auto_edit_mode"_s) == u"build"_s);
    const auto built = project(client);
    CHECK(pictures(built).size() >= 3 && editor.undoSteps() == 1 && editor.dirty());
    const auto saved = directory.filePath(u"完成.cutplay"_s);
    CHECK(editor.saveProject(QUrl::fromLocalFile(saved)));
    Project disk(er_project_load(saved.toUtf8().constData(), nullptr));
    CHECK(disk && valid(*disk));
    editor.seek(0.5);
    CHECK(waitFor([&] { return !store->frame().isNull(); }));
    const auto output = client.read(client.post(u"export"_s, {{u"name"_s, u"自动剪辑成片"_s}, {u"height"_s, 180}, {u"wait"_s, true}}), 60000);
    CHECK(!toolError(output) && content(output).value(u"status"_s) == u"done"_s);
    const auto path = content(output).value(u"file"_s).toString();
    QByteArray rgb, pcm;
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-ss"_s, u"0.5"_s, u"-i"_s, path, u"-frames:v"_s, u"1"_s,
        u"-pix_fmt"_s, u"rgb24"_s, u"-f"_s, u"rawvideo"_s, u"-"_s}, &rgb));
    CHECK(rgb.size() == 320 * 180 * 3);
    const QImage decoded(reinterpret_cast<const uchar *>(rgb.constData()), 320, 180, 320 * 3, QImage::Format_RGB888);
    const auto pixel = decoded.pixelColor(160, 90);
    CHECK(pixel.red() > 100 && pixel.red() > pixel.blue() + 50);
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-i"_s, path, u"-map"_s, u"0:a:0"_s, u"-t"_s, u"2"_s,
        u"-ac"_s, u"1"_s, u"-ar"_s, u"48000"_s, u"-f"_s, u"s16le"_s, u"-"_s}, &pcm));
    CHECK(pcm.size() >= 90000 * 2);
    double sum = 0;
    for (int i = 0; i < pcm.size() / 2; ++i) sum += std::abs(reinterpret_cast<const qint16 *>(pcm.constData())[i]);
    CHECK(sum / (pcm.size() / 2) > 100);
    editor.undo(); CHECK(project(client).value(u"clips"_s) == before.value(u"clips"_s) && editor.undoSteps() == 0);
    editor.redo(); CHECK(project(client).value(u"clips"_s) == built.value(u"clips"_s));

    // Existing edit is improved, not replaced by unrelated library footage.
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(server->port())});
    CHECK(bridge.waitForStarted());
    const auto send = [&](const QByteArray &bytes) { return bridge.write(bytes + '\n') == bytes.size() + 1; };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && !result(readLine(bridge)).isEmpty());
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/call"_s, tool(u"auto_edit"_s))));
    const auto improved = readLine(bridge);
    CHECK(!toolError(improved) && content(improved).value(u"auto_edit_mode"_s) == u"improve"_s);
    QSet<QString> builtIds;
    for (auto c : pictures(built)) builtIds.insert(c.toObject().value(u"id"_s).toString());
    for (auto c : pictures(project(client))) CHECK(builtIds.contains(c.toObject().value(u"id"_s).toString()));
    CHECK(editor.undoSteps() == 2);
    editor.undo(); CHECK(project(client).value(u"clips"_s) == built.value(u"clips"_s));
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }) && bridge.exitCode() == 0);
    CHECK(client.end());
    server.reset();

    // Use a fresh, longer source so a second rejected request is a dispatch
    // barrier before deliberately changing the live revision or cancelling.
    const auto longPath = directory.filePath(u"冲突长片.mp4"_s);
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
        u"testsrc2=s=640x360:r=12:d=60"_s, u"-c:v"_s, u"mpeg4"_s, longPath}));
    Asset longAsset(er_media_probe(longPath.toUtf8().constData(), nullptr));
    CHECK(longAsset);
    const auto key = mediaAnalysisKey({longPath, ER_MEDIA_VIDEO, longAsset->duration});
    const auto cache = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath(u"Analysis/"_s + QString::fromLatin1(key) + u".analysis.json"_s);
    Project conflict(er_project_new()); conflict->width = 320; conflict->height = 180;
    CHECK(er_project_add_asset(conflict.get(), longAsset.get(), nullptr));
    const auto conflictPath = directory.filePath(u"冲突.room"_s);
    CHECK(er_project_save(conflict.get(), conflictPath.toUtf8().constData(), nullptr));
    CHECK(editor.openProject(QUrl::fromLocalFile(conflictPath)));
    for (int test = 0; test < 3; ++test) {
        QFile::remove(cache);
        server = std::make_unique<QtMcp>(editor);
        CHECK(server->start(0, nullptr));
        McpClient connection(QUrl(u"http://127.0.0.1:%1/mcp"_s.arg(server->port())));
        CHECK(connection.initialize());
        auto *work = connection.post(u"auto_edit"_s);
        auto *other = connection.post(u"auto_edit"_s);
        CHECK(waitFor([&] { return work->isFinished() || other->isFinished(); }));
        // Independent HTTP connections may arrive in either order. The busy
        // response, not the client's post order, identifies the accepted job.
        if (work->isFinished()) std::swap(work, other);
        const auto busy = connection.read(other);
        CHECK(toolError(busy) && text(busy).contains(u"already running"_s));
        if (test == 0) {
            editor.addMarker();
            const auto failed = connection.read(work, 60000);
            CHECK(toolError(failed) && text(failed).contains(u"project changed"_s));
            CHECK(pictures(project(connection)).isEmpty() && editor.undoSteps() == 1);
            editor.undo();
        } else if (test == 1) {
            CHECK(editor.openProject(QUrl::fromLocalFile(room)));
            const auto failed = connection.read(work, 60000);
            CHECK(toolError(failed) && text(failed).contains(u"project changed"_s));
            CHECK(editor.undoSteps() == 0);
        } else {
            CHECK(connection.end()); // Destroys the deferred reply and cancels the worker.
            work->abort(); work->deleteLater();
        }
        server.reset(); // Joins workers: a late completion cannot commit after cancellation.
        CHECK(editor.undoSteps() == 0 && !editor.dirty());
        CHECK(editor.openProject(QUrl::fromLocalFile(conflictPath)));
    }
    CHECK(editor.openProject(QUrl::fromLocalFile(directory.filePath(u"missing.room"_s))) == false);
    qInfo() << "PASS auto_edit: Swift plain planner and improver, beat grid, linked sources, one undo,"
               " real export picture+audio, HTTP/stdio, revision/document conflicts and cancellation.";
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"EditroomAutoEditTest"_s);
    QCoreApplication::setApplicationName(u"AutoEdit"_s);
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir directory;
    if (argc != 3 || !directory.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    return verify(app.arguments()[1], app.arguments()[2], directory) ? 0 : 1;
}
