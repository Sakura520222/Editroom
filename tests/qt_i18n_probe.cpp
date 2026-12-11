#include "editor.hpp"
#include "language.hpp"
#ifdef Q_OS_WIN
#include "magic_controller.hpp"
#include "qt_magic_fixture.hpp"
#endif

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QVariant>
#include <algorithm>
#include <cmath>

namespace {
void settle()
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 150) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        QThread::msleep(2);
    }
}

#ifdef Q_OS_WIN
bool waitFor(const auto &ready)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 8000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        QThread::msleep(2);
    }
    return ready();
}
#endif

QJsonArray inspect(QQuickItem *root)
{
    QJsonArray failures;
    const auto visit = [&](const auto &self, QQuickItem *item) -> void {
        if (!item->isVisible() || item->opacity() <= 0 || item->width() <= 0 || item->height() <= 0)
            return;
        const auto text = item->property("text").toString();
        if (!text.isEmpty() && item->property("contentWidth").isValid() &&
            item->property("elide").toInt() == 3 && // Qt Text.ElideNone
            item->property("wrapMode").toInt() == 0 &&
            item->property("contentWidth").toDouble() > item->width() + 2) {
            failures.append(QJsonObject{{QStringLiteral("text"), text},
                {QStringLiteral("width"), item->width()},
                {QStringLiteral("contentWidth"), item->property("contentWidth").toDouble()}});
        }
        for (auto *child : item->childItems())
            self(self, child);
    };
    visit(visit, root);
    return failures;
}

#ifdef Q_OS_WIN
int verifyDarkPopups(QQuickWindow *window, const QString &output)
{
    const auto move = [&](QQuickItem *item) {
        const QPointF position = item->mapToScene({item->width() / 2, item->height() / 2});
        QMouseEvent motion(QEvent::MouseMove, position, window->mapToGlobal(position.toPoint()),
                            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &motion);
        settle();
    };
    const auto key = [&](int which) {
        QKeyEvent press(QEvent::KeyPress, which, Qt::NoModifier);
        QKeyEvent release(QEvent::KeyRelease, which, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
        settle();
    };
    const auto verify = [&](QObject *row, const QString &image) {
        if (!row || !row->property("highlighted").toBool())
            return false;
        auto *background = row->property("background").value<QObject *>();
        auto *label = row->property("contentItem").value<QObject *>();
        if (!background || !label)
            return false;
        const auto fill = background->property("color").value<QColor>();
        const auto text = label->property("color").value<QColor>();
        qInfo() << image << "highlight" << fill.name() << "text" << text.name();
        return fill.isValid() && text.isValid() && fill.lightness() < 100 && text.lightness() > 175 &&
            window->grabWindow().save(QDir(output).filePath(image + QStringLiteral(".png")));
    };
    settle();
    auto *tools = window->findChild<QObject *>(QStringLiteral("toolsMenu"));
    auto *update = window->findChild<QQuickItem *>(QStringLiteral("toolsUpdateItem"));
    if (!tools || !update || !QMetaObject::invokeMethod(tools, "open"))
        return EXIT_FAILURE;
    settle();
    move(update);
    const bool toolsOk = verify(update, QStringLiteral("tools-hover"));
    QMetaObject::invokeMethod(tools, "close");

    auto *magic = window->findChild<QObject *>(QStringLiteral("magicToolButton"));
    auto *provider = window->findChild<QObject *>(QStringLiteral("magicProvider"));
    auto *effort = window->findChild<QQuickItem *>(QStringLiteral("magicEffort"));
    if (!magic || !provider || !effort || !QMetaObject::invokeMethod(magic, "clicked"))
        return EXIT_FAILURE;
    provider->setProperty("currentIndex", 2); // Show the Codex controls without running an external account probe.
    settle();
    auto *popup = effort->property("popup").value<QObject *>();
    effort->forceActiveFocus(Qt::TabFocusReason);
    key(Qt::Key_Space);
    if (!popup || !popup->property("visible").toBool())
        return EXIT_FAILURE;
    settle();
    auto *list = popup->property("contentItem").value<QObject *>();
    const auto delegateAt = [list](int index) {
        QQuickItem *row = nullptr;
        if (list)
            QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
        return row;
    };
    auto *low = delegateAt(1);
    if (!low)
        return EXIT_FAILURE;
    move(low);
    const bool hoverOk = verify(low, QStringLiteral("magic-effort-hover"));
    key(Qt::Key_Down);
    qInfo() << "Magic highlighted index after Down:" << effort->property("highlightedIndex");
    const bool keyboardOk = effort->property("highlightedIndex").toInt() == 2 &&
        verify(delegateAt(2), QStringLiteral("magic-effort-keyboard"));
    qInfo() << "Tools hover, Magic hover, Magic keyboard highlight:" << toolsOk << hoverOk << keyboardOk;
    return toolsOk && hoverOk && keyboardOk ? EXIT_SUCCESS : EXIT_FAILURE;
}
#endif
}

