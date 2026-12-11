#ifndef EDITROOM_TEST_QT_MAGIC_FIXTURE_HPP
#define EDITROOM_TEST_QT_MAGIC_FIXTURE_HPP

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QProcess>

inline bool makeMagicAudioVideo(const QString &path)
{
    const auto adjacent = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ffmpeg.exe"));
    const auto ffmpeg = QFileInfo::exists(adjacent) ? adjacent : QStringLiteral("ffmpeg");
    QProcess process;
    using namespace Qt::StringLiterals;
    process.start(ffmpeg, {u"-v"_s, u"error"_s, u"-f"_s, u"lavfi"_s, u"-i"_s,
        u"testsrc2=s=160x90:r=24:d=3"_s, u"-f"_s, u"lavfi"_s, u"-i"_s, u"sine=frequency=520:d=3"_s,
        u"-c:v"_s, u"mpeg4"_s, u"-c:a"_s, u"aac"_s, path});
    if (process.waitForFinished(25000) && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
        return true;
    qWarning().noquote() << process.errorString() << process.readAllStandardError();
    return false;
}

#endif
