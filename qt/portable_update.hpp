#ifndef EDITROOM_QT_PORTABLE_UPDATE_HPP
#define EDITROOM_QT_PORTABLE_UPDATE_HPP

#include <QByteArray>
#include <QString>
#include <QTemporaryDir>
#include <functional>
#include <memory>

struct QtPortableArchive {
    QString path;
    qint64 bytes;
    QByteArray sha256;
};

struct QtPortableArchiveLimits {
    qint64 expandedBytes = 2LL * 1024 * 1024 * 1024;
    qint64 fileBytes = 512LL * 1024 * 1024;
    int entries = 10000;
};

/* This transaction always creates its own temporary installation. It accepts no live install path.
 * The smoke callback must finish its launched process before returning. */
class QtPortableUpdateFixture final
{
public:
    QtPortableUpdateFixture();
    QString installedDirectory() const;
    QString backupDirectory() const;
    QString stagedDirectory() const;
    bool stage(const QtPortableArchive &source, QString &error, const QtPortableArchiveLimits &limits = {});
    bool apply(const std::function<bool(const QString &)> &smoke, QString &error);

private:
    bool validRoot() const;
    bool retainRecovery(QString &error);

    QTemporaryDir m_root;
    QString m_canonicalRoot;
    std::unique_ptr<QTemporaryDir> m_staging;
};

#endif
