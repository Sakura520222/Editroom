#include "editor.hpp"
#include "preview.hpp"
#include "scrub_cache.hpp"

#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#endif

namespace {
constexpr int width = 3840, height = 2160, fps = 60, seconds = 4, sampleRate = 48000;
constexpr int checkWidth = 80, checkHeight = 45;
constexpr double playbackStart = 0.75;

enum class PlaybackMode { Original, Proxies, Rendered };

QString modeName(PlaybackMode mode)
{
    switch (mode) {
    case PlaybackMode::Original: return QStringLiteral("original");
    case PlaybackMode::Proxies: return QStringLiteral("proxies");
    case PlaybackMode::Rendered: return QStringLiteral("rendered");
    }
    return {};
}

struct Cue {
    int x, y, width, height;
    const char *color;
    double frequency, sourceIn, sourceOut, start, speed, scale;

    double in() const { return start + sourceIn / speed; }
    double out() const { return start + sourceOut / speed; }
    double canvasX() const { return 0.5 + ((x + width / 2.0) / ::width - 0.5) * scale; }
    double canvasY() const { return 0.5 + ((y + height / 2.0) / ::height - 0.5) * scale; }
};

constexpr std::array<Cue, 2> cues{{
    {128, 120, 640, 432, "red", 440, 1.0, 1.28, 0, 1, 1},
    {1410, 790, 1020, 580, "lime", 997, 0.7, 1.20, 0.5, 1.25, 0.5},
}};

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

bool waitFor(const auto &condition, int timeout = 20000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout) {
        if (condition())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return condition();
}

bool run(const QString &program, const QStringList &args, QByteArray *output = nullptr)
{
    QProcess child;
    child.start(program, args);
    if (!child.waitForStarted() || !child.waitForFinished(240000) ||
        child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) {
        qCritical().noquote() << program << child.errorString() << child.readAllStandardError();
        if (child.state() != QProcess::NotRunning) {
            child.kill();
            child.waitForFinished(3000);
        }
        return false;
    }
    if (output)
        *output = child.readAllStandardOutput();
    return true;
}

bool writeJson(const QString &path, const QJsonDocument &document)
{
    QFile file(path);
    const QByteArray json = document.toJson();
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(json) == json.size() && file.flush();
}

QJsonObject processMemory()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters),
                               sizeof(counters))) {
        constexpr double mib = 1024.0 * 1024.0;
        return {{"residentMiB", counters.WorkingSetSize / mib}, {"residentPeakMiB", counters.PeakWorkingSetSize / mib},
                {"privateMiB", counters.PrivateUsage / mib}};
    }
#endif
    return {};
}

bool makeSource(const QString &ffmpeg, const QString &path, const Cue &cue)
{
    const QString source = QStringLiteral("testsrc2=s=%1x%2:r=%3:d=%4").arg(width).arg(height).arg(fps).arg(seconds);
    const QString geometry = QStringLiteral("x=%1:y=%2:w=%3:h=%4:t=fill")
        .arg(cue.x).arg(cue.y).arg(cue.width).arg(cue.height);
    const QString gate = QStringLiteral("gte(t,%1)*lt(t,%2)").arg(cue.sourceIn).arg(cue.sourceOut);
    const QString picture = QStringLiteral("drawbox=x=1712:y=872:w=416:h=416:color=black:t=fill,"
                                           "drawbox=%1:color=black,drawbox=%1:color=%2:enable='%3'")
        .arg(geometry, QString::fromLatin1(cue.color), gate);
    const QString audio = QStringLiteral("aevalsrc=exprs='0.33*sin(2*PI*%1*t)*%2':s=%3:d=%4")
        .arg(cue.frequency).arg(gate).arg(sampleRate).arg(seconds);
    const QStringList input{"-nostdin", "-hide_banner", "-v", "error", "-y", "-filter_threads", "2", "-f", "lavfi", "-i", source,
                            "-f", "lavfi", "-i", audio, "-vf", picture};
    const QStringList output{"-g", "180", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
                             "-color_range", "tv", "-ac", "2", "-c:a", "aac", "-b:a", "160k", "-t", "4", path};
    if (run(ffmpeg, input + QStringList{"-pix_fmt", "nv12", "-c:v", "h264_mf", "-hw_encoding", "1", "-b:v", "16M",
                                        "-bsf:v", "h264_metadata=sample_aspect_ratio=1/1"} + output))
        return true;
    qInfo() << "Using the portable MPEG-4 long-GOP fixture encoder.";
    return run(ffmpeg, input + QStringList{"-pix_fmt", "yuv420p", "-c:v", "mpeg4", "-q:v", "4", "-bf", "2",
                                          "-sc_threshold", "0"} + output);
}

