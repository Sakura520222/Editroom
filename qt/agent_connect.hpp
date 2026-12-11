#ifndef EDITROOM_QT_AGENT_CONNECT_HPP
#define EDITROOM_QT_AGENT_CONNECT_HPP

#include <QList>
#include <QString>

namespace AgentConnect {

enum class Kind { ClaudeDesktop, ClaudeCode, Codex };
enum class State { Unavailable, Ready, Configured, Repair, Conflict, Invalid };

struct Client {
    Kind kind;
    QString file;
    bool available = true;
    bool ambiguous = false;
};

QList<Client> discover();
QString nativeCli(Kind kind);
QString name(Kind kind);
State status(const Client &client, const QString &executable);
bool change(const Client &client, const QString &executable, quint16 activePort, bool enabled, QString &error);

} // namespace AgentConnect
#endif
