#include "portable_update.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QObject>
#include <QSaveFile>
#include <QStringList>
#include <QtEndian>
#include <archive.h>
#include <archive_entry.h>
#include <algorithm>
#include <array>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
constexpr qint64 maxZipBytes = 2LL * 1024 * 1024 * 1024;
constexpr qint64 maxDirectoryBytes = 16LL * 1024 * 1024;
constexpr int maxCommentBytes = 65535;
constexpr int endRecordBytes = 22;
constexpr int memberRecordBytes = 46;
constexpr int localHeaderBytes = 30;
const QString bundleName = QStringLiteral("Editroom");
const QString editorPath = QStringLiteral("bin/editroom_qt.exe");

bool fail(QString &error, const QString &message)
{
    error = message;
    return false;
}

bool ordinaryPath(const QString &path, bool directory)
{
    const QFileInfo info(path);
    if ((directory ? !info.isDir() : !info.isFile()) || info.isSymbolicLink() || info.isJunction())
        return false;
#ifdef Q_OS_WIN
    QString native = QDir::toNativeSeparators(info.absoluteFilePath());
    if (native.startsWith(QStringLiteral("\\\\")))
        native = QStringLiteral("\\\\?\\UNC\\") + native.mid(2);
    else
        native.prepend(QStringLiteral("\\\\?\\"));
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<const wchar_t *>(native.utf16()));
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;
#endif
    return true;
}

bool pathExists(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymbolicLink() || info.isJunction();
}

bool verifiedSnapshot(const QtPortableArchive &source, const QString &destination, QString &error)
{
    if (source.bytes < endRecordBytes || source.bytes > maxZipBytes || source.sha256.size() != 64 ||
        QByteArray::fromHex(source.sha256).toHex() != source.sha256.toLower() ||
        !ordinaryPath(source.path, false))
        return fail(error, QObject::tr("Invalid portable update archive or checksum."));
    QFile input(source.path);
    QSaveFile snapshot(destination);
    snapshot.setDirectWriteFallback(false);
    if (!input.open(QIODevice::ReadOnly) || input.size() != source.bytes || !snapshot.open(QIODevice::WriteOnly))
        return fail(error, QObject::tr("Could not snapshot the expected update archive."));

    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 copied = 0;
    while (copied < source.bytes) {
        const QByteArray bytes = input.read(std::min(qint64(256 * 1024), source.bytes - copied));
        if (bytes.isEmpty() || snapshot.write(bytes) != bytes.size())
            return fail(error, QObject::tr("Could not copy the update archive."));
        copied += bytes.size();
        hash.addData(bytes);
    }
    if (!input.read(1).isEmpty() || hash.result().toHex() != source.sha256.toLower() || !snapshot.commit())
        return fail(error, QObject::tr("The update archive did not match its expected SHA-256."));
    return true;
}