bool inspectVideo(const QString &ffprobe, const QString &path, bool requireLongGop, QJsonObject &details)
{
    QByteArray data;
    CHECK(run(ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_streams", "-show_packets",
                       "-show_entries", "stream=codec_name,width,height,avg_frame_rate:packet=flags,pts_time",
                       "-of", "json", path}, &data));
    const auto probe = QJsonDocument::fromJson(data).object();
    const auto streams = probe.value("streams").toArray();
    CHECK(streams.size() == 1);
    const auto stream = streams[0].toObject();
    const QString codec = stream.value("codec_name").toString();
    CHECK((codec == QStringLiteral("h264") || (requireLongGop && codec == QStringLiteral("mpeg4"))) &&
          stream.value("width").toInt() == width &&
          stream.value("height").toInt() == height && stream.value("avg_frame_rate").toString() == QStringLiteral("60/1"));
    const auto packets = probe.value("packets").toArray();
    CHECK(packets.size() == seconds * fps);
    std::vector<double> pts;
    int prior = -1, maxGop = 0, keys = 0;
    for (int i = 0; i < packets.size(); i++) {
        const auto packet = packets[i].toObject();
        bool valid = false;
        pts.push_back(packet.value("pts_time").toString().toDouble(&valid));
        CHECK(valid);
        if (!packet.value("flags").toString().contains(u'K'))
            continue;
        if (prior >= 0)
            maxGop = std::max(maxGop, i - prior);
        prior = i;
        keys++;
    }
    CHECK(keys > 0);
    maxGop = std::max(maxGop, int(packets.size()) - prior);
    CHECK(!requireLongGop || maxGop >= 90);
    std::sort(pts.begin(), pts.end());
    for (size_t i = 0; i < pts.size(); i++)
        CHECK(std::abs(pts[i] - pts.front() - i / double(fps)) < 1e-4);
    details = {{"codec", codec}, {"frames", packets.size()}, {"width", width}, {"height", height}, {"fps", fps},
               {"keyPackets", keys}, {"longestGopFrames", maxGop}, {"videoStartSeconds", pts.front()},
               {"bytes", QFileInfo(path).size()}};
    return true;
}

bool setupProject(const std::array<QString, 2> &sources, const QString &path, QString &overlayTrack)
{
    Project project(er_project_new());
    project->width = width;
    project->height = height;
    project->fps = fps;
    CHECK(project->video_tracks->len == 2 && project->audio_tracks->len == 2);
    // The media graph composites video tracks in array order.
    const std::array<const ErTrack *, 2> videos{static_cast<const ErTrack *>(project->video_tracks->pdata[0]),
                                              static_cast<const ErTrack *>(project->video_tracks->pdata[1])};
    overlayTrack = QString::fromUtf8(videos[1]->id);
    const std::array<const ErTrack *, 2> audios{static_cast<const ErTrack *>(project->audio_tracks->pdata[0]),
                                              static_cast<const ErTrack *>(project->audio_tracks->pdata[1])};
    for (size_t i = 0; i < sources.size(); i++) {
        Asset imported(er_media_probe(sources[i].toUtf8().constData(), nullptr));
        CHECK(imported && imported->width == width && imported->height == height && imported->has_audio);
        const auto *asset = er_project_add_asset(project.get(), imported.get(), nullptr);
        CHECK(asset);
        const auto *placed = er_project_place(project.get(), asset->id, videos[i]->id, audios[i]->id, cues[i].start, nullptr);
        CHECK(placed);
        if (cues[i].speed != 1)
            CHECK(er_project_set_speed(project.get(), placed->id, cues[i].speed, nullptr));
        if (cues[i].scale != 1) {
            ErClipTransform transform = er_clip_transform_default();
            transform.scale = cues[i].scale;
            CHECK(er_project_set_transform(project.get(), placed->id, &transform, nullptr));
        }
    }
    CHECK(project->clips->len == 4 && std::abs(er_project_duration(project.get()) - seconds) < 1e-4);
    return er_project_save(project.get(), path.toUtf8().constData(), nullptr);
}

bool lit(const QColor &pixel, const Cue &cue)
{
    const bool red = cue.frequency == cues[0].frequency;
    const int value = red ? pixel.red() : pixel.green();
    const int opposite = red ? pixel.green() : pixel.red();
    return value > 115 && value > std::max(opposite, pixel.blue()) + 45;
}

