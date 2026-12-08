#include "portable_update.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <archive.h>
#include <archive_entry.h>

namespace {
void check(bool success, const QString &detail)
{
    if (!success)
        qFatal("%s", qPrintable(detail));
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), path + QStringLiteral(" could not be opened."));
    return file.readAll();
}

void writeFile(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    check(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(contents) == contents.size(),
          path + QStringLiteral(" could not be written."));
}

struct Entry {
    QByteArray path;
    QByteArray data;
    unsigned type = AE_IFREG;
    QByteArray link{};
};

QtPortableArchive zip(const QString &path, const QList<Entry> &entries)
{
    std::unique_ptr<struct archive, decltype(&archive_write_free)> writer(archive_write_new(), archive_write_free);
    check(bool(writer) && archive_write_set_format_zip(writer.get()) == ARCHIVE_OK &&
          archive_write_zip_set_compression_store(writer.get()) == ARCHIVE_OK &&
          archive_write_open_filename_w(writer.get(), path.toStdWString().c_str()) == ARCHIVE_OK,
          QStringLiteral("Could not create the ZIP fixture."));
    for (const Entry &value : entries) {
        std::unique_ptr<struct archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
        check(bool(entry), QStringLiteral("Could not allocate the ZIP fixture entry."));
        archive_entry_set_pathname_utf8(entry.get(), value.path.constData());
        archive_entry_set_filetype(entry.get(), value.type);
        archive_entry_set_perm(entry.get(), value.type == AE_IFREG ? 0644 : 0755);
        archive_entry_set_size(entry.get(), value.data.size());
        if (!value.link.isEmpty())
            archive_entry_set_symlink_utf8(entry.get(), value.link.constData());
        check(archive_write_header(writer.get(), entry.get()) == ARCHIVE_OK,
              QStringLiteral("Could not write a ZIP fixture header."));
        if (!value.data.isEmpty())
            check(archive_write_data(writer.get(), value.data.constData(), value.data.size()) == value.data.size(),
                  QStringLiteral("Could not write a ZIP fixture member."));
    }
    check(archive_write_close(writer.get()) == ARCHIVE_OK, QStringLiteral("Could not close the ZIP fixture."));
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    check(file.open(QIODevice::ReadOnly) && hash.addData(&file), QStringLiteral("Could not read the ZIP fixture."));
    return {path, file.size(), hash.result().toHex()};
}

QtPortableArchive upgradeArchive(const QTemporaryDir &fixtures)
{
    const QDir binaries(QLibraryInfo::path(QLibraryInfo::BinariesPath));
    const QDir plugins(QLibraryInfo::path(QLibraryInfo::PluginsPath));
    return zip(fixtures.filePath(QStringLiteral("升级.zip")), {
        {"Editroom/", {}, AE_IFDIR, {}},
        {"Editroom/bin/editroom_qt.exe", readFile(QCoreApplication::applicationFilePath())},
        {"Editroom/bin/Qt6Core.dll", readFile(binaries.filePath(QStringLiteral("Qt6Core.dll")))},
        {"Editroom/bin/platforms/qwindows.dll", readFile(plugins.filePath(QStringLiteral("platforms/qwindows.dll")))},
        {"Editroom/bin/qt.conf", "[Paths]\nPrefix=.\nPlugins=.\n"},
        {"Editroom/lib/mlt/", {}, AE_IFDIR, {}},
        {"Editroom/share/mlt/", {}, AE_IFDIR, {}},
        {"Editroom/version.txt", "new"},
    });
}

void seedOldInstall(const QtPortableUpdateFixture &fixture)
{
    check(QDir().mkdir(fixture.installedDirectory()), QStringLiteral("Could not create the old fixture."));
    const QDir old(fixture.installedDirectory());
    writeFile(old.filePath(QStringLiteral("version.txt")), "old");
    writeFile(old.filePath(QStringLiteral("old-only.txt")), "keep if rollback");
}

bool run(const QString &executable, const QStringList &arguments, const QProcessEnvironment &environment,
         bool reportFailure = false)
{
    QProcess process;
    process.setWorkingDirectory(QFileInfo(executable).absolutePath());
    process.setProcessEnvironment(environment);
    process.start(executable, arguments);
    if (!process.waitForStarted() || !process.waitForFinished(15000)) {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished();
        }
        if (reportFailure)
            qWarning().noquote() << process.errorString() << process.readAllStandardError();
        return false;
    }
    const bool success = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    if (!success && reportFailure)
        qWarning().noquote() << process.exitCode() << process.readAllStandardError();
    return success;
}

