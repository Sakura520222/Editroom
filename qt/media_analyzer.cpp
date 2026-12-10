#include "media_analyzer.hpp"

extern "C" {
#include "audio_waveform_cache.h"
#include "source_frames.h"
#include <libavformat/avformat.h>
}

#include "facedetectcnn.h"
#undef MIN
#undef MAX

#include <QColorSpace>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <numeric>
#include <stdexcept>

namespace {
using namespace Qt::StringLiterals;
constexpr int version = 1;
constexpr qint64 maxRecordBytes = 4 * 1024 * 1024, maxCacheBytes = 64 * 1024 * 1024;
constexpr int maxCacheFiles = 512;

double rounded(double v) { return std::round(v * 1000) / 1000; }

int faceCount(const QImage &source)
{
    QImage image = source.convertToFormat(QImage::Format_BGR888);
    alignas(int) std::array<unsigned char, FACEDETECTION_RESULT_BUFFER_SIZE> result{};
    // The upstream parameter tables are lazily initialized in global storage.
    static std::mutex lock;
    const std::lock_guard guard(lock);
    const int *faces = facedetect_cnn(result.data(), image.bits(), image.width(), image.height(), int(image.bytesPerLine()));
    if (!faces) throw std::runtime_error("The local face detector did not return a result.");
    int count = 0;
    for (int i = 0; i < std::clamp(faces[0], 0, FACEDETECTION_RESULT_MAX_FACES); ++i) {
        const auto *face = reinterpret_cast<const short *>(result.data() + 4) + FACEDETECTION_RESULT_STRIDE_SHORTS * i;
        if (face[0] >= 20 && double(face[3]) * face[4] / (image.width() * image.height()) > 0.004) ++count;
    }
    return count;
}

FrameMeasure measure(const QImage &source, double time, QImage &previous, bool faces, int lastFaces)
{
    const QImage gray = source.scaled(160, 90, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_Grayscale8);
    FrameMeasure result;
    result.time = time;
    double total = 0, difference = 0, lapTotal = 0, lapSquares = 0;
    for (int y = 0; y < gray.height(); ++y) {
        const auto *row = gray.constScanLine(y);
        for (int x = 0; x < gray.width(); ++x) {
            total += row[x];
            if (!previous.isNull()) difference += std::abs(int(row[x]) - int(previous.constScanLine(y)[x]));
            if (x > 0 && y > 0 && x + 1 < gray.width() && y + 1 < gray.height()) {
                const double lap = row[x - 1] + row[x + 1] + gray.constScanLine(y - 1)[x] +
                    gray.constScanLine(y + 1)[x] - 4 * row[x];
                lapTotal += lap;
                lapSquares += lap * lap;
            }
        }
    }
    result.luma = total / (160 * 90 * 255.0);
    result.motion = difference / (160 * 90 * 255.0);
    constexpr int pixels = 158 * 88;
    result.sharpness = std::max(0.0, lapSquares / pixels - std::pow(lapTotal / pixels, 2));
    previous = gray;
    const QImage color = source.scaled(48, 27, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGB888);
    double rg = 0, yb = 0, rgSquares = 0, ybSquares = 0;
    for (int y = 0; y < color.height(); ++y) {
        const auto *row = color.constScanLine(y);
        for (int x = 0; x < color.width(); ++x) {
            const double r = row[x * 3], g = row[x * 3 + 1], b = row[x * 3 + 2];
            const double a = r - g, c = 0.5 * (r + g) - b;
            rg += a; yb += c; rgSquares += a * a; ybSquares += c * c;
        }
    }
    constexpr int colors = 48 * 27;
    rg /= colors; yb /= colors;
    result.color = std::min(1.5, (std::sqrt(std::max(0.0, rgSquares / colors - rg * rg + ybSquares / colors - yb * yb)) +
        0.3 * std::hypot(rg, yb)) / 110);
    result.faces = faces ? faceCount(source) : lastFaces;
    return result;
}

int interrupt(void *data) { return g_cancellable_is_cancelled(static_cast<GCancellable *>(data)); }

struct SourceMetadata { double duration = 0; QDateTime created; };

std::optional<SourceMetadata> metadata(const AnalysisSource &source, GCancellable *cancel, QString &error)
{
    SourceMetadata result;
    AVFormatContext *input = avformat_alloc_context();
    int status = AVERROR(ENOMEM);
    if (input) {
        input->interrupt_callback = {interrupt, cancel};
        AVDictionary *options = nullptr;
        av_dict_set(&options, "protocol_whitelist", "file", 0);
        av_dict_set(&options, "format_blacklist", "concat,hls,dash,rtsp,sdp,image2", 0);
        status = avformat_open_input(&input, source.path.toUtf8().constData(), nullptr, &options);
        if (status >= 0) status = avformat_find_stream_info(input, nullptr);
        const int video = status >= 0 ? av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) : -1;
        if (status >= 0 && video < 0) status = AVERROR_INVALIDDATA;
        if (status >= 0) {
            const auto *stream = input->streams[video];
            result.duration = stream->duration > 0 ? stream->duration * av_q2d(stream->time_base) :
                input->duration > 0 ? double(input->duration) / AV_TIME_BASE : 0;
            if (source.kind == ER_MEDIA_IMAGE) result.duration = 5;
            const AVDictionaryEntry *entry = av_dict_get(input->metadata, "creation_time", nullptr, 0);
            if (entry) result.created = QDateTime::fromString(QString::fromUtf8(entry->value), Qt::ISODateWithMs);
        }
        av_dict_free(&options);
        avformat_close_input(&input);
    }
    if (status < 0 || !std::isfinite(result.duration) || result.duration <= 0 || result.duration > 1e9) {
        char detail[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(status < 0 ? status : AVERROR_INVALIDDATA, detail, sizeof detail);
        error = u"Could not read the visual source metadata (%1)."_s.arg(QString::fromUtf8(detail));
        return std::nullopt;
    }
    if (!result.created.isValid()) result.created = QFileInfo(source.path).birthTime();
    return result;
}

std::optional<ClipAnalysis> analyzeClip(const AnalysisSource &source, GCancellable *cancel, QString &error)
{
    const auto info = metadata(source, cancel, error);
    if (!info) return std::nullopt;
    ClipAnalysis analysis;
    analysis.duration = std::min(source.duration, info->duration);
    analysis.created = info->created;
    if (!(analysis.duration > 0) || !std::isfinite(analysis.duration)) {
        error = u"The source duration is invalid."_s;
        return std::nullopt;
    }
    QList<double> times;
    if (source.kind == ER_MEDIA_IMAGE) {
        QImageReader reader(source.path);
        reader.setAutoTransform(true);
        const auto dimensions = reader.size();
        if (std::max(dimensions.width(), dimensions.height()) > 320)
            reader.setScaledSize(dimensions.scaled(320, 320, Qt::KeepAspectRatio));
        QImage image = reader.read();
        if (!image.isNull()) {
            if (image.colorSpace().isValid()) image.convertToColorSpace(QColorSpace(QColorSpace::SRgb));
            image = image.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QImage previous;
            analysis.samples.append(measure(image, 0, previous, true, 0));
            return analysis;
        }
        times.append(0);
    } else {
        const double step = std::max(0.25, analysis.duration / 60);
        for (double at = step / 2; at < analysis.duration - 0.04; at += step) times.append(at);
        if (times.isEmpty()) times.append(0);
    }
    QImage previous;
    for (qsizetype at = 0; at < times.size(); at += ER_SOURCE_FRAMES_MAX) {
        if (g_cancellable_is_cancelled(cancel)) return std::nullopt;
        const guint count = guint(std::min(qsizetype(ER_SOURCE_FRAMES_MAX), times.size() - at));
        GError *failure = nullptr;
        const std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> frames(
            er_source_frames_read(source.path.toUtf8().constData(), times.data() + at, count, 320, cancel, &failure),
            g_ptr_array_unref);
        const CoreError owned(failure);
        if (!frames || frames->len != count) {
            error = owned ? QString::fromUtf8(owned->message) : u"Could not sample the source pictures."_s;
            return std::nullopt;
        }
        for (guint i = 0; i < frames->len; ++i) {
            if (g_cancellable_is_cancelled(cancel)) return std::nullopt;
            const auto &frame = *static_cast<const ErSourceFrame *>(frames->pdata[i]);
            gsize bytes = 0;
            const auto *data = static_cast<const uchar *>(g_bytes_get_data(frame.rgba, &bytes));
            if (bytes != gsize(frame.width) * frame.height * 4) {
                error = u"The source picture has an invalid pixel layout."_s;
                return std::nullopt;
            }
            const QImage image(data, frame.width, frame.height, frame.width * 4, QImage::Format_RGBA8888);
            const int count = int(analysis.samples.size());
            analysis.samples.append(measure(image, frame.time, previous, count % 2 == 0,
                count ? analysis.samples.last().faces : 0));
        }
    }
    return analysis;
}

QJsonObject record(const MediaAnalysis &analysis)
{
    QJsonObject out{{u"version"_s, version}, {u"key"_s, QString::fromLatin1(analysis.sourceKey)}};
    if (analysis.clip) {
        const auto &clip = *analysis.clip;
        QJsonArray samples;
        for (const auto &s : clip.samples)
            samples.append(QJsonObject{{u"time"_s, s.time}, {u"luma"_s, s.luma}, {u"sharpness"_s, s.sharpness},
                {u"motion"_s, s.motion}, {u"color"_s, s.color}, {u"faces"_s, s.faces}});
        out.insert(u"clip"_s, QJsonObject{{u"duration"_s, clip.duration},
            {u"created"_s, clip.created.toUTC().toString(Qt::ISODateWithMs)}, {u"samples"_s, samples}});
    } else if (analysis.music) {
        const auto &music = *analysis.music;
        QJsonArray beats, energy;
        for (double v : music.beats) beats.append(v);
        for (double v : music.energy) energy.append(v);
        out.insert(u"music"_s, QJsonObject{{u"duration"_s, music.duration}, {u"bpm"_s, music.bpm},
            {u"barPhase"_s, music.barPhase}, {u"beats"_s, beats}, {u"energy"_s, energy}});
    }
    return out;
}

bool number(const QJsonObject &o, const QString &key, double low, double high)
{
    const auto v = o.value(key);
    return v.isDouble() && std::isfinite(v.toDouble()) && v.toDouble() >= low && v.toDouble() <= high;
}

MediaAnalysis readRecord(const QString &path, const QByteArray &key)
{
    MediaAnalysis result;
    QFile file(path);
    const QFileInfo info(file);
    if (info.isSymLink() || info.lastModified().daysTo(QDateTime::currentDateTime()) > 30 ||
        info.size() > maxRecordBytes || !file.open(QIODevice::ReadOnly)) return result;
    const auto bytes = file.read(maxRecordBytes + 1);
    if (bytes.size() > maxRecordBytes) return result;
    const auto root = QJsonDocument::fromJson(bytes).object();
    const auto data = root.value(u"data"_s).toObject();
    if (root.value(u"sha256"_s).toString().toLatin1() != QCryptographicHash::hash(
            QJsonDocument(data).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex() ||
        data.value(u"version"_s).toInt(-1) != version || data.value(u"key"_s).toString().toLatin1() != key) return result;
    if (data.contains(u"clip"_s)) {
        const auto o = data.value(u"clip"_s).toObject();
        const auto samples = o.value(u"samples"_s).toArray();
        if (!number(o, u"duration"_s, 0.001, 1e9) || samples.isEmpty() || samples.size() > 64) return result;
        ClipAnalysis clip{o.value(u"duration"_s).toDouble(), QDateTime::fromString(o.value(u"created"_s).toString(), Qt::ISODateWithMs), {}};
        double last = -1;
        for (const auto &value : samples) {
            const auto s = value.toObject();
            if (!number(s, u"time"_s, std::max(0.0, last), clip.duration) || !number(s, u"luma"_s, 0, 1) ||
                !number(s, u"sharpness"_s, 0, 1040400) || !number(s, u"motion"_s, 0, 1) ||
                !number(s, u"color"_s, 0, 1.5) || !number(s, u"faces"_s, 0, 1024) ||
                s.value(u"faces"_s).toDouble() != s.value(u"faces"_s).toInt()) return result;
            last = s.value(u"time"_s).toDouble();
            clip.samples.append({last, s.value(u"luma"_s).toDouble(), s.value(u"sharpness"_s).toDouble(),
                s.value(u"motion"_s).toDouble(), s.value(u"color"_s).toDouble(), s.value(u"faces"_s).toInt()});
        }
        result.clip = std::move(clip);
    } else {
        const auto o = data.value(u"music"_s).toObject();
        const auto beats = o.value(u"beats"_s).toArray(), energy = o.value(u"energy"_s).toArray();
        if (!number(o, u"duration"_s, 6, 7200) || !number(o, u"bpm"_s, 40, 240) ||
            !number(o, u"barPhase"_s, 0, 3) || o.value(u"barPhase"_s).toDouble() != o.value(u"barPhase"_s).toInt() ||
            beats.size() < 2 || beats.size() > 30000 || energy.size() != beats.size()) return result;
        MusicAnalysis music{o.value(u"duration"_s).toDouble(), o.value(u"bpm"_s).toDouble(), {}, {}, o.value(u"barPhase"_s).toInt()};
        double last = -1;
        for (qsizetype i = 0; i < beats.size(); ++i) {
            if (!beats[i].isDouble() || !std::isfinite(beats[i].toDouble()) || beats[i].toDouble() <= last ||
                beats[i].toDouble() > music.duration || !energy[i].isDouble() ||
                !std::isfinite(energy[i].toDouble()) || energy[i].toDouble() < 0 || energy[i].toDouble() > 1) return result;
            last = beats[i].toDouble(); music.beats.append(last); music.energy.append(energy[i].toDouble());
        }
        result.music = std::move(music);
    }
    result.cached = true;
    result.sourceKey = key;
    return result;
}

void storeRecord(const QString &folder, const QByteArray &key, const MediaAnalysis &analysis)
{
    static std::mutex lock;
    const std::lock_guard guard(lock);
    if (folder.isEmpty() || !QDir().mkpath(folder) || QFileInfo(folder).isSymLink()) return;
    const auto data = record(analysis);
    const QByteArray bytes = QJsonDocument(QJsonObject{{u"data"_s, data}, {u"sha256"_s,
        QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(data).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex())}}).toJson(QJsonDocument::Compact);
    const QDir directory(folder);
    const QString name = QString::fromLatin1(key) + u".analysis.json"_s;
    QSaveFile file(directory.filePath(name));
    if (bytes.size() > maxRecordBytes || !file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) return;
    qint64 keptBytes = bytes.size();
    int keptFiles = 1;
    const auto files = directory.entryInfoList({u"*.analysis.json"_s}, QDir::Files | QDir::NoSymLinks, QDir::Time);
    for (const auto &entry : files) {
        const auto stem = entry.fileName().chopped(qsizetype(sizeof(".analysis.json") - 1));
        if (entry.fileName() == name || stem.size() != 64 ||
            !std::all_of(stem.begin(), stem.end(), [](QChar c) {
                return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f');
            })) continue;
        if (keptFiles >= maxCacheFiles || keptBytes + entry.size() > maxCacheBytes ||
            entry.lastModified().daysTo(QDateTime::currentDateTime()) > 30) QFile::remove(entry.filePath());
        else { ++keptFiles; keptBytes += entry.size(); }
    }
}
} // namespace