int zipDirectoryCount(const QString &path, int limit)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.read(4) != QByteArrayLiteral("PK\x03\x04"))
        return -1;
    const qint64 tailOffset = std::max(qint64(0), file.size() - endRecordBytes - maxCommentBytes);
    if (!file.seek(tailOffset))
        return -1;
    const QByteArray tail = file.readAll();
    qsizetype end = tail.size() - endRecordBytes;
    for (; end >= 0; --end) {
        if (tail.sliced(end, 4) == QByteArrayLiteral("PK\x05\x06") &&
            qFromLittleEndian<quint16>(tail.constData() + end + 20) == tail.size() - end - endRecordBytes)
            break;
    }
    if (end < 0)
        return -1;
    const char *record = tail.constData() + end;
    const int entries = qFromLittleEndian<quint16>(record + 10);
    const qint64 bytes = qFromLittleEndian<quint32>(record + 12);
    const qint64 offset = qFromLittleEndian<quint32>(record + 16);
    // The portable writer uses one disk and a ZIP32 directory. Constrain it before libarchive indexes it.
    if (qFromLittleEndian<quint16>(record + 4) != 0 || qFromLittleEndian<quint16>(record + 6) != 0 ||
        qFromLittleEndian<quint16>(record + 8) != entries || entries < 1 || entries == 65535 ||
        entries > limit || bytes > maxDirectoryBytes || offset < 4 || offset + bytes != tailOffset + end ||
        !file.seek(offset))
        return -1;
    const qint64 directoryEnd = offset + bytes;
    for (int i = 0; i < entries; ++i) {
        const QByteArray member = file.read(memberRecordBytes);
        if (member.size() != memberRecordBytes || !member.startsWith(QByteArrayLiteral("PK\x01\x02")))
            return -1;
        const char *header = member.constData();
        const int nameLength = qFromLittleEndian<quint16>(header + 28);
        const qint64 next = file.pos() + nameLength + qFromLittleEndian<quint16>(header + 30) +
            qFromLittleEndian<quint16>(header + 32);
        const quint16 method = qFromLittleEndian<quint16>(header + 10);
        const qint64 local = qFromLittleEndian<quint32>(header + 42);
        // The portable ZIP uses stored and deflated members, with bounded decoder workspace.
        if (nameLength < 1 || nameLength > 1024 || next > directoryEnd || (method != 0 && method != 8) ||
            (qFromLittleEndian<quint16>(header + 8) & 1) || local > offset - localHeaderBytes || !file.seek(local))
            return -1;
        const QByteArray localHeader = file.read(localHeaderBytes);
        if (localHeader.size() != localHeaderBytes || !localHeader.startsWith(QByteArrayLiteral("PK\x03\x04")) ||
            (qFromLittleEndian<quint16>(localHeader.constData() + 6) & 1) ||
            qFromLittleEndian<quint16>(localHeader.constData() + 8) != method || !file.seek(next))
            return -1;
    }
    return file.pos() == directoryEnd ? entries : -1;
}

bool windowsComponent(const QString &component)
{
    if (component.isEmpty() || component.size() > 255 || component.endsWith(u'.') || component.endsWith(u' '))
        return false;
    for (QChar character : component)
        if (character.unicode() < 32 || QStringLiteral("<>:\"\\|?*~").contains(character))
            return false;

    const QString base = component.section(u'.', 0, 0).trimmed().toUpper();
    if (base == QStringLiteral("CON") || base == QStringLiteral("PRN") ||
        base == QStringLiteral("AUX") || base == QStringLiteral("NUL") ||
        base == QStringLiteral("CONIN$") || base == QStringLiteral("CONOUT$") || base == QStringLiteral("CLOCK$"))
        return false;
    return !(base.size() == 4 && (base.startsWith(QStringLiteral("COM")) || base.startsWith(QStringLiteral("LPT"))) &&
        QStringLiteral("123456789¹²³").contains(base.back()));
}

struct Member {
    QString spelling;
    bool directory;
    bool listed;
};

bool recordMember(const QStringList &components, bool directory, int limit, QHash<QString, Member> &paths)
{
    QString relative;
    for (qsizetype i = 0; i < components.size(); ++i) {
        if (!windowsComponent(components.at(i)))
            return false;
        if (i != 0)
            relative += u'/';
        relative += components.at(i);
        const bool explicitMember = i + 1 == components.size();
        const bool directoryHere = !explicitMember || directory;
        const QString key = relative.normalized(QString::NormalizationForm_C).toCaseFolded();
        auto existing = paths.find(key);
        if (existing == paths.end()) {
            if (paths.size() >= limit)
                return false;
            paths.insert(key, {relative, directoryHere, explicitMember});
        } else {
            if (existing->spelling != relative || existing->directory != directoryHere ||
                (explicitMember && existing->listed))
                return false;
            existing->listed |= explicitMember;
        }
    }
    return true;
}

