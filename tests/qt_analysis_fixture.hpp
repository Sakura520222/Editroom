#ifndef EDITROOM_QT_ANALYSIS_FIXTURE_HPP
#define EDITROOM_QT_ANALYSIS_FIXTURE_HPP

#include <QDataStream>
#include <QFile>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace AnalysisFixture {
// A decaying kick plus a high-frequency transient, with accented downbeats.
// This produces real PCM for the decoder/FFT, not a stubbed onset envelope.
inline bool song(const QString &path, double bpm, double duration = 16, int rate = 44100,
                 int channels = 2, double first = 0.3)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const quint32 samples = quint32(std::llround(duration * rate)), bytes = samples * channels * 2;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4); out << quint32(bytes + 36);
    out.writeRawData("WAVEfmt ", 8); out << quint32(16) << quint16(1) << quint16(channels)
        << quint32(rate) << quint32(rate * channels * 2) << quint16(channels * 2) << quint16(16);
    out.writeRawData("data", 4); out << bytes;
    for (quint32 i = 0; i < samples; ++i) {
        const double t = double(i) / rate - first, period = 60 / std::max(1.0, bpm);
        const int beat = t >= 0 ? int(t / period) : -1;
        const double phase = t - beat * period;
        const double level = beat % 4 == 0 ? 0.9 : 0.5;
        const double value = bpm > 0 && beat >= 0 && phase < 0.14 ? level *
            (0.7 * std::sin(2 * std::numbers::pi * 85 * phase) * std::exp(-phase * 40) +
             0.3 * std::sin(2 * std::numbers::pi * 2400 * phase) * std::exp(-phase * 170)) : 0;
        const auto pcm = qint16(std::round(std::clamp(value, -1.0, 1.0) * 30000));
        for (int c = 0; c < channels; ++c) out << pcm;
    }
    return out.status() == QDataStream::Ok;
}
} // namespace AnalysisFixture
#endif
