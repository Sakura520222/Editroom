#include "editor.hpp"
#include "editor_sessions.hpp"
#include "preview.hpp"
#include "qt_mcp_client.hpp"

extern "C" {
#include "captions.h"
}

#include <QColor>
#include <QColorSpace>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>

#include <cmath>

namespace {

using namespace McpTest;

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

enum class Color { Red, Green, Blue };

struct ToolImage {
    QImage pixels;
    QString text;
};

ToolImage imageResult(const QJsonObject &response, QByteArray mime)
{
    const auto items = result(response).value(QStringLiteral("content")).toArray();
    if (toolError(response) || items.size() != 2) {
        qCritical().noquote() << "Expected image reply" << response;
        return {};
    }
    const auto encoded = items[0].toObject();
    const auto description = items[1].toObject();
    if (encoded.value(QStringLiteral("type")) != QStringLiteral("image") ||
        encoded.value(QStringLiteral("mimeType")).toString().toLatin1() != mime ||
        description.value(QStringLiteral("type")) != QStringLiteral("text"))
        return {};
    const auto raw = QByteArray::fromBase64Encoding(encoded.value(QStringLiteral("data")).toString().toLatin1(),
                                                     QByteArray::AbortOnBase64DecodingErrors);
    if (!raw)
        return {};
    const bool png = mime == "image/png";
    if ((png && !raw.decoded.startsWith("\x89PNG\r\n\x1a\n")) ||
        (!png && !raw.decoded.startsWith(QByteArray::fromHex("ffd8ff"))))
        return {};
    return {QImage::fromData(raw.decoded, png ? "PNG" : "JPEG"),
            description.value(QStringLiteral("text")).toString()};
}

bool hasColor(const QImage &image, Color expected, QPoint at = {-1, -1})
{
    if (image.isNull())
        return false;
    if (at.x() < 0)
        at = {image.width() / 2, image.height() / 2};
    if (!image.rect().contains(at))
        return false;
    const QColor pixel = image.pixelColor(at);
    switch (expected) {
    case Color::Red: return pixel.red() > 180 && pixel.green() < 75 && pixel.blue() < 75;
    case Color::Green: return pixel.green() > 180 && pixel.red() < 75 && pixel.blue() < 75;
    case Color::Blue: return pixel.blue() > 180 && pixel.red() < 75 && pixel.green() < 75;
    }
    return false;
}

int whiteInk(const QImage &image, QRect region)
{
    int count = 0;
    region = region.intersected(image.rect());
    for (int y = region.top(); y <= region.bottom(); ++y) {
        for (int x = region.left(); x <= region.right(); ++x) {
            const QColor p = image.pixelColor(x, y);
            count += p.red() > 220 && p.green() > 220 && p.blue() > 220;
        }
    }
    return count;
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

bool writeCfrClip(const QString &ffmpeg, const QString &path, bool blueWithSound)
{
    const QString color = blueWithSound ? QStringLiteral("blue") : QStringLiteral("red");
    QStringList arguments{QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"),
                          QStringLiteral("lavfi"), QStringLiteral("-i"),
                          QStringLiteral("color=c=%1:s=160x90:r=30:d=1").arg(color)};
    if (blueWithSound) {
        arguments << QStringLiteral("-f") << QStringLiteral("lavfi") << QStringLiteral("-i")
                  << QStringLiteral("sine=frequency=440:sample_rate=48000:duration=1")
                  << QStringLiteral("-c:a") << QStringLiteral("aac");
    }
    arguments << QStringLiteral("-c:v") << QStringLiteral("mpeg4") << QStringLiteral("-bf")
              << QStringLiteral("0") << path;
    return run(ffmpeg, arguments);
}

bool writeVfrClip(const QString &ffmpeg, const QString &raw, const QString &path)
{
    constexpr int frameBytes = 160 * 90 * 3;
    QByteArray images(frameBytes * 3, '\0');
    for (int channel = 0; channel < 3; ++channel) {
        char *frame = images.data() + channel * frameBytes;
        for (int pixel = 0; pixel < frameBytes; pixel += 3)
            frame[pixel + channel] = char(255);
    }
    CHECK(writeFile(raw, images));
    CHECK(run(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"),
                        QStringLiteral("-f"), QStringLiteral("rawvideo"), QStringLiteral("-pixel_format"),
                        QStringLiteral("rgb24"), QStringLiteral("-video_size"), QStringLiteral("160x90"),
                        QStringLiteral("-framerate"), QStringLiteral("100"), QStringLiteral("-i"), raw,
                        QStringLiteral("-vf"), QStringLiteral("setpts=if(eq(N\\,0)\\,0\\,if(eq(N\\,1)\\,36\\,117))"),
                        QStringLiteral("-enc_time_base"), QStringLiteral("1:100"),
                        QStringLiteral("-fps_mode"), QStringLiteral("passthrough"), QStringLiteral("-c:v"),
                        QStringLiteral("mpeg4"), QStringLiteral("-bf"), QStringLiteral("0"), QStringLiteral("-pix_fmt"),
                        QStringLiteral("yuv420p"), path}));
    QByteArray hashes;
    CHECK(run(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-i"), path,
                       QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-c:v"),
                       QStringLiteral("copy"), QStringLiteral("-f"), QStringLiteral("framemd5"),
                       QStringLiteral("-")}, &hashes));
    double scale = 0;
    QList<double> pts;
    for (const auto &line : hashes.split('\n')) {
        if (line.startsWith("#tb 0: ")) {
            const auto ratio = line.mid(7).split('/');
            CHECK(ratio.size() == 2 && ratio[1].toDouble() > 0);
            scale = ratio[0].toDouble() / ratio[1].toDouble();
        } else if (!line.isEmpty() && !line.startsWith('#')) {
            const auto columns = line.split(',');
            CHECK(columns.size() >= 3 && scale > 0);
            pts.append(columns[2].toDouble() * scale);
        }
    }
    CHECK(pts.size() == 3 && pts[0] == 0 && std::abs(pts[1] - 0.36) < 1e-6 &&
          std::abs(pts[2] - 1.17) < 1e-6);
    return true;
}

