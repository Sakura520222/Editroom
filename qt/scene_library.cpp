#include "scene_library.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <mutex>

using namespace Qt::StringLiterals;

namespace {

constexpr auto cacheVersion = 2;
constexpr auto maxRecordSize = 64 * 1024;
constexpr auto maxCacheEntries = 512;
constexpr auto suffix = ".scenes.json";

QString modelPath()
{
#ifdef Q_OS_WIN
    const QDir binaries(QCoreApplication::applicationDirPath());
    for (const auto &relative : {u"share/editroom/yolox_nano.onnx"_s, u"../share/editroom/yolox_nano.onnx"_s}) {
        const QString path = QDir::cleanPath(binaries.filePath(relative));
        if (QFileInfo(path).isFile())
            return path;
    }
#endif
    return {};
}

QString cachePath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    return base.isEmpty() ? QString{} : QDir(base).filePath(u"Scenes"_s);
}

QString singular(QString word)
{
    if (word.size() > 4 && word.endsWith(u"ies"))
        return word.chopped(3) + u'y';
    if (word.size() > 4 && (word.endsWith(u"ches") || word.endsWith(u"shes") || word.endsWith(u"xes") || word.endsWith(u"ses")))
        return word.chopped(2);
    if (word.size() > 3 && word.endsWith(u's') && !word.endsWith(u"ss"))
        word.chop(1);
    return word;
}

bool tagMatches(const QString &tag, const QString &term, bool typing)
{
    static const QHash<QString, QStringList> aliases{
        {u"person"_s, {u"people"_s, u"human"_s}}, {u"bicycle"_s, {u"bike"_s, u"cycle"_s, u"vehicle"_s}},
        {u"car"_s, {u"automobile"_s, u"vehicle"_s}}, {u"motorcycle"_s, {u"motorbike"_s, u"vehicle"_s}},
        {u"airplane"_s, {u"plane"_s, u"aircraft"_s}}, {u"bus"_s, {u"coach"_s, u"vehicle"_s}},
        {u"truck"_s, {u"lorry"_s, u"vehicle"_s}}, {u"boat"_s, {u"ship"_s}},
        {u"traffic light"_s, {u"signal"_s, u"stoplight"_s}}, {u"couch"_s, {u"sofa"_s}},
        {u"tv"_s, {u"television"_s, u"monitor"_s}}, {u"cell phone"_s, {u"cellphone"_s, u"smartphone"_s, u"mobile"_s}},
        {u"sports ball"_s, {u"football"_s, u"basketball"_s}}, {u"dining table"_s, {u"desk"_s}},
    };
    if (term.size() < 2)
        return false;
    const QString word = singular(term);
    const auto matches = [&](const QString &label) {
        return label == term || singular(label) == word || (typing && label.startsWith(term));
    };
    const auto parts = tag.split(u' ');
    const auto otherNames = aliases.value(tag);
    return std::any_of(parts.cbegin(), parts.cend(), matches) ||
        std::any_of(otherNames.cbegin(), otherNames.cend(), matches);
}

std::optional<QList<SceneTag>> readCache(const QString &path, const QByteArray &key, double duration)
{
    QFile file(path);
    if (QFileInfo(path).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > maxRecordSize)
        return std::nullopt;
    const auto record = QJsonDocument::fromJson(file.read(maxRecordSize + 1)).object();
    const auto tags = record.value(u"tags"_s);
    if (record.value(u"version"_s).toInt() != cacheVersion || record.value(u"key"_s).toString().toLatin1() != key ||
        !tags.isArray() || tags.toArray().size() > 80)
        return std::nullopt;
    QList<SceneTag> result;
    QSet<QString> names;
    for (const auto &value : tags.toArray()) {
        const auto tag = value.toObject();
        const QString name = tag.value(u"tag"_s).toString();
        const auto times = tag.value(u"times"_s).toArray();
        const double confidence = tag.value(u"confidence"_s).toDouble(-1);
        if (name.isEmpty() || name.size() > 32 || names.contains(name) || times.isEmpty() || times.size() > 20)
            return std::nullopt;
        if (!std::isfinite(confidence) || confidence < 0 || confidence > 1)
            return std::nullopt;
        names.insert(name);
        SceneTag entry{name, {}, confidence};
        for (const auto &time : times) {
            const double seconds = time.toDouble(-1);
            if (!std::isfinite(seconds) || seconds < 0 || seconds > duration + 0.001 ||
                (!entry.times.isEmpty() && seconds <= entry.times.back()))
                return std::nullopt;
            entry.times.append(seconds);
        }
        result.append(std::move(entry));
    }
    return result;
}