bool launch(const QString &executable, const QString &expected)
{
    return run(executable, {QStringLiteral("--fixture-probe"), expected}, QProcessEnvironment::systemEnvironment());
}

bool smokeWindowsPackage(const QString &executable, const QString &project)
{
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    const QString system = environment.value(QStringLiteral("SystemRoot"));
    if (system.isEmpty())
        return false;
    environment.insert(QStringLiteral("PATH"), QDir(system).filePath(QStringLiteral("System32")) + u';' + system);
    for (const auto &name : {"MSYSTEM", "MLT_REPOSITORY", "MLT_DATA", "MLT_PROFILES_PATH", "QTDIR",
                            "QML_IMPORT_PATH", "QML2_IMPORT_PATH", "QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH"})
        environment.remove(QString::fromLatin1(name));
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("windows"));
    environment.insert(QStringLiteral("QT_QUICK_BACKEND"), QStringLiteral("software"));
    environment.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
    QStringList arguments{QStringLiteral("--smoke-test")};
    if (!project.isEmpty())
        arguments.append(project);
    return run(executable, arguments, environment, true);
}

void testSwap(const QtPortableArchive &archive)
{
    QtPortableUpdateFixture success;
    seedOldInstall(success);
    QString error;
    check(success.stage(archive, error), error);
    check(readFile(QDir(success.stagedDirectory()).filePath("version.txt")) == "new",
          QStringLiteral("The validated stage does not contain the new version."));
    check(success.apply([](const QString &executable) { return launch(executable, QStringLiteral("new")); }, error), error);
    check(readFile(QDir(success.installedDirectory()).filePath("version.txt")) == "new" &&
          readFile(QDir(success.backupDirectory()).filePath("version.txt")) == "old" &&
          readFile(QDir(success.backupDirectory()).filePath("old-only.txt")) == "keep if rollback",
          QStringLiteral("The new launch or the old backup is missing."));

    QtPortableUpdateFixture failure;
    seedOldInstall(failure);
    check(failure.stage(archive, error), error);
    check(!failure.apply([](const QString &executable) { return launch(executable, QStringLiteral("wrong")); }, error) &&
          error.contains(QStringLiteral("restored")) && !QFileInfo::exists(failure.backupDirectory()) &&
          readFile(QDir(failure.installedDirectory()).filePath("version.txt")) == "old" &&
          readFile(QDir(failure.installedDirectory()).filePath("old-only.txt")) == "keep if rollback",
          QStringLiteral("The failed launch did not restore the old installation."));
    qInfo("Verified an actual temporary-directory upgrade, child launch and rollback.");
}

void reject(const QtPortableArchive &archive, const QString &reason, const QtPortableArchiveLimits &limits = {})
{
    QtPortableUpdateFixture fixture;
    seedOldInstall(fixture);
    QString error;
    check(!fixture.stage(archive, error, limits) && error.contains(reason) && fixture.stagedDirectory().isEmpty() &&
          !QFileInfo::exists(fixture.backupDirectory()) &&
          readFile(QDir(fixture.installedDirectory()).filePath("version.txt")) == "old",
          QStringLiteral("Invalid archive was accepted or affected the old fixture. %1").arg(error));
}