bool writeMember(struct archive *reader, const QString &path, qint64 size)
{
    QFile target(path);
    if (!target.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return false;
    std::array<char, 65536> buffer;
    qint64 written = 0;
    for (;;) {
        const qint64 count = archive_read_data(reader, buffer.data(), buffer.size());
        if (!count)
            return written == size && target.flush();
        if (count < 0 || count > size - written || target.write(buffer.data(), count) != count)
            return false;
        written += count;
    }
}

bool extractZip(const QString &snapshot, const QTemporaryDir &staging, const QtPortableArchiveLimits &limits,
                QString &error)
{
    const int count = zipDirectoryCount(snapshot, limits.entries);
    if (count < 0)
        return fail(error, QObject::tr("The update has an invalid or oversized ZIP directory."));
    std::unique_ptr<struct archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    if (!reader || archive_read_support_filter_none(reader.get()) != ARCHIVE_OK ||
        archive_read_support_format_zip_seekable(reader.get()) != ARCHIVE_OK ||
        archive_read_open_filename_w(reader.get(), snapshot.toStdWString().c_str(), 65536) != ARCHIVE_OK)
        return fail(error, QObject::tr("Could not open the update ZIP."));

    QHash<QString, Member> members;
    qint64 total = 0;
    int seen = 0;
    struct archive_entry *entry = nullptr;
    for (;;) {
        const int status = archive_read_next_header(reader.get(), &entry);
        if (status == ARCHIVE_EOF)
            break;
        if (status != ARCHIVE_OK || ++seen > count)
            return fail(error, QObject::tr("Could not read the update ZIP directory."));
        const auto type = archive_entry_filetype(entry);
        const bool directory = type == AE_IFDIR;
        const qint64 size = archive_entry_size(entry);
        if ((!directory && type != AE_IFREG) || archive_entry_hardlink(entry) || archive_entry_symlink(entry) ||
            archive_entry_is_encrypted(entry) || !archive_entry_size_is_set(entry) || size < 0 ||
            (directory && size != 0) || size > limits.fileBytes || size > limits.expandedBytes - total)
            return fail(error, QObject::tr("An update ZIP member has an unsupported type or size."));

        const char *encoded = archive_entry_pathname_utf8(entry);
        if (!encoded)
            return fail(error, QObject::tr("An update ZIP member has an invalid name."));
        QString name = QString::fromUtf8(encoded);
        if (directory && name.endsWith(u'/'))
            name.chop(1);
        const QStringList components = name.split(u'/');
        if (name.size() > 1024 || components.size() > 32 || components.first() != bundleName ||
            (components.size() == 1 && !directory) || !recordMember(components, directory, limits.entries, members))
            return fail(error, QObject::tr("The update ZIP contains an unsafe or duplicate path."));

        QString parent = staging.path();
        for (qsizetype i = 0; i < components.size() - (directory ? 0 : 1); ++i) {
            parent = QDir(parent).filePath(components.at(i));
            if ((!pathExists(parent) && !QDir().mkdir(parent)) || !ordinaryPath(parent, true))
                return fail(error, QObject::tr("Could not create a safe update folder."));
        }
        if (!directory && !writeMember(reader.get(), QDir(parent).filePath(components.last()), size))
            return fail(error, QObject::tr("Could not extract and verify an update ZIP member."));
        total += size;
    }
    if (seen != count)
        return fail(error, QObject::tr("The update ZIP directory does not match its members."));
    return true;
}

bool x64Executable(const QString &path)
{
    if (!ordinaryPath(path, false))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray dos = file.read(64);
    if (dos.size() != 64 || !dos.startsWith(QByteArrayLiteral("MZ")))
        return false;
    const qint64 offset = qFromLittleEndian<quint32>(dos.constData() + 60);
    if (offset < 64 || offset > file.size() - 26 || !file.seek(offset))
        return false;
    const QByteArray pe = file.read(26);
    if (pe.size() != 26)
        return false;
    const quint16 flags = qFromLittleEndian<quint16>(pe.constData() + 22);
    return pe.startsWith(QByteArrayLiteral("PE\0\0")) &&
        qFromLittleEndian<quint16>(pe.constData() + 4) == 0x8664 && (flags & 0x0002) && !(flags & 0x2000) &&
        qFromLittleEndian<quint16>(pe.constData() + 24) == 0x020b;
}

bool usableBundle(const QString &path)
{
    const QDir bundle(path);
    return ordinaryPath(path, true) && x64Executable(bundle.filePath(editorPath)) &&
        ordinaryPath(bundle.filePath(QStringLiteral("bin/Qt6Core.dll")), false) &&
        ordinaryPath(bundle.filePath(QStringLiteral("bin/platforms/qwindows.dll")), false) &&
        ordinaryPath(bundle.filePath(QStringLiteral("bin/qt.conf")), false) &&
        ordinaryPath(bundle.filePath(QStringLiteral("lib/mlt")), true) &&
        ordinaryPath(bundle.filePath(QStringLiteral("share/mlt")), true);
}

bool ordinaryTree(const QString &path)
{
    if (!ordinaryPath(path, true))
        return false;
    QStringList directories{path};
    int seen = 0;
    while (!directories.isEmpty()) {
        const QDir directory(directories.takeLast());
        for (const QFileInfo &entry : directory.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot |
                QDir::Hidden | QDir::System, QDir::NoSort)) {
            if (++seen > 10000 || !ordinaryPath(entry.absoluteFilePath(), entry.isDir()))
                return false;
            if (entry.isDir())
                directories.append(entry.absoluteFilePath());
        }
    }
    return true;
}
} // namespace

