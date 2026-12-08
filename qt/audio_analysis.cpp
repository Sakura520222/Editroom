#include "audio_analysis.hpp"
#include "editor.hpp"

extern "C" {
#include "audio_waveform.h"
#include "clip_time.h"
}

#include <QThreadPool>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr double meterFloor = -60;
constexpr int waveRate = ER_AUDIO_WAVEFORM_RATE;

class WaveformPool final : public QThreadPool
{
public:
    WaveformPool()
    {
        setMaxThreadCount(2);
        setThreadPriority(QThread::LowPriority);
    }
};

QString sourcePath(const ErProject *project, const ErClip *clip)
{
    const ErAsset *asset = er_project_asset(project, clip->asset_id);
    if (asset && asset->path && (asset->has_audio || asset->kind == ER_MEDIA_AUDIO))
        return QString::fromUtf8(asset->path);
    return {};
}

double linearGain(double db)
{
    return db <= -59.5 ? 0 : std::pow(10.0, db / 20.0);
}

double dbLevel(double power)
{
    return power > 0 ? std::max(meterFloor, 10.0 * std::log10(power)) : meterFloor;
}

const ErWaveformBucket &bucket(const GArray *wave, const ErClip *clip, qsizetype index)
{
    const auto actual = clip->reversed ? wave->len - 1 - index : index;
    return g_array_index(wave, ErWaveformBucket, actual);
}

} // namespace

QtAudioAnalysis::QtAudioAnalysis()
{
    connect(&job_, &QFutureWatcher<std::shared_ptr<GArray>>::finished, this, &QtAudioAnalysis::finished);
    clock_.start();
}

QtAudioAnalysis::~QtAudioAnalysis()
{
    if (cancel_)
        g_cancellable_cancel(cancel_.get());
    job_.waitForFinished();
}

void QtAudioAnalysis::setSources(const ErProject *project, bool active)
{
    QSet<QString> paths;
    if (active) {
        for (guint i = 0; i < project->clips->len; ++i) {
            const auto *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
            const auto *track = er_project_track(project, clip->track_id);
            if (track && track->kind == ER_AUDIO) {
                const QString path = sourcePath(project, clip);
                if (!path.isEmpty())
                    paths.insert(path);
            }
        }
    }
    paths_ = std::move(paths);
    if (cancel_ && !paths_.contains(readingPath_))
        g_cancellable_cancel(cancel_.get());
    if (waves_.removeIf([this](auto entry) { return !paths_.contains(entry.key()); }))
        Q_EMIT waveformsChanged();
    startNext();
}

void QtAudioAnalysis::invalidate(const QStringList &paths)
{
    bool changed = false;
    for (const auto &path : paths) {
        if (cancel_ && path == readingPath_)
            g_cancellable_cancel(cancel_.get());
        changed |= waves_.remove(path) != 0;
    }
    if (changed)
        Q_EMIT waveformsChanged();
    startNext();
}

void QtAudioAnalysis::startNext()
{
    if (cancel_)
        return;
    const auto next = std::find_if(paths_.cbegin(), paths_.cend(),
        [this](const QString &path) { return !waves_.contains(path); });
    if (next == paths_.cend())
        return;
    readingPath_ = *next;
    cancel_ = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    static WaveformPool pool;
    job_.setFuture(QtConcurrent::run(static_cast<QThreadPool *>(&pool),
        [path = readingPath_, cancel = cancel_] {
            GArray *wave = er_audio_waveform_read(path.toUtf8().constData(), cancel.get(), nullptr);
            return wave ? std::shared_ptr<GArray>(wave, g_array_unref) : std::shared_ptr<GArray>{};
        }));
}

