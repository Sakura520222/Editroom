#ifndef EDITROOM_QT_TRANSCRIPTION_HPP
#define EDITROOM_QT_TRANSCRIPTION_HPP

#include "core.hpp"

#include <QDateTime>
#include <QFutureWatcher>
#include <QObject>
#include <QProcess>

class QTemporaryDir;

class QtTranscription final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed FINAL)
    Q_PROPERTY(int progress READ progress NOTIFY changed FINAL)
    Q_PROPERTY(QString status READ status NOTIFY changed FINAL)

public:
    explicit QtTranscription(QObject *parent = nullptr);
    ~QtTranscription() override;

    bool busy() const;
    int progress() const; // -1 when the active stage does not report progress.
    QString status() const;
    bool unsupportedLanguage() const;

    bool start(const QString &sourcePath, const QString &whisperExecutable,
               const QString &modelPath, const QString &language, QString *error = nullptr);
    Q_INVOKABLE void cancel();

Q_SIGNALS:
    void changed();
    // The path is valid until the direct, synchronous ready() callbacks return.
    void ready(const QString &transcriptPath);
    void failed(const QString &error);
    void finished();

private:
    enum class Stage { Idle, Extracting, Recognizing };
    struct Extraction {
        QString error;
        double sourceOffset = 0;
    };

    bool sourceUnchanged() const;
    void extractionFinished();
    void readProgress();
    void recognitionFinished(int code, QProcess::ExitStatus state);
    void finish(const QString &error = {}, const QString &transcript = {});
    void show(const QString &status, int progress);

    Stage m_stage = Stage::Idle;
    QString m_source, m_program, m_model, m_language, m_status;
    qint64 m_sourceSize = -1;
    QDateTime m_sourceModified;
    QByteArray m_diagnostics;
    std::unique_ptr<QTemporaryDir> m_workspace;
    std::shared_ptr<GCancellable> m_cancel;
    QFutureWatcher<Extraction> m_extract;
    QProcess m_whisper;
    int m_progress = 0;
    double m_sourceOffset = 0;
    bool m_cancelled = false;
    bool m_unsupportedLanguage = false;
};

#endif
