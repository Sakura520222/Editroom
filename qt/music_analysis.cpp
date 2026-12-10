#include "media_analyzer.hpp"

extern "C" {
#include "analysis_audio.h"
}

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <numeric>
#include <vector>

namespace {
constexpr int rate = 22050, size = 1024, hop = 512;
constexpr double cadence = double(rate) / hop;

void fft(std::array<std::complex<double>, size> &data)
{
    for (unsigned i = 1, j = 0; i < size; ++i) {
        unsigned bit = size / 2;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    for (int length = 2; length <= size; length *= 2) {
        const auto step = std::polar(1.0, -2 * std::numbers::pi / length);
        for (int at = 0; at < size; at += length) {
            std::complex<double> phase{1, 0};
            for (int j = 0; j < length / 2; ++j) {
                const auto even = data[at + j], odd = data[at + j + length / 2] * phase;
                data[at + j] = even + odd;
                data[at + j + length / 2] = even - odd;
                phase *= step;
            }
        }
    }
}

struct Envelope {
    std::array<double, size> ring{}, window{};
    std::array<double, size / 2> previous{};
    std::vector<double> flux, bass, rms;
    quint64 samples = 0;
    Envelope()
    {
        for (int i = 0; i < size; ++i)
            window[i] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / size);
    }
    void append(float value)
    {
        ring[samples % size] = std::isfinite(value) ? value : 0;
        ++samples;
        if (samples < size || (samples - size) % hop) return;
        std::array<std::complex<double>, size> spectrum;
        double squares = 0;
        for (int i = 0; i < size; ++i) {
            // At this boundary `samples % size` is the oldest sample in the
            // full ring; walking forward produces the window in source order.
            const double v = ring[(samples + i) % size] * window[i];
            spectrum[i] = v;
            squares += v * v;
        }
        fft(spectrum);
        double onset = 0, low = 0;
        constexpr int lowBins = int(150.0 / (double(rate) / size));
        for (int i = 1; i < size / 2; ++i) {
            const double magnitude = std::log1p(100 * std::abs(spectrum[i]));
            const double change = std::max(0.0, magnitude - previous[i]);
            onset += change;
            if (i < lowBins) low += change;
            previous[i] = magnitude;
        }
        flux.push_back(onset);
        bass.push_back(low);
        rms.push_back(std::sqrt(squares / size));
    }
};

gboolean collect(const float *samples, int count, gpointer data, GError **)
{
    auto &envelope = *static_cast<Envelope *>(data);
    for (int i = 0; i < count; ++i) envelope.append(samples[i]);
    return TRUE;
}

std::vector<double> detrend(const std::vector<double> &values)
{
    std::vector<double> prefix(values.size() + 1), result(values.size());
    std::partial_sum(values.begin(), values.end(), prefix.begin() + 1);
    constexpr int radius = int(cadence * 0.25);
    for (int i = 0; i < int(values.size()); ++i) {
        const int low = std::max(0, i - radius), high = std::min(int(values.size()), i + radius + 1);
        result[i] = std::max(0.0, values[i] - (prefix[high] - prefix[low]) / (high - low));
    }
    return result;
}
} // namespace

