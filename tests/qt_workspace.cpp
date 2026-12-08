#include "editor_sessions.hpp"
#include "workspace.hpp"

extern "C" {
#include "recovery_files.h"
}

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
Project sampleProject(int width)
{
    Project project(er_project_new());
    project->width = width;
    GError *failure = nullptr;
    auto style = *er_text_style_default();
    char title[] = "恢复标题";
    style.string = title;
    const auto *clip = er_project_add_text(project.get(), 0, 2, &style, NULL, &failure);
    g_assert_no_error(failure);
    g_assert_nonnull(clip);
    return project;
}

Project load(const QString &path)
{
    GError *failure = nullptr;
    Project project(er_project_load(path.toUtf8().constData(), &failure));
    g_assert_no_error(failure);
    g_assert_nonnull(project.get());
    return project;
}

void save(const ErProject &project, const QString &path)
{
    GError *failure = nullptr;
    g_assert_true(er_project_save(&project, path.toUtf8().constData(), &failure));
    g_assert_no_error(failure);
}

QStringList recoveryFiles(const QString &directory)
{
    const QDir folder(QDir(directory).filePath(QStringLiteral("Recovery")));
    return folder.entryList({QStringLiteral("*.room")}, QDir::Files | QDir::NoSymLinks);
}

int crashWriter(QCoreApplication &app, const QString &directory, const QString &origin)
{
    QtWorkspaceRecovery workspace(directory);
    workspace.setAutosaveEnabled(false);
    workspace.recordOpened(origin);
    Project project = origin.isEmpty() ? sampleProject(1280) : load(origin);
    project->width = 1440;
    workspace.schedule(*project, origin, 1);
    project->width = 1280;
    workspace.schedule(*project, origin, 2);

    QTimer ready;
    ready.setInterval(30);
    QObject::connect(&ready, &QTimer::timeout, &app, [&] {
        if (recoveryFiles(directory).isEmpty())
            return;
        ready.stop();
        fputs("saved for recovery\n", stdout);
        fflush(stdout);
    });
    ready.start();
    QTimer::singleShot(12000, &app, [&app] { app.exit(EXIT_FAILURE); });
    return app.exec();
}

void awaitCheckpoint(QProcess &child)
{
    g_assert_true(child.waitForStarted(3000));
    QElapsedTimer timeout;
    timeout.start();
    QByteArray ready;
    while (!ready.contains("saved for recovery") && timeout.elapsed() < 8000) {
        child.waitForReadyRead(250);
        ready += child.readAllStandardOutput();
        if (child.state() == QProcess::NotRunning)
            break;
    }
    if (!ready.contains("saved for recovery"))
        g_test_message("Checkpoint writer stderr: %s", child.readAllStandardError().constData());
    g_assert_nonnull(strstr(ready.constData(), "saved for recovery"));
}

void killAfterCheckpoint(const QString &directory, const QString &origin)
{
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--crash-writer"), directory, origin});
    awaitCheckpoint(child);
    // A live owner's atomic copy must not be claimable by another editor.
    g_assert_cmpint(recoveryFiles(directory).size(), ==, 1);
    {
        QtWorkspaceRecovery concurrent(directory);
        WorkspaceDocument current = concurrent.restore();
        g_assert_false(current.dirty);
        g_assert_cmpint(recoveryFiles(directory).size(), ==, 1);
    }
    child.kill();
    g_assert_true(child.waitForFinished(5000));
}

