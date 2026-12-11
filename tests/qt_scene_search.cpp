#include "editor.hpp"
#include "editor_sessions.hpp"
#include "qt_mcp_client.hpp"
#include "scene_library.hpp"
#include "speech_library.hpp"

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {
using namespace Qt::StringLiterals;
using namespace McpTest;

#define CHECK(value) do { if (!(value)) { qCritical() << __LINE__ << #value; return false; } } while (0)

QJsonArray search(McpClient &client, const QString &query)
{
    return content(client.call(u"search_media"_s, {{u"shows"_s, query}})).value(u"found"_s).toArray();
}

bool verify(const QString &ffmpeg, const QString &portrait, const QTemporaryDir &directory)
{
    const QString photo = directory.filePath(u"素材 A.jpg"_s);
    const QString blank = directory.filePath(u"素材 B.png"_s);
    const QString video = directory.filePath(u"素材 C.mp4"_s);
    const QString room = directory.filePath(u"索引.room"_s);
    CHECK(QFile::copy(portrait, photo));
    const QImage reference(photo);
    CHECK(!reference.isNull());
    QImage black(reference.size(), QImage::Format_RGB32);
    black.fill(Qt::black);
    CHECK(black.save(blank));
    CHECK(run(ffmpeg, {u"-v"_s, u"error"_s, u"-loop"_s, u"1"_s, u"-framerate"_s, u"24"_s, u"-i"_s, photo,
        u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=frequency=440:sample_rate=48000"_s, u"-c:a"_s, u"aac"_s,
        u"-t"_s, u"2"_s, u"-vf"_s, u"scale=360:360:force_original_aspect_ratio=decrease:force_divisible_by=2"_s,
        u"-c:v"_s, u"mpeg4"_s, u"-pix_fmt"_s, u"yuv420p"_s, video}));
    QStringList ids;
    Project project(er_project_new());
    for (const auto &path : {photo, blank, video}) {
        Asset media(er_media_probe(path.toUtf8().constData(), nullptr));
        CHECK(media);
        const auto *asset = er_project_add_asset(project.get(), media.get(), nullptr);
        CHECK(asset);
        ids.append(QString::fromUtf8(asset->id));
    }
    CHECK(er_project_save(project.get(), room.toUtf8().constData(), nullptr));
    const QString profile = directory.filePath(u"profile"_s);
    const SpeechRuntime speech{QFileInfo(ffmpeg).absoluteFilePath(), photo, u"en"_s};
    speech.save();
    const auto speechKey = transcriptKey(video, speech.cli, speech.model, speech.language);
    // The cached words are fixed so this verifies search independently of the speech recognizer.
    const QtTranscriptCache transcripts(QDir(profile).filePath(u"transcripts"_s));
    CHECK(speechKey && transcripts.store(*speechKey, {u"en"_s, {{0.2, 0.4, u"red"_s}, {0.4, 0.7, u"apple"_s}}}));
    EditorSessions sessions(profile, false);
    sessions.restore();
    CHECK(sessions.openFile(QUrl::fromLocalFile(room)));
    auto *editor = sessions.active();
    editor->startMcp();
    CHECK(editor->mcpEnabled());
    McpClient client(editor->mcpEndpoint());
    CHECK(client.initialize());
    const auto original = content(client.call(u"get_project"_s));
    CHECK(waitFor([&] {
        return editor->sceneEntry(photo) && editor->sceneEntry(blank) && editor->sceneEntry(video);
    }, 60000));
    const auto byPrefix = editor->mediaEntries({}, u"peo"_s);
    const auto found = search(client, u"people"_s);
    CHECK(byPrefix.size() == 2 && found.size() == 2);
    CHECK(search(client, u"people stoplight"_s).isEmpty());
    const auto nameOnly = search(client, u"素材 B"_s);
    CHECK(nameOnly.size() == 1 && !nameOnly[0].toObject().contains(u"shows"_s));
    QHash<QString, QJsonArray> positions;
    for (const auto &value : found) {
        const auto hit = value.toObject();
        const auto tags = hit.value(u"shows"_s).toArray();
        CHECK(tags.size() == 1 && tags[0].toObject().value(u"tag"_s) == u"person"_s);
        positions.insert(hit.value(u"asset_id"_s).toString(), tags[0].toObject().value(u"times"_s).toArray());
    }
    CHECK(positions.value(ids[0]) == QJsonArray{0.0});
    const auto sampled = positions.value(ids[2]);
    CHECK(sampled.size() >= 3 && sampled.size() <= 8);
    CHECK(sampled.first().toDouble() > 0.0 && sampled.last().toDouble() < 2.0);
    const auto combined = content(client.call(u"search_media"_s, {{u"shows"_s, u"people"_s}, {u"said"_s, u"red apple"_s}}))
                              .value(u"found"_s).toArray();
    CHECK(combined.size() == 1 && combined[0].toObject().value(u"asset_id"_s) == ids[2]);
    CHECK(combined[0].toObject().value(u"said"_s).toArray().size() == 1);
    const auto listing = client.call(u"list_media"_s);
    CHECK(!toolError(listing) && !result(listing).contains(u"structuredContent"_s));
    const auto libraryText = result(listing).value(u"content"_s).toArray().first().toObject().value(u"text"_s).toString();
    const auto library = QJsonDocument::fromJson(libraryText.toUtf8()).array();
    CHECK(library.size() == 3);
    QHash<QString, QJsonObject> byId;
    for (const auto &value : library) {
        const auto item = value.toObject();
        byId.insert(item.value(u"id"_s).toString(), item);
    }
    const QJsonArray person{u"person"_s};
    CHECK(byId.value(ids[0]).value(u"shows"_s).toArray() == person && !byId.value(ids[0]).contains(u"speech"_s));
    CHECK(!byId.value(ids[1]).contains(u"shows"_s));
    CHECK(byId.value(ids[2]).value(u"shows"_s).toArray() == person && byId.value(ids[2]).value(u"speech"_s) == true);
    CHECK(byId.value(ids[2]).value(u"says"_s) == u"red apple"_s);
    CHECK(content(client.call(u"get_project"_s)) == original && !editor->dirty() && !editor->canUndo());

    // A second controller reads a persistent index for the same unchanged files.
    const QByteArray oldKey = editor->sceneEntry(photo)->key;
    const QString cache = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation))
                              .filePath(u"Scenes/"_s + QString::fromLatin1(oldKey) + u".scenes.json"_s);
    QFile cacheFile(cache);
    CHECK(cacheFile.open(QIODevice::ReadWrite));
    CHECK(cacheFile.setFileTime(QDateTime::fromSecsSinceEpoch(1700000000), QFileDevice::FileModificationTime));
    cacheFile.close();
    EditorSessions reopened(directory.filePath(u"reopened"_s), false);
    reopened.restore();
    CHECK(reopened.openFile(QUrl::fromLocalFile(room)));
    CHECK(waitFor([&] { return reopened.active()->sceneEntry(photo) != nullptr; }, 60000));
    CHECK(reopened.active()->sceneEntry(photo)->key == oldKey);
    CHECK(QFileInfo(cache).lastModified().toSecsSinceEpoch() == 1700000000);

    // Reloading pixels under the same path cannot retain the previous label.
    CHECK(black.save(photo, "JPG"));
    editor->reloadMedia(ids[0]);
    CHECK(waitFor([&] {
        const auto *entry = editor->sceneEntry(photo);
        return entry && entry->key != oldKey;
    }, 60000));
    const auto remaining = search(client, u"person"_s);
    CHECK(remaining.size() == 1 && remaining[0].toObject().value(u"asset_id"_s) == ids[2]);
    CHECK(client.end());
    return true;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(u"Editroom scene search test"_s);
    QCoreApplication::setApplicationName(u"Editroom scene search test"_s);
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir directory;
    if (app.arguments().size() != 3 || !directory.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.filePath(u"settings"_s));
    return verify(app.arguments().at(1), app.arguments().at(2), directory) ? 0 : 1;
}