int verifyTranslatedUi(QQuickWindow *window, UiLanguage &language, EditorController &editor,
                       const QString &output)
{
    if (!window || output.isEmpty() || !QDir().mkpath(output))
        return EXIT_FAILURE;
#ifdef Q_OS_WIN
    if (qEnvironmentVariableIsSet("EDITROOM_UI_CHECK_WINDOWS_POPUPS"))
        return verifyDarkPopups(window, output);
#endif
    QJsonArray cases;
    bool ok = true;
    const bool chinese = language.language() == QStringLiteral("zh_CN");
    ok &= editor.status() == (chinese ? QStringLiteral("就绪") : QStringLiteral("Ready"));
    const QString summary = chinese ? QStringLiteral("无法执行操作。") : QStringLiteral("Operation failed.");
    const CoreError diagnostic(g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "UNTRANSLATED_DIAGNOSTIC"));
    const auto failure = coreFailure(diagnostic.get(), summary);
    ok &= failure == summary + QLatin1Char(' ') + (chinese
        ? QStringLiteral("找不到文件或资源。") : QStringLiteral("The file or resource could not be found."));
    ok &= externalFailure(QStringLiteral("UNTRANSLATED_DIAGNOSTIC"), summary) == summary;
    // Test persistence without changing the user's real settings.
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    const auto original = language.language();
    language.setLanguage(QStringLiteral("invalid"));
    ok &= language.language() == original;
    language.setLanguage(chinese ? QStringLiteral("en_US") : QStringLiteral("zh_CN"));
    ok &= language.restartRequired();
    ok &= QSettings().value(QStringLiteral("interface/language")).toString() == language.language();
    language.setLanguage(original);
    ok &= !language.restartRequired();
    const QByteArray override = qgetenv("EDITROOM_LANGUAGE");
    qunsetenv("EDITROOM_LANGUAGE");
    {
        UiLanguage restarted;
        ok &= restarted.language() == original && !restarted.restartRequired();
    }
    qputenv("EDITROOM_LANGUAGE", override);

    const auto capture = [&](const QString &name) {
        settle();
        const auto failures = inspect(window->contentItem());
        const QString file = QDir(output).filePath(language.language() + QStringLiteral("-%1-%2x%3.png")
            .arg(name).arg(window->width()).arg(window->height()));
        const bool saved = window->grabWindow().save(file);
        cases.append(QJsonObject{{QStringLiteral("case"), name}, {QStringLiteral("screenshot"), file},
            {QStringLiteral("width"), window->width()}, {QStringLiteral("height"), window->height()},
            {QStringLiteral("unwrappedOverflow"), failures}});
        ok &= saved && failures.isEmpty();
    };
#ifdef Q_OS_WIN
    const auto magicMedia = settings.filePath(QStringLiteral("预演 magic with audio.mp4"));
    ok &= makeMagicAudioVideo(magicMedia);
    const auto magicProject = settings.filePath(QStringLiteral("预演 工程.room"));
    {
        Project room(er_project_new());
        auto *history = json_array_new();
        auto *entry = json_object_new();
        json_object_set_string_member(entry, "text", "Use @playhead");
        json_object_set_string_member(entry, "tab", "claude");
        json_object_set_double_member(entry, "date", 818445600);
        json_array_add_object_element(history, entry);
        er_project_set_magic_history(room.get(), history);
        json_array_unref(history);
        ok &= er_project_save(room.get(), magicProject.toUtf8().constData(), nullptr);
    }