void testNamedRecovery(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    const QString path = QDir(directory).filePath(QStringLiteral("原工程.room"));
    const Project initial = sampleProject(1920);
    save(*initial, path);

    killAfterCheckpoint(directory, path);
    g_assert_cmpint(load(path)->width, ==, 1920);

    const QDir snapshots(QDir(directory).filePath(QStringLiteral("Recovery")));
    const QByteArray root = snapshots.absolutePath().toUtf8();
    const QString source = snapshots.filePath(recoveryFiles(directory).first());
    const QByteArray from = source.toUtf8();
    GError *failure = nullptr;
    g_assert_null(er_recovery_claim_as(root.constData(), from.constData(), "../already-saved", &failure));
    g_assert_error(failure, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&failure);

    const QByteArray slot = QUuid::createUuid().toString(QUuid::WithoutBraces).toUtf8();
    const std::unique_ptr<char, decltype(&g_free)> collision(er_recovery_path(root.constData(), slot.constData()), g_free);
    g_assert_nonnull(collision.get());
    QFile held(QString::fromUtf8(collision.get()));
    g_assert_true(held.open(QIODevice::ReadWrite | QIODevice::NewOnly));
    const QByteArray sentinel("in use");
    g_assert_cmpint(held.write(sentinel), ==, sentinel.size());
    held.close();
    g_assert_null(er_recovery_claim_as(root.constData(), from.constData(), slot.constData(), &failure));
    g_assert_error(failure, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&failure);
    g_assert_true(QFile::exists(source));
    g_assert_true(held.open(QIODevice::ReadOnly));
    g_assert_true(held.readAll() == sentinel);
    g_assert_true(held.remove());

    QtWorkspaceRecovery workspace(directory);
    g_assert_false(workspace.autosaveEnabled());
    WorkspaceDocument recovered = workspace.restore();
    g_assert_true(recovered.dirty);
    g_assert_nonnull(recovered.project.get());
    g_assert_cmpint(recovered.project->width, ==, 1280);
    g_assert_true(QFileInfo(recovered.path).canonicalFilePath() == QFileInfo(path).canonicalFilePath());
    g_assert_cmpuint(recovered.project->clips->len, ==, 1);

    workspace.waitForWrite();
    save(*recovered.project, path);
    workspace.recordSaved(path);
    g_assert_true(recoveryFiles(directory).isEmpty());
    g_assert_cmpint(workspace.recentProjects().size(), ==, 1);

    QtWorkspaceRecovery restarted(directory);
    const WorkspaceDocument saved = restarted.restore();
    g_assert_nonnull(saved.project.get());
    g_assert_false(saved.dirty);
    g_assert_cmpint(saved.project->width, ==, 1280);
    restarted.clearRecentProjects();
    g_assert_true(restarted.recentProjects().isEmpty());
}

void testUntitledRecovery(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    killAfterCheckpoint(directory, {});
    QtWorkspaceRecovery workspace(directory);
    WorkspaceDocument recovered = workspace.restore();
    g_assert_true(recovered.dirty);
    g_assert_nonnull(recovered.project.get());
    g_assert_true(recovered.path.isEmpty());
    g_assert_cmpint(recovered.project->width, ==, 1280);
    workspace.clearRecovery();
    g_assert_true(recoveryFiles(directory).isEmpty());

    QtWorkspaceRecovery restarted(directory);
    const WorkspaceDocument blank = restarted.restore();
    g_assert_false(blank.dirty);
    g_assert_null(blank.project.get());
}

void testChangedOriginal(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    const QString path = QDir(directory).filePath(QStringLiteral("changed.room"));
    Project project = sampleProject(1920);
    save(*project, path);

    killAfterCheckpoint(directory, path);
    project->width = 640;
    save(*project, path);
    {
        QFile file(path);
        g_assert_true(file.open(QIODevice::ReadWrite));
        g_assert_true(file.setFileTime(QDateTime::currentDateTime().addSecs(2), QFileDevice::FileModificationTime));
    }

    QtWorkspaceRecovery workspace(directory);
    const WorkspaceDocument recovered = workspace.restore();
    g_assert_true(recovered.dirty);
    g_assert_nonnull(recovered.project.get());
    g_assert_true(recovered.path.isEmpty());
    g_assert_cmpint(recovered.project->width, ==, 1280);
    g_assert_cmpint(load(path)->width, ==, 640);
    workspace.clearRecovery();
}

void testAutosave(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    const QString origin = QDir(directory).filePath(QStringLiteral("autosave.room"));
    Project project = sampleProject(1920);
    save(*project, origin);
    QtWorkspaceRecovery workspace(directory);
    g_assert_true(workspace.autosaveEnabled());
    workspace.recordOpened(origin);
    quint64 savedRevision = 0;
    QString warning;
    QObject::connect(&workspace, &QtWorkspaceRecovery::autosaved, &workspace,
                     [&](quint64 revision, const QString &path) {
        g_assert_true(path == origin);
        savedRevision = revision;
    });
    QObject::connect(&workspace, &QtWorkspaceRecovery::problem, &workspace,
                     [&](const QString &message) { warning = message; });

    project->width = 1280;
    workspace.schedule(*project, origin, 2);
    g_assert_true(workspace.flush());
    g_assert_cmpuint(savedRevision, ==, 2);
    g_assert_cmpint(load(origin)->width, ==, 1280);
    g_assert_true(recoveryFiles(directory).isEmpty());

    // A new disk version must survive our stale edit, even with named autosave enabled.
    const Project external = sampleProject(800);
    save(*external, origin);
    project->width = 1600;
    workspace.schedule(*project, origin, 3);
    g_assert_true(workspace.flush());
    g_assert_false(warning.isEmpty());
    g_assert_cmpint(load(origin)->width, ==, 800);
    g_assert_cmpuint(savedRevision, ==, 2);
    g_assert_cmpint(recoveryFiles(directory).size(), ==, 1);
    workspace.clearRecovery();
    g_assert_true(recoveryFiles(directory).isEmpty());

    project->width = 1024;
    workspace.schedule(*project, origin, 4);
    workspace.clearRecovery();
    g_assert_true(workspace.flush());
    g_assert_cmpint(load(origin)->width, ==, 800);
    g_assert_true(recoveryFiles(directory).isEmpty());
}