const ErAsset *addAsset(ErProject &project, const QString &path)
{
    Asset info(er_media_probe(path.toUtf8().constData(), nullptr));
    return info ? er_project_add_asset(&project, info.get(), nullptr) : nullptr;
}

struct Projects {
    QString sourceProject, alternateProject;
    QString redClipId, alternateClipId, vfrId, photoName;
    double vfrDuration = 0;
    QColor photoExpected;
};

bool writeProjects(const QString &ffmpeg, const QTemporaryDir &directory, Projects &files)
{
    const auto red = directory.filePath(QStringLiteral("红色 原片.mp4"));
    const auto blue = directory.filePath(QStringLiteral("蓝色 原片.mp4"));
    const auto vfr = directory.filePath(QStringLiteral("可变帧率 红绿蓝.mp4"));
    const auto photo = directory.filePath(QStringLiteral("Display P3 照片.png"));
    const auto captions = directory.filePath(QStringLiteral("字幕.srt"));
    CHECK(writeCfrClip(ffmpeg, red, false) && writeCfrClip(ffmpeg, blue, true));
    CHECK(writeVfrClip(ffmpeg, directory.filePath(QStringLiteral("frames.rgb")), vfr));
    const QColor encodedColor(185, 82, 38);
    QImage still(1200, 600, QImage::Format_RGB32);
    still.fill(encodedColor);
    still.setColorSpace(QColorSpace::DisplayP3);
    CHECK(still.save(photo));
    const QImage reloaded(photo);
    CHECK(!reloaded.isNull() && reloaded.colorSpace().isValid());
    const auto srgb = reloaded.convertedToColorSpace(QColorSpace::SRgb);
    CHECK(!srgb.isNull());
    files.photoExpected = srgb.pixelColor(0, 0);
    CHECK(std::abs(encodedColor.blue() - files.photoExpected.blue()) > 10);
    CHECK(writeFile(captions, "1\n00:00:00,160 --> 00:00:00,710\nCaption test\n\n"));
    Project project(er_project_new());
    project->width = 960;
    project->height = 540;
    project->fps = 30;
    const auto *redAsset = addAsset(*project, red);
    const auto *blueAsset = addAsset(*project, blue);
    const auto *vfrAsset = addAsset(*project, vfr);
    const auto *photoAsset = addAsset(*project, photo);
    CHECK(redAsset && blueAsset && blueAsset->has_audio && vfrAsset && photoAsset);
    CHECK(photoAsset->kind == ER_MEDIA_IMAGE && vfrAsset->duration > 1.1 && vfrAsset->duration < 1.3);
    files.vfrId = QString::fromUtf8(vfrAsset->id);
    files.vfrDuration = vfrAsset->duration;
    files.photoName = QString::fromUtf8(photoAsset->name);
    const auto *videoTrack = static_cast<const ErTrack *>(project->video_tracks->pdata[0]);
    const auto *audioTrack = static_cast<const ErTrack *>(project->audio_tracks->pdata[0]);
    const auto *first = er_project_place(project.get(), redAsset->id, videoTrack->id, nullptr, 0, nullptr);
    CHECK(first);
    files.redClipId = QString::fromUtf8(first->id);
    const auto *second = er_project_place(project.get(), blueAsset->id, videoTrack->id, audioTrack->id, 1, nullptr);
    CHECK(second && er_project_import_srt(project.get(), second->id, captions.toUtf8().constData(), nullptr));
    files.sourceProject = directory.filePath(QStringLiteral("剪辑 A.room"));
    CHECK(er_project_save(project.get(), files.sourceProject.toUtf8().constData(), nullptr));

    Project alternate(er_project_new());
    alternate->width = 160;
    alternate->height = 90;
    const ErColor green{0, 1, 0, 1};
    const auto *solid = er_project_add_solid(alternate.get(), 0, 2, &green, nullptr, nullptr);
    CHECK(solid);
    files.alternateClipId = QString::fromUtf8(solid->id);
    files.alternateProject = directory.filePath(QStringLiteral("剪辑 B.room"));
    return er_project_save(alternate.get(), files.alternateProject.toUtf8().constData(), nullptr);
}

