#include "editor.hpp"
#include "preview.hpp"
#include "scrub_cache.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {
bool waitFor(const auto &ready, int timeout = 10000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeout) {
        if (ready())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return ready();
}

bool makeFixture(const QString &ffmpeg, const QString &path, int width, int height, int frames, bool replacement)
{
    const auto size = QStringLiteral("%1x%2").arg(width).arg(height);
    const QString video = (replacement ? QStringLiteral("color=black:s=%1:r=30")
                                       : QStringLiteral("testsrc2=s=%1:r=30")).arg(size);
    QProcess encode;
    encode.start(ffmpeg, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), video, QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("sine=440:r=48000"), QStringLiteral("-t"), QString::number(frames / 30.0, 'f', 6),
        QStringLiteral("-frames:v"), QString::number(frames),
        QStringLiteral("-c:v"), QStringLiteral("mpeg4"), QStringLiteral("-g"), QStringLiteral("150"),
        QStringLiteral("-bf"), QStringLiteral("2"), QStringLiteral("-threads"), QStringLiteral("4"),
        QStringLiteral("-q:v"), QStringLiteral("4"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        QStringLiteral("-color_range"), QStringLiteral("tv"), QStringLiteral("-color_trc"), QStringLiteral("bt709"),
        QStringLiteral("-colorspace"), QStringLiteral("bt709"), QStringLiteral("-color_primaries"),
        QStringLiteral("bt709"), QStringLiteral("-c:a"), QStringLiteral("aac"), path});
    if (encode.waitForStarted() && encode.waitForFinished(30000) &&
        encode.exitStatus() == QProcess::NormalExit && encode.exitCode() == 0)
        return true;
    qCritical().noquote() << encode.errorString() << encode.readAllStandardError();
    return false;
}

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

