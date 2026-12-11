#include "audio_scrub.hpp"
#include "editor.hpp"
#include "media_watch.hpp"
#include "preview.hpp"
#include "source_preview.hpp"

extern "C" {
#include "scrub_audio.h"
}

#include <SDL.h>
#include <QMutexLocker>
#include <QThreadPool>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr int snippetFrames = ER_SCRUB_AUDIO_RATE * 80 / 1000;
constexpr int fadeInFrames = 96;
constexpr int fadeOutFrames = 160;
constexpr int bytesPerFrame = ER_SCRUB_AUDIO_CHANNELS * ER_SCRUB_AUDIO_SAMPLE_BYTES;

class ScrubAudioPool final : public QThreadPool
{
public:
    ScrubAudioPool()
    {
        setMaxThreadCount(1);
        setThreadPriority(QThread::LowPriority);
    }
};

} // namespace

QByteArray audioScrubSnippet(GBytes *pcm, double seconds)
{
    const double position = seconds * ER_SCRUB_AUDIO_RATE;
    const gsize frames = g_bytes_get_size(pcm) / bytesPerFrame;
    if (!std::isfinite(position) || position < 0 || position >= double(frames))
        return {};
    const auto start = gsize(position);
    const auto *input = static_cast<const char *>(g_bytes_get_data(pcm, nullptr)) + start * bytesPerFrame;
    const int count = int(std::min<gsize>(snippetFrames, frames - start));
    QByteArray result(snippetFrames * bytesPerFrame, '\0');
    auto *output = result.data();
    // Also fade at the end of the available PCM if a scrub is close to EOF.
    for (int frame = 0; frame < count; ++frame) {
        const double in = std::min(1.0, double(frame) / fadeInFrames);
        const double out = std::min(1.0, double(count - frame) / fadeOutFrames);
        for (int channel = 0; channel < ER_SCRUB_AUDIO_CHANNELS; ++channel) {
            const int at = frame * bytesPerFrame + channel * ER_SCRUB_AUDIO_SAMPLE_BYTES;
            const auto sample = qFromLittleEndian<qint16>(input + at);
            qToLittleEndian(qint16(std::lround(sample * in * out)), output + at);
        }
    }
    return result;
}

AudioScrubOutput::~AudioScrubOutput()
{
    close();
}

QString AudioScrubOutput::open(const QObject *owner)
{
    if (!device_) {
        if (SDL_WasInit(SDL_INIT_AUDIO))
            return QObject::tr("The audio device is still in use.");
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
            return externalFailure(QString::fromUtf8(SDL_GetError()), QObject::tr("Could not initialize the audio device."));
        SDL_AudioSpec wanted{};
        wanted.freq = ER_SCRUB_AUDIO_RATE;
        wanted.format = AUDIO_S16LSB;
        wanted.channels = ER_SCRUB_AUDIO_CHANNELS;
        wanted.samples = 256;
        device_ = SDL_OpenAudioDevice(nullptr, 0, &wanted, nullptr, 0);
        if (!device_) {
            const QString error = externalFailure(QString::fromUtf8(SDL_GetError()),
                QObject::tr("Could not open the audio device."));
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            return error;
        }
        SDL_PauseAudioDevice(device_, 0);
    } else if (owner_ != owner) {
        SDL_ClearQueuedAudio(device_);
    }
    owner_ = owner;
    return {};
}

