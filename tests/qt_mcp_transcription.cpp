#include "editor_sessions.hpp"
#include "language.hpp"
#include "qt_mcp_client.hpp"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>

namespace {

using namespace McpTest;
using namespace Qt::StringLiterals;

#define CHECK(condition) do { \
    if (!(condition)) { \
        qCritical().noquote() << "Line" << __LINE__ << #condition; \
        return false; \
    } \
} while (false)

const QString getTranscript = u"get_transcript"_s;
const QString searchMedia = u"search_media"_s;
const QString setCaptions = u"set_captions"_s;
const QString getProject = u"get_project"_s;
const QJsonObject spokenQuery{{u"said"_s, u"RED, APPLE"_s}};

struct Fixture {
    QString room, source, sourceId, sourceName, stillId;
};

QJsonObject transcriptArgs(const QString &asset, bool words = false)
{
    return {{u"asset_id"_s, asset}, {u"words"_s, words}};
}

bool setModificationTime(const QString &path, const QDateTime &stamp)
{
    QFile file(path);
    return file.open(QIODevice::ReadWrite) && file.setFileTime(stamp, QFileDevice::FileModificationTime);
}

bool prepareFixture(const QTemporaryDir &directory, const QString &speech, Fixture &fixture)
{
    fixture.room = directory.filePath(u"语音工程.room"_s);
    fixture.source = directory.filePath(u"延时 台词.mp4"_s);
    const QString still = directory.filePath(u"没有声音.png"_s);
    CHECK(QFile::copy(speech, fixture.source));
    CHECK(setModificationTime(fixture.source, QDateTime::fromSecsSinceEpoch(1700000000)));
    QImage image(32, 32, QImage::Format_RGB32);
    image.fill(Qt::blue);
    CHECK(image.save(still));

    Project project(er_project_new());
    Asset media(er_media_probe(fixture.source.toUtf8().constData(), nullptr));
    Asset picture(er_media_probe(still.toUtf8().constData(), nullptr));
    CHECK(media && media->has_audio && picture && picture->kind == ER_MEDIA_IMAGE);
    const ErAsset *speechAsset = er_project_add_asset(project.get(), media.get(), nullptr);
    const ErAsset *stillAsset = er_project_add_asset(project.get(), picture.get(), nullptr);
    CHECK(speechAsset && stillAsset);
    fixture.sourceId = QString::fromUtf8(speechAsset->id);
    fixture.sourceName = QString::fromUtf8(speechAsset->name);
    fixture.stillId = QString::fromUtf8(stillAsset->id);
    const ErTrack *video = static_cast<const ErTrack *>(project->video_tracks->pdata[0]);
    const ErTrack *sound = static_cast<const ErTrack *>(project->audio_tracks->pdata[0]);
    CHECK(er_project_place(project.get(), speechAsset->id, video->id, sound->id, 0, nullptr));
    return er_project_save(project.get(), fixture.room.toUtf8().constData(), nullptr);
}

bool hasStatus(const QJsonObject &response, const QString &id, const QString &status)
{
    const auto data = content(response);
    if (toolError(response) || data.value(u"asset_id"_s) != id || data.value(u"status"_s) != status) {
        qCritical().noquote() << "Expected transcript status" << status << response;
        return false;
    }
    return true;
}

QString toolText(const QJsonObject &response)
{
    const auto item = result(response).value(u"content"_s).toArray().at(0).toObject();
    return item.value(u"type"_s) == u"text"_s ? item.value(u"text"_s).toString() : QString{};
}

bool verifyWords(const QJsonObject &data)
{
    const auto words = data.value(u"words"_s).toArray();
    CHECK(data.value(u"language"_s) == u"en"_s && words.size() >= 10);
    CHECK(!data.value(u"sentences"_s).toArray().isEmpty() && data.value(u"pauses"_s).isArray());
    const double first = words.first().toArray().at(0).toDouble();
    CHECK(first > 1.1);
    double last = first;
    QString spoken;
    for (const auto &value : words) {
        const auto word = value.toArray();
        CHECK(word.size() == 3 && word.at(0).isDouble() && word.at(1).isDouble() && word.at(2).isString());
        const double start = word[0].toDouble(), end = word[1].toDouble();
        CHECK(start >= last && end > start);
        last = start;
        spoken += word[2].toString() + u' ';
    }
    CHECK(spoken.contains(u"red apple"_s, Qt::CaseInsensitive) &&
          spoken.contains(u"window"_s, Qt::CaseInsensitive) && spoken.contains(u"door"_s, Qt::CaseInsensitive));
    qInfo() << "Recognized speech begins at source time" << first << "seconds";
    return true;
}