QtPortableUpdateFixture::QtPortableUpdateFixture()
    : m_root(QDir::temp().filePath(QStringLiteral("editroom-portable-update-XXXXXX"))),
      m_canonicalRoot(QFileInfo(m_root.path()).canonicalFilePath())
{
}

QString QtPortableUpdateFixture::installedDirectory() const
{
    return m_root.filePath(QStringLiteral("installed"));
}

QString QtPortableUpdateFixture::backupDirectory() const
{
    return m_root.filePath(QStringLiteral("previous"));
}

QString QtPortableUpdateFixture::stagedDirectory() const
{
    return m_staging ? m_staging->filePath(bundleName) : QString{};
}

bool QtPortableUpdateFixture::validRoot() const
{
    return m_root.isValid() && !m_canonicalRoot.isEmpty() && ordinaryPath(m_root.path(), true) &&
        QFileInfo(m_root.path()).canonicalFilePath() == m_canonicalRoot;
}

bool QtPortableUpdateFixture::stage(const QtPortableArchive &source, QString &error,
                                   const QtPortableArchiveLimits &limits)
{
    m_staging.reset();
    error.clear();
    if (!validRoot() || limits.entries < 1 || limits.entries > 10000 ||
        limits.expandedBytes < 1 || limits.expandedBytes > maxZipBytes ||
        limits.fileBytes < 1 || limits.fileBytes > maxZipBytes)
        return fail(error, QObject::tr("Invalid portable update workspace or archive limits."));
    auto staging = std::make_unique<QTemporaryDir>(m_root.filePath(QStringLiteral("stage-XXXXXX")));
    if (!staging->isValid())
        return fail(error, QObject::tr("Could not create a private update workspace."));
    const QString snapshot = staging->filePath(QStringLiteral("verified.zip"));
    if (!verifiedSnapshot(source, snapshot, error) || !extractZip(snapshot, *staging, limits, error))
        return false;
    if (!usableBundle(staging->filePath(bundleName)))
        return fail(error, QObject::tr("The archive lacks the Windows x64 Qt portable application layout."));
    m_staging = std::move(staging);
    return true;
}

bool QtPortableUpdateFixture::retainRecovery(QString &error)
{
    m_root.setAutoRemove(false);
    m_staging->setAutoRemove(false);
    return fail(error, QObject::tr("Could not restore the fixture. Its backup is in %1.").arg(backupDirectory()));
}

bool QtPortableUpdateFixture::apply(const std::function<bool(const QString &)> &smoke, QString &error)
{
    error.clear();
    const QString installed = installedDirectory();
    const QString backup = backupDirectory();
    const QString staged = stagedDirectory();
    if (!validRoot() || !smoke || !m_staging || !ordinaryTree(installed) ||
        !ordinaryPath(m_staging->path(), true) || !ordinaryTree(staged) || !usableBundle(staged) ||
        pathExists(backup))
        return fail(error, QObject::tr("The temporary fixture cannot be updated."));
    QDir directory(m_root.path());
    if (!directory.rename(installed, backup))
        return fail(error, QObject::tr("Could not move the old fixture to its backup."));
    if (!directory.rename(staged, installed)) {
        if (!directory.rename(backup, installed))
            return retainRecovery(error);
        return fail(error, QObject::tr("Could not activate the update. The old fixture was restored."));
    }

    bool launched = false;
    try {
        launched = smoke(QDir(installed).filePath(editorPath));
    } catch (...) {
        // A throwing probe is a failed launch and follows the same rollback.
    }
    if (!launched) {
        if (!directory.rename(installed, staged) || !directory.rename(backup, installed))
            return retainRecovery(error);
        m_staging.reset();
        return fail(error, QObject::tr("The update failed its launch probe. The old fixture was restored."));
    }
    m_staging.reset();
    return true;
}