void QtAudioAnalysis::finished()
{
    if (!cancel_)
        return;
    const bool current = paths_.contains(readingPath_) && !g_cancellable_is_cancelled(cancel_.get());
    auto wave = current ? job_.result() : std::shared_ptr<GArray>{};
    cancel_.reset();
    job_.setFuture({});
    if (current) {
        waves_.insert(readingPath_, wave);
        if (wave && wave->len)
            Q_EMIT waveformsChanged();
    }
    startNext();
}

QVariantList QtAudioAnalysis::waveform(const ErProject *project, const QString &id, double from, double to,
                                      int columns) const
{
    const auto *clip = er_project_clip(project, id.toUtf8().constData());
    const auto *track = clip ? er_project_track(project, clip->track_id) : nullptr;
    if (!track || track->kind != ER_AUDIO || !std::isfinite(from) || !std::isfinite(to) || columns < 2)
        return {};
    const auto wave = waves_.value(sourcePath(project, clip));
    if (!wave || !wave->len)
        return {};
    from = std::clamp(from, 0.0, clip->duration);
    to = std::clamp(to, 0.0, clip->duration);
    if (to <= from)
        return {};
    columns = std::min(columns, 2048);
    const double step = (to - from) / columns;

    // Sample the exact retime curve at four-column intervals, as the Swift
    // renderer does, then interpolate before collecting source RMS buckets.
    const int stride = clip->has_ramp ? 4 : columns + 4;
    std::vector<double> source;
    for (int i = 0; i < columns + 4 + stride; i += stride)
        source.push_back(er_clip_source_time(clip, clip->start + from + (i - 2) * step) * waveRate);
    const auto atColumn = [&](int i) {
        const int cell = i / stride;
        const int offset = i % stride;
        return offset ? std::lerp(source[cell], source[cell + 1], double(offset) / stride) : source[cell];
    };
    std::vector<double> raw(size_t(columns + 4));
    for (int i = 0; i < columns + 4; ++i) {
        const double a = atColumn(i), b = atColumn(i + 1);
        if (a >= wave->len || b < 0)
            continue;
        const qsizetype first = qsizetype(std::clamp(a, 0.0, double(wave->len - 1)));
        const qsizetype last = qsizetype(std::clamp(std::max(a, std::trunc(b) - 1), double(first),
                                                  double(wave->len - 1)));
        const qsizetype stepBucket = std::max<qsizetype>(1, (last - first) / 32);
        double squares = 0;
        int count = 0;
        for (qsizetype j = first; j <= last; j += stepBucket) {
            const double rms = bucket(wave.get(), clip, j).rms;
            squares += rms * rms;
            ++count;
        }
        raw[size_t(i)] = std::sqrt(squares / count);
    }
    const double gain = linearGain(clip->gain_db);
    QVariantList heights;
    heights.reserve(columns);
    for (int i = 0; i < columns; ++i) {
        double sum = 0;
        for (int j = 0; j < 5; ++j)
            sum += raw[size_t(i + j)];
        heights.append(0.92 * std::min(1.0, sum * gain * 2 / 5));
    }
    return heights;
}

bool QtAudioAnalysis::Reading::measure(double db, qint64 now)
{
    const double nextLevel = std::max(db, std::max(meterFloor, level - 4));
    double nextPeak = peak;
    if (db >= peak) {
        nextPeak = db;
        holdUntil = now + 500;
    } else if (now > holdUntil) {
        nextPeak = std::max(meterFloor, peak - 2);
    }
    const bool nextClipped = db >= -0.1;
    const bool changed = nextLevel != level || nextPeak != peak || nextClipped != clipped;
    level = nextLevel;
    peak = nextPeak;
    clipped = nextClipped;
    return changed;
}

QVariantMap QtAudioAnalysis::Reading::values() const
{
    return {{QStringLiteral("level"), level}, {QStringLiteral("peak"), peak},
            {QStringLiteral("clipped"), clipped}};
}

