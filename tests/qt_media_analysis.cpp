#include "media_analyzer.hpp"
#include "qt_analysis_fixture.hpp"
#include "qt_mcp_client.hpp"

extern "C" {
#include "analysis_audio.h"
}

#include <QGuiApplication>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>
#include <QtConcurrentRun>
#include <limits>

namespace {
using namespace Qt::StringLiterals;
using namespace McpTest;
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return false; } } while (0)

AnalysisSource source(const QString &path)
{
    Asset asset(er_media_probe(path.toUtf8().constData(), nullptr));
    return asset ? AnalysisSource{path, asset->kind, asset->duration} : AnalysisSource{};
}

bool moments()
{
    MediaAnalysis a;
    a.clip = ClipAnalysis{40.13, {}, {}};
    for (int i = 0; i < 60; ++i) a.clip->samples.append({i * 0.67, (i % 9) / 10.0,
        double(i * i % 81), (i % 7) / 11.0, (i % 5) / 6.0, i % 4 == 0 ? 1 : 0});
    // Independent literal Swift window loop, including ties and fractional tails.
    for (double length : {0.01, 0.25, 0.77, 2.0, 7.13, 40.0, 100.0}) {
        const double len = std::min(a.clip->duration, length);
        struct W { double at, score; int faces; };
        QList<W> windows, picked;
        const auto scores = analysisScores(a.clip->samples);
        for (double at = 0; at + len <= a.clip->duration + 1e-6; at += 0.25) {
            double total = 0, worst = 1e9;
            int n = 0, faces = 0;
            for (qsizetype i = 0; i < scores.size(); ++i) {
                const auto &s = a.clip->samples[i];
                if (s.time < at || s.time > at + len) continue;
                total += scores[i]; worst = std::min(worst, scores[i]); faces = std::max(faces, s.faces); ++n;
            }
            if (n) windows.append({at, 0.75 * total / n + 0.25 * worst, faces});
        }
        std::stable_sort(windows.begin(), windows.end(), [](const auto &x, const auto &y) { return x.score > y.score; });
        for (const auto &w : windows) {
            if (picked.size() == 5) break;
            if (std::all_of(picked.begin(), picked.end(), [&](const auto &p) { return w.at + len <= p.at || w.at >= p.at + len; }))
                picked.append(w);
        }
        const auto actual = mediaAnalysisJson(a, length).value(u"best_moments"_s).toArray();
        CHECK(actual.size() == picked.size());
        for (qsizetype i = 0; i < actual.size(); ++i) {
            const auto w = actual[i].toObject();
            CHECK(std::abs(w.value(u"start"_s).toDouble() - picked[i].at) < 0.0011);
            CHECK(std::abs(w.value(u"end"_s).toDouble() - picked[i].at - len) < 0.0011);
            CHECK(std::abs(w.value(u"score"_s).toDouble() - picked[i].score) < 0.0011);
            CHECK(w.value(u"faces"_s).toInt() == picked[i].faces);
        }
    }
    a.clip->duration = 1e9;
    CHECK(!mediaAnalysisJson(a, 1e8).value(u"best_moments"_s).toArray().isEmpty());
    CHECK(mediaAnalysisJson(a, std::numeric_limits<double>::quiet_NaN()).isEmpty());
    return true;
}

bool audio(const QString &folder, const QString &ffmpeg)
{
    const std::unique_ptr<GCancellable, decltype(&g_object_unref)> cancel(g_cancellable_new(), g_object_unref);
    for (double bpm : {90.0, 120.0, 132.0, 170.0}) {
        const QString file = QDir(folder).filePath(QString::number(bpm) + u" 拍.wav"_s);
        CHECK(AnalysisFixture::song(file, bpm));
        const auto a = analyzeMedia(source(file), {}, cancel.get());
        qInfo() << "PCM tempo" << bpm << (a.music ? a.music->bpm : 0) << a.error;
        CHECK(a.error.isEmpty() && a.music && !a.clip);
        CHECK(std::abs(a.music->bpm - bpm) < 1.5);
        CHECK(std::abs(a.music->duration - 16) < 0.02);
        CHECK(a.music->beats.size() > 15 && a.music->beats.size() == a.music->energy.size());
        double maxPhaseError = 0;
        for (double beat : a.music->beats)
            maxPhaseError = std::max(maxPhaseError, std::abs(std::remainder(beat - 0.3, 60 / bpm)));
        qInfo() << "beat phase error" << maxPhaseError << "grid" << a.music->beats;
        CHECK(maxPhaseError < 0.065);
        const auto json = mediaAnalysisJson(a, 2);
        CHECK(std::abs(json.value(u"beat_length"_s).toDouble() - 60 / bpm) < 0.01);
        CHECK(json.value(u"bar_starts"_s).toArray().size() >= 4);
        const auto bars = json.value(u"bar_starts"_s).toArray();
        for (qsizetype i = 1; i < bars.size(); ++i)
            CHECK(std::abs(bars[i].toDouble() - bars[i - 1].toDouble() - 240 / bpm) < 0.07);
    }
    const auto delayed = QDir(folder).filePath(u"延时.wav"_s), encoded = QDir(folder).filePath(u"延时.m4a"_s);
    CHECK(AnalysisFixture::song(delayed, 120, 16, 48000, 2, 1.3));
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-y"_s, u"-i"_s, delayed, u"-c:a"_s, u"aac"_s, encoded}));
    const auto a = analyzeMedia(source(encoded), {}, cancel.get());
    CHECK(a.music && a.error.isEmpty() && std::abs(a.music->bpm - 120) < 1);
    // Beat grids extend through leading silence; onsets must stay on the source clock.
    CHECK(std::abs(std::remainder(a.music->beats[4] - 1.3, 0.5)) < 0.065);

    const auto silent = QDir(folder).filePath(u"静音.wav"_s), shortFile = QDir(folder).filePath(u"短音.wav"_s);
    CHECK(AnalysisFixture::song(silent, 0) && AnalysisFixture::song(shortFile, 120, 4));
    CHECK(!analyzeMedia(source(silent), {}, cancel.get()).error.isEmpty());
    CHECK(!analyzeMedia(source(shortFile), {}, cancel.get()).error.isEmpty());
    GError *error = nullptr;
    const auto stop = [](const float *, int, gpointer user, GError **) -> gboolean {
        g_cancellable_cancel(static_cast<GCancellable *>(user)); return TRUE;
    };
    CHECK(!er_analysis_audio_read(delayed.toUtf8().constData(), stop, cancel.get(), cancel.get(), &error));
    CHECK(error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));
    g_clear_error(&error);
    CHECK(!analyzeMedia(source(encoded), folder + u"/cancelled-cache"_s, cancel.get()).music);
    CHECK(!QFileInfo::exists(folder + u"/cancelled-cache"_s));
    return true;
}