#endif
    for (const QSize size : {QSize{1280, 800}, QSize{860, 560}}) {
        window->resize(size);
        capture(QStringLiteral("main"));
        for (const QString &name : {QStringLiteral("settingsDialog"), QStringLiteral("exportDialog"),
             QStringLiteral("exportQueueDialog"), QStringLiteral("captionsDialog"),
             QStringLiteral("sequenceDialog"), QStringLiteral("updatesDialog")}) {
            auto *dialog = window->findChild<QObject *>(name);
            if (!dialog || !QMetaObject::invokeMethod(dialog, "open")) {
                ok = false;
                continue;
            }
            if (name == QStringLiteral("settingsDialog"))
                ok &= dialog->property("title").toString() ==
                    (chinese ? QStringLiteral("设置") : QStringLiteral("Settings"));
            capture(name);
            ok &= QMetaObject::invokeMethod(dialog, "close");
        }
#ifdef Q_OS_WIN
        auto *magicButton = window->findChild<QObject *>(QStringLiteral("magicToolButton"));
        auto *magicDialog = window->findChild<QObject *>(QStringLiteral("magicDialog"));
        auto *prepare = window->findChild<QObject *>(QStringLiteral("magicRun"));
        auto *preview = window->findChild<QObject *>(QStringLiteral("magicPreview"));
        auto *provider = window->findChild<QObject *>(QStringLiteral("magicProvider"));
        auto *request = window->findChild<QObject *>(QStringLiteral("magicRequest"));
        auto *references = window->findChild<QObject *>(QStringLiteral("magicReferences"));
        auto *history = window->findChild<QObject *>(QStringLiteral("magicHistory"));
        auto *play = window->findChild<QObject *>(QStringLiteral("magicPlay"));
        auto *undo = window->findChild<QObject *>(QStringLiteral("magicUndo"));
        auto *redo = window->findChild<QObject *>(QStringLiteral("magicRedo"));
        auto *reconnect = window->findChild<QObject *>(QStringLiteral("magicReopenAudio"));
        if (magicButton && magicDialog && prepare && preview && provider && request && references &&
            history && play && undo && redo && reconnect && QFile::exists(magicMedia)) {
            ok &= editor.openProject(QUrl::fromLocalFile(magicProject));
            editor.importMedia({QUrl::fromLocalFile(magicMedia)});
            ok &= waitFor([&] { return !editor.importing() && editor.assets().size() == 1; });
            ok &= QMetaObject::invokeMethod(magicButton, "clicked");
            settle();
            ok &= magicDialog->property("visible").toBool();
            provider->setProperty("currentIndex", 1);
            settle();
            ok &= history->property("count").toInt() == 1 &&
                QMetaObject::invokeMethod(history, "activated", Q_ARG(int, 0)) &&
                request->property("text") == QStringLiteral("Use @playhead");
            request->setProperty("text", QStringLiteral("Use @pl"));
            request->setProperty("cursorPosition", 7);
            ok &= references->property("count").toInt() == 1 &&
                QMetaObject::invokeMethod(references, "activated", Q_ARG(int, 0)) &&
                request->property("text") == QStringLiteral("Use @playhead ");
            capture(QStringLiteral("magicRequest"));
            provider->setProperty("currentIndex", 0);
            request->setProperty("text", QString{});
            ok &= QMetaObject::invokeMethod(prepare, "clicked");
            ok &= waitFor([&] { return editor.magic()->phase() == MagicController::Review &&
                preview->property("status").toInt() == 1; }); // QML Image.Ready
            ok &= editor.duration() == 0 && editor.undoSteps() == 0;
            capture(QStringLiteral("magicDraft"));
            ok &= QMetaObject::invokeMethod(undo, "clicked") && !prepare->property("enabled").toBool() &&
                  editor.magic()->duration() == 0;
            ok &= QMetaObject::invokeMethod(redo, "clicked") && prepare->property("enabled").toBool();
            ok &= QMetaObject::invokeMethod(play, "clicked");
            ok &= waitFor([&] { return editor.magic()->playing() && editor.magic()->time() > 0.12; });
            ok &= QMetaObject::invokeMethod(reconnect, "clicked");
            ok &= waitFor([&] { return editor.magic()->playing() && editor.magic()->time() > 0.25; });
            if (size.width() > 900) {
                ok &= QMetaObject::invokeMethod(prepare, "clicked") && editor.duration() > 0 && editor.undoSteps() == 1;
                settle();
                ok &= QMetaObject::invokeMethod(magicButton, "clicked");
                const auto title = chinese ? QStringLiteral("添加标题“全新预演”在结尾")
                                           : QStringLiteral("Add title “Fresh preview” at the end");
                request->setProperty("text", title);
                const auto clipCount = [&] {
                    qsizetype total = 0;
                    for (const auto &track : editor.tracks())
                        total += track.toMap().value(QStringLiteral("clips")).toList().size();
                    return total;
                };
                const auto originalClips = clipCount();
                ok &= QMetaObject::invokeMethod(prepare, "clicked");
                ok &= waitFor([&] { return editor.magic()->phase() == MagicController::Review &&
                    preview->property("status").toInt() == 1; });
                ok &= editor.magic()->clipCount() == originalClips + 1 && clipCount() == originalClips;
                editor.magic()->seek(editor.magic()->time() + 0.45);
                capture(QStringLiteral("magicTitle"));
                ok &= QMetaObject::invokeMethod(prepare, "clicked") && editor.undoSteps() == 2 &&
                    clipCount() == originalClips + 1;
                editor.undo();
                ok &= clipCount() == originalClips;
                editor.undo();
            } else {
                ok &= QMetaObject::invokeMethod(magicDialog, "close");
            }
            settle();
            ok &= editor.magic()->phase() == MagicController::Idle && editor.duration() == 0 && editor.undoSteps() == 0;
            editor.newProject();
        } else {
            ok = false;
        }
#endif
        auto *properties = window->findChild<QObject *>(QStringLiteral("clipPropertiesDialog"));
        auto *tabs = window->findChild<QObject *>(QStringLiteral("clipPropertiesTabs"));
        auto *scroll = window->findChild<QObject *>(QStringLiteral("clipPropertiesScroll"));
        auto *scrollBar = window->findChild<QQuickItem *>(QStringLiteral("clipPropertiesScrollBar"));
        auto *hint = window->findChild<QQuickItem *>(QStringLiteral("clipPropertiesScrollHint"));
        auto *edge = window->findChild<QQuickItem *>(QStringLiteral("clipPropertiesScrollEdge"));
        if (!properties || !tabs || !scroll || !scrollBar || !hint || !edge) {
            ok = false;
            continue;
        }
        for (bool title : {false, true}) {
            editor.addGeneratedClip(title);
            const auto id = editor.selectedClipId();
            if (!title) {
                ok &= editor.applyClipProperties(id, {{QStringLiteral("effects"), QVariantMap{
                    {QStringLiteral("mask"), QVariantMap{{QStringLiteral("enabled"), true}}},
                    {QStringLiteral("chroma"), QVariantMap{{QStringLiteral("enabled"), true}}},
                    {QStringLiteral("shadow"), QVariantMap{{QStringLiteral("enabled"), true}}}}}});
            } else {
                ok &= editor.applyClipProperties(id, {{QStringLiteral("style"), QVariantMap{
                    {QStringLiteral("outline"), true}, {QStringLiteral("shadow"), true}}}});
            }
            ok &= QMetaObject::invokeMethod(properties, "openFor", Q_ARG(QVariant, QVariant(id)));
            settle();
            ok &= properties->property("visible").toBool();
            ok &= std::abs(properties->property("height").toDouble() - std::min(565, window->height() - 20)) < 1;
            for (int page = 0; page < tabs->property("count").toInt(); ++page) {
                tabs->setProperty("currentIndex", page);
                settle();
                auto *flickable = qobject_cast<QQuickItem *>(scroll->property("contentItem").value<QObject *>());
                if (!flickable) {
                    ok = false;
                    continue;
                }
                // Switching pages must not keep the previous page's bottom offset.
                ok &= std::abs(flickable->property("contentY").toDouble()) < 1;
                ok &= flickable->clip() && flickable->height() > 40;
                const auto name = QStringLiteral("clip-%1-%2").arg(title ? QStringLiteral("title") : QStringLiteral("solid"),
                    properties->property("page").toString());
                capture(name);
                const double bottom = flickable->property("contentHeight").toDouble() - flickable->property("height").toDouble();
                if (bottom > 1) {
                    ok &= scrollBar->isVisible() && scrollBar->property("interactive").toBool();
                    ok &= hint->isVisible() && edge->isVisible();
                    ok &= hint->property("text").toString().endsWith(QChar(0x2193));
                    const auto viewportBottom = flickable->mapToScene(QPointF(0, flickable->height())).y();
                    ok &= hint->mapToScene(QPointF{}).y() >= viewportBottom;
                    const auto viewportRight = flickable->mapToScene(QPointF(flickable->width(), 0)).x();
                    ok &= scrollBar->mapToScene(QPointF{}).x() >= viewportRight;
                    flickable->setProperty("contentY", bottom);
                    capture(name + QStringLiteral("-bottom"));
                    ok &= std::abs(flickable->property("contentY").toDouble() - bottom) < 1;
                    ok &= hint->property("text").toString().endsWith(QChar(0x2191));
                }
            }
            ok &= QMetaObject::invokeMethod(properties, "close");
            editor.newProject();
        }
        ok &= !editor.openProject(QUrl::fromLocalFile(settings.filePath(QStringLiteral("missing.room"))));
        ok &= editor.status().startsWith(chinese ? QStringLiteral("无法打开") : QStringLiteral("Could not open"));
        capture(QStringLiteral("file-error"));
        editor.newProject();
    }
    QFile result(QDir(output).filePath(language.language() + QStringLiteral(".json")));
    if (!result.open(QIODevice::WriteOnly))
        return EXIT_FAILURE;
    result.write(QJsonDocument(QJsonObject{{QStringLiteral("language"), language.language()},
        {QStringLiteral("passed"), ok}, {QStringLiteral("cases"), cases}}).toJson());
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
