#include "transcript_cache.hpp"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#else
#include <sys/stat.h>
#endif

namespace {

constexpr int version = 1;
constexpr qint64 maxDocumentBytes = 16 * 1024 * 1024;
constexpr qint64 maxCacheBytes = 128 * 1024 * 1024;
constexpr int maxCacheFiles = 512;

QByteArray fileStamp(const QString &path)
{
    const QFileInfo file(path);
    const QString canonical = file.canonicalFilePath();
    if (canonical.isEmpty() || !file.isFile())
        return {};
    QByteArray stamp;
    QDataStream out(&stamp, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << canonical;
#ifdef Q_OS_WIN
    const QString native = QDir::toNativeSeparators(canonical);
    const HANDLE handle = CreateFileW(reinterpret_cast<const wchar_t *>(native.utf16()),
        FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    BY_HANDLE_FILE_INFORMATION identity{};
    FILE_BASIC_INFO clock{};
    const bool valid = GetFileInformationByHandle(handle, &identity) &&
        GetFileInformationByHandleEx(handle, FileBasicInfo, &clock, sizeof(clock)) &&
        !(identity.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(handle);
    if (!valid)
        return {};
    out << quint32(identity.dwVolumeSerialNumber) << quint32(identity.nFileIndexHigh)
        << quint32(identity.nFileIndexLow) << quint32(identity.nFileSizeHigh) << quint32(identity.nFileSizeLow)
        << qint64(clock.LastWriteTime.QuadPart) << qint64(clock.ChangeTime.QuadPart);
#else
    struct stat identity{};
    if (::stat(QFile::encodeName(canonical).constData(), &identity) != 0 || !S_ISREG(identity.st_mode))
        return {};
#ifdef Q_OS_MACOS
    const auto &modified = identity.st_mtimespec, &changed = identity.st_ctimespec;
#else
    const auto &modified = identity.st_mtim, &changed = identity.st_ctim;
#endif
    out << quint64(identity.st_dev) << quint64(identity.st_ino) << qint64(identity.st_size)
        << qint64(modified.tv_sec) << qint64(modified.tv_nsec) << qint64(changed.tv_sec) << qint64(changed.tv_nsec);
#endif
    return stamp;
}

std::optional<Transcript> parseTranscript(const QJsonObject &record)
{
    const auto language = record.value(QStringLiteral("language"));
    const auto words = record.value(QStringLiteral("words"));
    if (!language.isString() || !words.isArray())
        return std::nullopt;
    Transcript result{language.toString(), {}};
    const QJsonArray list = words.toArray();
    result.words.reserve(list.size());
    for (const auto value : list) {
        const auto word = value.toObject();
        const double start = word.value(QStringLiteral("start")).toDouble(-1);
        const double end = word.value(QStringLiteral("end")).toDouble(-1);
        const QString text = word.value(QStringLiteral("text")).toString().trimmed();
        if (!std::isfinite(start) || !std::isfinite(end) || start < 0 || end <= start || text.isEmpty())
            return std::nullopt;
        result.words.append({start, end, text});
    }
    if (!std::is_sorted(result.words.cbegin(), result.words.cend(),
                        [](const auto &a, const auto &b) { return a.start < b.start; }))
        return std::nullopt;
    return result;
}

QJsonObject readObject(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxDocumentBytes)
        return {};
    const auto contents = file.read(maxDocumentBytes + 1);
    if (contents.size() > maxDocumentBytes)
        return {};
    return QJsonDocument::fromJson(contents).object();
}

bool validDigest(const QByteArray &digest)
{
    return digest.size() == 64 && std::all_of(digest.cbegin(), digest.cend(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

void prune(const QDir &directory, const QString &keep)
{
    auto files = directory.entryInfoList({QStringLiteral("*.transcript.json")}, QDir::Files | QDir::NoSymLinks, QDir::Time);
    qint64 bytes = QFileInfo(directory.filePath(keep)).size();
    int count = 1;
    for (const auto &file : files) {
        if (file.fileName() == keep)
            continue;
        QString filename = file.fileName();
        filename.chop(qsizetype(sizeof(".transcript.json") - 1));
        if (!validDigest(filename.toLatin1()))
            continue;
        if (count < maxCacheFiles && file.size() <= maxCacheBytes - bytes) {
            ++count;
            bytes += file.size();
        } else {
            QFile::remove(file.absoluteFilePath());
        }
    }
}

double rounded(double seconds) { return std::round(seconds * 1000) / 1000; }

QJsonObject timeRange(double start, double end)
{
    return {{QStringLiteral("start"), rounded(start)}, {QStringLiteral("end"), rounded(end)}};
}

QStringList tokenize(QString text)
{
    text.replace(u'’', u'\'');
    text = text.toCaseFolded().normalized(QString::NormalizationForm_C);
    static const QRegularExpression tokens(QStringLiteral("[\\p{L}\\p{N}]+(?:'[\\p{L}\\p{N}]+)*"));
    QStringList values;
    auto matches = tokens.globalMatch(text);
    while (matches.hasNext())
        values.append(matches.next().captured());
    return values;
}

QString wordsText(const QList<TranscriptWord> &words, qsizetype first, qsizetype end)
{
    QString text;
    for (auto i = first; i < end; ++i) {
        const QString &word = words[i].text;
        if (!text.isEmpty() && !QStringLiteral(".,!?;:%)]}。！？、，").contains(word.front()))
            text.append(u' ');
        text.append(word);
    }
    return text;
}

} // namespace

std::optional<TranscriptKey> transcriptKey(const QString &source, const QString &cli,
                                           const QString &model, const QString &language)
{
    const QByteArray media = fileStamp(source), executable = fileStamp(cli), weights = fileStamp(model);
    if (media.isEmpty() || executable.isEmpty() || weights.isEmpty())
        return std::nullopt;
    QByteArray encoded;
    QDataStream recipe(&encoded, QIODevice::WriteOnly);
    recipe.setVersion(QDataStream::Qt_6_0);
    recipe << version << media << executable << weights << language;
    return TranscriptKey{source, cli, model, language,
        QCryptographicHash::hash(encoded, QCryptographicHash::Sha256).toHex()};
}

bool TranscriptKey::current() const
{
    const auto now = transcriptKey(source, cli, model, language);
    return now && digest == now->digest;
}

QtTranscriptCache::QtTranscriptCache(QString directory) : m_directory(std::move(directory)) {}

std::optional<Transcript> QtTranscriptCache::readRecognition(const QString &path, QString *error)
{
    const auto transcript = parseTranscript(readObject(path));
    if (!transcript && error)
        *error = QStringLiteral("The recognition result is unreadable or has invalid source times.");
    return transcript;
}

std::optional<Transcript> QtTranscriptCache::lookup(const TranscriptKey &key) const
{
    if (m_directory.isEmpty() || !validDigest(key.digest) || !key.current())
        return std::nullopt;
    const QString path = QDir(m_directory).filePath(QString::fromLatin1(key.digest) + QStringLiteral(".transcript.json"));
    if (QFileInfo(path).isSymLink())
        return std::nullopt;
    const auto object = readObject(path);
    if (object.value(QStringLiteral("version")).toInt(-1) != version ||
        object.value(QStringLiteral("digest")).toString().toLatin1() != key.digest)
        return std::nullopt;
    auto transcript = parseTranscript(object);
    return transcript && key.current() ? std::move(transcript) : std::nullopt;
}

bool QtTranscriptCache::store(const TranscriptKey &key, const Transcript &transcript) const
{
    if (m_directory.isEmpty() || !validDigest(key.digest) || !key.current() || !QDir().mkpath(m_directory))
        return false;
    const QDir directory(m_directory);
    const QString name = QString::fromLatin1(key.digest) + QStringLiteral(".transcript.json");
    QJsonArray words;
    for (const auto &word : transcript.words)
        words.append(QJsonObject{{QStringLiteral("start"), word.start}, {QStringLiteral("end"), word.end},
                                 {QStringLiteral("text"), word.text}});
    const auto json = QJsonDocument(QJsonObject{{QStringLiteral("version"), version},
        {QStringLiteral("digest"), QString::fromLatin1(key.digest)}, {QStringLiteral("language"), transcript.language},
        {QStringLiteral("words"), words}}).toJson(QJsonDocument::Compact);
    if (json.size() > maxDocumentBytes)
        return false;
    QSaveFile output(directory.filePath(name));
    if (!output.open(QIODevice::WriteOnly) || output.write(json) != json.size() || !key.current() || !output.commit())
        return false;
    const bool current = key.current();
    prune(directory, name);
    return current;
}

QJsonObject transcriptResult(const Transcript &transcript, const QString &assetId, const QString &name,
                             double duration, bool includeWords)
{
    const auto &words = transcript.words;
    QJsonObject result{{QStringLiteral("asset_id"), assetId}, {QStringLiteral("name"), name},
                       {QStringLiteral("duration"), rounded(duration)}};
    if (words.isEmpty()) {
        result.insert(QStringLiteral("status"), QStringLiteral("no_speech"));
        result.insert(QStringLiteral("note"), QStringLiteral("No speech was recognized in the source."));
        return result;
    }
    QJsonArray sentences;
    QJsonArray pauses;
    double spokenEnd = 0;
    qsizetype first = 0;
    for (qsizetype i = 0; i < words.size(); ++i) {
        const auto &word = words[i];
        if (word.start - spokenEnd >= 0.5)
            pauses.append(timeRange(spokenEnd, word.start));
        spokenEnd = std::max(spokenEnd, word.end);
        const bool last = i + 1 == words.size();
        if (last || QStringLiteral(".?!。！？").contains(word.text.back()) || words[i + 1].start - word.end >= 0.8) {
            auto sentence = timeRange(words[first].start, word.end);
            sentence.insert(QStringLiteral("text"), wordsText(words, first, i + 1));
            sentences.append(sentence);
            first = i + 1;
        }
    }
    if (duration - spokenEnd >= 0.5)
        pauses.append(timeRange(spokenEnd, duration));
    result.insert(QStringLiteral("status"), QStringLiteral("ready"));
    result.insert(QStringLiteral("language"), transcript.language);
    result.insert(QStringLiteral("times"), QStringLiteral("Seconds in the source file, like source_start."));
    result.insert(QStringLiteral("sentences"), sentences);
    result.insert(QStringLiteral("pauses"), pauses);
    if (includeWords) {
        QJsonArray values;
        for (const auto &word : words)
            values.append(QJsonArray{rounded(word.start), rounded(word.end), word.text});
        result.insert(QStringLiteral("words"), values);
    }
    return result;
}

QJsonArray transcriptSearch(const Transcript &transcript, const QString &phrase)
{
    const auto query = tokenize(phrase);
    QJsonArray hits;
    if (query.isEmpty())
        return hits;
    QStringList tokens;
    QList<qsizetype> origins;
    const auto &words = transcript.words;
    for (qsizetype i = 0; i < words.size(); ++i) {
        for (const auto &token : tokenize(words[i].text)) {
            tokens.append(token);
            origins.append(i);
        }
    }
    for (auto from = tokens.cbegin(); from != tokens.cend() && hits.size() < 10; ) {
        const auto hit = std::search(from, tokens.cend(), query.cbegin(), query.cend());
        if (hit == tokens.cend())
            break;
        const qsizetype first = origins[hit - tokens.cbegin()];
        const qsizetype last = origins[hit - tokens.cbegin() + query.size() - 1];
        auto entry = timeRange(words[first].start, words[last].end);
        entry.insert(QStringLiteral("words"), wordsText(words, std::max<qsizetype>(0, first - 4),
                                                        std::min(words.size(), last + 6)));
        hits.append(entry);
        from = hit + 1;
    }
    return hits;
}