struct EditorState {
    double time;
    QString selection;
    QString asset;
    QUrl preview;
    bool dirty;
    bool undo;
    bool operator==(const EditorState &) const = default;
};

EditorState state(const EditorController &editor)
{
    return {editor.time(), editor.selectedClipId(), editor.selectedAssetId(),
            editor.previewSource(), editor.dirty(), editor.canUndo()};
}

bool setEditorState(EditorController &editor, PreviewProvider &provider, const QString &clip, double time, Color color)
{
    editor.selectClip(clip);
    editor.seek(time);
    CHECK(waitFor([&] {
        const auto preview = editor.previewSource();
        return !preview.isEmpty() && hasColor(provider.requestImage(preview.path().mid(1), nullptr, {}), color);
    }));
    return editor.selectedClipId() == clip && std::abs(editor.time() - time) < 1e-6;
}

QJsonObject frameTime(double time)
{
    return {{QStringLiteral("time"), time}};
}

QJsonObject asset(const QString &id)
{
    return {{QStringLiteral("asset_id"), id}};
}

bool verifySchema(McpClient &client, const Projects &files)
{
    const auto names = result(client.send(QStringLiteral("tools/list"))).value(QStringLiteral("tools")).toArray();
    QJsonObject frame, source;
    for (const auto &definition : names) {
        const auto schema = definition.toObject();
        const auto name = schema.value(QStringLiteral("name")).toString();
        if (name == QStringLiteral("get_frame"))
            frame = schema;
        else if (name == QStringLiteral("look_at_media"))
            source = schema;
    }
    const auto frameSchema = frame.value(QStringLiteral("inputSchema")).toObject();
    const auto sourceSchema = source.value(QStringLiteral("inputSchema")).toObject();
    CHECK(frame.value(QStringLiteral("annotations")).toObject().value(QStringLiteral("readOnlyHint")).toBool());
    CHECK(source.value(QStringLiteral("annotations")).toObject().value(QStringLiteral("readOnlyHint")).toBool());
    CHECK(frameSchema.value(QStringLiteral("properties")).toObject().value(QStringLiteral("time")).toObject()
              .value(QStringLiteral("type")) == QStringLiteral("number"));
    CHECK(sourceSchema.value(QStringLiteral("required")).toArray().contains(QStringLiteral("asset_id")));
    CHECK(toolError(client.call(QStringLiteral("get_frame"), {{QStringLiteral("time"), QStringLiteral("bad")}})));
    CHECK(toolError(client.call(QStringLiteral("look_at_media"))));
    auto bad = asset(files.vfrId);
    bad.insert(QStringLiteral("times"), QJsonArray{0.2, QStringLiteral("bad")});
    CHECK(toolError(client.call(QStringLiteral("look_at_media"), bad)));
    return true;
}

QList<double> labels(const QString &text)
{
    const auto start = text.indexOf(QStringLiteral("Frames at "));
    if (start < 0)
        return {};
    static const QRegularExpression seconds(QStringLiteral("([0-9]+(?:\\.[0-9]+)?)s"));
    QList<double> times;
    auto matches = seconds.globalMatch(text.mid(start + 10));
    while (matches.hasNext())
        times.append(matches.next().captured(1).toDouble());
    return times;
}

