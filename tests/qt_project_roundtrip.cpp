// Exercise the public Qt document API, not a replacement JSON serializer.
#include "editor.hpp"
#include "preview.hpp"

#include <QGuiApplication>
#include <QDebug>
#include <QSettings>
#include <QTemporaryDir>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    if (argc != 3)
        return 2;
    QTemporaryDir settings;
    if (!settings.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QCoreApplication::setOrganizationName(QStringLiteral("EditroomProjectTest"));
    QCoreApplication::setApplicationName(QStringLiteral("Roundtrip"));
    EditorController editor(std::make_shared<PreviewStore>());
    if (!editor.openProject(QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1]))) ||
        !editor.saveProject(QUrl::fromLocalFile(QString::fromLocal8Bit(argv[2])))) {
        qCritical() << "Qt document roundtrip failed";
        return 1;
    }
    return 0;
}
