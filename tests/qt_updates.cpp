#include "updates.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <utility>

namespace {
const QString repository = QStringLiteral("Sakura520222/Editroom");
const QString stable = QStringLiteral("v1.2.5");
const QString beta = QStringLiteral("v1.3.0-beta.10");
QString archiveFixture;

QString archiveName(const QString &tag)
{
    return QStringLiteral("Editroom-%1-windows-qt-x64.zip").arg(tag);
}

QUrl assetUrl(const QString &tag, const QString &name)
{
    return QUrl(QStringLiteral("https://github.com/%1/releases/download/%2/%3").arg(repository, tag, name));
}

QJsonObject asset(const QString &tag, const QString &name, qint64 size, const QByteArray &digest = {})
{
    QJsonObject record{{"name", name}, {"browser_download_url", assetUrl(tag, name).toString()},
                       {"state", QStringLiteral("uploaded")}, {"size", size}};
    if (!digest.isEmpty())
        record.insert("digest", QStringLiteral("sha256:") + QString::fromLatin1(digest));
    return record;
}

QJsonObject release(const QString &tag, const QJsonArray &assets, bool prerelease = false)
{
    return {{"tag_name", tag}, {"draft", false}, {"prerelease", prerelease},
            {"assets", assets}, {"body", QStringLiteral("Fixture release notes")}};
}

QByteArray feed(const QJsonArray &releases)
{
    return QJsonDocument(releases).toJson(QJsonDocument::Compact);
}

QByteArray tinyZip()
{
    // Stored ZIP containing fixture.txt.
    return QByteArray::fromHex(
        "504b0304140000000000000021001ffbe35c17000000170000000b000000666978747572652e747874"
        "45646974726f6f6d207570646174652066697874757265504b01021400140000000000000021001ffbe35c"
        "17000000170000000b0000000000000000000000800100000000666978747572652e747874504b0506"
        "000000000100010039000000400000000000");
}

QByteArray fileDigest(const QString &path)
{
    QFile file(path);
    g_assert_true(file.open(QIODevice::ReadOnly));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    g_assert_true(hash.addData(&file));
    return hash.result().toHex();
}

struct Response {
    QByteArray body{};
    QString file{};
    QUrl redirect{};
    int status = 200;
    bool pauseAfterFirstPacket = false;
};

class FixtureReply final : public QNetworkReply
{
public:
    FixtureReply(const QNetworkRequest &request, const Response &response, QObject *parent)
        : QNetworkReply(parent), m_pause(response.pauseAfterFirstPacket)
    {
        setRequest(request);
        setUrl(request.url());
        setOperation(QNetworkAccessManager::GetOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, response.status);
        if (!response.redirect.isEmpty())
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, response.redirect);

        if (!response.file.isEmpty()) {
            m_source = std::make_unique<QFile>(response.file);
        } else {
            auto buffer = std::make_unique<QBuffer>();
            buffer->setData(response.body);
            m_source = std::move(buffer);
        }
        g_assert_true(m_source->open(QIODevice::ReadOnly));
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        QTimer::singleShot(0, this, [this] { deliver(); });
    }

    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return m_available + QNetworkReply::bytesAvailable(); }

    void abort() override
    {
        if (!isFinished()) {
            setError(QNetworkReply::OperationCanceledError, QStringLiteral("Canceled fixture request"));
            finish();
        }
    }

protected:
    qint64 readData(char *buffer, qint64 size) override
    {
        if (!m_available)
            return isFinished() ? -1 : 0;
        const qint64 count = m_source->read(buffer, std::min(size, m_available));
        if (count > 0)
            m_available -= count;
        return count;
    }