bool verifyHits(const QJsonObject &response, const QString &assetId, const QJsonArray &words)
{
    const auto data = content(response);
    const auto hits = data.value(u"found"_s).toArray();
    CHECK(!toolError(response) && hits.size() == 1 && data.value(u"times"_s).toString().contains(u"source_start"_s));
    const auto media = hits.first().toObject();
    CHECK(media.value(u"asset_id"_s) == assetId);
    const auto phrases = media.value(u"said"_s).toArray();
    CHECK(phrases.size() == 1);
    const auto phrase = phrases.first().toObject();
    CHECK(phrase.value(u"words"_s).toString().contains(u"red apple"_s, Qt::CaseInsensitive));
    for (qsizetype i = 1; i < words.size(); ++i) {
        const auto previous = words.at(i - 1).toArray();
        const auto next = words.at(i).toArray();
        if (previous.at(2).toString().compare(u"red"_s, Qt::CaseInsensitive) == 0 &&
            next.at(2).toString().compare(u"apple"_s, Qt::CaseInsensitive) == 0) {
            CHECK(phrase.value(u"start"_s) == previous.at(0) && phrase.value(u"end"_s) == next.at(1));
            return true;
        }
    }
    qCritical() << "The phrase was missing from the underlying words";
    return false;
}

bool verifyBridge(const QString &program, const QUrl &endpoint, const QString &assetName,
                  const QJsonObject &transcript, const QJsonObject &hits)
{
    QProcess process;
    process.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(endpoint.port())});
    CHECK(process.waitForStarted());
    const auto send = [&](const QByteArray &request) {
        return process.write(request + '\n') == request.size() + 1;
    };
    CHECK(send(rpc(1, u"initialize"_s, hello())));
    CHECK(result(readLine(process)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/call"_s, tool(getTranscript, transcriptArgs(assetName, true)))));
    CHECK(send(rpc(3, u"tools/call"_s, tool(searchMedia, spokenQuery))));
    QHash<int, QJsonObject> received;
    for (int i = 0; i < 2; ++i) {
        const auto response = readLine(process);
        CHECK(!result(response).isEmpty() && !toolError(response));
        received.insert(response.value(u"id"_s).toInt(), content(response));
    }
    CHECK(received.value(2) == transcript && received.value(3) == hits);
    process.closeWriteChannel();
    CHECK(waitFor([&] { return process.state() == QProcess::NotRunning; }));
    CHECK(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0);
    return true;
}

bool verifyTranscript(const QString &profile, const Fixture &fixture, const QUrl &cli, const QUrl &model,
                      const QString &program, QJsonArray &words)
{
    EditorSessions sessions(profile, false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(fixture.room)));
    auto &editor = *sessions.active();
    editor.startMcp();
    const QUrl endpoint = editor.mcpEndpoint();
    CHECK(endpoint.host() == u"127.0.0.1"_s && endpoint.port() > 0);
    McpClient client(endpoint);
    CHECK(client.initialize());
    CHECK(hasStatus(client.call(getTranscript, transcriptArgs(fixture.stillId)), fixture.stillId, u"no_sound"_s));
    /* Speech was configured for the captions step, so the transcript is served from cache. */
    CHECK(hasStatus(client.call(getTranscript, transcriptArgs(fixture.sourceId)), fixture.sourceId, u"ready"_s));
    CHECK(toolError(client.call(getTranscript, transcriptArgs(u"unknown asset"_s))));
    CHECK(toolError(client.call(searchMedia)));
    CHECK(editor.setTranscriptionRuntime(cli, model, u" EN "_s));
    QSettings settings;
    settings.sync();
    CHECK(settings.status() == QSettings::NoError && QFileInfo::exists(settings.fileName()));
    const auto state = content(client.call(u"get_project"_s));
    CHECK(!state.isEmpty());

    auto *withWords = client.post(getTranscript, transcriptArgs(fixture.sourceId.toUpper(), true));
    auto *withoutWords = client.post(getTranscript, transcriptArgs(fixture.sourceName));
    CHECK(client.send(u"ping"_s).value(u"result"_s).isObject());
    CHECK(content(client.call(u"get_project"_s)) == state);
    const auto detailed = client.read(withWords, 60000);
    const auto summary = client.read(withoutWords);
    CHECK(hasStatus(detailed, fixture.sourceId, u"ready"_s) && hasStatus(summary, fixture.sourceId, u"ready"_s));
    const auto data = content(detailed);
    CHECK(verifyWords(data));
    words = data.value(u"words"_s).toArray();
    auto expectedSummary = data;
    expectedSummary.remove(u"words"_s);
    CHECK(content(summary) == expectedSummary);
    const auto matches = client.call(searchMedia, spokenQuery);
    CHECK(verifyHits(matches, fixture.sourceId, words));
    CHECK(verifyBridge(program, endpoint, fixture.sourceName, data, content(matches)));
    CHECK(content(client.call(u"get_project"_s)) == state && !editor.dirty());
    return client.end();
}