bool lit(const QImage &image, const Cue &cue)
{
    return !image.isNull() && lit(image.pixelColor(int(image.width() * cue.canvasX()),
                                                      int(image.height() * cue.canvasY())), cue);
}

QJsonObject latencySummary(std::vector<double> timings)
{
    const double first = timings.front();
    std::sort(timings.begin(), timings.end());
    return {{"samples", int(timings.size())}, {"firstMs", first}, {"p50Ms", timings[timings.size() / 2]},
            {"p95Ms", timings[size_t(std::ceil(timings.size() * 0.95)) - 1]}, {"maxMs", timings.back()}};
}

bool measureSeeks(EditorController &editor, bool proxy, QJsonObject &details)
{
    const int positions[] = {72, 197, 44, 111, 159, 23, 206, 95, 61, 134, 225, 17, 78, 182, 98, 204};
    std::vector<double> timings;
    for (int frame : positions) {
        const QUrl prior = editor.previewSource();
        QElapsedTimer timer;
        timer.start();
        if (proxy)
            editor.scrubTo(frame / double(fps));
        else
            editor.seek(frame / double(fps));
        CHECK(waitFor([&] { return editor.previewSource() != prior && editor.previewIsProxy() == proxy; }));
        timings.push_back(timer.nsecsElapsed() / 1e6);
    }
    details = latencySummary(std::move(timings));
    return true;
}

bool checkPlayback(EditorController &editor, const PreviewStore &store, PlaybackMode mode, QJsonObject &details,
                   QJsonArray &trace)
{
    const double start = playbackStart;
    const auto before = editor.previewSource();
    editor.seek(start);
    CHECK(waitFor([&] { return editor.previewSource() != before && !editor.previewIsProxy(); }));
    QElapsedTimer clock;
    int frames = 0, distinctFrames = 0, proxyFrames = 0, renderedFrames = 0;
    double firstTime = start, lastTime = start, firstWall = 0, lastWall = 0;
    bool correct = true;
    std::array<double, 2> observed{-1, -1};
    std::array<int, 2> withinCue{};
    struct Presentation {
        double time, wall;
        bool proxy, rendered;
        int cueMask;
    };
    std::vector<Presentation> callbacks;
    callbacks.reserve(seconds * fps);
    QSize frameSize;
    const auto connection = QObject::connect(&editor, &EditorController::previewChanged, &editor, [&] {
        if (!editor.playing())
            return;
        const auto frame = store.frame();
        if (frame.isNull())
            return;
        const double time = editor.time();
        const double wall = clock.nsecsElapsed() / 1e9;
        if (!frames) {
            firstWall = wall;
            firstTime = time;
        }
        if (!frames || time > lastTime + 1e-7)
            distinctFrames++;
        frames++;
        const bool proxy = editor.previewIsProxy(), rendered = editor.previewIsRendered();
        proxyFrames += proxy;
        renderedFrames += rendered;
        lastWall = wall;
        correct &= time + 1e-7 >= lastTime;
        lastTime = time;
        frameSize = frame.size();
        int cueMask = 0;
        for (size_t i = 0; i < cues.size(); i++) {
            const bool visible = lit(frame, cues[i]);
            if (time >= cues[i].in() + 1.0 / fps && time <= cues[i].out() - 1.0 / fps) {
                withinCue[i]++;
                correct &= visible;
            }
            if (visible) {
                cueMask |= 1 << i;
                correct &= time >= cues[i].in() - 0.05 && time <= cues[i].out() + 0.05;
                if (observed[i] < 0)
                    observed[i] = time;
            }
        }
        callbacks.push_back({time, wall, proxy, rendered, cueMask});
    });
    clock.start();
    editor.togglePlayback();
    const bool ended = waitFor([&] { return !editor.playing(); }, 90000);
    QObject::disconnect(connection);
    if (!ended && editor.playing())
        editor.togglePlayback();
    const double span = lastWall - firstWall;
    const int positions = frames > 0 ? int(std::lround((lastTime - firstTime) * fps)) + 1 : 0;
    const bool expectedSource = proxyFrames == (mode == PlaybackMode::Original ? 0 : frames) &&
                                renderedFrames == (mode == PlaybackMode::Rendered ? frames : 0);
    constexpr int firstPosition = int(playbackStart * fps);
    constexpr int lastPosition = seconds * fps;
    std::array<bool, lastPosition> covered{};
    std::vector<double> distinctWall;
    std::vector<double> gaps;
    for (const auto &entry : callbacks) {
        const int position = int(std::lround(entry.time * fps));
        trace.append(QJsonObject{{"frame", position}, {"timelineSeconds", entry.time}, {"wallMs", entry.wall * 1000},
                                 {"proxy", entry.proxy}, {"rendered", entry.rendered}, {"cueMask", entry.cueMask}});
        if (position < firstPosition || position >= lastPosition || covered[position])
            continue;
        covered[position] = true;
        if (!distinctWall.empty())
            gaps.push_back((entry.wall - distinctWall.back()) * 1000);
        distinctWall.push_back(entry.wall);
    }
    QJsonArray steadyWindows;
    for (double at = firstWall; at + 1 <= lastWall; at += 1) {
        const int count = int(std::count_if(distinctWall.begin(), distinctWall.end(),
            [at](double observedAt) { return at <= observedAt && observedAt < at + 1; }));
        steadyWindows.append(count);
    }
    details = {{"presentedFrames", frames}, {"wallSeconds", clock.nsecsElapsed() / 1e9},
               {"distinctFrames", distinctFrames}, {"proxyFrames", proxyFrames}, {"firstFrameTimelineSeconds", firstTime},
               {"renderedFrames", renderedFrames}, {"intervalFrameCount", lastPosition - firstPosition},
               {"intervalPresentedFrames", int(distinctWall.size())},
               {"intervalMissedFrames", lastPosition - firstPosition - int(distinctWall.size())},
               {"duplicateFrames", frames - distinctFrames}, {"completeWallSecondPresentedFrames", steadyWindows},
               {"imageWidth", frameSize.width()}, {"imageHeight", frameSize.height()},
               {"lastFrameTimelineSeconds", lastTime}, {"missedPositionsBetweenFrames", std::max(0, positions - distinctFrames)},
               {"startupMs", firstWall * 1000}, {"presentedFps", span > 0 ? (distinctFrames - 1) / span : 0},
               {"wallMinusTimelineMs", (span - (lastTime - firstTime)) * 1000},
               {"firstVisibleCueSeconds", QJsonArray{observed[0], observed[1]}},
               {"presentedFramesInCueWindows", QJsonArray{withinCue[0], withinCue[1]}},
               {"cueImagesMatchPresentationClock", correct}, {"expectedPreviewSource", expectedSource},
               {"ended", ended}, {"finalTimelineSeconds", editor.time()}};
    if (!gaps.empty())
        details.insert("presentationGaps", latencySummary(std::move(gaps)));
    CHECK(ended && correct && expectedSource && frames > 8 && observed[0] >= 0 && observed[1] >= 0 &&
          editor.time() >= seconds - 1.0 / fps);
    return true;
}