private:
    void finish()
    {
        setFinished(true);
        Q_EMIT finished();
    }

    void deliver()
    {
        if (isFinished())
            return;
        const qint64 packet = m_pause ? 5 : 256 * 1024;
        m_available = std::min(packet, m_source->size() - m_source->pos());
        if (m_available)
            Q_EMIT readyRead();
        if (isFinished() || m_pause)
            return;
        if (m_source->atEnd())
            finish();
        else
            QTimer::singleShot(0, this, [this] { deliver(); });
    }

    std::unique_ptr<QIODevice> m_source;
    qint64 m_available = 0;
    bool m_pause;
};

class FixtureNetwork final : public QNetworkAccessManager
{
public:
    QHash<QUrl, Response> routes;
    QList<QUrl> requests;

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request, QIODevice *) override
    {
        g_assert_cmpint(operation, ==, GetOperation);
        g_assert_cmpint(request.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt(),
            ==, QNetworkRequest::ManualRedirectPolicy);
        requests.append(request.url());
        const Response missing{{}, {}, {}, 404};
        return new FixtureReply(request, routes.value(request.url(), missing), this);
    }
};

void waitUntil(const auto &condition)
{
    QElapsedTimer timeout;
    timeout.start();
    while (!condition() && timeout.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    g_assert_true(condition());
}

bool active(const QtUpdates &updates)
{
    return updates.state().value(QStringLiteral("busy")).toBool();
}

void completeCheck(QtUpdates &updates, const QString &tag)
{
    updates.checkNow();
    g_assert_true(active(updates));
    waitUntil([&] { return !active(updates); });
    g_assert_true(updates.state().value(QStringLiteral("tag")).toString() == tag);
}

void assertNoFiles(const QtUpdates &updates, const QString &staging)
{
    g_assert_false(active(updates));
    g_assert_true(updates.state().value(QStringLiteral("stagedPath")).toString().isEmpty());
    g_assert_true(QDir(staging).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
}
} // namespace

class QtUpdatesTest
{
    static std::unique_ptr<QtUpdates> make(const QString &settings, const QString &staging,
        const QByteArray &json, FixtureNetwork *network, std::shared_ptr<std::atomic_int> checks = {})
    {
        QtUpdates::Check check = [json, checks](ErWindowsUpdateChannel channel, const QByteArray &skip, GCancellable *) {
            if (checks)
                ++*checks;
            ErWindowsUpdate *raw = nullptr;
            GError *error = nullptr;
            if (!er_windows_update_select_for_edition(json.constData(), json.size(), repository.toUtf8().constData(),
                "1.2.4", channel, ER_WINDOWS_UPDATE_QT, &raw, &error)) {
                const CoreError owned(error);
                return QtUpdates::CheckResult{{}, QString::fromUtf8(owned->message)};
            }
            QtUpdates::Update candidate(raw, er_windows_update_free);
            if (candidate && QByteArray(candidate->tag) == skip)
                candidate.reset();
            return QtUpdates::CheckResult{candidate, {}};
        };
        return std::unique_ptr<QtUpdates>(new QtUpdates(settings, staging, true, std::move(check), network, nullptr));
    }

public:
    static void preferences()
    {
        const QTemporaryDir temp;
        g_assert_true(temp.isValid());
        const QString path = temp.filePath(QStringLiteral("中文-updates.ini"));
        QFile file(path);
        g_assert_true(file.open(QIODevice::WriteOnly));
        const QByteArray unrelated("# Keep a custom setting\n[Other]\nkeep=unchanged\n");
        g_assert_cmpint(file.write(unrelated), ==, unrelated.size());
        file.close();

        const QByteArray json = feed({
            release(stable, {asset(stable, archiveName(stable), 100)}),
            release(beta, {asset(beta, archiveName(beta), 100)}, true),
            release(QStringLiteral("v9.0.0"), {asset(QStringLiteral("v9.0.0"),
                QStringLiteral("Editroom-v9.0.0-windows-x64.zip"), 100)}),
        });
        const auto checks = std::make_shared<std::atomic_int>(0);
        const auto open = [&] { return make(path, temp.filePath("stage"), json, new FixtureNetwork, checks); };
        auto updates = open();
        updates->automaticCheck();
        g_assert_false(active(*updates));
        g_assert_cmpint(checks->load(), ==, 0);
        updates->setAutomatic(true);
        updates->setIncludeBetas(true);
        completeCheck(*updates, beta);
        g_assert_false(updates->state().value("lastCheck").toString().isEmpty());
        updates->skip();
        updates = open();
        g_assert_true(updates->state().value("automatic").toBool());
        g_assert_true(updates->state().value("beta").toBool());
        g_assert_true(updates->state().value("skipTag").toString() == beta);

        updates->m_preferences.last_check = 0;
        updates->automaticCheck();
        g_assert_true(active(*updates));
        waitUntil([&] { return !active(*updates); });
        g_assert_cmpint(checks->load(), ==, 2);
        g_assert_true(updates->state().value("tag").toString().isEmpty());
        completeCheck(*updates, beta);
        updates->remindLater();
        updates = open();
        g_assert_cmpint(updates->m_preferences.remind_after, >, QDateTime::currentSecsSinceEpoch());
        updates->m_preferences.last_check = 0;
        updates->automaticCheck();
        g_assert_cmpint(checks->load(), ==, 3);
        g_assert_false(active(*updates));
        updates->setIncludeBetas(false);
        updates = open();
        g_assert_false(updates->state().value("beta").toBool());
        completeCheck(*updates, stable);
        g_assert_true(file.open(QIODevice::ReadOnly));
        const QByteArray saved = file.readAll();
        g_assert_true(saved.contains("[Other]\nkeep=unchanged"));
        g_assert_true(saved.contains("# Keep a custom setting"));
    }

    static void archiveDownload()
    {
        const QTemporaryDir temp;
        g_assert_true(temp.isValid());
        const QByteArray bytes = tinyZip();
        const qint64 size = archiveFixture.isEmpty() ? bytes.size() : QFileInfo(archiveFixture).size();
        const QByteArray digest = archiveFixture.isEmpty() ?
            QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() : fileDigest(archiveFixture);
        const QUrl archive = assetUrl(stable, archiveName(stable));
        const QUrl cdn(QStringLiteral("https://release-assets.githubusercontent.com/fixture/archive"));
        auto *network = new FixtureNetwork;
        network->routes.insert(archive, {{}, {}, cdn, 302});
        network->routes.insert(cdn, {bytes, archiveFixture, {}, 200});
        const auto updates = make(temp.filePath("updates.ini"), temp.filePath("stage"),
            feed({release(stable, {asset(stable, archiveName(stable), size, digest)})}), network);
        completeCheck(*updates, stable);
        g_assert_true(updates->state().value("canDownload").toBool());
        updates->download();
        waitUntil([&] { return !active(*updates); });
        const QString path = updates->state().value("stagedPath").toString();
        g_assert_true(QFileInfo(path).fileName() == archiveName(stable));
        g_assert_cmpint(QFileInfo(path).size(), ==, size);
        g_assert_true(fileDigest(path) == digest);
        g_assert_true(network->requests == QList<QUrl>({archive, cdn}));
        if (!archiveFixture.isEmpty())
            g_test_message("Verified and staged %lld bytes, SHA-256 %s", static_cast<long long>(size), digest.constData());
    }

    static void checksumFile()
    {
        const QTemporaryDir temp;
        g_assert_true(temp.isValid());
        const QByteArray bytes = tinyZip();
        const QByteArray hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        const QUrl archive = assetUrl(stable, archiveName(stable));
        const QUrl checksums = assetUrl(stable, QStringLiteral("SHA256SUMS.txt"));
        QByteArray sidecar = hash + "  Editroom-v1.2.5-windows-x64.zip\r\n";
        sidecar += hash.toUpper() + " *" + archiveName(stable).toUtf8() + "\r\n";
        const QByteArray json = feed({release(stable, {asset(stable, archiveName(stable), bytes.size()),
            asset(stable, QStringLiteral("SHA256SUMS.txt"), sidecar.size())})});
        const QString staging = temp.filePath("stage");
        auto *network = new FixtureNetwork;
        network->routes.insert(checksums, {sidecar});
        network->routes.insert(archive, {bytes});
        auto updates = make(temp.filePath("updates.ini"), staging, json, network);
        completeCheck(*updates, stable);
        updates->download();
        waitUntil([&] { return !active(*updates); });
        g_assert_true(fileDigest(updates->state().value("stagedPath").toString()) == hash);
        g_assert_true(network->requests == QList<QUrl>({checksums, archive}));

        auto *duplicate = new FixtureNetwork;
        duplicate->routes.insert(checksums, {sidecar + hash + " *" + archiveName(stable).toUtf8() + "\n"});
        const QString badStage = temp.filePath("duplicate");
        updates = make(temp.filePath("updates.ini"), badStage, json, duplicate);
        completeCheck(*updates, stable);
        updates->download();
        waitUntil([&] { return !active(*updates); });
        assertNoFiles(*updates, badStage);
        g_assert_true(duplicate->requests == QList<QUrl>({checksums}));
    }

    static void failedDownload()
    {
        const QByteArray bytes = tinyZip();
        const QByteArray goodHash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        const QUrl url = assetUrl(stable, archiveName(stable));
        const QTemporaryDir temp;
        g_assert_true(temp.isValid());
        const QString staging = temp.filePath("stage");
        const auto rejects = [&](const Response &response, QByteArray digest, qint64 size) {
            auto *network = new FixtureNetwork;
            network->routes.insert(url, response);
            const auto updates = make(temp.filePath("updates.ini"), staging,
                feed({release(stable, {asset(stable, archiveName(stable), size, digest)})}), network);
            completeCheck(*updates, stable);
            updates->download();
            waitUntil([&] { return !active(*updates); });
            assertNoFiles(*updates, staging);
            g_assert_true(network->requests == QList<QUrl>({url}));
        };
        rejects({bytes}, QByteArray(64, '0'), bytes.size());
        rejects({bytes}, goodHash, bytes.size() - 1);
        rejects({{}, {}, QUrl(QStringLiteral("https://release-assets.githubusercontent.com.example.org/archive")), 302},
            goodHash, bytes.size());
    }

    static void canceledDownload()
    {
        const QTemporaryDir temp;
        g_assert_true(temp.isValid());
        const QString staging = temp.filePath("stage");
        const QByteArray bytes = tinyZip();
        auto *network = new FixtureNetwork;
        network->routes.insert(assetUrl(stable, archiveName(stable)), {bytes, {}, {}, 200, true});
        const QByteArray hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        const auto updates = make(temp.filePath("updates.ini"), staging,
            feed({release(stable, {asset(stable, archiveName(stable), bytes.size(), hash)})}), network);
        completeCheck(*updates, stable);
        updates->download();
        waitUntil([&] { return updates->state().value("progress").toDouble() > 0; });
        g_assert_true(active(*updates));
        updates->cancelDownload();
        assertNoFiles(*updates, staging);
        QCoreApplication::processEvents();
        assertNoFiles(*updates, staging);
    }
};

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, nullptr);
    QCoreApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--archive")) {
        archiveFixture = arguments.at(2);
        g_assert_true(QFileInfo(archiveFixture).isFile());
    } else {
        g_assert_cmpint(arguments.size(), ==, 1);
    }
    g_test_add_func("/qt-updates/preferences", QtUpdatesTest::preferences);
    g_test_add_func("/qt-updates/archive", QtUpdatesTest::archiveDownload);
    g_test_add_func("/qt-updates/checksum-file", QtUpdatesTest::checksumFile);
    g_test_add_func("/qt-updates/rejected-download", QtUpdatesTest::failedDownload);
    g_test_add_func("/qt-updates/cancel", QtUpdatesTest::canceledDownload);
    return g_test_run();
}
