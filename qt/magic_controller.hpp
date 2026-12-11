#ifndef EDITROOM_QT_MAGIC_CONTROLLER_HPP
#define EDITROOM_QT_MAGIC_CONTROLLER_HPP

#include "core.hpp"

#include <QImage>
#include <QJsonArray>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <QVariantList>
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
    Q_PROPERTY(QUrl preview READ preview NOTIFY previewChanged FINAL)
    Q_PROPERTY(QString previewError READ previewError NOTIFY previewChanged FINAL)
    Q_PROPERTY(double time READ time NOTIFY previewChanged FINAL)
    Q_PROPERTY(bool playing READ playing NOTIFY previewChanged FINAL)
    Q_PROPERTY(double volume READ volume NOTIFY volumeChanged FINAL)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed FINAL)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changed FINAL)
    Q_PROPERTY(bool canApply READ canApply NOTIFY changed FINAL)
    Q_PROPERTY(QVariantList history READ history NOTIFY changed FINAL)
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
    QUrl preview() const;
    QImage previewImage() const;
    QString previewError() const { return previewError_; }
    double time() const;
    bool playing() const;
    double volume() const { return volume_; }
    bool canUndo() const;
    bool canRedo() const;
    bool canApply() const;
    QVariantList history() const;
    double duration() const;
    int clipCount() const;

    Q_INVOKABLE void probe(int provider);
    Q_INVOKABLE void start(int provider, const QString &request, const QString &model, const QString &effort);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void seek(double seconds);
    Q_INVOKABLE void togglePlayback();
    Q_INVOKABLE void setVolume(double volume);
    Q_INVOKABLE void reopenAudio();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE QStringList referenceChoices(const QString &prefix) const;
    Q_INVOKABLE bool apply();

Q_SIGNALS:
    void changed();
    void previewChanged();
    void volumeChanged();

private:
    enum class Command { Help, Auth, Config, Run };

    void beginProbe(Provider provider, bool edit);
    void spawn(Command command, const QStringList &arguments);
    void consume();
    void configLine(const QByteArray &line);
    void consumeLine(const QByteArray &line);
    void finished(int exitCode, QProcess::ExitStatus status);
    void beginDraft();
    void prepareLocalTitle();
    void pollLocal();
    void review();
    void stopWork();
    void fail(const QString &message);
    void recordPrompt();
    bool current() const;

    QPointer<EditorController> editor_;
    MagicOptions options_;
    std::unique_ptr<EditorController> draft_;
    std::unique_ptr<QTemporaryDir> directory_;
    QProcess process_;
    QTimer deadline_, poll_;
    gpointer localJob_ = nullptr;
    void *processJob_ = nullptr;
    Phase phase_ = Idle;
    Provider provider_ = Local;
    Command command_ = Command::Help;
    QString program_, prompt_, model_, effort_, status_, reply_, previewError_;
    QStringList codexServers_;
    QJsonArray references_;
    QByteArray output_, errors_;
    QUuid origin_;
    quint64 generation_ = 0, initialRevision_ = 0;
    double volume_ = 1;
    bool previewReserved_ = false;
    bool requestedEdit_ = false, terminal_ = false, terminalFailed_ = false, stopping_ = false, configReady_ = false;
};

#endif