bool verifyCache(const QTemporaryDir &directory, const QString &profile, const Fixture &fixture,
                 const QUrl &cli, const QUrl &model, const QJsonArray &words)
{
    // Reopening must still find the persisted words before changing the file.
    {
        EditorSessions reopened(profile, false);
        reopened.restore();
        CHECK(reopened.openFile(QUrl::fromLocalFile(fixture.room)));
        reopened.active()->startMcp();
        McpClient cached(reopened.active()->mcpEndpoint());
        CHECK(cached.initialize() && verifyHits(cached.call(searchMedia, spokenQuery), fixture.sourceId, words));
        CHECK(cached.end());
    }
    // Swap the file before opening the project: a placed clip keeps the source open on Windows.
    const QFileInfo before(fixture.source);
    const auto stamp = before.lastModified();
    const auto size = before.size();
    const QString replacement = directory.filePath(u"替换.mp4"_s);
    CHECK(QFile::copy(fixture.source, replacement) && setModificationTime(replacement, stamp));
    CHECK(QFile::rename(fixture.source, directory.filePath(u"原始.mp4"_s)) &&
          QFile::rename(replacement, fixture.source));
    CHECK(QFileInfo(fixture.source).size() == size && QFileInfo(fixture.source).lastModified() == stamp);

    EditorSessions sessions(profile, false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(fixture.room)));
    auto &editor = *sessions.active();
    CHECK(editor.transcriptionCli() == cli && editor.transcriptionModel() == model &&
          editor.transcriptionLanguage() == u"en"_s);
    editor.startMcp();
    McpClient client(editor.mcpEndpoint());
    CHECK(client.initialize());
    const auto stale = client.call(searchMedia, spokenQuery);
    const auto data = content(stale);
    CHECK(!toolError(stale) && data.value(u"found"_s).isArray() && data.value(u"found"_s).toArray().isEmpty());
    CHECK(data.value(u"note"_s).toString().contains(u"do not have a current cached transcript"_s));
    qInfo() << "Persisted speech cache reopened and invalidated after same-size, same-mtime replacement.";
    return client.end();
}