bool checkSeekEpoch(EditorController &editor, const PreviewStore &store, const QImage &exact,
                    double settle, PlaybackMode mode, QJsonObject &details)
{
    auto before = editor.previewSource();
    editor.seek(0.9);
    CHECK(waitFor([&] { return editor.previewSource() != before && !store.frame().isNull() && !editor.previewIsProxy(); }));
    before = editor.previewSource();
    editor.togglePlayback();
    CHECK(waitFor([&] { return editor.playing() && editor.previewSource() != before && !store.frame().isNull(); }));
    const bool replayUsedRender = editor.previewIsRendered();

    int wrongFrames = 0, deliveries = 0;
    QElapsedTimer timer;
    timer.start();
    const auto connection = QObject::connect(&editor, &EditorController::previewChanged, &editor, [&] {
        const QImage image = store.frame();
        if (image.isNull())
            return;
        deliveries++;
        if (editor.previewIsProxy() || editor.previewIsRendered() || std::abs(editor.time() - settle) > 1e-7 || image != exact)
            wrongFrames++;
    });
    before = editor.previewSource();
    editor.seek(settle);
    const bool restored = waitFor([&] { return !editor.playing() && editor.previewSource() != before &&
                                             !editor.previewIsProxy() && store.frame() == exact; });
    const double seekMs = timer.nsecsElapsed() / 1e6;
    timer.restart();
    waitFor([&] { return timer.elapsed() >= 180; }, 350);
    QObject::disconnect(connection);
    details = {{"restoreMs", seekMs}, {"deliveriesAfterSeek", deliveries}, {"staleDeliveries", wrongFrames},
               {"exactRestored", restored}, {"replayUsedRender", replayUsedRender},
               {"renderStillReady", editor.playbackPreviewReady()}};
    CHECK(restored && wrongFrames == 0 && deliveries > 0);
    CHECK(mode != PlaybackMode::Rendered || (replayUsedRender && editor.playbackPreviewReady()));
    return true;
}

