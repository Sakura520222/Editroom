#include "speech_library.hpp"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSettings>
#include <QTextBoundaryFinder>
#include <QtConcurrentRun>
#include <algorithm>

namespace {

constexpr auto cliKey = "transcription/cli";
constexpr auto modelKey = "transcription/model";
constexpr auto languageKey = "transcription/language";
constexpr int maxLookups = 8;
constexpr int maxRecordings = 8;
constexpr int maxWaitersPerRecording = 16;

QJsonObject transcriptStatus(const SpeechAsset &asset, const QString &status, const QString &detail)
{
    return {{QStringLiteral("asset_id"), asset.id}, {QStringLiteral("status"), status},
            {QStringLiteral("note"), detail}};
}

QJsonObject findMedia(const QList<SpeechAsset> &assets, const QString &shows, const QString &said,
                      const SpeechRuntime &runtime, const QtTranscriptCache &cache)
{
    const auto terms = sceneTerms(shows);
    QJsonArray found;
    int unindexedSpeech = 0, unindexedScenes = 0;
    for (const auto &asset : assets) {
        const SceneEntry *scene = nullptr;
        if (!terms.isEmpty()) {
            if (asset.scene && asset.scene->current())
                scene = &*asset.scene;
            else if (asset.hasVisual)
                ++unindexedScenes;
            if (!sceneMatches(asset.name, scene, terms))
                continue;
        }
        QJsonArray spoken;
        if (!said.isEmpty()) {
            if (!asset.hasAudio)
                continue;
            const auto key = transcriptKey(asset.path, runtime.cli, runtime.model, runtime.language);
            const auto transcript = key ? cache.lookup(*key) : std::nullopt;
            if (!transcript) {
                ++unindexedSpeech;
                continue;
            }
            spoken = transcriptSearch(*transcript, said);
            if (spoken.isEmpty())
                continue;
        }
        QJsonObject hit{{QStringLiteral("asset_id"), asset.id}, {QStringLiteral("name"), asset.name}};
        const auto tags = sceneMatchesJson(scene, terms);
        if (!tags.isEmpty())
            hit.insert(QStringLiteral("shows"), tags);
        if (!said.isEmpty())
            hit.insert(QStringLiteral("said"), spoken);
        found.append(hit);
    }
    QJsonObject result{{QStringLiteral("found"), found},
                       {QStringLiteral("times"), QStringLiteral("Seconds in each file, like source_start.")}};
    QStringList notes;
    if (unindexedScenes)
        notes.append(QStringLiteral("%1 visual assets do not have a current scene index yet.").arg(unindexedScenes));
    if (unindexedSpeech)
        notes.append(QStringLiteral("%1 matching sound assets do not have a current cached transcript.").arg(unindexedSpeech));
    if (!notes.isEmpty())
        result.insert(QStringLiteral("note"), notes.join(u' '));
    return result;
}

QString shortSpeech(const Transcript &transcript)
{
    QStringList words;
    words.reserve(transcript.words.size());
    for (const auto &word : transcript.words)
        words.append(word.text);
    const QString text = words.join(u' ');
    QTextBoundaryFinder boundaries(QTextBoundaryFinder::Grapheme, text);
    for (int i = 0; i < 120; ++i) {
        if (boundaries.toNextBoundary() < 0)
            return text;
    }
    const qsizetype end = boundaries.position();
    return end < text.size() ? text.left(end) + u'…' : text;
}

QJsonObject librarySummary(const QList<SpeechAsset> &assets, QJsonArray library,
                           const SpeechRuntime &runtime, const QtTranscriptCache &cache)
{
    QList<const SceneEntry *> scenes;
    QHash<QString, int> occurrences;
    int indexed = 0;
    for (const auto &asset : assets) {
        const auto *scene = asset.scene && asset.scene->current() ? &*asset.scene : nullptr;
        scenes.append(scene);
        if (!scene)
            continue;
        ++indexed;
        for (const auto &tag : scene->tags)
            ++occurrences[tag.name];
    }
    const bool speechAvailable = runtime.available();
    for (qsizetype i = 0; i < assets.size(); ++i) {
        const auto &asset = assets.at(i);
        auto item = library.at(i).toObject();
        if (const auto *scene = scenes.at(i)) {
            auto tags = scene->tags;
            std::stable_sort(tags.begin(), tags.end(), [](const SceneTag &a, const SceneTag &b) {
                return a.confidence > b.confidence;
            });
            QJsonArray shows;
            for (const auto &tag : tags.sliced(0, std::min<qsizetype>(20, tags.size()))) {
                if (indexed < 4 || occurrences.value(tag.name) < indexed * 0.6)
                    shows.append(tag.name);
                if (shows.size() == 8)
                    break;
            }
            if (!shows.isEmpty())
                item.insert(QStringLiteral("shows"), shows);
        }
        if (speechAvailable && asset.hasAudio) {
            const auto key = transcriptKey(asset.path, runtime.cli, runtime.model, runtime.language);
            const auto transcript = key ? cache.lookup(*key) : std::nullopt;
            if (transcript) {
                item.insert(QStringLiteral("speech"), !transcript->words.isEmpty());
                if (!transcript->words.isEmpty())
                    item.insert(QStringLiteral("says"), shortSpeech(*transcript));
            }
        }
        library.replace(i, item);
    }
    return {{QStringLiteral("library"), library}};
}

} // namespace

