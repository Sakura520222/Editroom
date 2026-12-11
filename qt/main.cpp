#include "editor.hpp"
#include "editor_sessions.hpp"
#include "platform_open.hpp"
#include "preview.hpp"
#include "updates.hpp"
#include "language.hpp"
#include "command_line.hpp"

extern "C" {
#include "audio_waveform.h"
}

#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QWindow>
#include <algorithm>

#ifdef ER_UI_TESTING
int verifyTranslatedUi(QQuickWindow *window, UiLanguage &language, EditorController &editor,
                       const QString &output);
#endif

#ifdef Q_OS_MACOS
#include <mach-o/dyld.h>

namespace {

void configureMacBundleMedia()
{
    QByteArray executable(1024, '\0');
    uint32_t length = uint32_t(executable.size());
    if (_NSGetExecutablePath(executable.data(), &length) != 0) {
        executable.resize(length);
        if (_NSGetExecutablePath(executable.data(), &length) != 0)
            return;
    }
    const QFileInfo program(QFileInfo(QFile::decodeName(executable.constData())).canonicalFilePath());
    QDir contents = program.dir();
    if (contents.dirName() != QStringLiteral("MacOS") || !contents.cdUp() ||
        contents.dirName() != QStringLiteral("Contents") ||
        !contents.absolutePath().endsWith(QStringLiteral(".app/Contents")))
        return;
    const QString modules = contents.filePath(QStringLiteral("PlugIns/mlt"));
    const QString data = contents.filePath(QStringLiteral("Resources/mlt"));
    const QString profiles = QDir(data).filePath(QStringLiteral("profiles"));
    if (!QDir(modules).exists() || !QDir(profiles).exists())
        return;

    // Set these before the first media graph or any Qt worker thread. Explicit
    // paths from the development environment still take precedence.
    if (qEnvironmentVariableIsEmpty("MLT_REPOSITORY"))
        qputenv("MLT_REPOSITORY", QFile::encodeName(modules));
    if (qEnvironmentVariableIsEmpty("MLT_DATA"))
        qputenv("MLT_DATA", QFile::encodeName(data));
    if (qEnvironmentVariableIsEmpty("MLT_PROFILES_PATH"))
        qputenv("MLT_PROFILES_PATH", QFile::encodeName(profiles));
    const QString imageLoaders = contents.filePath(QStringLiteral("Resources/pixbuf/loaders.cache"));
    if (qEnvironmentVariableIsEmpty("GDK_PIXBUF_MODULE_FILE") && QFileInfo(imageLoaders).isFile())
        qputenv("GDK_PIXBUF_MODULE_FILE", QFile::encodeName(imageLoaders));
}

} // namespace
#endif