QByteArray mediaAnalysisKey(const AnalysisSource &source)
{
    const QFileInfo info(source.path);
    const QString canonical = info.canonicalFilePath();
    if (!info.isAbsolute() || canonical.isEmpty() || !info.isFile() || !std::isfinite(source.duration) ||
        source.duration <= 0 || source.duration > 1e9 ||
        (source.kind != ER_MEDIA_VIDEO && source.kind != ER_MEDIA_IMAGE && source.kind != ER_MEDIA_AUDIO)) return {};
    const QByteArray fileName = canonical.toUtf8();
    const std::unique_ptr<GFile, decltype(&g_object_unref)> file(g_file_new_for_path(fileName.constData()), g_object_unref);
    const std::unique_ptr<GFileInfo, decltype(&g_object_unref)> stamp(er_waveform_file_stamp(file.get(), nullptr, nullptr), g_object_unref);
    if (!stamp || g_file_info_get_file_type(stamp.get()) != G_FILE_TYPE_REGULAR) return {};
    QByteArray encoded;
    QDataStream out(&encoded, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << version << canonical << int(source.kind) << source.duration << qint64(g_file_info_get_size(stamp.get()))
        << QByteArray(g_file_info_get_attribute_string(stamp.get(), G_FILE_ATTRIBUTE_ID_FILE));
    for (const char *field : {"time::modified", "time::changed"})
        out << quint64(g_file_info_get_attribute_uint64(stamp.get(), field));
    for (const char *field : {"time::modified-usec", "time::modified-nsec", "time::changed-usec", "time::changed-nsec"})
        out << quint32(g_file_info_get_attribute_uint32(stamp.get(), field));
    return QCryptographicHash::hash(encoded, QCryptographicHash::Sha256).toHex();
}

MediaAnalysis analyzeMedia(const AnalysisSource &source, const QString &cacheDirectory, GCancellable *cancel)
{
    MediaAnalysis result;
    result.sourceKey = mediaAnalysisKey(source);
    if (result.sourceKey.isEmpty()) { result.error = u"The analysis source is unavailable."_s; return result; }
    if (g_cancellable_is_cancelled(cancel)) { result.error = u"The media analysis was cancelled."_s; return result; }
    if (!cacheDirectory.isEmpty() && !QFileInfo(cacheDirectory).isSymLink()) {
        auto cached = readRecord(QDir(cacheDirectory).filePath(QString::fromLatin1(result.sourceKey) + u".analysis.json"_s), result.sourceKey);
        if ((cached.clip || cached.music) && mediaAnalysisKey(source) == result.sourceKey) return cached;
    }
    if (source.kind == ER_MEDIA_AUDIO) result.music = analyzeMusic(source.path, cancel, result.error);
    else result.clip = analyzeClip(source, cancel, result.error);
    if (g_cancellable_is_cancelled(cancel)) result.error = u"The media analysis was cancelled."_s;
    else if (mediaAnalysisKey(source) != result.sourceKey) result.error = u"The source changed during media analysis."_s;
    if (result.error.isEmpty() && (result.clip || result.music)) storeRecord(cacheDirectory, result.sourceKey, result);
    else { result.clip.reset(); result.music.reset(); }
    return result;
}

QList<double> analysisScores(const QList<FrameMeasure> &samples)
{
    const auto percentile = [](QList<double> values, double fraction) {
        std::sort(values.begin(), values.end());
        return values.isEmpty() ? 0.0 : values[qsizetype((values.size() - 1) * fraction)];
    };
    QList<double> sharp, motion, color, result;
    for (const auto &s : samples) { sharp.append(std::log1p(s.sharpness)); motion.append(s.motion); color.append(s.color); }
    const double s10 = percentile(sharp, 0.1), s90 = std::max(percentile(sharp, 0.9), s10 + 1e-6);
    const double m90 = std::max(percentile(motion, 0.9), 0.02), c90 = std::max(percentile(color, 0.9), 0.05);
    for (const auto &s : samples) {
        double value = 0.36 * std::clamp((std::log1p(s.sharpness) - s10) / (s90 - s10), 0.0, 1.0) +
            0.2 * (1 - std::min(1.0, std::abs(s.luma - 0.45) / 0.38)) + 0.14 * std::min(1.0, s.color / c90) +
            (s.faces > 0 ? 0.16 : 0) + 0.12;
        if (s.motion / m90 > 1.1) value -= std::min(0.3, (s.motion / m90 - 1.1) * 0.3);
        result.append(value);
    }
    return result;
}

QJsonObject mediaAnalysisJson(const MediaAnalysis &analysis, double momentLength)
{
    if (analysis.music) {
        const auto &music = *analysis.music;
        QJsonArray bars;
        for (qsizetype i = 0; i < music.beats.size() && bars.size() < 80; ++i)
            if ((i - music.barPhase) % 4 == 0) bars.append(rounded(music.beats[i]));
        return {{u"bpm"_s, rounded(music.bpm)}, {u"beat_length"_s, rounded(60 / music.bpm)},
            {u"beat_count"_s, music.beats.size()}, {u"first_beat"_s, rounded(music.beats.first())}, {u"bar_starts"_s, bars}};
    }
    if (!analysis.clip || !std::isfinite(momentLength) || momentLength <= 0) return {};
    const auto &clip = *analysis.clip;
    const double length = std::min(clip.duration, momentLength);
    const auto scores = analysisScores(clip.samples);
    struct Window { qint64 first, last; double score; int faces; };
    struct Moment { double start, score; int faces; };
    QList<Window> windows;
    QList<Moment> picked;
    // A score only changes when a measured frame enters or leaves a window.
    // Represent runs on Swift's exact 0.25 s grid instead of storing millions
    // of identical windows for a long source or a very long requested moment.
    const qint64 last = qint64(std::floor((clip.duration - length + 1e-6) * 4));
    QList<qint64> edges{0, last + 1};
    for (const auto &s : clip.samples) {
        edges.append(std::clamp(qint64(std::ceil((s.time - length) * 4)), qint64(0), last + 1));
        edges.append(std::clamp(qint64(std::floor(s.time * 4)) + 1, qint64(0), last + 1));
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    for (qsizetype edge = 0; edge + 1 < edges.size(); ++edge) {
        const double at = edges[edge] / 4.0;
        double sum = 0, worst = 1e9;
        int faces = 0, count = 0;
        for (qsizetype i = 0; i < clip.samples.size(); ++i) {
            const auto &s = clip.samples[i];
            if (s.time < at || s.time > at + length) continue;
            sum += scores[i]; worst = std::min(worst, scores[i]); faces = std::max(faces, s.faces); ++count;
        }
        if (count) windows.append({edges[edge], edges[edge + 1] - 1, sum / count * 0.75 + worst * 0.25, faces});
    }
    std::stable_sort(windows.begin(), windows.end(), [](const auto &a, const auto &b) { return a.score > b.score; });
    for (const auto &window : windows) {
        if (picked.size() == 5) break;
        qint64 tick = window.first;
        while (tick <= window.last && picked.size() < 5) {
            const double start = tick / 4.0;
            const auto overlap = std::find_if(picked.begin(), picked.end(), [&](const auto &p) {
                return start + length > p.start && start < p.start + length;
            });
            if (overlap != picked.end()) tick = std::max(tick + 1, qint64(std::ceil((overlap->start + length) * 4)));
            else { picked.append({start, window.score, window.faces}); ++tick; }
        }
    }
    QJsonArray moments;
    for (const auto &m : picked) moments.append(QJsonObject{{u"start"_s, rounded(m.start)},
        {u"end"_s, rounded(m.start + length)}, {u"score"_s, rounded(m.score)}, {u"faces"_s, m.faces}});
    double brightness = 0;
    bool faces = false;
    for (const auto &s : clip.samples) { brightness += s.luma; faces |= s.faces > 0; }
    QJsonObject out{{u"duration"_s, rounded(clip.duration)}, {u"best_moments"_s, moments},
        {u"average_brightness"_s, rounded(brightness / std::max(qsizetype(1), clip.samples.size()))}, {u"has_faces"_s, faces}};
    if (clip.created.isValid()) out.insert(u"filmed"_s, clip.created.toUTC().toString(Qt::ISODate));
    return out;
}