SpeechRuntime SpeechRuntime::load()
{
    const QSettings settings;
    return {settings.value(QLatin1StringView(cliKey)).toString(), settings.value(QLatin1StringView(modelKey)).toString(),
            settings.value(QLatin1StringView(languageKey), QStringLiteral("auto")).toString()};
}

bool SpeechRuntime::available() const
{
    const QFileInfo executable(cli), modelFile(model);
    static const QRegularExpression code(QStringLiteral("^(auto|[a-z]{2,3})$"));
    return executable.isAbsolute() && executable.isFile() && executable.isExecutable() &&
        modelFile.isAbsolute() && modelFile.isFile() && modelFile.size() > 0 &&
        code.match(language).hasMatch();
}

void SpeechRuntime::save() const
{
    QSettings settings;
    settings.setValue(QLatin1StringView(cliKey), cli);
    settings.setValue(QLatin1StringView(modelKey), model);
    settings.setValue(QLatin1StringView(languageKey), language);
}

SpeechLibrary::SpeechLibrary()
{
    pool_.setMaxThreadCount(2);
    connect(&worker_, &QtTranscription::ready, this, [this](const QString &path) { recognized(path); });
    connect(&worker_, &QtTranscription::failed, this, [this](const QString &error) {
        deliver(nullptr, error, worker_.unsupportedLanguage());
    });
}

SpeechLibrary::~SpeechLibrary()
{
    worker_.cancel();
    pool_.waitForDone();
}

void SpeechLibrary::setDirectory(const QString &directory)
{
    cache_ = QtTranscriptCache(directory);
}

QtTranscriptCache SpeechLibrary::cache() const { return cache_; }

std::shared_ptr<SpeechLibrary::Reply> SpeechLibrary::transcript(SpeechAsset asset, bool includeWords)
{
    if (lookups_ >= maxLookups)
        return {};
    struct Preparation {
        std::optional<TranscriptKey> key;
        std::optional<Transcript> cached;
        bool configured = false;
    };
    auto reply = std::make_shared<Reply>();
    auto *watcher = new QFutureWatcher<Preparation>(this);
    ++lookups_;
    const QString path = asset.path;
    connect(watcher, &QFutureWatcher<Preparation>::finished, this,
        [this, watcher, request = Request{reply, std::move(asset), includeWords}] {
            const auto prepared = watcher->result();
            watcher->deleteLater();
            --lookups_;
            auto &response = request.reply->result;
            if (prepared.cached) {
                response = transcriptResult(*prepared.cached, request.asset.id, request.asset.name,
                                            request.asset.duration, request.includeWords);
            } else if (!prepared.configured) {
                response = transcriptStatus(request.asset, QStringLiteral("unavailable"),
                    tr("Choose a local whisper.cpp executable and model in the captions dialog."));
            } else if (!prepared.key) {
                response = transcriptStatus(request.asset, QStringLiteral("failed"),
                    tr("The source or transcription runtime could not be identified."));
            } else if (auto existing = records_.value(prepared.key->digest)) {
                if (existing->requests.size() < maxWaitersPerRecording)
                    existing->requests.append(request);
                else
                    response = transcriptStatus(request.asset, QStringLiteral("unavailable"), tr("Too many requests."));
            } else if (records_.size() >= maxRecordings) {
                response = transcriptStatus(request.asset, QStringLiteral("unavailable"), tr("The transcription queue is full."));
            } else {
                auto work = std::make_shared<Recording>(Recording{*prepared.key, {request}});
                records_.insert(work->key.digest, work);
                pending_.append(work);
                startNext();
            }
        });
    watcher->setFuture(QtConcurrent::run(&pool_, [path, runtime = SpeechRuntime::load(), cache = cache_]() {
        Preparation result;
        result.configured = runtime.available();
        if (result.configured) {
            result.key = transcriptKey(path, runtime.cli, runtime.model, runtime.language);
            if (result.key)
                result.cached = cache.lookup(*result.key);
        }
        return result;
    }));
    return reply;
}