void AudioScrubOutput::close()
{
    if (device_) {
        SDL_CloseAudioDevice(std::exchange(device_, 0));
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    owner_ = nullptr;
}

QString AudioScrubOutput::warm(const QObject *owner)
{
    const QMutexLocker lock(&mutex_);
    return transports_ ? QString{} : open(owner);
}

bool AudioScrubOutput::play(const QObject *owner, const QByteArray &snippet)
{
    const QMutexLocker lock(&mutex_);
    if (snippet.isEmpty()) {
        if (owner_ == owner && device_)
            SDL_ClearQueuedAudio(device_);
        return true;
    }
    if (transports_ || !open(owner).isEmpty() || !device_)
        return false;
    SDL_ClearQueuedAudio(device_);
    return SDL_QueueAudio(device_, snippet.constData(), Uint32(snippet.size())) == 0;
}

void AudioScrubOutput::stop(const QObject *owner, bool releaseDevice)
{
    const QMutexLocker lock(&mutex_);
    if (owner_ != owner)
        return;
    if (releaseDevice)
        close();
    else if (device_)
        SDL_ClearQueuedAudio(device_);
}

void AudioScrubOutput::beginTransport()
{
    const QMutexLocker lock(&mutex_);
    close();
    ++transports_;
}

void AudioScrubOutput::endTransport()
{
    bool released;
    {
        const QMutexLocker lock(&mutex_);
        Q_ASSERT(transports_ > 0);
        released = --transports_ == 0;
    }
    if (released)
        Q_EMIT transportReleased();
}

PreviewAudioTransport::PreviewAudioTransport(AudioScrubOutput &output) : output_(output)
{
    output_.beginTransport();
}

PreviewAudioTransport::~PreviewAudioTransport()
{
    output_.endTransport();
}

bool EditorController::audioScrubbing() const { return m_audioScrubbing; }
bool EditorController::skimming() const { return m_skimming; }
double EditorController::skimTime() const { return m_skimTime; }

void EditorController::setAudioScrubbing(bool enabled)
{
    setScrubPreferences(enabled, m_skimming);
}

void EditorController::setSkimming(bool enabled)
{
    setScrubPreferences(m_audioScrubbing, enabled);
}

void EditorController::setScrubPreferences(bool audio, bool skim)
{
    if (m_audioScrubbing == audio && m_skimming == skim)
        return;
    m_audioScrubbing = audio;
    m_skimming = skim;
    if (!skim)
        finishSkim();
    if (audio)
        prepareScrubAudio();
    else
        invalidateScrubAudio();
    Q_EMIT scrubPreferencesChanged();
}

void EditorController::prepareScrubAudio()
{
    if (!m_foreground || m_previewReserved || !m_audioScrubbing || m_playing || m_importing ||
        (m_sourcePreview && m_sourcePreview->active()) || m_scrubAudioCancel ||
        m_scrubAudio.pcm || m_scrubAudio.failed || duration() <= 0 ||
        !m_mediaWatch->pendingChanges().isEmpty())
        return;

    auto snapshot = ProjectSnapshot(er_project_copy(m_project.get()), ProjectDeleter{});
    m_scrubAudioCancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    static ScrubAudioPool pool;
    m_scrubAudioJob.setFuture(QtConcurrent::run(static_cast<QThreadPool *>(&pool),
        [snapshot = std::move(snapshot), cancel = m_scrubAudioCancel] {
            GError *failure = nullptr;
            GBytes *pcm = er_scrub_audio_render(snapshot.get(), cancel.get(), &failure);
            const CoreError error(failure);
            return ScrubAudioResult{pcm ? std::shared_ptr<GBytes>(pcm, g_bytes_unref) : nullptr,
                                    error ? coreFailure(error.get(), QObject::tr("Could not prepare audio scrubbing.")) : QString{}, !pcm};
        }));
}

void EditorController::finishScrubAudio()
{
    if (!m_scrubAudioCancel)
        return;
    const bool cancelled = g_cancellable_is_cancelled(m_scrubAudioCancel.get());
    if (!cancelled)
        m_scrubAudio = m_scrubAudioJob.result();
    m_scrubAudioCancel.reset();
    m_scrubAudioJob.setFuture({});
    if (cancelled) {
        prepareScrubAudio();
    } else if (!m_scrubAudio.error.isEmpty()) {
        setStatus(m_scrubAudio.error);
    } else if (m_scrubAudio.pcm && g_bytes_get_size(m_scrubAudio.pcm.get()) > 0) {
        const QString error = m_previewThread->audioOutput().warm(this);
        if (!error.isEmpty())
            setStatus(tr("Could not open audio scrubbing: %1").arg(error));
    }
}

void EditorController::invalidateScrubAudio()
{
    if (m_scrubAudioCancel)
        g_cancellable_cancel(m_scrubAudioCancel.get());
    m_scrubAudio = {};
    silenceScrubAudio(true);
}

void EditorController::silenceScrubAudio(bool releaseDevice)
{
    m_pendingAudition.clear();
    m_previewThread->audioOutput().stop(this, releaseDevice);
    if (!m_playing)
        resetAudioMeters();
}

void EditorController::audition(double seconds)
{
    if (m_audioScrubbing && m_foreground && !m_previewReserved && !m_playing && m_scrubAudio.pcm) {
        m_pendingAuditionTime = seconds;
        m_pendingAudition = audioScrubSnippet(m_scrubAudio.pcm.get(), seconds);
        m_auditionDeadline.setRemainingTime(120, Qt::PreciseTimer);
        if (m_pendingAudition.isEmpty())
            silenceScrubAudio();
        else
            playPendingAudition();
    }
}

void EditorController::playPendingAudition()
{
    if (!m_foreground || m_previewReserved || !m_audioScrubbing || m_playing ||
        (!m_scrubbing && m_skimTime < 0) || m_auditionDeadline.hasExpired()) {
        m_pendingAudition.clear();
        return;
    }
    if (!m_pendingAudition.isEmpty() && m_previewThread->audioOutput().play(this, m_pendingAudition)) {
        m_pendingAudition.clear();
        m_auditionMeterTime = m_pendingAuditionTime;
        m_auditionMeterUntil.setRemainingTime(130, Qt::PreciseTimer);
        if (!m_audioMeterTimer.isActive()) {
            updateAudioMeters();
            m_audioMeterTimer.start();
        }
    }
}