QStringList sessionSlots(const QString &directory)
{
    const QSettings settings(QDir(directory).filePath(QStringLiteral("session.ini")), QSettings::IniFormat);
    QStringList result;
    for (const QVariant &entry : settings.value(QStringLiteral("session/slots")).toList()) {
        const QString slot = entry.toMap().value(QStringLiteral("id")).toString();
        g_assert_false(QUuid::fromString(slot).isNull());
        result.append(slot);
    }
    g_assert_cmpint(QSet<QString>(result.cbegin(), result.cend()).size(), ==, result.size());
    return result;
}

void checkMixedSession(EditorSessions &sessions)
{
    const QVariantList tabs = sessions.tabs();
    g_assert_cmpint(tabs.size(), ==, 5);
    g_assert_cmpint(sessions.currentIndex(), ==, 1);
    g_assert_true(sessions.active()->projectUrl().isEmpty());
    g_assert_cmpint(sessions.active()->frameWidth(), ==, 1280);
    const std::array widths{1440, 1280, 1024, 800, 1920};
    const std::array dirty{true, true, false, true, false};
    const std::array titles{u"命名 A", u"Untitled", u"命名 B", u"Untitled", u"Untitled"};
    for (int i = 0; i < tabs.size(); ++i) {
        sessions.selectTab(i);
        g_assert_true(sessions.active()->title() == QString::fromUtf16(titles[i]));
        g_assert_cmpint(sessions.active()->frameWidth(), ==, widths[i]);
        g_assert_cmpint(sessions.active()->dirty(), ==, dirty[i]);
    }
    sessions.selectTab(1);
}

int mixedSessionWriter(QCoreApplication &app, const QString &directory, bool restoreAgain)
{
    const QDir folder(directory);
    const QUrl a = QUrl::fromLocalFile(folder.filePath(QStringLiteral("命名 A.room")));
    const QUrl b = QUrl::fromLocalFile(folder.filePath(QStringLiteral("命名 B.cutplay")));
    EditorSessions sessions(directory);
    sessions.restore();
    if (restoreAgain) {
        checkMixedSession(sessions);
    } else {
        sessions.setAutosaveEnabled(false);
        g_assert_true(sessions.openFile(a));
        g_assert_true(sessions.active()->setSequenceProfile(1440, 900, 30, false));
        sessions.newTab();
        g_assert_true(sessions.active()->setSequenceProfile(1280, 720, 30, false));
        g_assert_true(sessions.openFile(b));
        sessions.newTab();
        g_assert_true(sessions.active()->setSequenceProfile(800, 600, 30, false));
        sessions.newTab();
        sessions.selectTab(1);
        g_assert_true(sessions.prepareQuit());
    }
    g_assert_cmpint(recoveryFiles(directory).size(), ==, 3);
    fputs("saved for recovery\n", stdout);
    fflush(stdout);
    QTimer::singleShot(12000, &app, [&app] { app.exit(EXIT_FAILURE); });
    return app.exec();
}

void testMixedSession(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    const QDir folder(directory);
    const QString a = folder.filePath(QStringLiteral("命名 A.room"));
    const QString b = folder.filePath(QStringLiteral("命名 B.cutplay"));
    Project project(er_project_new());
    project->width = 1760;
    save(*project, a);
    project->width = 1024;
    save(*project, b);

    QProcess first;
    first.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--mixed-session"), directory});
    awaitCheckpoint(first);
    first.kill();
    g_assert_true(first.waitForFinished(5000));
    const QStringList originalSlots = sessionSlots(directory);
    g_assert_cmpint(originalSlots.size(), ==, 5);
    const QStringList originalSnapshots = recoveryFiles(directory);

    QProcess second;
    second.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--reclaim-session"), directory});
    awaitCheckpoint(second);
    g_assert_true(sessionSlots(directory) == originalSlots);
    const QStringList reassigned = recoveryFiles(directory);
    g_assert_true(reassigned != originalSnapshots);
    for (const int index : {0, 1, 3}) {
        const QString uuid = originalSlots[index];
        g_assert_cmpint(reassigned.filter(uuid).size(), ==, 1);
    }
    second.kill();
    g_assert_true(second.waitForFinished(5000));

    EditorSessions sessions(directory);
    sessions.restore();
    checkMixedSession(sessions);
    const QString saved = folder.filePath(QStringLiteral("另存为.room"));
    g_assert_true(sessions.saveActive(QUrl::fromLocalFile(saved)));
    g_assert_cmpint(load(saved)->width, ==, 1280);
    g_assert_true(sessionSlots(directory) == originalSlots);
    g_assert_true(sessions.closeTab(0, true));
    g_assert_true(sessions.closeTab(2, true));
    g_assert_true(recoveryFiles(directory).isEmpty());
    g_assert_cmpint(load(a)->width, ==, 1760);
    g_assert_cmpint(load(b)->width, ==, 1024);

    EditorSessions reopened(directory);
    reopened.restore();
    g_assert_cmpint(reopened.tabs().size(), ==, 3);
    g_assert_cmpint(reopened.currentIndex(), ==, 0);
    g_assert_true(reopened.active()->projectUrl() == QUrl::fromLocalFile(saved));
    g_assert_false(reopened.active()->dirty());
}