bool verifySheets(McpClient &client, const Projects &files, ToolImage &photo)
{
    auto explicitTimes = asset(files.vfrId.toUpper());
    explicitTimes.insert(QStringLiteral("frames"), 1);
    explicitTimes.insert(QStringLiteral("times"), QJsonArray{200.0, 0.81, 0.16, -9.0});
    const auto sheet = imageResult(client.call(QStringLiteral("look_at_media"), explicitTimes), "image/jpeg");
    const auto requested = labels(sheet.text);
    CHECK(sheet.pixels.size() == QSize(652, 90) && requested.size() == 4);
    CHECK(requested[0] == 0 && requested[1] == 0.2 && requested[2] == 0.8 &&
          std::abs(requested[3] - (files.vfrDuration - 0.05)) <= 0.051);
    // Source PTS are 0.00, 0.36 and 1.17. Text is the clamped requested
    // position; the cells must visibly come from native frames.
    const Color expected[] = {Color::Red, Color::Green, Color::Blue, Color::Blue};
    for (int i = 0; i < 4; ++i)
        CHECK(hasColor(sheet.pixels, expected[i], QPoint(80 + 164 * i, 48)));
    CHECK(whiteInk(sheet.pixels, QRect(4, 4, 80, 36)) > 6);

    const auto defaults = imageResult(client.call(QStringLiteral("look_at_media"), asset(files.vfrId)), "image/jpeg");
    const auto spread = labels(defaults.text);
    CHECK(defaults.pixels.size() == QSize(488, 184) && spread.size() == 6);
    for (int i = 0; i < 6; ++i)
        CHECK(std::abs(spread[i] - (i + 0.5) * files.vfrDuration / 6.0) <= 0.051);

    auto capped = asset(files.vfrId);
    capped.insert(QStringLiteral("frames"), 40);
    const auto maximum = imageResult(client.call(QStringLiteral("look_at_media"), capped), "image/jpeg");
    CHECK(maximum.pixels.size() == QSize(652, 278) && labels(maximum.text).size() == 12);
    QJsonArray around;
    for (int i = 0; i < 12; ++i)
        around.append(0.3 + 0.04 * (11 - i));
    around.append(0.0);
    capped.insert(QStringLiteral("times"), around);
    const auto maximumTimes = imageResult(client.call(QStringLiteral("look_at_media"), capped), "image/jpeg");
    const auto prefix = labels(maximumTimes.text);
    CHECK(maximumTimes.pixels.size() == QSize(652, 278) && prefix.size() == 12 && prefix[0] == 0.3);
    CHECK(!prefix.contains(0.0));
    photo = imageResult(client.call(QStringLiteral("look_at_media"), asset(files.photoName)), "image/jpeg");
    CHECK(photo.pixels.size() == QSize(768, 384));
    const QColor actual = photo.pixels.pixelColor(384, 192);
    CHECK(std::abs(actual.red() - files.photoExpected.red()) <= 6 &&
          std::abs(actual.green() - files.photoExpected.green()) <= 6 &&
          std::abs(actual.blue() - files.photoExpected.blue()) <= 6);
    CHECK(photo.text.contains(files.photoName) && photo.text.contains(QStringLiteral("a photo")));
    qInfo() << "Original VFR cells red/green/blue/blue verified with sorted and clipped sampling labels,"
               " six default cells, twelve maximum, and a 768×384 sRGB JPEG from a Display P3 photo.";
    return true;
}

bool verifyBridge(const QString &program, const QUrl &endpoint, const QString &photoName,
                  const ToolImage &caption, const ToolImage &photo)
{
    QProcess process;
    process.start(program, {QStringLiteral("--mcp"), QStringLiteral("--mcp-port"), QString::number(endpoint.port())});
    CHECK(process.waitForStarted());
    const auto send = [&](QByteArray line) {
        line.append('\n');
        return process.write(line) == line.size();
    };
    CHECK(send(rpc(601, QStringLiteral("initialize"), hello())));
    CHECK(result(readLine(process)).contains(QStringLiteral("protocolVersion")));
    CHECK(send(rpc(-1, QStringLiteral("notifications/initialized"))));
    CHECK(send(rpc(602, QStringLiteral("tools/call"), tool(QStringLiteral("get_frame"), frameTime(1.4)))));
    CHECK(send(rpc(603, QStringLiteral("tools/call"), tool(QStringLiteral("look_at_media"), asset(photoName)))));
    CHECK(send(rpc(604, QStringLiteral("ping"))));
    QHash<int, QJsonObject> received;
    for (int i = 0; i < 3; ++i) {
        const auto reply = readLine(process);
        CHECK(reply.value(QStringLiteral("result")).isObject());
        received.insert(reply.value(QStringLiteral("id")).toInt(), reply);
    }
    CHECK(received.contains(604));
    CHECK(imageResult(received.value(602), "image/png").pixels == caption.pixels);
    CHECK(imageResult(received.value(603), "image/jpeg").pixels == photo.pixels);
    process.closeWriteChannel();
    CHECK(waitFor([&] { return process.state() == QProcess::NotRunning; }));
    CHECK(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0);
    return true;
}