bool verify(const QString &ffmpeg, const QString &sample)
{
    QTemporaryDir directory;
    CHECK(directory.isValid());
    const QString source = directory.filePath(QStringLiteral("长 GOP 工程.mp4"));
    CHECK(sample.isEmpty() ? makeFixture(ffmpeg, source, 1280, 720, 120, false) : QFile::copy(sample, source));
    Asset media(er_media_probe(source.toUtf8().constData(), nullptr));
    CHECK(media && media->has_audio && media->fps > 0 && media->duration >= 1.0);
    constexpr double timelineFps = 30;
    const int frames = int(std::round(media->duration * timelineFps));
    Project project(er_project_new());
    project->width = media->width;
    project->height = media->height;
    project->fps = timelineFps;
    const auto *asset = er_project_add_asset(project.get(), media.get(), nullptr);
    const auto *video = static_cast<const ErTrack *>(g_ptr_array_index(project->video_tracks, 0));
    const auto *audio = static_cast<const ErTrack *>(g_ptr_array_index(project->audio_tracks, 0));
    CHECK(asset && er_project_place(project.get(), asset->id, video->id, audio->id, 0, nullptr));
    const QString location = directory.filePath(QStringLiteral("预览测试.room"));
    CHECK(er_project_save(project.get(), location.toUtf8().constData(), nullptr));

    EditorServices services;
    services.scrubCache = std::make_shared<QtScrubCache>(directory.filePath(QStringLiteral("Cache")));
    const auto store = std::make_shared<PreviewStore>();
    EditorController editor(store, nullptr, services);
    QString proxyPath;
    int readyCount = 0;
    QObject::connect(services.scrubCache.get(), &QtScrubCache::ready, &editor,
        [&](const QString &, const QString &path) { proxyPath = path; ++readyCount; });
    int invalidated = 0;
    QObject::connect(services.scrubCache.get(), &QtScrubCache::invalidated, &editor,
                     [&] { ++invalidated; });
    CHECK(editor.openProject(QUrl::fromLocalFile(location)));
    CHECK(waitFor([&] { return !store->frame().isNull() && readyCount == 1; }, 30000));
    CHECK(!editor.previewIsProxy() && QFile::exists(proxyPath));
    const QString firstProxy = proxyPath;
    const double settleAt = std::min(2.0, std::floor(media->duration * timelineFps / 2) / timelineFps);
    const QUrl opened = editor.previewSource();
    editor.seek(settleAt);
    CHECK(waitFor([&] { return editor.previewSource() != opened && !editor.previewIsProxy(); }));
    const QImage exact = store->frame();
    CHECK(!exact.isNull());

    int updates = 0;
    const auto observer = QObject::connect(&editor, &EditorController::previewChanged, &editor, [&] {
        if (editor.previewIsProxy())
            ++updates;
    });
    // Feed positions faster than the decoder can serve them and accept completed frames during the drag.
    const int samples = std::min(100, frames - 2);
    for (int i = 0; i < 45; ++i) {
        editor.scrubTo(((i * 37) % samples) / timelineFps);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(12);
    }
    CHECK(updates >= 2);
    QObject::disconnect(observer);
    const QUrl afterBurst = editor.previewSource();
    editor.finishScrub();
    CHECK(waitFor([&] { return editor.previewSource() != afterBurst && !editor.previewIsProxy(); }));

    const auto measure = [&](bool proxy) {
        std::vector<double> latencies;
        for (int i = 0; i < 48; ++i) {
            const double position = (1 + (i * 7 + i * i) % (frames - 2)) / timelineFps;
            if (editor.time() == position)
                continue;
            const QUrl before = editor.previewSource();
            QElapsedTimer timer;
            timer.start();
            if (proxy)
                editor.scrubTo(position);
            else
                editor.seek(position);
            CHECK(waitFor([&] { return editor.previewSource() != before && editor.previewIsProxy() == proxy; }));
            latencies.push_back(timer.nsecsElapsed() / 1e6);
        }
        std::sort(latencies.begin(), latencies.end());
        CHECK(latencies.size() >= 45);
        qInfo() << (proxy ? "Qt proxy" : "Qt original") << media->width << media->height
                << "sample count" << latencies.size() << "P50 ms" << latencies[latencies.size() / 2]
                << "P95 ms" << latencies[size_t(std::ceil(latencies.size() * 0.95)) - 1];
        return true;
    };
    if (!sample.isEmpty())
        CHECK(measure(false));
    CHECK(measure(true));

    editor.scrubTo(settleAt);
    const QUrl beforeRelease = editor.previewSource();
    editor.finishScrub();
    CHECK(waitFor([&] { return editor.previewSource() != beforeRelease && !editor.previewIsProxy(); }));
    CHECK(store->frame() == exact);
    qInfo() << "SCRUB_STAGE original playback";
    const int stressCycles = qEnvironmentVariableIntValue("EDITROOM_PLAY_STOP_CYCLES");
    for (int cycle = 0; cycle < stressCycles; ++cycle) {
        editor.setPlaybackProxiesEnabled(false);
        editor.seek(0);
        editor.togglePlayback();
        CHECK(waitFor([&] { return editor.playing() && editor.time() > 0; }));
        editor.togglePlayback();
        const QUrl stopping = editor.previewSource();
        editor.seek(settleAt);
        CHECK(waitFor([&] { return editor.previewSource() != stopping && !editor.previewIsProxy(); }));
        qInfo() << "PLAY_STOP_CYCLE" << cycle + 1;
    }
    editor.setPlaybackProxiesEnabled(false);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > settleAt && !editor.previewIsProxy(); }));
    editor.togglePlayback();
    editor.setPlaybackProxiesEnabled(true);
    if (qint64(media->width) * media->height > 1920LL * 1080) {
        editor.seek(settleAt);
        editor.togglePlayback();
        CHECK(waitFor([&] { return editor.playing() && editor.time() > settleAt && editor.previewIsProxy(); }));
        editor.togglePlayback();
        CHECK(waitFor([&] { return !editor.previewIsProxy(); }));
    }

    const auto originalTracks = editor.tracks();
    qInfo() << "SCRUB_STAGE render preview";
    editor.seek(settleAt);
    editor.preparePlaybackPreview();
    CHECK(waitFor([&] { return !editor.playbackPreviewPreparing(); }, 90000));
    if (!editor.playbackPreviewReady())
        qCritical().noquote() << editor.status();
    CHECK(editor.playbackPreviewReady() && !editor.dirty() && editor.tracks() == originalTracks);
    qInfo() << "SCRUB_STAGE rendered playback";
    editor.setPlaybackProxiesEnabled(false);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > settleAt && !editor.previewIsRendered(); }));
    editor.togglePlayback();
    editor.setPlaybackProxiesEnabled(true);
    editor.seek(settleAt);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > settleAt && editor.previewIsRendered(); }));
    editor.togglePlayback();
    CHECK(waitFor([&] { return !editor.previewIsRendered() && !editor.previewSource().isEmpty(); }));
    editor.addMarker();
    CHECK(!editor.playbackPreviewReady());
    editor.undo();
    CHECK(!editor.playbackPreviewReady() && editor.tracks() == originalTracks);

    editor.preparePlaybackPreview();
    editor.cancelPlaybackPreview();
    qInfo() << "SCRUB_STAGE render cancellation";
    CHECK(waitFor([&] { return !editor.playbackPreviewPreparing(); }));
    CHECK(!editor.playbackPreviewReady() && !editor.dirty());

    editor.seek(0.3);
    qInfo() << "SCRUB_STAGE range loop";
    editor.setRangePoint(true);
    editor.seek(1.0);
    editor.setRangePoint(false);
    editor.setLoopPlayback(true);
    editor.preparePlaybackPreview();
    CHECK(waitFor([&] { return !editor.playbackPreviewPreparing() && editor.playbackPreviewReady(); }, 30000));
    editor.seek(0.3);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.previewIsRendered() && editor.time() >= 0.3 && editor.time() < 1.0; }));
    editor.togglePlayback();
    editor.setLoopPlayback(false);
    editor.seek(0);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0 && !editor.previewIsRendered(); }));
    editor.togglePlayback();
    editor.clearRange();
    CHECK(!editor.playbackPreviewReady());
    editor.preparePlaybackPreview();
    CHECK(waitFor([&] { return !editor.playbackPreviewPreparing() && editor.playbackPreviewReady(); }, 30000));
    editor.seek(0);
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.time() > 0 && editor.previewIsRendered(); }));
    editor.togglePlayback();

    const QString replacement = directory.filePath(QStringLiteral("替换素材.mp4"));
    qInfo() << "SCRUB_STAGE source replacement";
    CHECK(makeFixture(ffmpeg, replacement, media->width, media->height, frames, true));
    editor.setForeground(false);
    const QString original = directory.filePath(QStringLiteral("旧素材.mp4"));
    CHECK(waitFor([&] { return QFile::rename(source, original); }));
    CHECK(QFile::rename(replacement, source));
    editor.setForeground(true);
    editor.seek(settleAt);
    CHECK(waitFor([&] {
        const QImage frame = store->frame();
        return !frame.isNull() && frame.pixelColor(frame.width() / 2, frame.height() / 2).value() < 8;
    }));
    CHECK(waitFor([&] { return readyCount >= 2 && proxyPath != firstProxy; }, 30000));
    CHECK(invalidated > 0 && !editor.playbackPreviewReady());
    editor.scrubTo(settleAt);
    CHECK(waitFor([&] { return editor.previewIsProxy(); }));
    const QImage update = store->frame();
    CHECK(update.pixelColor(update.width() / 2, update.height() / 2).value() < 8);
    qInfo() << "Frames during rapid drag, exact release/playback, and on-disk source replacement verified.";
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() < 2 || args.size() > 3)
        return EXIT_FAILURE;
    return verify(args[1], args.size() == 3 ? args[2] : QString{}) ? EXIT_SUCCESS : EXIT_FAILURE;
}