void testLegacySession(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    const QDir folder(directory);
    const QString a = folder.filePath(QStringLiteral("Legacy A.room"));
    const QString b = folder.filePath(QStringLiteral("Legacy B.room"));
    const Project project = sampleProject(1920);
    save(*project, a);
    save(*project, b);
    {
        QSettings legacy(folder.filePath(QStringLiteral("session.ini")), QSettings::IniFormat);
        legacy.setValue(QStringLiteral("session/files"), QStringList{a, b});
        legacy.setValue(QStringLiteral("session/active"), b);
    }
    killAfterCheckpoint(directory, a);

    EditorSessions sessions(directory);
    sessions.restore();
    g_assert_cmpint(sessions.tabs().size(), ==, 2);
    g_assert_cmpint(sessions.currentIndex(), ==, 1);
    g_assert_true(sessions.active()->projectUrl() == QUrl::fromLocalFile(b));
    g_assert_cmpint(sessionSlots(directory).size(), ==, 2);
    sessions.selectTab(0);
    g_assert_true(sessions.active()->projectUrl() == QUrl::fromLocalFile(a));
    g_assert_true(sessions.active()->dirty());
    g_assert_cmpint(sessions.active()->frameWidth(), ==, 1280);
    g_assert_true(sessions.closeTab(0, true));
}

void testDetachedSlot(const QString &directory)
{
    g_assert_true(QDir().mkpath(directory));
    const QDir folder(directory);
    const QString origin = folder.filePath(QStringLiteral("Reappeared.room"));
    const Project project = sampleProject(1920);
    save(*project, origin);
    killAfterCheckpoint(directory, origin);
    const QString id = QFileInfo(recoveryFiles(directory).first()).completeBaseName().section(u'-', 1);
    // The session records that this earlier recovery was detached from its original file.
    {
        QSettings settings(folder.filePath(QStringLiteral("session.ini")), QSettings::IniFormat);
        settings.setValue(QStringLiteral("session/slots"), QVariantList{
            QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("path"), QString{}}}});
        settings.setValue(QStringLiteral("session/activeSlot"), id);
    }
    EditorSessions sessions(directory);
    sessions.restore();
    g_assert_cmpint(sessions.tabs().size(), ==, 1);
    g_assert_true(sessions.active()->projectUrl().isEmpty());
    g_assert_true(sessions.active()->dirty());
    g_assert_cmpint(sessions.active()->frameWidth(), ==, 1280);
    g_assert_cmpint(load(origin)->width, ==, 1920);
    g_assert_true(sessions.closeTab(0, true));
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    if (arguments.size() == 4 && arguments[1] == QStringLiteral("--crash-writer"))
        return crashWriter(app, arguments[2], arguments[3]);
    if (arguments.size() == 3 && arguments[1] == QStringLiteral("--mixed-session"))
        return mixedSessionWriter(app, arguments[2], false);
    if (arguments.size() == 3 && arguments[1] == QStringLiteral("--reclaim-session"))
        return mixedSessionWriter(app, arguments[2], true);
    QTemporaryDir temporary;
    g_assert_true(temporary.isValid());
    const QDir directory(temporary.path());
    testNamedRecovery(directory.filePath(QStringLiteral("命名工程 恢复")));
    testUntitledRecovery(directory.filePath(QStringLiteral("未命名")));
    testChangedOriginal(directory.filePath(QStringLiteral("外部修改")));
    testAutosave(directory.filePath(QStringLiteral("自动保存")));
    testMixedSession(directory.filePath(QStringLiteral("混合标签")));
    testLegacySession(directory.filePath(QStringLiteral("旧版标签")));
    testDetachedSlot(directory.filePath(QStringLiteral("分离恢复")));
    puts("Qt workspace autosave, crash recovery and restart passed.");
    return EXIT_SUCCESS;
}
