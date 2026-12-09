// Stage 3: real codec fixtures through the public controller and live MCP.
#include "editor.hpp"
#include "mcp.hpp"
#include "preview.hpp"
#include "qt_mcp_client.hpp"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <cmath>

using namespace Qt::StringLiterals;
using namespace McpTest;

#define CHECK(x) do { if (!(x)) { qCritical() << "Stage 3 line" << __LINE__ << #x; return false; } } while (false)

namespace {
bool near(double a, double b) { return std::abs(a - b) < 1e-6; }
QJsonObject document(EditorController &editor, const QString &path)
{
    if (!editor.saveProject(QUrl::fromLocalFile(path)))
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object().value(u"project"_s).toObject();
}
QJsonArray clips(McpClient &client)
{
    return content(client.call(u"get_project"_s)).value(u"clips"_s).toArray();
}
QJsonObject videoAt(const QJsonArray &items, double start)
{
    for (const auto &item : items) {
        const auto c = item.toObject();
        if (c.value(u"kind"_s) == u"video"_s && near(c.value(u"start"_s).toDouble(), start))
            return c;
    }
    return {};
}
bool linkedPair(const QJsonArray &items, double start, double duration, double source)
{
    const auto video = videoAt(items, start);
    for (const auto &item : items) {
        const auto audio = item.toObject();
        if (audio.value(u"id"_s) != video.value(u"linked_to"_s))
            continue;
        return audio.value(u"kind"_s) == u"audio"_s
            && audio.value(u"linked_to"_s) == video.value(u"id"_s)
            && near(audio.value(u"start"_s).toDouble(), start)
            && near(audio.value(u"duration"_s).toDouble(), duration)
            && near(video.value(u"duration"_s).toDouble(), duration)
            && near(audio.value(u"source_start"_s).toDouble(), source)
            && near(video.value(u"source_start"_s).toDouble(), source);
    }
    return false;
}
bool inventory(McpClient &client, const QString &root)
{
    QFile swift(QDir(root).filePath(u"Editroom/MCP/MCPTools.swift"_s));
    CHECK(swift.open(QIODevice::ReadOnly));
    const QString source = QString::fromUtf8(swift.readAll());
    QSet<QString> baseline, available;
    auto matches = QRegularExpression(u"tool\\(\"([a-z_]+)\""_s).globalMatch(source);
    while (matches.hasNext())
        baseline.insert(matches.next().captured(1));
    const auto response = client.send(u"tools/list"_s);
    CHECK(!response.contains(u"error"_s));
    for (const auto &item : result(response).value(u"tools"_s).toArray())
        available.insert(item.toObject().value(u"name"_s).toString());
    CHECK(baseline.size() == 44);
    CHECK(baseline - available == QSet<QString>({u"analyze_media"_s, u"auto_edit"_s, u"set_effects"_s}));
    CHECK(available - baseline == QSet<QString>({u"cancel_export"_s}));
    qInfo() << "MCP inventory:" << baseline.size() << "Swift tools; missing:" << baseline - available;
    return true;
}
bool commandSmoke(McpClient &client, EditorController &editor, const QString &path, const QString &id)
{
    // These baseline command tools were not all exercised by the old MCP suites.
    const auto before = document(editor, path);
    const QList<QPair<QString, QJsonObject>> calls{
        {u"split_clip"_s, {{u"clip_id"_s, id}, {u"at"_s, 1}}},
        {u"trim_clip"_s, {{u"clip_id"_s, id}, {u"start"_s, 0.25}, {u"end"_s, 1.75}}},
        {u"set_speed"_s, {{u"clip_id"_s, id}, {u"speed"_s, 2}}},
        {u"add_track"_s, {{u"kind"_s, u"audio"_s}}},
        {u"set_marker"_s, {{u"time"_s, 1}, {u"name"_s, u"剪辑检查"_s}}},
        {u"set_in_out"_s, {{u"in"_s, 0.25}, {u"out"_s, 1.75}}}
    };
    for (const auto &[name, arguments] : calls) {
        const auto response = client.call(name, arguments);
        CHECK(!response.contains(u"error"_s) && !toolError(response) && !result(response).isEmpty());
        CHECK(document(editor, path) != before);
        CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})));
        CHECK(document(editor, path) == before);
        qInfo() << "PASS MCP command + single undo" << name;
    }
    return true;
}
bool verify(const QString &ffmpeg, const QString &root, const QString &codec, int width,
            int height, int rate, int audioStreams)
{
    QTemporaryDir temp;
    CHECK(temp.isValid());
    const auto source = temp.filePath(u"中文 素材-%1.mp4"_s.arg(codec));
    QStringList args{u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
        u"testsrc2=s=%1x%2:r=%3:d=4"_s.arg(width).arg(height).arg(rate),
        u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=f=440:r=48000:d=4"_s};
    if (audioStreams == 2)
        args << u"-f"_s << u"lavfi"_s << u"-i"_s << u"sine=f=880:r=48000:d=4"_s;
    args << u"-map"_s << u"0:v"_s << u"-map"_s << u"1:a"_s;
    if (audioStreams == 2)
        args << u"-map"_s << u"2:a"_s;
    args << u"-c:v"_s << codec << u"-preset"_s << u"ultrafast"_s << u"-threads"_s << u"2"_s;
    if (codec == u"libx265"_s)
        args << u"-x265-params"_s << u"pools=1:frame-threads=1:log-level=error"_s;
    args << u"-g"_s << QString::number(rate * 2) << u"-c:a"_s << u"aac"_s << source;
    CHECK(run(ffmpeg, args));
    // Confirm the fixture really contains the requested streams and codec.
    const auto probe = QDir(QFileInfo(ffmpeg).absolutePath()).filePath(
#ifdef Q_OS_WIN
        u"ffprobe.exe"_s
#else
        u"ffprobe"_s
#endif
    );
    QProcess process;
    process.start(probe, {u"-v"_s, u"error"_s, u"-show_streams"_s, u"-of"_s, u"json"_s, source});
    CHECK(process.waitForFinished(30000) && process.exitCode() == 0);
    const auto streams = QJsonDocument::fromJson(process.readAllStandardOutput()).object().value(u"streams"_s).toArray();
    CHECK(streams.size() == audioStreams + 1);
    CHECK(streams[0].toObject().value(u"codec_name"_s) == (codec == u"libx264"_s ? u"h264"_s : u"hevc"_s));

    EditorController editor(std::make_shared<PreviewStore>());
    editor.importMedia({QUrl::fromLocalFile(source)});
    CHECK(waitFor([&] { return !editor.importing() && editor.assets().size() == 1; }, 20000));
    const auto asset = editor.assets().first().toMap();
    CHECK(asset.value(u"width"_s).toInt() == width && asset.value(u"height"_s).toInt() == height);
    CHECK(near(asset.value(u"fps"_s).toDouble(), rate));
    editor.selectAsset(asset.value(u"id"_s).toString());
    editor.seek(0);
    editor.placeSelected();
    QtMcp server(editor);
    CHECK(server.start(0, nullptr));
    McpClient client(QUrl(u"http://127.0.0.1:%1/mcp"_s.arg(server.port())));
    CHECK(client.initialize() && inventory(client, root));
    auto layout = clips(client);
    // Swift places one linked audio clip, not a track for each source stream.
    CHECK(layout.size() == 2 && !videoAt(layout, 0).value(u"linked_to"_s).toString().isEmpty());
    const auto path = temp.filePath(u"编辑链.room"_s);
    const auto placed = document(editor, path);
    CHECK(!placed.isEmpty() && linkedPair(layout, 0, 4, 0));
    const QString left = videoAt(layout, 0).value(u"id"_s).toString();
    editor.selectClip(left);
    editor.seek(2);
    editor.splitSelected();
    layout = clips(client);
    CHECK(layout.size() == 4);
    const auto rightClip = videoAt(layout, 2);
    const QString right = rightClip.value(u"id"_s).toString();
    CHECK(!right.isEmpty() && near(rightClip.value(u"source_start"_s).toDouble(), 2));
    CHECK(linkedPair(layout, 0, 2, 0) && linkedPair(layout, 2, 2, 2));
    CHECK(rightClip.value(u"linked_to"_s) != videoAt(layout, 0).value(u"linked_to"_s));
    editor.trimClip(right, 2.5, 3.5);
    CHECK(near(videoAt(clips(client), 2.5).value(u"source_start"_s).toDouble(), 2.5));
    CHECK(linkedPair(clips(client), 2.5, 1, 2.5));
    CHECK(!toolError(client.call(u"move_clip"_s, {{u"clip_id"_s, right}, {u"start"_s, 5}})));
    CHECK(near(videoAt(clips(client), 5).value(u"duration"_s).toDouble(), 1));
    CHECK(linkedPair(clips(client), 5, 1, 2.5));
    // A failed operation must not create a history entry or partially trim links.
    const auto beforeBad = document(editor, path);
    CHECK(toolError(client.call(u"trim_clip"_s, {{u"clip_id"_s, right}, {u"end"_s, 99}})));
    CHECK(document(editor, path) == beforeBad);
    CHECK(!toolError(client.call(u"delete_clips"_s, {{u"clip_ids"_s, QJsonArray{right}}})));
    CHECK(clips(client).size() == 2);
    editor.seek(0.51); editor.setRangePoint(true);
    editor.seek(1.51); editor.setRangePoint(false);
    CHECK(editor.hasRange() && near(editor.inPoint(), 0.5) && near(editor.outPoint(), 1.5));
    editor.seek(1.75); editor.setRangePoint(true);
    CHECK(editor.outPoint() < 0); // Swift clears the crossed edge.
    editor.undo();
    const auto final = document(editor, path);
    // Undo range twice, deletion, move, trim, split: one transaction each.
    for (int i = 0; i < 6; ++i) editor.undo();
    CHECK(document(editor, path) == placed);
    for (int i = 0; i < 6; ++i) editor.redo();
    CHECK(document(editor, path) == final);
    CHECK(editor.openProject(QUrl::fromLocalFile(path)));
    CHECK(document(editor, path) == final && !editor.canUndo() && !editor.canRedo());
    CHECK(commandSmoke(client, editor, path, left));
    // Decode a real edited timeline picture, not merely codec metadata.
    Project saved(er_project_load(path.toUtf8().constData(), nullptr));
    CHECK(saved);
    Media media(er_media_new(saved.get(), nullptr));
    CHECK(media);
    int decodedWidth = 0, decodedHeight = 0;
    GBytes *pixels = er_media_seek(media.get(), 0.75, 160, 90, &decodedWidth, &decodedHeight, nullptr);
    CHECK(pixels && decodedWidth > 0 && decodedHeight > 0);
    g_bytes_unref(pixels);
    CHECK(client.end());
    // Imports belong to the library, not the editing history (Swift semantics).
    EditorController libraryHistory(std::make_shared<PreviewStore>());
    libraryHistory.importMedia({QUrl::fromLocalFile(source)});
    CHECK(waitFor([&] { return !libraryHistory.importing() && libraryHistory.assets().size() == 1; }));
    libraryHistory.undo();
    CHECK(libraryHistory.assets().size() == 1 && !libraryHistory.canUndo() && !libraryHistory.canRedo());
    libraryHistory.redo();
    CHECK(libraryHistory.assets().size() == 1);
    qInfo() << "PASS Swift library import history boundary";
    qInfo() << "PASS stage3" << codec << width << height << rate << "source audio streams" << audioStreams;
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    if (argc != 3) return 2;
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QCoreApplication::setOrganizationName(u"EditroomStage3Test"_s);
    QCoreApplication::setApplicationName(u"EditParity"_s);
    const auto ffmpeg = QString::fromLocal8Bit(argv[1]), root = QString::fromLocal8Bit(argv[2]);
    return verify(ffmpeg, root, u"libx264"_s, 320, 180, 24, 1)
        && verify(ffmpeg, root, u"libx264"_s, 640, 360, 60, 2)
        && verify(ffmpeg, root, u"libx265"_s, 256, 144, 25, 1)
        && verify(ffmpeg, root, u"libx265"_s, 480, 270, 30, 2) ? 0 : 1;
}