bool visual(const QString &folder, const QString &ffmpeg, const QString &face)
{
    const auto cache = folder + u"/cache"_s, picture = folder + u"/灰色.bmp"_s, video = folder + u"/真实 视频.mp4"_s;
    QImage image(320, 180, QImage::Format_RGB32);
    image.fill(QColor(96, 96, 96));
    CHECK(image.save(picture));
    const auto s = source(picture);
    const auto first = analyzeMedia(s, cache, nullptr);
    CHECK(first.clip && !first.music && !first.cached && first.error.isEmpty());
    CHECK(first.clip->samples.size() == 1 && first.clip->samples[0].faces == 0);
    CHECK(std::abs(first.clip->samples[0].luma - 96.0 / 255) < 0.005);
    CHECK(first.clip->samples[0].sharpness == 0 && first.clip->samples[0].color == 0);
    const auto again = analyzeMedia(s, cache, nullptr);
    CHECK(again.cached && mediaAnalysisJson(first, 2) == mediaAnalysisJson(again, 2));
    CHECK(mediaAnalysisJson(first, 1) != mediaAnalysisJson(again, 2));
    // Pruning owns only the exact SHA-256 record names; keep unrelated files.
    for (int i = 0; i < 520; ++i) {
        QFile old(QDir(cache).filePath(QString::number(i, 16).rightJustified(64, u'0') + u".analysis.json"_s));
        CHECK(old.open(QIODevice::WriteOnly) && old.write("{}") == 2);
    }
    QFile unrelated(QDir(cache).filePath(u"my.analysis.json"_s));
    CHECK(unrelated.open(QIODevice::WriteOnly) && unrelated.write("keep") == 4);
    unrelated.close();
    const auto path = QDir(cache).filePath(QString::fromLatin1(first.sourceKey) + u".analysis.json"_s);
    QFile broken(path);
    CHECK(broken.open(QIODevice::WriteOnly | QIODevice::Truncate) && broken.write("{bad") == 4);
    broken.close();
    const auto repaired = analyzeMedia(s, cache, nullptr);
    CHECK(repaired.clip && !repaired.cached && analyzeMedia(s, cache, nullptr).cached);
    CHECK(QDir(cache).entryList({u"*.analysis.json"_s}, QDir::Files).size() == 513);
    CHECK(QFileInfo::exists(unrelated.fileName()));
    const auto before = QFileInfo(picture).lastModified();
    const auto beforeSize = QFileInfo(picture).size();
    image.fill(Qt::black);
    CHECK(image.save(picture));
    QFile sameTime(picture);
    CHECK(sameTime.open(QIODevice::ReadWrite) && sameTime.setFileTime(before, QFileDevice::FileModificationTime));
    sameTime.close();
    CHECK(QFileInfo(picture).size() == beforeSize && QFileInfo(picture).lastModified() == before);
    CHECK(mediaAnalysisKey(s) != first.sourceKey);
    const auto changed = analyzeMedia(s, cache, nullptr);
    CHECK(!changed.cached && changed.clip && changed.clip->samples[0].luma == 0);

    const auto portrait = analyzeMedia(source(face), cache, nullptr);
    CHECK(portrait.clip && portrait.error.isEmpty() && portrait.clip->samples[0].faces >= 1);
    CHECK(mediaAnalysisJson(portrait, 2).value(u"has_faces"_s).toBool());
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-y"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
        u"testsrc2=size=192x108:rate=24:duration=16"_s, u"-c:v"_s, u"mpeg4"_s, video}));
    const auto frames = analyzeMedia(source(video), cache, nullptr);
    CHECK(frames.clip && frames.error.isEmpty() && frames.clip->samples.size() == 60);
    CHECK(std::any_of(frames.clip->samples.begin(), frames.clip->samples.end(), [](const auto &s) { return s.motion > 0.01; }));
    CHECK(std::any_of(frames.clip->samples.begin(), frames.clip->samples.end(), [](const auto &s) { return s.sharpness > 10 && s.color > 0.1; }));
    CHECK(!mediaAnalysisJson(frames, 2).value(u"best_moments"_s).toArray().isEmpty());
    CHECK(!analyzeMedia({folder + u"/missing"_s, ER_MEDIA_VIDEO, 5}, cache, nullptr).error.isEmpty());
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 3) return 2;
    QTemporaryDir directory;
    return directory.isValid() && moments() && audio(directory.path(), args[1]) &&
        visual(directory.path(), args[1], args[2]) ? 0 : 1;
}