void writeCache(const QDir &directory, const QString &name, const SceneEntry &entry)
{
    static std::mutex cacheMutex;
    const std::lock_guard lock(cacheMutex);
    if (!QDir().mkpath(directory.path()) || QFileInfo(directory.path()).isSymLink())
        return;
    QJsonArray tags;
    for (const auto &tag : entry.tags) {
        QJsonArray times;
        for (const double time : tag.times)
            times.append(time);
        tags.append(QJsonObject{{u"tag"_s, tag.name}, {u"times"_s, times}, {u"confidence"_s, tag.confidence}});
    }
    const QByteArray bytes = QJsonDocument(QJsonObject{{u"version"_s, cacheVersion},
        {u"key"_s, QString::fromLatin1(entry.key)}, {u"tags"_s, tags}}).toJson(QJsonDocument::Compact);
    QSaveFile file(directory.filePath(name));
    if (bytes.size() > maxRecordSize || !file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return;
    static const QRegularExpression cacheName(u"^[a-f0-9]{64}\\.scenes\\.json$"_s);
    int kept = 1;
    for (const auto &candidate : directory.entryInfoList(QDir::Files | QDir::NoSymLinks, QDir::Time)) {
        if (candidate.fileName() == name || !cacheName.match(candidate.fileName()).hasMatch())
            continue;
        if (kept >= maxCacheEntries)
            QFile::remove(candidate.filePath());
        else
            ++kept;
    }
}

std::optional<SceneEntry> indexSource(const AnalysisSource &source, const QString &model, const QString &folder,
                                     GCancellable *cancel)
{
    const QByteArray key = mediaAnalysisKey(source);
    if (key.isEmpty() || g_cancellable_is_cancelled(cancel))
        return std::nullopt;
    const QDir directory(folder);
    const QString filename = QString::fromLatin1(key) + QLatin1StringView(suffix);
    const bool useCache = !folder.isEmpty() && !QFileInfo(folder).isSymLink();
    if (useCache) {
        if (auto tags = readCache(directory.filePath(filename), key, source.duration)) {
            SceneEntry entry{source, key, std::move(*tags)};
            if (entry.current())
                return entry;
            return std::nullopt;
        }
    }
    auto tags = detectScenes(source, model, cancel);
    if (!tags || g_cancellable_is_cancelled(cancel))
        return std::nullopt;
    SceneEntry entry{source, key, std::move(*tags)};
    if (!entry.current())
        return std::nullopt;
    if (useCache)
        writeCache(directory, filename, entry);
    return entry;
}

} // namespace

bool SceneEntry::current() const
{
    return !key.isEmpty() && mediaAnalysisKey(source) == key;
}

QStringList sceneTerms(const QString &query)
{
    static const QRegularExpression separators(u"[^\\p{L}\\p{N}]+"_s);
    static const QSet<QString> ignored{u"a"_s, u"an"_s, u"the"_s, u"of"_s, u"in"_s, u"on"_s, u"at"_s, u"with"_s};
    auto terms = query.toCaseFolded().split(separators, Qt::SkipEmptyParts);
    terms.removeIf([](const QString &term) { return ignored.contains(term); });
    return terms;
}