bool verifyCaptions(const QString &profile, const Fixture &fixture, const QUrl &cli, const QUrl &model,
                    const QString &program)
{
    EditorSessions sessions(profile, false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(fixture.room)));
    auto &editor = *sessions.active();
    editor.startMcp();
    McpClient client(editor.mcpEndpoint());
    CHECK(client.initialize());

    // Nothing configured yet in this fresh profile, like Transcripts.available in Swift.
    CHECK(hasStatus(client.call(getTranscript, transcriptArgs(fixture.sourceId)), fixture.sourceId, u"unavailable"_s));
    auto unconfigured = client.call(setCaptions);
    CHECK(toolError(unconfigured) &&
          toolText(unconfigured).contains(u"Captions need speech recognition"_s));

    CHECK(editor.setTranscriptionRuntime(cli, model, u" en "_s));
    const auto invalidEdit = client.call(setCaptions, {{u"edit"_s, QJsonArray{QJsonObject{{u"at"_s, 1}}}}});
    CHECK(toolError(invalidEdit) && toolText(invalidEdit).contains(u"Each edit needs"_s));
    auto invalidIds = client.call(setCaptions, {{u"clip_ids"_s, QJsonArray{u"不存在的片段"_s}}});
    CHECK(toolError(invalidIds) && toolText(invalidIds) == u"clip_ids aren't clip ids from get_project."_s);

    // Hold recognition in flight, then edit the original document. The stale
    // request must not add captions or roll back the intervening marker.
    auto *stalePost = client.post(setCaptions);
    CHECK(client.send(u"ping"_s).value(u"result"_s).isObject());
    CHECK(!toolError(client.call(u"set_marker"_s, {{u"time"_s, 0.5}, {u"name"_s, u"keep edit"_s}})));
    const auto staleCaption = client.read(stalePost, 240000);
    CHECK(toolError(staleCaption) && toolText(staleCaption).contains(u"project changed"_s));
    const auto changedProject = content(client.call(getProject));
    CHECK(changedProject.value(u"captions"_s).isNull()
          && changedProject.value(u"markers"_s).toArray().size() == 1);
    editor.undo();

    // Default targets: the placed video's own sound. Recognition runs through the cache.
    auto *captionedPost = client.post(setCaptions, {{u"size"_s, 96}, {u"position"_s, 0.85}});
    const auto captioned = client.read(captionedPost, 240000);
    auto captions = content(captioned).value(u"captions"_s).toObject();
    CHECK(!toolError(captioned) && !captions.isEmpty()
          && captions.value(u"size"_s).toDouble() == 96
          && captions.value(u"position"_s).toDouble() == 0.85
          && captions.value(u"clip_ids"_s).toArray().size() == 1
          && captions.value(u"count"_s).toInt() >= 1);
    const auto blocks = captions.value(u"captions"_s).toArray();
    CHECK(!blocks.isEmpty());
    QString spoken;
    for (const auto &block : blocks)
        spoken += block.toObject().value(u"text"_s).toString() + u' ';
    CHECK(spoken.contains(u"red apple"_s, Qt::CaseInsensitive));
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    const auto firstBlock = blocks.first().toObject();
    const double at = (firstBlock.value(u"start"_s).toDouble() + firstBlock.value(u"end"_s).toDouble()) / 2;
    const auto editsAt = [at](const QString &text) {
        return QJsonObject{{u"edit"_s, QJsonArray{QJsonObject{{u"at"_s, at}, {u"text"_s, text}}}}};
    };
    const auto equalWords = client.call(setCaptions, editsAt(u"A green pear is"_s));
    CHECK(!toolError(equalWords) && content(equalWords).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"A green pear is"_s);
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    // A shorter, unpunctuated replacement is allowed to regroup with later
    // speech; undo must restore all affected phrases, not only the first one.
    const auto regrouped = client.call(setCaptions, editsAt(u"改写字幕"_s));
    CHECK(!toolError(regrouped) && content(regrouped).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s).toString().startsWith(u"改写字幕"_s));
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    CHECK(editor.canUndo());
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).isNull());
    editor.redo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);

    CHECK(!toolError(client.call(setCaptions, {{u"edit"_s, QJsonArray{}}})));
    const auto nearFirst = client.call(setCaptions, {{u"edit"_s, QJsonArray{QJsonObject{
        {u"at"_s, firstBlock.value(u"start"_s).toDouble() - 0.49}, {u"text"_s, u"Nearby."_s}}}}});
    CHECK(!toolError(nearFirst) && content(nearFirst).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"Nearby."_s);
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    CHECK(toolError(client.call(setCaptions, {{u"edit"_s, QJsonArray{QJsonObject{
        {u"at"_s, firstBlock.value(u"start"_s).toDouble() - 0.51}, {u"text"_s, u"Too far."_s}}}}})));
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    for (const QJsonValue &bad : QJsonArray{42, QJsonObject{{u"at"_s, u"1"_s}, {u"text"_s, u"bad"_s}},
                                          QJsonObject{{u"at"_s, at}, {u"text"_s, false}}}) {
        CHECK(toolError(client.call(setCaptions, {{u"edit"_s, QJsonArray{bad}}})));
        CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    }
    // The second invalid target rolls back the first edit and the requested style.
    const auto failedBatch = client.call(setCaptions, {{u"size"_s, 45}, {u"edit"_s, QJsonArray{
        QJsonObject{{u"at"_s, at}, {u"text"_s, u"discard this"_s}},
        QJsonObject{{u"at"_s, 99999}, {u"text"_s, u"missing"_s}}}}});
    CHECK(toolError(failedBatch) && toolText(failedBatch).contains(u"No caption at"_s));
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    // A sentence boundary keeps this short replacement separate from the
    // following phrase; otherwise Swift's layout may regroup the shorter text.
    const auto rewritten = client.call(setCaptions, editsAt(u"改写字幕."_s));
    const auto rewrittenData = content(rewritten).value(u"captions"_s).toObject();
    CHECK(!toolError(rewritten));
    CHECK(rewrittenData.value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"改写字幕."_s);
    const auto rewrittenBlock = rewrittenData.value(u"captions"_s).toArray().first().toObject();
    CHECK(rewrittenBlock.value(u"start"_s) == firstBlock.value(u"start"_s)
          && rewrittenBlock.value(u"end"_s) == firstBlock.value(u"end"_s));
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);
    editor.redo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == rewrittenData);
    // Reusing the original layout in a batch lets its last replacement win,
    // even when an earlier entry temporarily deletes the caption.
    const auto batch = client.call(setCaptions, {{u"edit"_s, QJsonArray{
        QJsonObject{{u"at"_s, at}, {u"text"_s, u""_s}},
        QJsonObject{{u"at"_s, at}, {u"text"_s, u"再次改写."_s}}}}});
    CHECK(!toolError(batch));
    CHECK(content(batch).value(u"captions"_s).toObject().value(u"captions"_s).toArray()
          .first().toObject().value(u"text"_s) == u"再次改写."_s);
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == rewrittenData);
    const auto deleted = client.call(setCaptions, editsAt(u" \t\u3000\n"_s));
    CHECK(!toolError(deleted) && content(deleted).value(u"captions"_s).toObject()
          .value(u"count"_s).toInt() == rewrittenData.value(u"count"_s).toInt() - 1);
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == rewrittenData);
    editor.undo();
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject() == captions);

    // Hidden flag, then removal of the whole track.
    auto hidden = client.call(setCaptions, {{u"hidden"_s, true}});
    CHECK(!toolError(hidden) && content(hidden).value(u"captions"_s).toObject().value(u"hidden"_s) == true);
    CHECK(!toolError(client.call(setCaptions, {{u"hidden"_s, true}}))); // A no-op is not an error.
    CHECK(!toolError(client.call(setCaptions, editsAt(u"隐藏改词."_s))));
    const auto shownAgain = client.call(setCaptions, {{u"hidden"_s, false}});
    CHECK(!toolError(shownAgain) && content(shownAgain).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"隐藏改词."_s);
    auto removed = client.call(setCaptions, {{u"remove"_s, true}});
    CHECK(!toolError(removed) && content(removed).contains(u"captions"_s)
          && content(removed).value(u"captions"_s).isNull());
    CHECK(content(client.call(getProject)).value(u"captions"_s).isNull());
    CHECK(!toolError(client.call(setCaptions, {{u"remove"_s, true}})));

    // Caption one clip explicitly by id (its linked sound receives the flag).
    auto placed = content(client.call(getProject)).value(u"clips"_s).toArray();
    QString soundId;
    for (const auto &item : placed) {
        const auto clip = item.toObject();
        if (clip.value(u"track"_s).toString() == u"A1"_s && clip.value(u"start"_s).toDouble() == 0)
            soundId = clip.value(u"id"_s).toString();
    }
    CHECK(!soundId.isEmpty());
    const auto failedCreation = client.call(setCaptions, {{u"clip_ids"_s, QJsonArray{soundId}},
        {u"edit"_s, QJsonArray{QJsonObject{{u"at"_s, 99999}, {u"text"_s, u"missing"_s}}}}});
    CHECK(toolError(failedCreation) && content(client.call(getProject)).value(u"captions"_s).isNull());
    auto explicitArgs = editsAt(u"新建并改词."_s);
    explicitArgs.insert(u"clip_ids"_s, QJsonArray{soundId});
    explicitArgs.insert(u"highlight"_s, false);
    auto explicitClip = client.call(setCaptions, explicitArgs);
    auto explicitData = content(explicitClip).value(u"captions"_s).toObject();
    CHECK(!toolError(explicitClip) && explicitData.value(u"highlight"_s) == false
           && explicitData.value(u"clip_ids"_s).toArray().contains(soundId));
    CHECK(explicitData.value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"新建并改词."_s);
    const auto clamped = client.call(setCaptions, {{u"size"_s, 1000}, {u"position"_s, -1}});
    const auto clampedStyle = content(clamped).value(u"captions"_s).toObject();
    CHECK(!toolError(clamped) && clampedStyle.value(u"size"_s).toDouble() == 140
           && clampedStyle.value(u"position"_s).toDouble() == 0.1);
    CHECK(!toolError(client.call(setCaptions, editsAt(u"保存改词."_s))));
    CHECK(editor.saveProject({}));
    Project saved(er_project_load(fixture.room.toUtf8().constData(), nullptr));
    ErCaptionStyle savedStyle{};
    CHECK(saved && er_project_get_caption_style(saved.get(), &savedStyle)
          && savedStyle.size == 140 && savedStyle.y == 0.1 && !savedStyle.highlight);
    std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> savedBlocks(
        er_project_caption_layout(saved.get()), g_ptr_array_unref);
    CHECK(savedBlocks->len > 0);
    CHECK(QString::fromUtf8(static_cast<const ErTimelineCaption *>(savedBlocks->pdata[0])->text) == u"保存改词."_s);
    CHECK(sessions.openFile(QUrl::fromLocalFile(fixture.room)));
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"保存改词."_s);
    // stdio uses the same live document and commits one undoable transaction.
    QProcess bridge;
    bridge.start(program, {u"--mcp"_s, u"--mcp-port"_s, QString::number(editor.mcpEndpoint().port())});
    CHECK(bridge.waitForStarted());
    auto send = [&](const QByteArray &request) { return bridge.write(request + '\n') == request.size() + 1; };
    CHECK(send(rpc(1, u"initialize"_s, hello())));
    CHECK(result(readLine(bridge)).contains(u"protocolVersion"_s));
    CHECK(send(rpc(-1, u"notifications/initialized"_s)));
    CHECK(send(rpc(2, u"tools/call"_s, tool(setCaptions, editsAt(u"stdio 改词."_s)))));
    const auto bridgedEdit = readLine(bridge);
    CHECK(!toolError(bridgedEdit) && content(bridgedEdit).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"stdio 改词."_s);
    bridge.closeWriteChannel();
    CHECK(waitFor([&] { return bridge.state() == QProcess::NotRunning; }));
    CHECK(bridge.exitStatus() == QProcess::NormalExit && bridge.exitCode() == 0);
    CHECK(content(client.call(getProject)).value(u"captions"_s).toObject()
          .value(u"captions"_s).toArray().first().toObject().value(u"text"_s) == u"stdio 改词."_s);
    auto removeClip = client.call(setCaptions, {{u"remove"_s, true}, {u"clip_ids"_s, QJsonArray{soundId}}});
    CHECK(!toolError(removeClip) && content(removeClip).value(u"captions"_s).isNull());
    CHECK(editor.saveProject({}));
    CHECK(client.end());
    qInfo() << "MCP captions recognized, rewrote, hid, saved and removed captions through HTTP and stdio.";
    return true;
}

