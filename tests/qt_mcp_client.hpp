#ifndef EDITROOM_QT_MCP_TEST_CLIENT_HPP
#define EDITROOM_QT_MCP_TEST_CLIENT_HPP

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QProcess>
#include <QThread>

namespace McpTest {

inline bool waitFor(const auto &ready, int milliseconds = 10000)
{
    QElapsedTimer timeout;
    timeout.start();
    while (!ready() && timeout.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return ready();
}

inline QByteArray rpc(int id, const QString &method, const QJsonObject &params = {})
{
    QJsonObject request{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                        {QStringLiteral("method"), method}};
    if (id >= 0)
        request.insert(QStringLiteral("id"), id);
    if (!params.isEmpty())
        request.insert(QStringLiteral("params"), params);
    return QJsonDocument(request).toJson(QJsonDocument::Compact);
}

inline QJsonObject tool(const QString &name, const QJsonObject &arguments = {})
{
    return {{QStringLiteral("name"), name}, {QStringLiteral("arguments"), arguments}};
}

inline QJsonObject hello()
{
    return {{QStringLiteral("protocolVersion"), QStringLiteral("2025-03-26")},
            {QStringLiteral("capabilities"), QJsonObject{}},
            {QStringLiteral("clientInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("qt-export-fixture")},
                                                      {QStringLiteral("version"), QStringLiteral("1")}}}};
}

inline QJsonObject result(const QJsonObject &response)
{
    return response.value(QStringLiteral("result")).toObject();
}

inline bool toolError(const QJsonObject &response)
{
    return result(response).value(QStringLiteral("isError")).toBool();
}

inline QJsonObject content(const QJsonObject &response)
{
    const QJsonObject value = result(response);
    const auto structured = value.value(QStringLiteral("structuredContent"));
    if (structured.isObject())
        return structured.toObject();
    const auto items = value.value(QStringLiteral("content")).toArray();
    if (items.isEmpty())
        return {};
    return QJsonDocument::fromJson(items.first().toObject().value(QStringLiteral("text"))
                                       .toString().toUtf8()).object();
}

class McpClient
{
public:
    explicit McpClient(const QUrl &endpoint) : service(endpoint)
    {
        network.setProxy(QNetworkProxy::NoProxy);
    }

    bool initialize()
    {
        const QJsonObject response = send(QStringLiteral("initialize"), hello());
        if (session.isEmpty() || !result(response).contains(QStringLiteral("protocolVersion")))
            return false;
        QNetworkReply *reply = network.post(request(), rpc(-1, QStringLiteral("notifications/initialized")));
        return checkStatus(reply, 202);
    }

    QNetworkReply *post(const QString &name, const QJsonObject &arguments = {})
    {
        return network.post(request(), rpc(++id, QStringLiteral("tools/call"), tool(name, arguments)));
    }

    QJsonObject send(const QString &method, const QJsonObject &params = {})
    {
        return read(network.post(request(), rpc(++id, method, params)));
    }

    QJsonObject call(const QString &name, const QJsonObject &arguments = {})
    {
        return read(post(name, arguments));
    }

    bool end()
    {
        return checkStatus(network.deleteResource(request()), 204);
    }

    QJsonObject read(QNetworkReply *reply, int milliseconds = 10000)
    {
        if (!waitFor([&] { return reply->isFinished(); }, milliseconds)) {
            reply->abort();
            reply->deleteLater();
            return {};
        }
        if (reply->hasRawHeader("Mcp-Session-Id"))
            session = reply->rawHeader("Mcp-Session-Id");
        const auto body = reply->readAll();
        const int code = statusOf(reply);
        reply->deleteLater();
        if (code != 200) {
            qCritical().noquote() << "MCP HTTP status" << code << body;
            return {};
        }
        return QJsonDocument::fromJson(body).object();
    }

    static int statusOf(QNetworkReply *reply)
    {
        return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    }

private:
    QNetworkRequest request() const
    {
        QNetworkRequest request(service);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "application/json, text/event-stream");
        if (!session.isEmpty())
            request.setRawHeader("Mcp-Session-Id", session);
        return request;
    }

    static bool checkStatus(QNetworkReply *reply, int expected)
    {
        const bool finished = waitFor([&] { return reply->isFinished(); });
        if (!finished)
            reply->abort();
        const bool matched = statusOf(reply) == expected;
        reply->deleteLater();
        return finished && matched;
    }

    QUrl service;
    QNetworkAccessManager network;
    QByteArray session;
    int id = 0;
};

inline QJsonObject readLine(QProcess &process)
{
    if (!waitFor([&] { return process.canReadLine() || process.state() == QProcess::NotRunning; }) ||
        !process.canReadLine()) {
        qCritical().noquote() << process.readAllStandardError();
        return {};
    }
    return QJsonDocument::fromJson(process.readLine()).object();
}

inline bool run(const QString &program, const QStringList &arguments, QByteArray *output = nullptr,
         QByteArray *diagnostics = nullptr)
{
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForStarted() || !process.waitForFinished(20000) ||
        process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        qCritical().noquote() << program << arguments << process.errorString() << process.readAllStandardError();
        return false;
    }
    if (output)
        *output = process.readAllStandardOutput();
    if (diagnostics)
        *diagnostics = process.readAllStandardError();
    return true;
}

} // namespace McpTest
#endif