bool sceneMatches(const QString &name, const SceneEntry *entry, const QStringList &terms, bool typing)
{
    for (qsizetype i = 0; i < terms.size(); ++i) {
        const auto &term = terms.at(i);
        if (!name.contains(term, Qt::CaseInsensitive) && (!entry ||
            std::none_of(entry->tags.cbegin(), entry->tags.cend(), [&](const SceneTag &tag) {
                return tagMatches(tag.name, term, typing && i == terms.size() - 1);
            })))
            return false;
    }
    return true;
}

QJsonArray sceneMatchesJson(const SceneEntry *entry, const QStringList &terms)
{
    QJsonArray result;
    if (entry) {
        for (const auto &tag : entry->tags) {
            if (std::none_of(terms.cbegin(), terms.cend(), [&](const auto &term) { return tagMatches(tag.name, term, false); }))
                continue;
            QJsonArray times;
            for (const double time : tag.times.sliced(0, std::min<qsizetype>(8, tag.times.size())))
                times.append(time);
            result.append(QJsonObject{{u"tag"_s, tag.name}, {u"times"_s, times}});
        }
    }
    return result;
}

SceneLibrary::SceneLibrary() : model_(modelPath()), directory_(cachePath())
{
    pool_.setMaxThreadCount(1);
    pool_.setThreadPriority(QThread::LowPriority);
    connect(&watcher_, &QFutureWatcherBase::finished, this, [this] {
        if (!g_cancellable_is_cancelled(cancel_.get())) {
            auto result = watcher_.result();
            const bool hasTags = result && !result->tags.isEmpty();
            entries_.insert(working_.path, std::move(result));
            if (hasTags)
                notifyChanged();
        }
        cancel_.reset();
        startNext();
    });
}

SceneLibrary::~SceneLibrary()
{
    if (cancel_)
        g_cancellable_cancel(cancel_.get());
    pool_.waitForDone();
}

void SceneLibrary::setActive(bool active)
{
    active_ = active;
    if (!active_ && cancel_)
        g_cancellable_cancel(cancel_.get());
    startNext();
}

void SceneLibrary::setSources(QList<AnalysisSource> sources)
{
    if (model_.isEmpty())
        return;
    for (auto &source : sources)
        source.path = QDir::fromNativeSeparators(source.path);
    if (sources == sources_)
        return;
    QHash<QString, AnalysisSource> newSources;
    for (const auto &source : sources)
        newSources.insert(source.path, source);
    QStringList changedPaths;
    for (const auto &source : sources_) {
        if (newSources.value(source.path) != source)
            changedPaths.append(source.path);
    }
    sources_ = std::move(sources);
    invalidate(changedPaths);
}

void SceneLibrary::invalidate(const QStringList &paths)
{
    bool removed = false;
    for (const auto &path : paths) {
        const QString normalized = QDir::fromNativeSeparators(path);
        removed |= entries_.remove(normalized);
        if (cancel_ && working_.path == normalized)
            g_cancellable_cancel(cancel_.get());
    }
    if (removed)
        notifyChanged();
    startNext();
}

const SceneEntry *SceneLibrary::entry(const QString &path) const
{
    const auto found = entries_.constFind(QDir::fromNativeSeparators(path));
    return found != entries_.cend() && *found ? &**found : nullptr;
}

quint64 SceneLibrary::revision() const { return revision_; }

void SceneLibrary::notifyChanged()
{
    ++revision_;
    Q_EMIT changed();
}

void SceneLibrary::startNext()
{
    if (!active_ || cancel_)
        return;
    const auto next = std::find_if(sources_.cbegin(), sources_.cend(), [this](const auto &source) {
        return !entries_.contains(source.path);
    });
    if (next == sources_.cend())
        return;
    working_ = *next;
    cancel_.reset(g_cancellable_new());
    watcher_.setFuture(QtConcurrent::run(&pool_, indexSource, working_, model_, directory_, cancel_.get()));
}
