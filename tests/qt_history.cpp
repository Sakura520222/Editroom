#include "editor.hpp"
#include "history.hpp"
#include "preview.hpp"
extern "C" {
#include "project_internal.h"
}

#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

namespace {
#define CHECK(c) do { if (!(c)) { qCritical() << __LINE__ << #c; return false; } } while (false)
size_t privateBytes()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters)))
        return counters.PrivateUsage;
#endif
    return 0;
}

Project fixture(int count)
{
    Project p(er_project_new());
    const auto *track = static_cast<const ErTrack *>(p->video_tracks->pdata[0]);
    const auto *audio = static_cast<const ErTrack *>(p->audio_tracks->pdata[0]);
    const ErAsset *asset = nullptr;
    for (int i = 0; i < count; i += 2) {
        if (i % 10 == 0) {
            const QByteArray path = QStringLiteral("C:/HistoryFixture/素材-%1.mp4").arg(i).toUtf8();
            ErAsset source{};
            source.path = const_cast<char *>(path.constData());
            source.name = const_cast<char *>("History fixture with audio");
            source.kind = ER_MEDIA_VIDEO;
            source.duration = 120;
            source.fps = 30;
            source.width = 1920;
            source.height = 1080;
            source.has_audio = TRUE;
            asset = er_project_add_asset(p.get(), &source, nullptr);
        }
        er_project_place_span(p.get(), asset->id, track->id, audio->id, i, 0, 2, nullptr);
    }
    return p;
}

