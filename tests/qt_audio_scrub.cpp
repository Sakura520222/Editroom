#include "audio_scrub.hpp"
#include "editor.hpp"
#include "editor_sessions.hpp"
#include "preview.hpp"
#include "source_preview.hpp"

extern "C" {
#include "scrub_audio.h"
}

#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <cmath>

namespace {

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

bool waitFor(const auto &ready, int timeout = 6000)
{
    QElapsedTimer clock;
    clock.start();
    while (!ready() && clock.elapsed() < timeout) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return ready();
}

bool makeMedia(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    constexpr int frames = 96000;
    QDataStream wave(&file);
    wave.setByteOrder(QDataStream::LittleEndian);
    wave.writeRawData("RIFF", 4);
    wave << quint32(36 + frames * 4);
    wave.writeRawData("WAVEfmt ", 8);
    wave << quint32(16) << quint16(1) << quint16(2) << quint32(48000) << quint32(192000)
         << quint16(4) << quint16(16);
    wave.writeRawData("data", 4);
    wave << quint32(frames * 4);
    for (int frame = 0; frame < frames; ++frame) {
        if (frame < frames / 2)
            wave << qint16(8000) << qint16(-12000);
        else
            wave << qint16(-6000) << qint16(16000);
    }
    return wave.status() == QDataStream::Ok && file.flush();
}

bool verifySnippet()
{
    constexpr int samples = 3200;
    QByteArray source(samples * 4, '\0');
    for (int frame = 0; frame < samples; ++frame) {
        qToLittleEndian(qint16(frame < 500 ? 16000 : 3200), source.data() + frame * 4);
        qToLittleEndian(qint16(-16000), source.data() + frame * 4 + 2);
    }
    std::shared_ptr<GBytes> pcm(g_bytes_new(source.constData(), source.size()), g_bytes_unref);
    const QByteArray snippet = audioScrubSnippet(pcm.get(), 0);
    const auto sample = [](const QByteArray &bytes, int frame, int channel = 0) {
        return qFromLittleEndian<qint16>(bytes.constData() + 4 * frame + 2 * channel);
    };
    CHECK(snippet.size() == 2560 * 4 && sample(snippet, 0) == 0);
    CHECK(sample(snippet, 48) == 8000 && sample(snippet, 96, 1) == -16000);
    CHECK(sample(snippet, 499) == 16000 && sample(snippet, 500) == 3200);
    CHECK(sample(snippet, 2400) == 3200 && sample(snippet, 2480) == 1600 && sample(snippet, 2559) == 20);
    const QByteArray edge = audioScrubSnippet(pcm.get(), 0.095);
    CHECK(edge.size() == snippet.size() && sample(edge, 120) == 800 && sample(edge, 160) == 0);
    CHECK(audioScrubSnippet(pcm.get(), 0.1).isEmpty());
    return true;
}

bool verifyDeviceOutput()
{
    QTemporaryDir directory;
    CHECK(directory.isValid());
    const auto capture = directory.filePath(QStringLiteral("scrub.s16le"));
    qputenv("SDL_AUDIO_DRIVER", "disk");
    qputenv("SDL_AUDIODRIVER", "disk");
    qputenv("SDL_AUDIO_DISK_OUTPUT_FILE", capture.toUtf8());
    qputenv("SDL_DISKAUDIOFILE", capture.toUtf8());

    const auto source = directory.filePath(QStringLiteral("capture.wav"));
    CHECK(makeMedia(source));
    Asset media(er_media_probe(source.toUtf8().constData(), nullptr));
    Project project(er_project_new());
    const auto *asset = media ? er_project_add_asset(project.get(), media.get(), nullptr) : nullptr;
    CHECK(asset && er_project_place_at_playhead(project.get(), asset->id, nullptr, 0, nullptr));
    const auto room = directory.filePath(QStringLiteral("capture.room"));
    CHECK(er_project_save(project.get(), room.toUtf8().constData(), nullptr));
    const std::shared_ptr<GBytes> pcm(er_scrub_audio_render(project.get(), nullptr, nullptr), g_bytes_unref);
    CHECK(pcm);
    const auto expected = audioScrubSnippet(pcm.get(), 0.5);
    CHECK(expected.size() == 2560 * 4);
    const int left = qFromLittleEndian<qint16>(expected.constData() + 800);
    const int right = qFromLittleEndian<qint16>(expected.constData() + 802);
    CHECK(left > 1000 && right < -1000);

    EditorController editor(std::make_shared<PreviewStore>());
    CHECK(editor.openProject(QUrl::fromLocalFile(room)));
    editor.setAudioScrubbing(true);
    CHECK(waitFor([] { return SDL_WasInit(SDL_INIT_AUDIO); }));
    const char *driver = SDL_GetCurrentAudioDriver();
    CHECK(driver && QByteArray(driver) == "disk");
    editor.scrubTo(0.5);
    // Let the SDL callback drain the 80ms audition and add some idle silence.
    QThread::msleep(300);
    editor.finishScrub();
    editor.setAudioScrubbing(false);
    CHECK(!SDL_WasInit(SDL_INIT_AUDIO));
    QFile file(capture);
    CHECK(file.open(QIODevice::ReadOnly));
    const QByteArray captured = file.readAll();
    const auto sample = [&](qsizetype frame, int channel = 0) {
        return int(qFromLittleEndian<qint16>(captured.constData() + 4 * frame + 2 * channel));
    };
    const qsizetype end = captured.size() / 4;
    qsizetype first = -1, last = -1;
    for (qsizetype frame = 0; frame < end; ++frame) {
        if (std::abs(sample(frame)) > 80 || std::abs(sample(frame, 1)) > 80) {
            if (first < 0)
                first = frame;
            last = frame;
        }
    }
    // SDL may resample to the physical disk device's format.
    const qsizetype length = last - first + 1;
    qInfo() << "Disk capture frames" << end << "audible interval" << first << last;
    CHECK(length >= 2500 && length <= 3950 && end - last >= 64);
    const int rise = sample(first + length / 100);
    const int fall = sample(last - length / 50);
    const int heardLeft = sample(first + length / 2);
    const int heardRight = sample(first + length / 2, 1);
    qInfo() << "Levels left/right actual" << heardLeft << heardRight
            << "expected" << left << right << "ramp values" << rise << fall;
    CHECK(std::abs(heardLeft - left) <= 4 && std::abs(heardRight - right) <= 4);
    CHECK(rise > left / 10 && rise < left / 2 && fall > left / 10 && fall < left / 2);
    qInfo() << "Timeline audition reached the SDL device with matching stereo levels and both ramps.";
    return true;
}

bool verifyTransport()
{
    const auto audioActive = [] { return bool(SDL_WasInit(SDL_INIT_AUDIO)); };
    QTemporaryDir directory;
    CHECK(directory.isValid());
    const QString source = directory.filePath(QStringLiteral("试听 素材.wav"));
    CHECK(makeMedia(source));
    Asset media(er_media_probe(source.toUtf8().constData(), nullptr));
    CHECK(media && media->has_audio);
    Project project(er_project_new());
    const auto *asset = er_project_add_asset(project.get(), media.get(), nullptr);
    CHECK(asset && project->audio_tracks->len >= 2);
    const auto *firstTrack = static_cast<const ErTrack *>(project->audio_tracks->pdata[0]);
    const auto *secondTrack = static_cast<const ErTrack *>(project->audio_tracks->pdata[1]);
    const auto *clip = er_project_place(project.get(), asset->id, firstTrack->id, nullptr, 0, nullptr);
    CHECK(clip);
    const auto clipId = QString::fromUtf8(clip->id);
    const auto firstId = QString::fromUtf8(firstTrack->id);
    const auto secondId = QString::fromUtf8(secondTrack->id);
    CHECK(er_project_place(project.get(), asset->id, secondTrack->id, nullptr, 0, nullptr));
    CHECK(er_project_set_track_gain(project.get(), secondTrack->id, -6, nullptr));
    const QString id = QString::fromUtf8(asset->id);
    const auto room = directory.filePath(QStringLiteral("试听 工程.room"));
    CHECK(er_project_save(project.get(), room.toUtf8().constData(), nullptr));

    {
        EditorSessions sessions(directory.filePath(QStringLiteral("profile")), true);
        sessions.restore();
        CHECK(sessions.openFile(QUrl::fromLocalFile(room)));
        auto *editor = sessions.active();
        const auto meter = [editor](const QString &channel) {
            return editor->audioMeters().value(channel).toMap().value(QStringLiteral("level")).toDouble();
        };
        const auto trackLevel = [editor](const QString &id) {
            const auto reading = editor->audioMeters().value(QStringLiteral("tracks")).toMap().value(id).toMap();
            return reading.value(QStringLiteral("level"), -60).toDouble();
        };
        const auto db = [](double amplitude) { return 20 * std::log10(amplitude / 32768); };
        const auto near = [](double measured, double expected) { return std::abs(measured - expected) < 0.05; };
        CHECK(editor->skimming() && !editor->audioScrubbing() && !audioActive());
        CHECK(waitFor([&] { return !editor->clipWaveform(clipId, 0.2, 0.6, 37).isEmpty(); }));
        const auto firstWave = editor->clipWaveform(clipId, 0.2, 0.6, 37);
        const auto secondWave = editor->clipWaveform(clipId, 1.2, 1.6, 79);
        CHECK(firstWave.size() == 37 && secondWave.size() == 79);
        CHECK(near(firstWave[18].toDouble(), 0.92 * 2 * 12000 / 32768));
        CHECK(near(secondWave[39].toDouble(), 0.92 * 2 * 16000 / 32768));
        CHECK(meter(QStringLiteral("left")) == -60 && meter(QStringLiteral("right")) == -60);
        editor->setAudioScrubbing(true);
        CHECK(waitFor(audioActive));
        editor->skimTo(0.5);
        CHECK(editor->time() == 0 && editor->skimTime() == 0.5);
        const double masterGain = std::sqrt(1 + std::pow(10.0, -6 / 10.0));
        CHECK(waitFor([&] { return near(trackLevel(firstId), db(12000)) &&
            near(trackLevel(secondId), db(12000) - 6) &&
            near(meter(QStringLiteral("left")), db(8000 * masterGain)) &&
            near(meter(QStringLiteral("right")), db(12000 * masterGain)); }));
        CHECK(waitFor([&] { return meter(QStringLiteral("right")) == -60; }, 500));
        editor->finishSkim();
        CHECK(editor->time() == 0 && editor->skimTime() < 0 && audioActive());
        editor->scrubTo(0.3);
        editor->finishScrub();
        CHECK(editor->time() == 0.3 && audioActive());
        editor->skimTo(0.5);
        editor->togglePlayback();
        CHECK(editor->skimTime() < 0 && waitFor([&] { return editor->playing() && editor->time() > 0.5; }));
        CHECK(near(meter(QStringLiteral("right")), db(12000 * masterGain)));
        editor->togglePlayback();
        CHECK(meter(QStringLiteral("right")) == -60);
        CHECK(waitFor([&] { return !audioActive(); }));
        editor->scrubTo(0.4);
        CHECK(waitFor(audioActive));
        editor->finishScrub();

        CHECK(editor->openSourcePreview(id));
        CHECK(!audioActive());
        editor->sourcePreview()->togglePlayback();
        CHECK(waitFor([&] { return editor->sourcePreview()->time() > 0.1; }));
        editor->sourcePreview()->close();
        CHECK(waitFor([&] { return !audioActive(); }));
        editor->scrubTo(0.4);
        CHECK(waitFor(audioActive));
        editor->finishScrub();

        editor->setTrackFlag(secondId, QStringLiteral("muted"), true);
        CHECK(waitFor(audioActive));
        editor->skimTo(0.5);
        CHECK(waitFor([&] { return near(meter(QStringLiteral("right")), db(12000)) &&
            trackLevel(secondId) == -60; }));
        editor->finishSkim();
        editor->seek(0.2);
        CHECK(meter(QStringLiteral("left")) == -60);
        CHECK(editor->setTrackDucking(secondId, firstId, -18));
        const auto duckTarget = [editor, secondId] {
            for (const auto &value : editor->tracks()) {
                const auto track = value.toMap();
                if (track.value(QStringLiteral("id")).toString() == secondId)
                    return track.value(QStringLiteral("duckUnder")).toString();
            }
            return QString{};
        };
        CHECK(duckTarget() == firstId);
        editor->undo();
        CHECK(duckTarget().isEmpty());

        sessions.newTab();
        CHECK(sessions.active() != editor && sessions.active()->audioScrubbing() && !audioActive());
        sessions.active()->setSkimming(false);
        CHECK(!editor->skimming());
        sessions.active()->setAudioScrubbing(false);
        CHECK(!editor->audioScrubbing());
        sessions.selectTab(0);
        CHECK(sessions.active() == editor);
        editor->skimTo(0.7);
        editor->scrubTo(0.5);
        editor->finishScrub();
        CHECK(editor->skimTime() < 0 && !audioActive());
        CHECK(sessions.prepareQuit());
    }
    EditorSessions restored(directory.filePath(QStringLiteral("profile")), true);
    restored.restore();
    CHECK(!restored.active()->skimming() && !restored.active()->audioScrubbing());
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--disk")))
        return verifyDeviceOutput() ? EXIT_SUCCESS : EXIT_FAILURE;
    return verifySnippet() && verifyTransport() ? EXIT_SUCCESS : EXIT_FAILURE;
}