bool checkRenderInvalidation(EditorController &editor, const PreviewStore &store, const QImage &exact,
                             double settle, const QString &overlayTrack, QJsonObject &details)
{
    auto before = editor.previewSource();
    editor.setTrackFlag(overlayTrack, QStringLiteral("hidden"), true);
    const bool retiredAfterEdit = !editor.playbackPreviewReady() && !editor.playbackPreviewPreparing();
    const bool hidden = waitFor([&] { return editor.previewSource() != before && lit(store.frame(), cues[0]) &&
                                            !lit(store.frame(), cues[1]); });
    int samplesInCue = 0, staleFrames = 0;
    if (hidden) {
        const auto connection = QObject::connect(&editor, &EditorController::previewChanged, &editor, [&] {
            const double time = editor.time();
            const auto image = store.frame();
            if (!editor.playing() || image.isNull() || time < settle - 1.0 / fps || time >= cues[0].out())
                return;
            samplesInCue++;
            if (editor.previewIsRendered() || lit(image, cues[1]) || !lit(image, cues[0]))
                staleFrames++;
        });
        editor.togglePlayback();
        waitFor([&] { return samplesInCue >= 2 || editor.time() >= cues[0].out(); }, 6000);
        QObject::disconnect(connection);
    }
    editor.seek(settle);
    before = editor.previewSource();
    editor.undo();
    const bool retiredAfterUndo = !editor.playbackPreviewReady() && !editor.playbackPreviewPreparing();
    const bool undoRestored = waitFor([&] { return editor.previewSource() != before && !editor.previewIsProxy() &&
                                                   store.frame() == exact; });
    details = {{"retiredAfterEdit", retiredAfterEdit}, {"editedImageVerified", hidden},
               {"editedPlaybackCueFrames", samplesInCue}, {"staleEditedFrames", staleFrames},
               {"retiredAfterUndo", retiredAfterUndo}, {"undoRestoredOriginalImage", undoRestored}};
    CHECK(retiredAfterEdit && hidden && samplesInCue > 0 && staleFrames == 0 && retiredAfterUndo && undoRestored);
    return true;
}

double amplitude(const QByteArray &pcm, int first, int count, double frequency)
{
    const double omega = 2 * std::acos(-1.0) * frequency / sampleRate;
    double re = 0, im = 0;
    for (int i = 0; i < count; i++) {
        const double sample = qFromLittleEndian<qint16>(pcm.constData() + 2 * (first + i)) / 32768.0;
        re += sample * std::cos(i * omega);
        im += sample * std::sin(i * omega);
    }
    return 2 * std::hypot(re, im) / count;
}