int main(int argc, char **argv)
{
    if (const auto result = runEditroomCommand(argc, argv))
        return *result;
#ifdef Q_OS_MACOS
    configureMacBundleMedia();
#endif
    QCoreApplication::setApplicationName(QStringLiteral("Editroom"));
    QCoreApplication::setOrganizationName(QStringLiteral("Editroom"));
    if (std::any_of(argv + 1, argv + argc, [](const char *arg) { return QByteArrayView(arg) == "--smoke-test"; }))
        QStandardPaths::setTestModeEnabled(true);
    configureGuiDiagnostics();
    QGuiApplication app(argc, argv);
#ifdef Q_OS_WIN
    app.setWindowIcon(QIcon(QStringLiteral(":/editroom-brand/icon.png")));
#endif
    UiLanguage language;
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption smokeTest(QStringLiteral("smoke-test"), QObject::tr("Verify the editor window and exit."));
    const QCommandLineOption smokePlayback(QStringLiteral("smoke-playback"),
                                           QObject::tr("Verify playback on the project supplied to --smoke-test."));
    parser.addOption(smokeTest);
    parser.addOption(smokePlayback);
#ifdef ER_UI_TESTING
    const QCommandLineOption uiTest(QStringLiteral("ui-test-output"),
                                    QStringLiteral("Write UI validation evidence (requires --smoke-test)."),
                                    QStringLiteral("directory"));
    parser.addOption(uiTest);
#endif
    parser.addPositionalArgument(QStringLiteral("files"), QObject::tr("Editroom projects or media to open."),
                                 QStringLiteral("[files...]"));
    parser.process(app);

    QStringList files;
    for (const QString &path : parser.positionalArguments())
        files.append(QFileInfo(path).absoluteFilePath());
    const bool smoke = parser.isSet(smokeTest);
    const bool testPlayback = parser.isSet(smokePlayback);
#ifdef ER_UI_TESTING
    if (parser.isSet(uiTest) && !smoke)
        return EXIT_FAILURE;
#endif
    if (testPlayback && (!smoke || files.isEmpty()))
        return EXIT_FAILURE;
    const QString config = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    PlatformOpen fileRequests;
    if (!smoke) {
        QString error;
        switch (fileRequests.start(config, files, &error)) {
        case PlatformOpen::Result::Forwarded:
            return EXIT_SUCCESS;
        case PlatformOpen::Result::Error:
            qCritical().noquote() << error;
            return EXIT_FAILURE;
        case PlatformOpen::Result::Primary:
            app.installEventFilter(&fileRequests);
            break;
        }
        const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (!cache.isEmpty()) {
            const auto waveforms = QDir(cache).filePath(QStringLiteral("waveforms")).toUtf8();
            er_audio_waveform_set_cache_directory(waveforms.constData());
        }
    }
    EditorSessions sessions({}, !smoke);
    sessions.restore();
    QtUpdates updater(config.isEmpty() || smoke ? QString{} :
                       QDir(config).filePath(QStringLiteral("updates.ini")));
    QQmlApplicationEngine engine;
    engine.setUiLanguage(language.language().replace(u'_', u'-'));
    engine.rootContext()->setContextProperty(QStringLiteral("editorSessions"), &sessions);
    engine.rootContext()->setContextProperty(QStringLiteral("editor"), sessions.active());
    engine.rootContext()->setContextProperty(QStringLiteral("updates"), &updater);
    engine.rootContext()->setContextProperty(QStringLiteral("platformOpen"), &fileRequests);
    engine.rootContext()->setContextProperty(QStringLiteral("uiLanguage"), &language);
    engine.addImageProvider(QStringLiteral("preview"), new PreviewProvider(sessions.previews()));
    engine.loadFromModule(QStringLiteral("Editroom"), QStringLiteral("Main"));
    auto *window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QWindow *>(engine.rootObjects().first());
    if (!window)
        return EXIT_FAILURE;

#ifdef ER_UI_TESTING
    if (parser.isSet(uiTest))
        return verifyTranslatedUi(qobject_cast<QQuickWindow *>(window), language, *sessions.active(),
                                  parser.value(uiTest));
#endif

    const bool inputsOpened = openExternalFiles(sessions, files, true);
    auto *editor = sessions.active();
    if (smoke) {
        if (!window->isVisible() || !inputsOpened || (testPlayback && editor->duration() < 0.25))
            return EXIT_FAILURE;
        // Auto-quit only after a settled frame. The playback variant also
        // waits for consumer-driven time to advance on the real project.
        bool started = false;
        bool finished = false;
        bool framePresented = false;
        QObject smokeLifetime;
        const auto complete = [&app, editor, window, hasInputs = !files.isEmpty(),
                               testPlayback, &started, &finished, &framePresented] {
            if (finished || !framePresented)
                return;
            if (editor->importing() || (editor->duration() != 0 && editor->previewSource().isEmpty()))
                return;
            if (testPlayback) {
                if (!started) {
                    started = true;
                    editor->togglePlayback();
                }
                if (!editor->playing() || editor->time() < 0.1)
                    return;
            }
            finished = true;
            const bool opened = !hasInputs || !editor->projectUrl().isEmpty() || !editor->assets().isEmpty();
            qInfo().noquote() << "Qt smoke passed: platform=" + QGuiApplication::platformName()
                             << "visible=" << window->isVisible() << "exposed=" << window->isExposed()
                             << "size=" << window->size() << "frameSwapped=" << framePresented
                             << "inputsOpened=" << opened << "playback=" << testPlayback;
            QTimer::singleShot(75, &app, [&app, opened] { app.exit(opened ? EXIT_SUCCESS : EXIT_FAILURE); });
        };
        auto *quickWindow = qobject_cast<QQuickWindow *>(window);
        if (!quickWindow)
            return EXIT_FAILURE;
        QObject::connect(quickWindow, &QQuickWindow::frameSwapped, &smokeLifetime, [&framePresented, complete] {
            framePresented = true;
            complete();
        }, Qt::QueuedConnection);
        QObject::connect(editor, &EditorController::previewChanged, &smokeLifetime, complete);
        QObject::connect(editor, &EditorController::importingChanged, &smokeLifetime, complete);
        if (testPlayback)
            QObject::connect(editor, &EditorController::timeChanged, &smokeLifetime, complete);
        QTimer::singleShot(10000, &app, [&app] { app.exit(EXIT_FAILURE); });
        complete();
        return app.exec();
    } else {
        QObject::connect(&app, &QGuiApplication::applicationStateChanged, &sessions,
            [&sessions](Qt::ApplicationState state) {
                if (state == Qt::ApplicationActive && sessions.active())
                    sessions.active()->refreshMedia();
            });
        fileRequests.setHandler([&sessions, window = QPointer<QWindow>(window)](const QStringList &paths, bool atLaunch) {
            openExternalFiles(sessions, paths, atLaunch);
            if (!window)
                return;
            window->setWindowStates(window->windowStates() & ~Qt::WindowMinimized);
            window->show();
            window->raise();
            window->requestActivate();
        });
        editor->startMcp();
        updater.start();
    }
    return app.exec();
}
