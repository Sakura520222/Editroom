#ifndef EDITROOM_QT_MAGIC_CONTROLLER_HPP
#define EDITROOM_QT_MAGIC_CONTROLLER_HPP

#include "core.hpp"

#include <QFutureWatcher>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QUuid>
#include <memory>

class EditorController;
class QTemporaryDir;

struct MagicOptions {
    QString claude, codex;
    QString workingDirectoryTemplate;
    int idleTimeoutMs = 300000;
};

class MagicController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(Phase phase READ phase NOTIFY changed FINAL)
    Q_PROPERTY(QString status READ status NOTIFY changed FINAL)
    Q_PROPERTY(QString reply READ reply NOTIFY changed FINAL)
    Q_PROPERTY(QString preview READ preview NOTIFY changed FINAL)
    Q_PROPERTY(double duration READ duration NOTIFY changed FINAL)
    Q_PROPERTY(int clipCount READ clipCount NOTIFY changed FINAL)

public:
    enum Phase { Idle, Checking, Editing, Review, Failed };
    Q_ENUM(Phase)
    enum Provider { Local, ClaudeCode, Codex };
    Q_ENUM(Provider)

    explicit MagicController(EditorController &editor, MagicOptions options = {});
    ~MagicController() override;

    Phase phase() const { return phase_; }
    QString status() const { return status_; }
    QString reply() const { return reply_; }
    QString preview() const { return preview_; }
    double duration() const;
    int clipCount() const;

    Q_INVOKABLE void probe(int provider);
    Q_INVOKABLE void start(int provider, const QString &request, const QString &model, const QString &effort);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void seek(double seconds);
    Q_INVOKABLE bool apply();

Q_SIGNALS:
    void changed();

private:
    enum class Command { Help, Auth, Config, Run };
    struct PreviewResult { QString url, error; quint64 request = 0; };

    void beginProbe(Provider provider, bool edit);
    void spawn(Command command, const QStringList &arguments);
    void consume();
    void configLine(const QByteArray &line);
    void consumeLine(const QByteArray &line);
    void finished(int exitCode, QProcess::ExitStatus status);
    void beginDraft();
    void pollLocal();
    void review();
    void stopWork();
    void fail(const QString &message);
    bool current() const;
    void renderPending();

    QPointer<EditorController> editor_;
    MagicOptions options_;
    std::unique_ptr<EditorController> draft_;
    std::unique_ptr<QTemporaryDir> directory_;
    QProcess process_;
    QTimer deadline_, poll_;
    QFutureWatcher<PreviewResult> renderer_;
    std::shared_ptr<GCancellable> renderCancel_;
    gpointer localJob_ = nullptr;
    void *processJob_ = nullptr;
    Phase phase_ = Idle;
    Provider provider_ = Local;
    Command command_ = Command::Help;
    QString program_, prompt_, model_, effort_, status_, reply_, preview_;
    QStringList codexServers_;
    QByteArray output_, errors_;
    QUuid origin_;
    quint64 generation_ = 0, initialRevision_ = 0, previewRequest_ = 0;
    double previewTime_ = 0;
    bool requestedEdit_ = false, terminal_ = false, terminalFailed_ = false, stopping_ = false, configReady_ = false;
};

#endif