bool checkDecoded(const QString &ffmpeg, const QString &ffprobe, const QString &file,
                  double videoStart, QJsonObject &details)
{
    QByteArray audioProbe, pictures, pcm;
    CHECK(run(ffprobe, {"-v", "error", "-select_streams", "a:0", "-show_streams", "-show_entries",
        "stream=codec_name,channels,sample_rate,start_time", "-of", "json", file}, &audioProbe));
    const auto streams = QJsonDocument::fromJson(audioProbe).object().value("streams").toArray();
    CHECK(streams.size() == 1);
    const auto audio = streams[0].toObject();
    CHECK(audio.value("codec_name").toString() == QStringLiteral("aac") && audio.value("channels").toInt() == 2 &&
          audio.value("sample_rate").toString().toInt() == sampleRate);
    bool valid = false;
    const double audioStartTime = audio.value("start_time").toString().toDouble(&valid);
    CHECK(valid);
    CHECK(run(ffmpeg, {"-nostdin", "-hide_banner", "-v", "error", "-i", file, "-map", "0:v:0", "-an",
                      "-vf", "scale=80:45", "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"}, &pictures));
    CHECK(run(ffmpeg, {"-nostdin", "-hide_banner", "-v", "error", "-i", file, "-map", "0:a:0", "-vn",
                      "-ac", "1", "-ar", "48000", "-f", "s16le", "-"}, &pcm));
    constexpr int pictureBytes = checkWidth * checkHeight * 3;
    CHECK(pictures.size() == seconds * fps * pictureBytes && pcm.size() / 2 >= (seconds - 0.04) * sampleRate);
    QJsonArray markers;
    for (const auto &cue : cues) {
        const int pixel = (int(cue.canvasY() * checkHeight) * checkWidth + int(cue.canvasX() * checkWidth)) * 3;
        int begin = -1, end = -1;
        for (int i = 0; i < seconds * fps; i++) {
            const auto *p = reinterpret_cast<const unsigned char *>(pictures.constData() + i * pictureBytes + pixel);
            if (!lit(QColor(p[0], p[1], p[2]), cue))
                continue;
            if (begin < 0)
                begin = i;
            end = i + 1;
        }
        CHECK(begin >= 0);
        const double pictureOn = videoStart + begin / double(fps), pictureOff = videoStart + end / double(fps);
        CHECK(std::abs(pictureOn - cue.in()) < 2.0 / fps && std::abs(pictureOff - cue.out()) < 2.0 / fps);
        const int halfWindow = sampleRate / 100;
        const int center = int(std::lround((cue.in() + cue.out()) * sampleRate / 2));
        const double stable = amplitude(pcm, center - halfWindow, 2 * halfWindow, cue.frequency);
        CHECK(stable > 0.06);
        if (cue.speed != 1)
            CHECK(stable > 4 * amplitude(pcm, center - halfWindow, 2 * halfWindow, cue.frequency * cue.speed));
        int audioStart = -1, audioEnd = -1;
        for (int i = halfWindow; i + halfWindow < pcm.size() / 2; i += sampleRate / 1000) {
            if (amplitude(pcm, i - halfWindow, 2 * halfWindow, cue.frequency) < stable * 0.5)
                continue;
            if (audioStart < 0)
                audioStart = i;
            audioEnd = i;
        }
        CHECK(audioStart >= 0);
        const double audioOn = audioStartTime + audioStart / double(sampleRate);
        const double audioOff = audioStartTime + audioEnd / double(sampleRate);
        const double syncError = (audioOn - pictureOn) * 1000;
        qInfo() << "Decoded cue" << cue.frequency << "Hz at A/V" << audioOn << pictureOn << "seconds";
        CHECK(std::abs(syncError) <= 65 && std::abs((audioOff - pictureOff) * 1000) <= 65);
        markers.append(QJsonObject{{"toneHz", cue.frequency}, {"expectedSeconds", cue.in()}, {"videoSeconds", pictureOn},
            {"audioSeconds", audioOn}, {"audioMinusVideoMs", syncError}, {"amplitude", stable}});
    }
    const int overlap = int(1.20 * sampleRate);
    CHECK(amplitude(pcm, overlap, 960, cues[0].frequency) > 0.06 && amplitude(pcm, overlap, 960, cues[1].frequency) > 0.06);
    details = {{"markers", markers}, {"decodedAudioFrames", pcm.size() / 2}, {"audioStartSeconds", audioStartTime}};
    return true;
}

