#include "editor.hpp"
#include "mcp.hpp"
#include "preview.hpp"
#include "qt_mcp_client.hpp"

#include <QFile>
#include <QGuiApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <cmath>

using namespace Qt::StringLiterals;
using namespace McpTest;

#define CHECK(x) do { if (!(x)) { qCritical() << "Effects line" << __LINE__ << #x; return false; } } while (false)

namespace {
QJsonArray arrayResult(const QJsonObject &response)
{
    const auto items = result(response).value(u"content"_s).toArray();
    return items.isEmpty() ? QJsonArray{} : QJsonDocument::fromJson(
        items.first().toObject().value(u"text"_s).toString().toUtf8()).array();
}

QString textResult(const QJsonObject &response)
{
    const auto items = result(response).value(u"content"_s).toArray();
    return items.isEmpty() ? QString{} : items.first().toObject().value(u"text"_s).toString();
}

QJsonObject clipState(McpClient &client, const QString &id)
{
    for (const auto &item : content(client.call(u"get_project"_s)).value(u"clips"_s).toArray())
        if (item.toObject().value(u"id"_s) == id)
            return item.toObject();
    return {};
}

QString clipId(McpClient &client, const QString &kind)
{
    for (const auto &item : content(client.call(u"get_project"_s)).value(u"clips"_s).toArray())
        if (item.toObject().value(u"kind"_s).toString() == kind)
            return item.toObject().value(u"id"_s).toString();
    return {};
}

QImage frame(McpClient &client, double time = 0.5)
{
    const auto response = client.call(u"get_frame"_s, {{u"time"_s, time}});
    if (toolError(response)) {
        qCritical() << response;
        return {};
    }
    for (const auto &item : result(response).value(u"content"_s).toArray()) {
        const auto o = item.toObject();
        if (o.value(u"type"_s) == u"image"_s && o.value(u"mimeType"_s) == u"image/png"_s)
            return QImage::fromData(QByteArray::fromBase64(o.value(u"data"_s).toString().toLatin1()), "PNG");
    }
    return {};
}

QColor pixel(const QImage &image, double x = 0.25, double y = 0.5)
{
    return image.isNull() ? QColor{} : image.pixelColor(int(x * image.width()), int(y * image.height()));
}

bool nearColor(QColor a, QColor b, int tolerance = 8)
{
    const bool matched = a.isValid() && b.isValid() && std::abs(a.red() - b.red()) <= tolerance &&
        std::abs(a.green() - b.green()) <= tolerance && std::abs(a.blue() - b.blue()) <= tolerance;
    if (!matched)
        qCritical() << "Color mismatch" << a << b << tolerance;
    return matched;
}

QJsonObject savedDocument(EditorController &editor, const QString &path)
{
    if (!editor.saveProject(QUrl::fromLocalFile(path)))
        return {};
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}

QJsonObject savedClip(const QJsonObject &document, const QString &id)
{
    for (const auto &item : document.value(u"project"_s).toObject().value(u"clips"_s).toArray())
        if (item.toObject().value(u"id"_s) == id)
            return item.toObject();
    return {};
}

bool verify(const QString &ffmpeg, const QString &program, QTemporaryDir &directory)
{
    const auto source = directory.filePath(u"红蓝 及声音.mp4"_s);
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
        u"color=c=0xCC4C33:s=160x90:r=30:d=1,drawbox=x=80:y=0:w=80:h=90:color=blue:t=fill"_s,
        u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=f=440:r=48000:d=1"_s,
        u"-c:v"_s, u"mpeg4"_s, u"-q:v"_s, u"1"_s, u"-c:a"_s, u"aac"_s, u"-shortest"_s, source}));
    Project project(er_project_new());
    project->width = 320;
    project->height = 180;
    project->fps = 30;
    Asset probed(er_media_probe(source.toUtf8().constData(), nullptr));
    const auto *asset = probed ? er_project_add_asset(project.get(), probed.get(), nullptr) : nullptr;
    const auto *placed = asset ? er_project_place_at_playhead(project.get(), asset->id, nullptr, 0, nullptr) : nullptr;
    CHECK(placed);
    const QString id = QString::fromUtf8(placed->id);
    const auto path = directory.filePath(u"色彩效果.room"_s);
    CHECK(er_project_save(project.get(), path.toUtf8().constData(), nullptr));
    auto store = std::make_shared<PreviewStore>();
    EditorController editor(store);
    CHECK(editor.openProject(QUrl::fromLocalFile(path)));
    QtMcp server(editor);
    CHECK(server.start(0, nullptr));
    McpClient client(QUrl(u"http://127.0.0.1:%1/mcp"_s.arg(server.port())));
    CHECK(client.initialize());
    const auto call = [&](QJsonObject arguments, const QString &clip = QString{}) {
        arguments.insert(u"clip_id"_s, clip.isEmpty() ? id : clip);
        return client.call(u"set_effects"_s, arguments);
    };
    const auto baseline = clipState(client, id);
    const auto original = frame(client);
    CHECK(!baseline.isEmpty() && !original.isNull());
    CHECK(pixel(original).red() > 180 && pixel(original, 0.75).blue() > 180);
    const QJsonObject redShift{{u"range"_s, u"reds"_s}, {u"hue"_s, 120}};
    const QJsonObject levels{{u"black"_s, 16}, {u"white"_s, 240}, {u"midtones"_s, 70}};
    const QJsonObject mask{{u"width"_s, 0.8}, {u"height"_s, 0.8}, {u"corners"_s, 25}, {u"shadow"_s, 30}};
    const auto applied = call({{u"hue_saturation"_s, redShift}, {u"levels"_s, levels}, {u"mask"_s, mask}});
    CHECK(!toolError(applied) && arrayResult(applied).size() == 1);
    const auto edited = clipState(client, id);
    CHECK(edited.value(u"hue_saturation"_s).toObject().value(u"ranges"_s).toObject().value(u"reds"_s)
        .toObject().value(u"hue"_s) == 120);
    const auto adjusted = frame(client);
    CHECK(pixel(adjusted).green() > pixel(adjusted).red() + 100);
    CHECK(pixel(adjusted, 0.75).blue() > 180 && pixel(adjusted, 0.02).value() < 15);
    editor.seek(0.5);
    CHECK(waitFor([&] { return pixel(store->frame()).green() > pixel(store->frame()).red() + 100; }));
    CHECK(nearColor(pixel(store->frame()), pixel(adjusted), 5));
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})));
    CHECK(clipState(client, id) == baseline && nearColor(pixel(frame(client)), pixel(original), 1));
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"redo"_s}})));
    CHECK(clipState(client, id) == edited);

    // Store the Swift gamma value, not the public 0–255 midpoint. Reopen .room and .cutplay.
    const auto document = savedDocument(editor, path);
    const auto saved = savedClip(document, id);
    const double gamma = saved.value(u"levels"_s).toObject().value(u"midtones"_s).toDouble();
    const double expectedGamma = std::log((70.0 - 16) / (240 - 16)) / std::log(0.5);
    CHECK(std::abs(gamma - expectedGamma) < 1e-10);
    const auto cutplay = directory.filePath(u"效果.cutplay"_s);
    CHECK(!savedDocument(editor, cutplay).isEmpty());
    CHECK(editor.openProject(QUrl::fromLocalFile(cutplay)));
    CHECK(clipState(client, id) == edited && nearColor(pixel(frame(client)), pixel(adjusted), 1));
    CHECK(!editor.canUndo());
    const auto preserve = call({{u"levels"_s, QJsonObject{{u"black"_s, 32}, {u"white"_s, 220}}}});
    CHECK(!toolError(preserve));
    CHECK(std::abs(savedClip(savedDocument(editor, path), id).value(u"levels"_s).toObject()
        .value(u"midtones"_s).toDouble() - gamma) < 1e-10);
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})));
    CHECK(clipState(client, id) == edited);

    // Updating another hue range keeps Reds, and off keeps values while drawing the source unchanged.
    CHECK(!toolError(call({{u"hue_saturation"_s, QJsonObject{{u"range"_s, u"BLUES"_s}, {u"hue"_s, -120}}}})));
    const auto ranges = clipState(client, id).value(u"hue_saturation"_s).toObject().value(u"ranges"_s).toObject();
    CHECK(ranges.size() == 2 && ranges.value(u"reds"_s).toObject().value(u"hue"_s) == 120);
    CHECK(pixel(frame(client), 0.75).green() > 180);
    CHECK(!toolError(call({{u"hue_saturation"_s, QJsonObject{{u"on"_s, false}}},
        {u"levels"_s, QJsonObject{{u"on"_s, false}}}, {u"mask"_s, false}})));
    CHECK(nearColor(pixel(frame(client)), pixel(original), 1));
    CHECK(clipState(client, id).value(u"hue_saturation"_s).toObject().value(u"ranges"_s).toObject().size() == 2);
    CHECK(!toolError(call({{u"hue_saturation"_s, QJsonObject{}}, {u"levels"_s, QJsonObject{}}, {u"mask"_s, mask}})));

    // Invalid nested fields and Apple-only Voice Isolation must not partially apply a valid mask.
    const auto beforeInvalid = clipState(client, id);
    const QList<QJsonObject> invalid{
        {{u"mask"_s, QJsonObject{{u"x"_s, 0.3}}}, {u"levels"_s, QJsonObject{{u"black"_s, u"bad"_s}}}},
        {{u"levels"_s, QJsonObject{{u"on"_s, 1}}}}, {{u"mask"_s, true}}, {{u"mask"_s, QJsonArray{}}},
        {{u"mask"_s, QJsonObject{{u"unknown"_s, 1}}}}, {{u"unrecognized"_s, QJsonObject{}}},
        {{u"levels"_s, QJsonObject{{u"black"_s, 240}, {u"white"_s, 10}, {u"midtones"_s, 100}}}}, {}};
    for (const auto &bad : invalid) {
        CHECK(toolError(call(bad)));
        CHECK(clipState(client, id) == beforeInvalid);
    }
    const auto unsupported = call({{u"voice_isolation"_s, QJsonObject{{u"amount"_s, 100}}},
        {u"mask"_s, QJsonObject{{u"x"_s, 0.3}}}});
    CHECK(toolError(unsupported) && textResult(unsupported).contains(u"not supported on Windows"_s));
    CHECK(clipState(client, id) == beforeInvalid);
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})));
    CHECK(nearColor(pixel(frame(client)), pixel(original), 1));
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"redo"_s}})));

    // The real MCP export decodes to the same colors and retains the source tone.
    const auto expected = frame(client);
    const auto output = client.read(client.post(u"export"_s, {{u"name"_s, u"真实效果"_s},
        {u"height"_s, 180}, {u"include_audio"_s, true}, {u"wait"_s, true}}), 30000);
    CHECK(!toolError(output) && content(output).value(u"status"_s) == u"done"_s);
    const auto outputPath = content(output).value(u"file"_s).toString();
    QByteArray rgb;
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-ss"_s, u"0.5"_s, u"-i"_s, outputPath,
        u"-frames:v"_s, u"1"_s, u"-pix_fmt"_s, u"rgb24"_s, u"-f"_s, u"rawvideo"_s, u"-"_s}, &rgb));
    CHECK(rgb.size() == 320 * 180 * 3);
    const QImage decoded(reinterpret_cast<const uchar *>(rgb.constData()), 320, 180, 320 * 3, QImage::Format_RGB888);
    CHECK(nearColor(pixel(decoded), pixel(expected), 10) && nearColor(pixel(decoded, 0.75), pixel(expected, 0.75), 10));
    // MCP-only effects follow the real Qt grade node in the same order as
    // Inspector preview/export, including a deliberately non-commuting exposure.
    CHECK(!toolError(client.call(u"set_grade"_s, {{u"clip_id"_s, id}, {u"exposure"_s, 1.0}})));
    const auto gradedExport = client.read(client.post(u"export"_s, {{u"name"_s, u"调色效果顺序"_s},
        {u"height"_s, 180}, {u"wait"_s, true}}), 30000);
    CHECK(!toolError(gradedExport) && content(gradedExport).value(u"status"_s) == u"done"_s);
    QByteArray gradedRgb;
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-ss"_s, u"0.5"_s,
        u"-i"_s, content(gradedExport).value(u"file"_s).toString(), u"-frames:v"_s, u"1"_s,
        u"-pix_fmt"_s, u"rgb24"_s, u"-f"_s, u"rawvideo"_s, u"-"_s}, &gradedRgb));
    CHECK(gradedRgb.size() == 320 * 180 * 3);
    const QImage gradedImage(reinterpret_cast<const uchar *>(gradedRgb.constData()), 320, 180, 320 * 3,
                             QImage::Format_RGB888);
    const auto gradedPixel = pixel(gradedImage);
    CHECK(gradedPixel.green() > gradedPixel.red() + 60 && gradedPixel.green() > 220);
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})));
    CHECK(clipState(client, id) == beforeInvalid);
    QByteArray pcm;
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-i"_s, outputPath, u"-map"_s, u"0:a:0"_s,
        u"-ac"_s, u"1"_s, u"-ar"_s, u"48000"_s, u"-f"_s, u"s16le"_s, u"-"_s}, &pcm));
    int crossings = 0;
    CHECK(pcm.size() >= 42000 * 2);
    for (int i = 2001; i < 42000; i++) {
        const auto *samples = reinterpret_cast<const qint16 *>(pcm.constData());
        crossings += samples[i - 1] < 0 && samples[i] >= 0;
    }
    CHECK(std::abs(crossings * 48000.0 / 40000 - 440) < 5);

    // Clamp like Swift, and remove without leaving render-affecting or serialized fields.
    CHECK(!toolError(call({{u"hue_saturation"_s, QJsonObject{{u"range"_s, u"master"_s},
        {u"hue"_s, 999}, {u"saturation"_s, -999}, {u"lightness"_s, 999}}},
        {u"levels"_s, QJsonObject{{u"black"_s, 999}, {u"white"_s, -999}}}})));
    const auto clamped = clipState(client, id);
    const auto master = clamped.value(u"hue_saturation"_s).toObject().value(u"ranges"_s).toObject().value(u"master"_s).toObject();
    CHECK(master.value(u"hue"_s) == 180 && master.value(u"saturation"_s) == -100 && master.value(u"lightness"_s) == 100);
    CHECK(clamped.value(u"levels"_s).toObject().value(u"black"_s) == 254 &&
        clamped.value(u"levels"_s).toObject().value(u"white"_s) == 255);
    const QJsonObject remove{{u"remove"_s, true}};
    CHECK(!toolError(call({{u"hue_saturation"_s, remove}, {u"levels"_s, false}, {u"mask"_s, remove}})));
    CHECK(clipState(client, id) == baseline && nearColor(pixel(frame(client)), pixel(original), 1));
    const auto clean = savedClip(savedDocument(editor, path), id);
    CHECK(!clean.contains(u"hueSaturation"_s) && !clean.contains(u"levels"_s) && !clean.contains(u"mask"_s));

    // No-op must not consume the removal's undo step. Locked clips/audio/titles reject pictures' effects.
    CHECK(!toolError(call({{u"levels"_s, false}})));
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"undo"_s}})));
    CHECK(clipState(client, id) == clamped);
    CHECK(!toolError(client.call(u"history"_s, {{u"action"_s, u"redo"_s}})));
    CHECK(!toolError(client.call(u"set_track"_s, {{u"track"_s, u"V1"_s}, {u"locked"_s, true}})));
    CHECK(toolError(call({{u"mask"_s, mask}})) && clipState(client, id) == baseline);
    CHECK(!toolError(client.call(u"set_track"_s, {{u"track"_s, u"V1"_s}, {u"locked"_s, false}})));
    const auto audio = clipId(client, u"audio"_s);
    CHECK(!audio.isEmpty() && toolError(call({{u"mask"_s, mask}}, audio)));
    const auto solidResponse = client.call(u"add_solid"_s, {{u"color"_s, u"#FFFFFF"_s}});
    CHECK(arrayResult(solidResponse).size() == 1);
    const auto solid = arrayResult(solidResponse).first().toObject().value(u"id"_s).toString();
    CHECK(!solid.isEmpty() && !toolError(call({{u"mask"_s, mask}}, solid)));
    CHECK(toolError(call({{u"hue_saturation"_s, redShift}}, solid)));
    CHECK(toolError(call({{u"green_screen"_s, QJsonObject{}}}, solid)));
    const auto title = content(client.call(u"add_title"_s, {{u"text"_s, u"标题"_s}}))
        .value(u"added"_s).toObject().value(u"id"_s).toString();
    CHECK(!title.isEmpty() && toolError(call({{u"mask"_s, mask}}, title)));
    CHECK(toolError(call({{u"mask"_s, mask}}, u"missing"_s)));

    // The stdio bridge advertises and mutates the same tool.
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(server.port())});
    CHECK(bridge.waitForStarted());
    const auto send = [&](QByteArray bytes) { bytes.append('\n'); return bridge.write(bytes) == bytes.size(); };
    CHECK(send(rpc(1, u"initialize"_s, hello())) && !result(readLine(bridge)).isEmpty());
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/call"_s, tool(u"set_effects"_s, {{u"clip_id"_s, id}, {u"hue_saturation"_s, redShift}}))));
    const auto bridged = readLine(bridge);
    CHECK(!toolError(bridged) && arrayResult(bridged).size() == 1);
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitCode() == 0 && client.end());
    qInfo() << "PASS set_effects: Swift ranges/gamma, multi-effect undo, real Qt/MCP preview, save/reopen,"
               " real export colors+440Hz, atomic errors, no-op history and stdio.";
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QTemporaryDir directory;
    if (argc != 3 || !directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    QCoreApplication::setOrganizationName(u"EditroomEffectsTest"_s);
    QCoreApplication::setApplicationName(u"Effects"_s);
    return verify(app.arguments()[1], app.arguments()[2], directory) ? 0 : 1;
}