bool verify()
{
    QTemporaryDir temp;
    CHECK(temp.isValid());
    for (int count : {10, 100, 1000}) {
        auto p = fixture(count);
        // Warm the allocator, then hold 100 independent deep copies concurrently.
        { Project warm(er_project_copy(p.get())); }
        const size_t before = privateBytes();
        std::vector<Project> copies;
        for (int i = 0; i < 100; ++i)
            copies.emplace_back(er_project_copy(p.get()));
        const size_t after = privateBytes();
        qInfo() << "HISTORY_MEMORY clips" << count << "assets" << p->assets->len << "copies" << copies.size()
                << "private_delta" << (after > before ? after - before : 0)
                << "charge_per_snapshot" << projectHistoryBytes(*p);
        copies.clear();
        const auto saved = temp.filePath(QStringLiteral("fixture-%1.room").arg(count));
        CHECK(er_project_save(p.get(), saved.toUtf8().constData(), nullptr));
        Project loaded(er_project_load(saved.toUtf8().constData(), nullptr));
        CHECK(loaded && loaded->clips->len == guint(count));
        const size_t loadedBefore = privateBytes();
        for (int i = 0; i < 100; ++i)
            copies.emplace_back(er_project_copy(loaded.get()));
        const size_t loadedAfter = privateBytes();
        qInfo() << "HISTORY_MEMORY_REOPENED clips" << count << "copies" << copies.size()
                << "private_delta" << (loadedAfter > loadedBefore ? loadedAfter - loadedBefore : 0)
                << "charge_per_snapshot" << projectHistoryBytes(*loaded);
        if (count == 1000) {
            copies.clear();
            EditorController loadedEditor(std::make_shared<PreviewStore>());
            loadedEditor.setForeground(false);
            CHECK(loadedEditor.openProject(QUrl::fromLocalFile(saved)));
            for (int i = 1; i <= 200; ++i)
                CHECK(loadedEditor.setSequenceProfile(1920 + 2 * i, 1080, 30, false));
            CHECK(loadedEditor.undoSteps() > 0 && loadedEditor.historyBytes() <= loadedEditor.historyBudget);
            qInfo() << "HISTORY_REOPENED_EFFECTIVE_STEPS" << loadedEditor.undoSteps()
                    << "bytes" << loadedEditor.historyBytes();
        }
    }

    EditorController editor(std::make_shared<PreviewStore>());
    editor.setForeground(false);
    for (int i = 1; i <= 210; ++i)
        CHECK(editor.setSequenceProfile(1920 + 2 * i, 1080, 30, false));
    CHECK(editor.undoSteps() == 200 && editor.redoSteps() == 0 && editor.historyBytes() <= editor.historyBudget);
    for (int i = 0; i < 200; ++i) editor.undo();
    CHECK(editor.frameWidth() == 1940 && !editor.canUndo() && editor.redoSteps() == 200);
    for (int i = 0; i < 200; ++i) editor.redo();
    CHECK(editor.frameWidth() == 2340 && !editor.canRedo() && editor.undoSteps() == 200);
    editor.undo();
    CHECK(editor.setSequenceProfile(2560, 1080, 30, false));
    CHECK(!editor.canRedo() && editor.undoSteps() == 200);

    // Identical document state saved with and without history must be identical JSON.
    for (const QString &extension : {QStringLiteral("room"), QStringLiteral("cutplay")}) {
        const auto path = temp.filePath(QStringLiteral("history.") + extension);
        CHECK(editor.saveProject(QUrl::fromLocalFile(path)) && !editor.dirty() && editor.canUndo());
        QFile file(path);
        CHECK(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        file.close();
        const auto json = QJsonDocument::fromJson(bytes).object();
        CHECK(!json.contains(QStringLiteral("undoStack")) && !json.contains(QStringLiteral("redoStack")));
        editor.undo();
        CHECK(editor.dirty());
        editor.redo();
        CHECK(!editor.dirty());
        CHECK(editor.openProject(QUrl::fromLocalFile(path)));
        CHECK(!editor.canUndo() && !editor.canRedo() && editor.historyBytes() == 0);
        CHECK(editor.saveProject(QUrl::fromLocalFile(path)));
        CHECK(file.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(file.readAll()).object() == json);
        file.close();
        CHECK(editor.setSequenceProfile(extension == QStringLiteral("room") ? 3000 : 3002, 1080, 30, false));
    }

    // Large opaque forward-compatible metadata is shared by core copies but charged
    // conservatively per entry; pressure must evict oldest entries, never current state.
    Project large(er_project_new());
    er_project_add_solid(large.get(), 0, 2, nullptr, nullptr, nullptr);
    large->extra = json_object_new();
    const QByteArray payload(2 * 1024 * 1024, 'x');
    json_object_set_string_member(large->extra, "futureExtension", payload.constData());
    const auto path = temp.filePath(QStringLiteral("large.room"));
    CHECK(er_project_save(large.get(), path.toUtf8().constData(), nullptr));
    CHECK(editor.openProject(QUrl::fromLocalFile(path)));
    for (int i = 1; i <= 45; ++i)
        CHECK(editor.setSequenceProfile(1920 + 2 * i, 1080, 30, false));
    const size_t retained = editor.undoSteps();
    CHECK(retained > 0 && retained < 45 && editor.historyBytes() <= editor.historyBudget);
    qInfo() << "HISTORY_BUDGET retained" << retained << "bytes" << editor.historyBytes();
    for (size_t i = 0; i < retained; ++i) editor.undo();
    CHECK(!editor.canUndo() && editor.frameWidth() == 1920 + 2 * (45 - retained));
    for (size_t i = 0; i < retained; ++i) editor.redo();
    CHECK(!editor.canRedo() && editor.frameWidth() == 2010 && editor.historyBytes() <= editor.historyBudget);
    Project oversized(er_project_new());
    oversized->extra = json_object_new();
    const QByteArray oversizedPayload(34 * 1024 * 1024, 'x');
    json_object_set_string_member(oversized->extra, "futureExtension", oversizedPayload.constData());
    CHECK(er_project_save(oversized.get(), path.toUtf8().constData(), nullptr));
    CHECK(editor.openProject(QUrl::fromLocalFile(path)));
    CHECK(editor.setSequenceProfile(2048, 1080, 30, false));
    CHECK(editor.frameWidth() == 2048 && !editor.canUndo() && editor.historyBytes() == 0);
    editor.newProject();
    CHECK(editor.historyBytes() == 0 && !editor.canUndo() && !editor.canRedo());
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    return verify() ? 0 : 1;
}