bool verify(const QString &ffmpeg, const QString &ffprobe, const QDir &out, const QString &fixtures,
            PlaybackMode mode, QJsonObject &report)
{
    const std::array<QString, 2> names{QStringLiteral("底层 4K60.mp4"), QStringLiteral("上层 4K60.mp4")};
    const std::array<QString, 2> sources{out.filePath(names[0]), out.filePath(names[1])};
    QJsonArray sourceMetrics;
    for (size_t i = 0; i < sources.size(); i++) {
        qInfo().noquote() << "Preparing source" << sources[i];
        QElapsedTimer encode;
        encode.start();
        CHECK(fixtures.isEmpty() ? makeSource(ffmpeg, sources[i], cues[i])
                                 : QFile::copy(QDir(fixtures).filePath(names[i]), sources[i]));
        QJsonObject movie;
        CHECK(inspectVideo(ffprobe, sources[i], true, movie));
        movie.insert("preparationSeconds", encode.nsecsElapsed() / 1e9);
        sourceMetrics.append(movie);
    }
    report.insert("sources", sourceMetrics);
    report.insert("initialMemory", processMemory());
    const QString project = out.filePath(QStringLiteral("双视频双音轨.room"));
    QString overlayTrack;
    CHECK(setupProject(sources, project, overlayTrack));
    EditorServices services;
    services.scrubCache = std::make_shared<QtScrubCache>(out.filePath(QStringLiteral("proxy-cache")));
    const auto store = std::make_shared<PreviewStore>();
    EditorController editor(store, nullptr, services);
    editor.setPlaybackProxiesEnabled(mode != PlaybackMode::Original);
    QSet<QString> proxies;
    QObject::connect(services.scrubCache.get(), &QtScrubCache::ready, &editor,
        [&](const QString &source, const QString &) { proxies.insert(QFileInfo(source).canonicalFilePath()); });
    QElapsedTimer timer;
    timer.start();
    CHECK(editor.openProject(QUrl::fromLocalFile(project)));
    CHECK(waitFor([&] { return !store->frame().isNull() && !editor.previewIsProxy(); }, 60000));
    report.insert("openFirstFrameMs", timer.nsecsElapsed() / 1e6);
    const QString bed = QFileInfo(sources[0]).canonicalFilePath();
    CHECK(waitFor([&] { return proxies.contains(bed); }, 90000));
    report.insert("openBedProxyMs", timer.nsecsElapsed() / 1e6);
    if (mode != PlaybackMode::Original) {
        const QString overlay = QFileInfo(sources[1]).canonicalFilePath();
        CHECK(waitFor([&] { return proxies.contains(overlay); }, 90000));
        report.insert("openBothPlaybackProxiesMs", timer.nsecsElapsed() / 1e6);
    }

    qInfo() << "Measuring original seeks and cached proxy scrubbing.";
    QJsonObject original, proxy;
    CHECK(measureSeeks(editor, false, original) && measureSeeks(editor, true, proxy));
    report.insert("originalSeek", original);
    proxy.insert("sourcesWithProxies", proxies.size());
    report.insert("proxySeek", proxy);
    const double settle = 1.20;
    auto before = editor.previewSource();
    editor.seek(settle);
    CHECK(waitFor([&] { return editor.previewSource() != before && !editor.previewIsProxy(); }));
    const QImage exact = store->frame();
    CHECK(exact.save(out.filePath(QStringLiteral("exact.png"))));
    CHECK(lit(exact, cues[0]) && lit(exact, cues[1]));

    int proxyFrames = 0;
    const auto drag = QObject::connect(&editor, &EditorController::previewChanged, &editor,
        [&] { if (editor.previewIsProxy()) proxyFrames++; });
    timer.restart();
    for (int i = 0; i < 100; i++) {
        editor.scrubTo(((13 + 37 * i) % 220) / double(fps));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(16);
    }
    QObject::disconnect(drag);
    report.insert("dragBurstMs", timer.nsecsElapsed() / 1e6);
    report.insert("dragProxyFrames", proxyFrames);
    CHECK(proxyFrames > 0);
    before = editor.previewSource();
    editor.scrubTo(settle);
    CHECK(waitFor([&] { return editor.previewSource() != before && editor.previewIsProxy() &&
                              lit(store->frame(), cues[0]) && lit(store->frame(), cues[1]); }));
    CHECK(store->frame().save(out.filePath(QStringLiteral("proxy.png"))));
    before = editor.previewSource();
    timer.restart();
    editor.finishScrub();
    CHECK(waitFor([&] { return editor.previewSource() != before && !editor.previewIsProxy(); }));
    CHECK(editor.time() == settle && store->frame() == exact);
    report.insert("releaseMs", timer.nsecsElapsed() / 1e6);
    report.insert("scrubMemory", processMemory());

    if (mode == PlaybackMode::Rendered) {
        timer.restart();
        editor.preparePlaybackPreview();
        const bool completed = waitFor([&] { return !editor.playbackPreviewPreparing(); }, 180000);
        report.insert("renderPreparationMs", timer.nsecsElapsed() / 1e6);
        report.insert("renderPreparationMemory", processMemory());
        if (!editor.playbackPreviewReady())
            qCritical().noquote() << editor.status();
        CHECK(completed && editor.playbackPreviewReady());
    }
    QJsonObject playback;
    QJsonArray trace;
    qInfo().noquote() << "Measuring playback" << modeName(mode);
    const bool played = checkPlayback(editor, *store, mode, playback, trace);
    if (!trace.isEmpty())
        CHECK(writeJson(out.filePath(QStringLiteral("presentation.json")), QJsonDocument(trace)));
    playback.insert("passed", played);
    report.insert("playback", playback);
    report.insert("playbackMemory", processMemory());
    qInfo() << "Playback presented" << playback.value("intervalPresentedFrames").toInt() << "of"
            << playback.value("intervalFrameCount").toInt() << "positions at"
            << playback.value("presentedFps").toDouble() << "fps, rendered"
            << playback.value("renderedFrames").toInt() << ", cue match"
            << playback.value("cueImagesMatchPresentationClock").toBool();
    before = editor.previewSource();
    editor.seek(settle);
    const bool restored = waitFor([&] { return editor.previewSource() != before && !editor.previewIsProxy(); }) &&
                          store->frame() == exact;
    report.insert("exactSeekAfterPlaybackPassed", restored);
    if (!restored)
        qCritical() << "Original geometry after playback differs from the exact seek before playback.";
    const QString exportFile = out.filePath(QStringLiteral("4K60-timeline.mp4"));
    qInfo().noquote() << "Rendering 4K60 H.264" << exportFile;
    timer.restart();
    editor.exportProject(QUrl::fromLocalFile(exportFile), ER_EXPORT_H264, true, false);
    CHECK(waitFor([&] { return !editor.exporting(); }, 300000));
    if (!QFileInfo::exists(exportFile))
        qCritical().noquote() << editor.status();
    QJsonObject exported;
    CHECK(inspectVideo(ffprobe, exportFile, false, exported));
    exported.insert("wallSeconds", timer.nsecsElapsed() / 1e9);
    QJsonObject decoded;
    const bool synchronized = checkDecoded(ffmpeg, ffprobe, exportFile, exported.value("videoStartSeconds").toDouble(), decoded);
    exported.insert("decodedSync", decoded);
    exported.insert("decodedSyncPassed", synchronized);
    report.insert("export", exported);
    report.insert("exportMemory", processMemory());
    QJsonObject epoch;
    const bool seekEpoch = checkSeekEpoch(editor, *store, exact, settle, mode, epoch);
    report.insert("seekEpoch", epoch);
    bool invalidated = true;
    if (mode == PlaybackMode::Rendered) {
        QJsonObject invalidation;
        invalidated = checkRenderInvalidation(editor, *store, exact, settle, overlayTrack, invalidation);
        report.insert("cacheInvalidation", invalidation);
    }
    return played && restored && synchronized && seekEpoch && invalidated;
}
} // namespace