std::shared_ptr<SpeechLibrary::Reply> SpeechLibrary::search(QList<SpeechAsset> assets, const QString &shows,
                                                           const QString &said)
{
    return lookup([assets = std::move(assets), shows, said, runtime = SpeechRuntime::load(), cache = cache_] {
        return findMedia(assets, shows, said, runtime, cache);
    });
}

std::shared_ptr<SpeechLibrary::Reply> SpeechLibrary::describe(QList<SpeechAsset> assets, QJsonArray library)
{
    return lookup([assets = std::move(assets), library = std::move(library), runtime = SpeechRuntime::load(), cache = cache_]() mutable {
        return librarySummary(assets, std::move(library), runtime, cache);
    });
}

std::shared_ptr<SpeechLibrary::Reply> SpeechLibrary::lookup(std::function<QJsonObject()> task)
{
    if (lookups_ >= maxLookups)
        return {};
    auto reply = std::make_shared<Reply>();
    auto *watcher = new QFutureWatcher<QJsonObject>(this);
    ++lookups_;
    connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [this, watcher, reply] {
        --lookups_;
        reply->result = watcher->result();
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run(&pool_, std::move(task)));
    return reply;
}

void SpeechLibrary::startNext()
{
    if (active_ || pending_.isEmpty() || worker_.busy())
        return;
    active_ = pending_.takeFirst();
    const auto &key = active_->key;
    QString error;
    if (!key.current())
        error = tr("The source or transcription runtime changed before recognition started.");
    else if (worker_.start(key.source, key.cli, key.model, key.language, &error))
        return;
    deliver(nullptr, error);
}

void SpeechLibrary::recognized(const QString &path)
{
    if (!active_)
        return;
    QString error;
    auto recognition = QtTranscriptCache::readRecognition(path, &error);
    if (recognition) {
        const auto key = active_->key;
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this,
                [this, watcher, recognition = *recognition] {
                    const bool current = watcher->result();
                    watcher->deleteLater();
                    if (current)
                        deliver(&recognition, {});
                    else
                        deliver(nullptr, tr("The source or transcription runtime changed during recognition."));
                });
        watcher->setFuture(QtConcurrent::run(&pool_, [cache = cache_, key, recognition = std::move(*recognition)] {
            if (!key.current())
                return false;
            cache.store(key, recognition);
            return key.current();
        }));
    } else {
        deliver(nullptr, error);
    }
}

void SpeechLibrary::deliver(const Transcript *transcript, const QString &error, bool unsupportedLanguage)
{
    if (!active_)
        return;
    records_.remove(active_->key.digest);
    for (const Request &request : active_->requests) {
        request.reply->result = transcript
            ? transcriptResult(*transcript, request.asset.id, request.asset.name,
                               request.asset.duration, request.includeWords)
            : transcriptStatus(request.asset, unsupportedLanguage ? QStringLiteral("unsupported_language")
                                                                 : QStringLiteral("failed"), error);
    }
    active_.reset();
    QMetaObject::invokeMethod(this, [this] { startNext(); }, Qt::QueuedConnection);
}