QVariantMap QtAudioAnalysis::meters() const
{
    QVariantMap tracks;
    for (auto it = tracks_.cbegin(); it != tracks_.cend(); ++it)
        tracks.insert(it.key(), it->values());
    return {{QStringLiteral("tracks"), tracks}, {QStringLiteral("left"), left_.values()},
            {QStringLiteral("right"), right_.values()}};
}

void QtAudioAnalysis::measure(const ErProject *project, double time)
{
    struct Peaks { double combined = 0, left = 0, right = 0; };
    QHash<QString, double> gains;
    QHash<QString, Peaks> peaks;
    QSet<QString> ids;
    for (guint i = 0; i < project->audio_tracks->len; ++i) {
        const auto *track = static_cast<const ErTrack *>(project->audio_tracks->pdata[i]);
        const auto id = QString::fromUtf8(track->id);
        ids.insert(id);
        if (er_project_track_audible(project, track))
            gains.insert(id, linearGain(track->gain_db));
    }
    for (guint i = 0; i < project->clips->len; ++i) {
        const auto *clip = static_cast<const ErClip *>(project->clips->pdata[i]);
        if (time < clip->start || time >= clip->start + clip->duration)
            continue;
        const QString id = QString::fromUtf8(clip->track_id);
        const auto gain = gains.constFind(id);
        if (gain == gains.cend())
            continue;
        const auto wave = waves_.value(sourcePath(project, clip));
        if (!wave || !wave->len)
            continue;
        const double source = er_clip_source_time(clip, time);
        if (source < 0)
            continue;
        const double lookback = 0.03 * er_clip_speed_at_source(clip, source);
        const double low = std::max(0.0, (source - lookback) * waveRate);
        const double high = std::min(source * waveRate, double(wave->len - 1));
        if (std::trunc(low) > std::trunc(high))
            continue;
        const double volume = *gain * linearGain(clip->gain_db) * er_clip_fade_gain(clip, time);
        auto &peak = peaks[id];
        for (auto i = qsizetype(low); i <= qsizetype(high); ++i) {
            const auto &value = bucket(wave.get(), clip, i);
            peak.combined = std::max(peak.combined, value.peak * volume);
            peak.left = std::max(peak.left, value.left * volume);
            peak.right = std::max(peak.right, value.right * volume);
        }
    }
    activeMeters_ = true;
    bool changed = tracks_.removeIf([&](auto entry) { return !ids.contains(entry.key()); }) != 0;
    const auto now = clock_.elapsed();
    double powerLeft = 0, powerRight = 0;
    for (const auto &id : ids) {
        const auto peak = peaks.value(id);
        changed |= tracks_[id].measure(dbLevel(peak.combined * peak.combined), now);
        powerLeft += peak.left * peak.left;
        powerRight += peak.right * peak.right;
    }
    changed |= left_.measure(dbLevel(powerLeft), now);
    changed |= right_.measure(dbLevel(powerRight), now);
    if (changed)
        Q_EMIT metersChanged();
}

void QtAudioAnalysis::silence()
{
    if (!activeMeters_)
        return;
    activeMeters_ = false;
    tracks_.clear();
    left_ = {};
    right_ = {};
    Q_EMIT metersChanged();
}

QVariantList EditorController::clipWaveform(const QString &id, double from, double to, int columns) const
{
    return m_audioAnalysis->waveform(m_project.get(), id, from, to, columns);
}

QVariantMap EditorController::audioMeters() const
{
    return m_audioAnalysis->meters();
}

void EditorController::updateAudioMeters()
{
    if (m_foreground && m_playing) {
        m_audioAnalysis->measure(m_project.get(), m_time);
    } else if (m_foreground && !m_auditionMeterUntil.hasExpired()) {
        m_audioAnalysis->measure(m_project.get(), m_auditionMeterTime);
    } else {
        resetAudioMeters();
    }
}

void EditorController::resetAudioMeters()
{
    m_audioMeterTimer.stop();
    m_auditionMeterUntil = {};
    m_audioAnalysis->silence();
}