void testRejected(const QTemporaryDir &fixtures, const QtPortableArchive &archive)
{
    QtPortableArchive wrongDigest = archive;
    wrongDigest.sha256 = QByteArray(64, '0');
    reject(wrongDigest, QStringLiteral("SHA-256"));

    const QString sentinel = fixtures.filePath(QStringLiteral("outside.txt"));
    writeFile(sentinel, "untouched");
    reject(zip(fixtures.filePath("escape.zip"), {
        {"Editroom/../../outside.txt", "overwritten"},
    }), QStringLiteral("unsafe or duplicate path"));
    check(readFile(sentinel) == "untouched", QStringLiteral("A traversal modified the outside sentinel."));
    reject(zip(fixtures.filePath("absolute.zip"), {
        {QDir::fromNativeSeparators(sentinel).toUtf8(), "overwritten"},
    }), QStringLiteral("unsafe or duplicate path"));
    reject(zip(fixtures.filePath("link.zip"), {
        {"Editroom/bin/link", {}, AE_IFLNK, sentinel.toUtf8()},
    }), QStringLiteral("unsupported type"));
    reject(zip(fixtures.filePath("duplicate.zip"), {
        {"Editroom/bin/file.txt", "first"},
        {"Editroom/bin/file.txt", "second"},
    }), QStringLiteral("unsafe or duplicate path"));
    reject(zip(fixtures.filePath("aliased.zip"), {
        {"Editroom/Bin/first", "x"},
        {"Editroom/bin/second", "y"},
    }), QStringLiteral("unsafe or duplicate path"));
    reject(zip(fixtures.filePath("device.zip"), {
        {"Editroom/bin/CON.txt", "x"},
    }), QStringLiteral("unsafe or duplicate path"));
    reject(zip(fixtures.filePath("stream.zip"), {
        {"Editroom/bin/main:alternate", "x"},
    }), QStringLiteral("unsafe or duplicate path"));
    reject(zip(fixtures.filePath("trailing.zip"), {
        {"Editroom/bin/file. ", "x"},
    }), QStringLiteral("unsafe or duplicate path"));
    const QByteArray original = "portable update CRC fixture";
    const QtPortableArchive unmodified = zip(fixtures.filePath("crc.zip"), {{"Editroom/bin/crc.txt", original}});
    QByteArray damaged = readFile(unmodified.path);
    const qsizetype offset = damaged.indexOf(original);
    check(offset >= 0, QStringLiteral("Could not find the stored ZIP member to corrupt."));
    damaged[offset] = '!';
    const QString corruptPath = fixtures.filePath("damaged-crc.zip");
    writeFile(corruptPath, damaged);
    reject({corruptPath, damaged.size(), QCryptographicHash::hash(damaged, QCryptographicHash::Sha256).toHex()},
           QStringLiteral("extract and verify"));
    QByteArray inconsistent = readFile(unmodified.path);
    inconsistent[8] = 14; // A different method in the local header must fail before decompression.
    const QString inconsistentPath = fixtures.filePath("mismatched-method.zip");
    writeFile(inconsistentPath, inconsistent);
    reject({inconsistentPath, inconsistent.size(),
            QCryptographicHash::hash(inconsistent, QCryptographicHash::Sha256).toHex()},
           QStringLiteral("invalid or oversized ZIP directory"));
    reject(archive, QStringLiteral("oversized ZIP directory"), {2LL * 1024 * 1024 * 1024, 512LL * 1024 * 1024, 1});
    reject(archive, QStringLiteral("unsupported type or size"), {64, 64, 10000});
    check(readFile(sentinel) == "untouched", QStringLiteral("A rejected archive modified the outside sentinel."));
    qInfo("Rejected traversal, absolute paths, links, duplicates, aliases, devices, streams, and size limits.");
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    if (arguments.size() == 3 && arguments[1] == QStringLiteral("--fixture-probe")) {
        const QDir install(QCoreApplication::applicationDirPath() + QStringLiteral("/.."));
        return readFile(install.filePath(QStringLiteral("version.txt"))) == arguments[2].toUtf8() ? 0 : 1;
    }
    const bool archiveOnly = arguments.size() == 4;
    const bool smokeArchive = (arguments.size() == 5 || arguments.size() == 6) &&
        arguments[4] == QStringLiteral("--smoke");
    if ((archiveOnly || smokeArchive) && arguments[1] == QStringLiteral("--archive")) {
        QtPortableUpdateFixture fixture;
        QString error;
        const QtPortableArchive source{arguments[2], QFileInfo(arguments[2]).size(), arguments[3].toLatin1()};
        check(fixture.stage(source, error), error);
        if (smokeArchive) {
            seedOldInstall(fixture);
            const QString project = arguments.size() == 6 ? QFileInfo(arguments[5]).absoluteFilePath() : QString{};
            check(fixture.apply([&](const QString &path) { return smokeWindowsPackage(path, project); }, error), error);
            qInfo("Swapped and launched the verified Windows Qt archive in a temporary fixture with a system-only PATH.");
        }
        qInfo("Verified placement and Windows x64 layout for %lld archive bytes.", static_cast<long long>(source.bytes));
        return 0;
    }
    check(arguments.size() == 1,
          QStringLiteral("Usage: editroom_qt_portable_update_test [--archive ZIP SHA256 [--smoke [PROJECT]]]"));
    const QTemporaryDir fixtures;
    check(fixtures.isValid(), QStringLiteral("Could not create the archive fixtures."));
    const QtPortableArchive archive = upgradeArchive(fixtures);
    testSwap(archive);
    testRejected(fixtures, archive);
    return 0;
}