bool verifyUnsupportedLanguage(const QString &profile, const Fixture &fixture, const QUrl &cli, const QUrl &model)
{
    qputenv("EDITROOM_LANGUAGE", "zh_CN");
    UiLanguage language;
    CHECK(language.language() == u"zh_CN"_s);
    EditorSessions sessions(profile, false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(fixture.room)));
    auto &editor = *sessions.active();
    CHECK(editor.setTranscriptionRuntime(cli, model, u"zz"_s));
    editor.startMcp();
    McpClient client(editor.mcpEndpoint());
    CHECK(client.initialize());
    const auto response = client.call(getTranscript, transcriptArgs(fixture.sourceId));
    CHECK(hasStatus(response, fixture.sourceId, u"unsupported_language"_s));
    CHECK(content(response).value(u"note"_s).toString() == u"语音模型不支持所选语言。"_s);
    CHECK(client.end());
    qunsetenv("EDITROOM_LANGUAGE");
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"Editroom MCP speech regression"_s);
    QCoreApplication::setApplicationName(u"Editroom MCP speech regression"_s);
    QTemporaryDir directory;
    if (app.arguments().size() != 5 || !directory.isValid())
        return 2;
    const auto arguments = app.arguments();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    const auto settings = directory.filePath(u"settings"_s);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings);
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settings);
    const auto cli = QUrl::fromLocalFile(QFileInfo(arguments.at(1)).absoluteFilePath());
    const auto model = QUrl::fromLocalFile(QFileInfo(arguments.at(2)).absoluteFilePath());
    const auto profile = directory.filePath(u"profile"_s);
    Fixture fixture;
    QJsonArray words;
    return prepareFixture(directory, arguments.at(3), fixture) &&
            verifyCaptions(profile, fixture, cli, model, arguments.at(4)) &&
           verifyTranscript(profile, fixture, cli, model, arguments.at(4), words) &&
           verifyCache(directory, profile, fixture, cli, model, words) &&
           verifyUnsupportedLanguage(profile, fixture, cli, model) ? 0 : 1;
}
