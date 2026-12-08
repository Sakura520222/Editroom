#include "preview.hpp"
#include "source_preview.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <cmath>
#include <cstdlib>
#include <functional>

namespace {

void require(bool condition, const QString &message)
{
    if (!condition)
        qFatal("%s", qPrintable(message));
}

bool waitFor(const std::function<bool()> &condition, int limit = 10000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < limit) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return condition();
}

void makeFile(const QString &ffmpeg, const QStringList &arguments)
{
    QProcess process;
    process.start(ffmpeg, QStringList{QStringLiteral("-v"), QStringLiteral("error")} + arguments);
    const bool finished = process.waitForFinished(12000);
    require(finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            QStringLiteral("Could not create source preview fixture: %1").arg(QString::fromUtf8(process.readAllStandardError())));
}

Asset assetFor(const QString &path, const char *id)
{
    Asset asset(er_media_probe(path.toUtf8().constData(), nullptr));
    require(bool(asset), QStringLiteral("Could not probe %1").arg(path));
    g_free(asset->id);
    asset->id = g_strdup(id);
    return asset;
}

QImage frame(const QtSourcePreview &preview, const PreviewRegistry &registry)
{
    const QString id = preview.previewSource().path().section(u'/', 0, 0, QString::SectionSkipEmpty);
    return registry.frame(id);
}

bool colorAtCenter(const QImage &image, int red, int green, int blue)
{
    if (image.isNull())
        return false;
    const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
    return std::abs(center.red() - red) < 35 && std::abs(center.green() - green) < 35 &&
           std::abs(center.blue() - blue) < 35;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    require(app.arguments().size() == 2, QStringLiteral("Pass the FFmpeg executable path"));
    qputenv("SDL_AUDIODRIVER", QByteArrayLiteral("dummy"));
    const QString ffmpeg = app.arguments()[1];
    QTemporaryDir temporary;
    require(temporary.isValid(), QStringLiteral("No isolated source preview workspace"));
    const QString movie = temporary.filePath(QStringLiteral("颜色片段.mp4"));
    const QString image = temporary.filePath(QStringLiteral("静止图.png"));
    const QString audio = temporary.filePath(QStringLiteral("原音.wav"));
    makeFile(ffmpeg, {QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("color=c=red:s=160x90:r=24:d=1"), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("color=c=blue:s=160x90:r=24:d=1"), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("sine=frequency=440:duration=2"), QStringLiteral("-filter_complex"),
        QStringLiteral("[0:v][1:v]concat=n=2:v=1:a=0[v]"), QStringLiteral("-map"), QStringLiteral("[v]"),
        QStringLiteral("-map"), QStringLiteral("2:a:0"), QStringLiteral("-r"), QStringLiteral("24"),
        QStringLiteral("-c:v"), QStringLiteral("mpeg4"),
        QStringLiteral("-c:a"), QStringLiteral("aac"), movie});
    makeFile(ffmpeg, {QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("color=c=lime:s=160x90"), QStringLiteral("-frames:v"), QStringLiteral("1"), image});
    makeFile(ffmpeg, {QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("sine=frequency=550:duration=1.5"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), audio});

    const auto video = assetFor(movie, "c38560e8-35d1-4890-a24a-d096caf40a0d");
    const auto still = assetFor(image, "ae6c4ae2-596e-410e-9782-29a67acbdc9e");
    const auto sound = assetFor(audio, "46afa114-6c48-475f-9b53-eac974b9ca6a");
    require(video->has_audio && still->kind == ER_MEDIA_IMAGE && sound->kind == ER_MEDIA_AUDIO,
            QStringLiteral("Expected real video/audio, still and sound fixtures"));

    const auto registry = std::make_shared<PreviewRegistry>();
    const auto thread = std::make_shared<PreviewThread>();
    QtSourcePreview preview(thread, registry);
    int opens = 0;
    QObject::connect(&preview, &QtSourcePreview::aboutToOpen, &preview, [&] { ++opens; });
    require(preview.open(*video) && preview.active() && preview.playable() && opens == 1,
            QStringLiteral("Could not open source preview"));
    require(preview.assetId() == QString::fromUtf8(video->id) && preview.assetPath() == QString::fromUtf8(video->path) &&
            std::abs(preview.duration() - 2.0) < 0.01 && preview.fps() == 24.0,
            QStringLiteral("Preview did not preserve original metadata"));
    require(waitFor([&] { return colorAtCenter(frame(preview, *registry), 255, 0, 0); }),
            QStringLiteral("The original red start frame was not rendered: %1").arg(preview.status()));

    preview.seek(0.25);
    preview.seek(1.25);
    preview.seek(1.5);
    require(waitFor([&] { return colorAtCenter(frame(preview, *registry), 0, 0, 255); }) && preview.time() == 1.5,
            QStringLiteral("The latest seek did not settle on the original blue source frame"));
    preview.seek(0.25);
    preview.togglePlayback();
    require(waitFor([&] { return preview.playing() && preview.time() > 0.45; }), QStringLiteral("Source playback did not advance"));
    preview.togglePlayback();
    const double paused = preview.time();
    require(!waitFor([&] { return preview.time() != paused; }, 150) && !preview.playing(),
            QStringLiteral("Source pause did not hold the source time"));
    preview.seek(preview.duration() - 0.15);
    preview.togglePlayback();
    require(waitFor([&] { return !preview.playing() && preview.time() == preview.duration(); }),
            QStringLiteral("Source playback did not stop at EOF"));
    preview.togglePlayback();
    require(waitFor([&] { return preview.playing() && preview.time() > 0.05 && preview.time() < 1; }),
            QStringLiteral("Play at EOF did not restart the original source"));

    require(preview.open(*still) && !preview.playing() && !preview.playable() && opens == 1,
            QStringLiteral("Switching a playing source to a still did not stop transport"));
    require(waitFor([&] { return colorAtCenter(frame(preview, *registry), 0, 255, 0); }),
            QStringLiteral("The new still's original pixels did not replace queued video frames"));
    preview.togglePlayback();
    require(!preview.playing() && preview.time() == 0, QStringLiteral("Still images started transport"));
    preview.close();
    require(!preview.active() && preview.previewSource().isEmpty(), QStringLiteral("Closing did not clear the source viewer"));

    require(preview.open(*sound) && preview.playable() && opens == 2, QStringLiteral("Could not open audio-only media"));
    require(waitFor([&] { return colorAtCenter(frame(preview, *registry), 0, 0, 0); }),
            QStringLiteral("Audio-only source produced no valid viewer frame"));
    preview.togglePlayback();
    require(waitFor([&] { return preview.playing() && preview.time() > 0.12; }),
            QStringLiteral("Audio-only source playback did not advance"));

    const QByteArray missing = temporary.filePath(QStringLiteral("已离线.mp4")).toUtf8();
    ErAsset offline = *video;
    offline.path = const_cast<char *>(missing.constData());
    require(preview.open(offline), QStringLiteral("A valid offline asset should report a preview error asynchronously"));
    require(waitFor([&] { return !preview.status().isEmpty(); }) && !preview.playing() && preview.previewSource().isEmpty(),
            QStringLiteral("An offline source displayed stale content or no diagnostic"));
    preview.close();
    require(preview.open(*video) && opens == 3 &&
            waitFor([&] { return colorAtCenter(frame(preview, *registry), 255, 0, 0); }),
            QStringLiteral("Source preview could not reopen cleanly after an offline failure"));
    preview.close();
    qInfo("Qt source preview rendered and played original media, isolated seeks and handled offline media.");
    return EXIT_SUCCESS;
}