std::optional<MusicAnalysis> analyzeMusic(const QString &path, GCancellable *cancel, QString &error)
{
    Envelope envelope;
    GError *failure = nullptr;
    if (!er_analysis_audio_read(path.toUtf8().constData(), collect, &envelope, cancel, &failure)) {
        const CoreError owned(failure);
        error = owned ? QString::fromUtf8(owned->message) : QStringLiteral("Could not read the source sound.");
        return std::nullopt;
    }
    if (envelope.samples <= rate * 6) {
        error = QStringLiteral("Finding a beat needs more than six seconds of sound.");
        return std::nullopt;
    }
    const auto onset = detrend(envelope.flux), bass = detrend(envelope.bass);
    const int frames = int(onset.size());
    double bestTempo = 0, bestScore = 0;
    for (int tick = 700; tick <= 1800; tick += 2) {
        if (g_cancellable_is_cancelled(cancel)) return std::nullopt;
        const double tempo = tick / 10.0, lag = 60 / tempo * cadence;
        const int whole = int(lag), count = frames - whole - 1;
        const double fraction = lag - whole;
        double correlation = 0;
        for (int i = 0; i < count; ++i)
            correlation += onset[i] * (onset[i + whole] * (1 - fraction) + onset[i + whole + 1] * fraction);
        const double octave = std::log2(tempo / 120);
        const double score = correlation / std::max(1, count) * std::exp(-0.5 * octave * octave / (0.9 * 0.9));
        if (score > bestScore) { bestScore = score; bestTempo = tempo; }
    }
    // Silence and sustained tones must not become a made-up fixed BPM.
    if (bestScore <= 1e-8 || bestTempo == 0) {
        error = QStringLiteral("No recurring beat could be measured in the source sound.");
        return std::nullopt;
    }
    const double period = 60 / bestTempo * cadence;
    const double onsetTop = std::max(1e-6, *std::max_element(onset.begin(), onset.end()));
    const double bassTop = std::max(1e-6, *std::max_element(bass.begin(), bass.end()));
    std::vector<double> pulse(frames);
    for (int i = 0; i < frames; ++i) pulse[i] = onset[i] / onsetTop + bass[i] / bassTop;
    double phase = 0, phaseScore = -1;
    // A slightly inaccurate tempo estimate can drift by a whole frame grid over
    // a long song. Establish the phase from the first few bars, then let the
    // tracked beat pass below follow any real timing drift.
    const int phaseFrames = std::min(frames, std::max(1, int(period * 8)));
    for (double p = 0; p < period; p += 0.5) {
        double score = 0;
        for (double at = p; int(at) < phaseFrames; at += period)
            score += pulse[std::clamp(int(at), 0, frames - 1)];
        if (score > phaseScore) { phaseScore = score; phase = p; }
    }
    std::vector<double> beats{phase};
    for (double at = phase;;) {
        const double predicted = at + period;
        if (int(predicted) >= frames - 1) break;
        const int low = std::max(0, int(predicted - period * 0.08));
        const int high = std::min(frames - 1, int(predicted + period * 0.08));
        double top = 0, nearest = predicted;
        for (int i = low; i <= high; ++i)
            if (pulse[i] > top) { top = pulse[i]; nearest = i; }
        at = top > 0 ? predicted + (nearest - predicted) * 0.5 : predicted;
        beats.push_back(at);
    }
    if (beats.size() > 8) {
        const double meanIndex = (beats.size() - 1) / 2.0;
        const double meanTime = std::accumulate(beats.begin(), beats.end(), 0.0) / beats.size();
        double numerator = 0, denominator = 0;
        for (int i = 0; i < int(beats.size()); ++i) {
            numerator += (i - meanIndex) * (beats[i] - meanTime);
            denominator += (i - meanIndex) * (i - meanIndex);
        }
        const double slope = numerator / denominator, intercept = meanTime - slope * meanIndex;
        double residual = 0;
        for (int i = 0; i < int(beats.size()); ++i)
            residual += std::pow(beats[i] - intercept - slope * i, 2);
        if (std::sqrt(residual / beats.size()) / cadence < 0.03) {
            for (int i = 0; i < int(beats.size()); ++i) beats[i] = intercept + slope * i;
            std::erase_if(beats, [](double v) { return v < 0; });
        } else {
            auto smoothed = beats;
            for (int i = 0; i < int(beats.size()); ++i) {
                const int low = std::max(0, i - 1), high = std::min(int(beats.size()) - 1, i + 1);
                smoothed[i] = std::accumulate(beats.begin() + low, beats.begin() + high + 1, 0.0) / (high - low + 1);
            }
            beats = std::move(smoothed);
        }
    }
    if (g_cancellable_is_cancelled(cancel)) return std::nullopt;
    MusicAnalysis result;
    result.duration = double(envelope.samples) / rate;
    result.bpm = 60 / ((beats.back() - beats.front()) / (beats.size() - 1) / cadence);
    double barScore = -1;
    for (int phase = 0; phase < 4; ++phase) {
        double score = 0;
        for (int i = phase; i < int(beats.size()); i += 4) {
            const int k = std::clamp(int(std::round(beats[i])), 0, frames - 1);
            score += bass[k] + 0.25 * onset[k];
        }
        if (score > barScore) { barScore = score; result.barPhase = phase; }
    }
    double topEnergy = 0;
    for (int i = 0; i < int(beats.size()); ++i) {
        const int low = std::clamp(int(beats[i]), 0, frames);
        const int high = std::clamp(int(i + 1 < int(beats.size()) ? beats[i + 1] : beats[i] + period), low, frames);
        const double energy = high > low ? std::accumulate(envelope.rms.begin() + low,
            envelope.rms.begin() + high, 0.0) / (high - low) : 0;
        result.energy.append(energy);
        topEnergy = std::max(topEnergy, energy);
        result.beats.append(beats[i] / cadence + double(size / 2) / rate);
    }
    if (topEnergy > 0) for (double &e : result.energy) e /= topEnergy;
    return result;
}