bool verify(const QString &ffmpeg, const QString &program, const QTemporaryDir &directory)
{
    Projects files;
    CHECK(writeProjects(ffmpeg, directory, files));
    EditorSessions sessions(directory.filePath(QStringLiteral("profile")), false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(files.sourceProject)));
    auto *first = sessions.active();
    PreviewProvider preview(sessions.previews());
    CHECK(setEditorState(*first, preview, files.redClipId, 0.3, Color::Red));
    const auto untouched = state(*first);
    first->startMcp();
    CHECK(first->mcpEnabled());
    const QUrl endpoint = first->mcpEndpoint();
    CHECK(endpoint.host() == QStringLiteral("127.0.0.1") && endpoint.port() > 0);
    McpClient client(endpoint);
    CHECK(client.initialize() && verifySchema(client, files));

    auto *pendingRed = client.post(QStringLiteral("get_frame"), frameTime(29.0 / 30.0));
    auto *pendingBlue = client.post(QStringLiteral("get_frame"), frameTime(1.0));
    const auto concurrent = content(client.call(QStringLiteral("get_project")));
    CHECK(concurrent.value(QStringLiteral("name")) == first->title() &&
          concurrent.value(QStringLiteral("playhead")) == untouched.time);
    const auto red = imageResult(client.read(pendingRed), "image/png");
    const auto blue = imageResult(client.read(pendingBlue), "image/png");
    CHECK(red.pixels.size() == QSize(640, 360) && hasColor(red.pixels, Color::Red));
    CHECK(blue.pixels.size() == QSize(640, 360) && hasColor(blue.pixels, Color::Blue));
    const auto atPlayhead = imageResult(client.call(QStringLiteral("get_frame")), "image/png");
    CHECK(atPlayhead.pixels == red.pixels && atPlayhead.text.contains(QStringLiteral("0.3s")));
    const auto after = imageResult(client.call(QStringLiteral("get_frame"), frameTime(300.0)), "image/png");
    CHECK(hasColor(after.pixels, Color::Blue));
    const auto caption = imageResult(client.call(QStringLiteral("get_frame"), frameTime(1.4)), "image/png");
    const QRect captionRegion(80, 180, 480, 180);
    CHECK(hasColor(caption.pixels, Color::Blue) && whiteInk(blue.pixels, captionRegion) == 0 &&
          whiteInk(caption.pixels, captionRegion) > 20);
    CHECK(state(*first) == untouched);

    ToolImage photo;
    CHECK(verifySheets(client, files, photo));
    CHECK(state(*first) == untouched);
    CHECK(sessions.openFile(QUrl::fromLocalFile(files.alternateProject)));
    auto *second = sessions.active();
    CHECK(first != second && sessions.tabs().size() == 2 && second->mcpEnabled());
    CHECK(setEditorState(*second, preview, files.alternateClipId, 0.5, Color::Green));
    const auto other = state(*second);
    const auto green = imageResult(client.call(QStringLiteral("get_frame")), "image/png");
    CHECK(green.pixels.size() == QSize(160, 90) && hasColor(green.pixels, Color::Green));
    CHECK(toolError(client.call(QStringLiteral("look_at_media"), asset(files.vfrId))));
    CHECK(state(*second) == other && first->time() == untouched.time && first->selectedClipId() == untouched.selection);

    sessions.selectTab(0);
    CHECK(sessions.active() == first && first->time() == untouched.time &&
          first->selectedClipId() == untouched.selection);
    CHECK(waitFor([&] {
        const auto current = first->previewSource();
        return !current.isEmpty() && hasColor(preview.requestImage(current.path().mid(1), nullptr, {}), Color::Red);
    }));
    const auto reactivated = state(*first);
    CHECK(verifyBridge(program, endpoint, files.photoName, caption, photo));
    CHECK(state(*first) == reactivated);
    CHECK(client.end());
    qInfo() << "HTTP and stdio typed images verified; exact original cut, caption ink, and editor state preserved.";
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("Editroom MCP images regression"));
    QCoreApplication::setApplicationName(QStringLiteral("Editroom MCP images regression"));
    QTemporaryDir directory;
    if (argc != 3 || !directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(QStringLiteral("settings")));
    const auto arguments = app.arguments();
    return verify(arguments.at(1), arguments.at(2), directory) ? 0 : 1;
}