int main(int argc, char **argv)
{
    qputenv("SDL_AUDIODRIVER", "dummy");
    QGuiApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("ffmpeg"), QStringLiteral("Absolute FFmpeg executable path."));
    parser.addPositionalArgument(QStringLiteral("ffprobe"), QStringLiteral("Absolute FFprobe executable path."));
    parser.addPositionalArgument(QStringLiteral("output"), QStringLiteral("Absolute empty output directory."));
    const QCommandLineOption original(QStringLiteral("original-playback"), QStringLiteral("Use original media during playback."));
    const QCommandLineOption rendered(QStringLiteral("rendered-playback"), QStringLiteral("Prepare and use composed playback preview."));
    const QCommandLineOption reuse(QStringLiteral("fixtures"), QStringLiteral("Copy both sources from a previous diagnostic."),
                                   QStringLiteral("absolute-directory"));
    parser.addOption(original);
    parser.addOption(rendered);
    parser.addOption(reuse);
    parser.process(app);
    const QStringList args = parser.positionalArguments();
    const QString fixtures = parser.value(reuse);
    if (args.size() != 3 || !QDir::isAbsolutePath(args[0]) || !QFileInfo(args[0]).isFile() ||
        !QDir::isAbsolutePath(args[1]) || !QFileInfo(args[1]).isFile() || !QDir::isAbsolutePath(args[2]) ||
        (parser.isSet(original) && parser.isSet(rendered)) ||
        (parser.isSet(reuse) && (!QDir::isAbsolutePath(fixtures) || !QFileInfo(fixtures).isDir()))) {
        qCritical().noquote() << parser.helpText();
        return EXIT_FAILURE;
    }
    const QDir output(args[2]);
    if ((!output.exists() && !QDir().mkpath(output.absolutePath())) ||
        !output.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty()) {
        qCritical().noquote() << "Choose a new or empty output directory:" << args[2];
        return EXIT_FAILURE;
    }
    const PlaybackMode mode = parser.isSet(original) ? PlaybackMode::Original
        : parser.isSet(rendered) ? PlaybackMode::Rendered : PlaybackMode::Proxies;
    QJsonObject report{{"audioDriver", QStringLiteral("dummy")},
                      {"playbackMode", modeName(mode)}};
    const bool success = verify(args[0], args[1], output, fixtures, mode, report);
    report.insert("passed", success);
    const QJsonDocument json(report);
    if (!writeJson(output.filePath(QStringLiteral("metrics.json")), json))
        return EXIT_FAILURE;
    qInfo().noquote() << json.toJson();
    return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
