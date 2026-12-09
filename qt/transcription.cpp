#include "transcription.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QThread>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <utility>

extern "C" {
#include "transcription_audio.h"
}

namespace {
const auto inputFile = QStringLiteral("source.wav");
const auto whisperPrefix = QStringLiteral("recognition");
const auto transcriptFile = QStringLiteral("words.json");
const auto alternateModel = QStringLiteral("model.bin");

bool needsLocalModel(QStringView path)
{
#ifdef Q_OS_WIN
    /* Some upstream Windows CLI builds still receive ANSI argv. A relative,
       ASCII name works even when the model's real path is Unicode. */
    return std::any_of(path.begin(), path.end(), [](QChar c) { return c.unicode() > 127; });
#else
    (void)path;
    return false;
#endif
}

QString stageModel(const QString &source, const QString &destination, GCancellable *cancel)
{
    if (destination.isEmpty() || g_cancellable_is_cancelled(cancel))
        return {};
    // A hard link changes the original file's metadata on Windows. Keep the
    // selected model's identity stable so recognition can share its cache.
    QFile input(source), output(destination);
    if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return QObject::tr("Could not prepare a local path for the Whisper model.");
    while (!g_cancellable_is_cancelled(cancel) && !input.atEnd()) {
        const QByteArray chunk = input.read(1024 * 1024);
        if (chunk.isEmpty() || output.write(chunk) != chunk.size())
            return QObject::tr("Could not copy the Whisper model into the temporary directory.");
    }
    if (!output.flush())
        return QObject::tr("Could not finish preparing the Whisper model.");
    return {};
}

QString convertTranscript(const QString &input, const QString &output, double sourceOffset)
{
    QFile recognised(input);
    if (!recognised.open(QIODevice::ReadOnly))
        return QObject::tr("Whisper did not produce a recognition result.");
    if (recognised.size() > 16 * 1024 * 1024)
        return QObject::tr("The recognition result exceeds 16 MB.");
    QJsonParseError error;
    QJsonDocument report = QJsonDocument::fromJson(recognised.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !report.isObject())
        return externalFailure(error.errorString(), QObject::tr("Whisper returned invalid JSON."));
    QJsonObject root = report.object();
    const QJsonValue transcription = root.value(QStringLiteral("transcription"));
    if (!transcription.isArray())
        return QObject::tr("Whisper did not return timestamped text.");

    QJsonArray words;
    for (const QJsonValue &segment : transcription.toArray()) {
        const QJsonObject entry = segment.toObject();
        const QString text = entry.value(QStringLiteral("text")).toString().trimmed();
        if (text.isEmpty())
            continue;
        const QJsonObject offsets = entry.value(QStringLiteral("offsets")).toObject();
        const double start = offsets.value(QStringLiteral("from")).toDouble(-1) / 1000.0;
        const double end = offsets.value(QStringLiteral("to")).toDouble(-1) / 1000.0;
        if (!std::isfinite(start) || !std::isfinite(end) || start < 0 || end <= start)
            return QObject::tr("Whisper returned speech without a usable time interval.");
        words.append(QJsonObject{{QStringLiteral("start"), sourceOffset + start},
                                 {QStringLiteral("end"), sourceOffset + end},
                                 {QStringLiteral("text"), text}});
    }
    const QString language = root.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("language")).toString();
    const QByteArray document = QJsonDocument(QJsonObject{
        {QStringLiteral("language"), language},
        {QStringLiteral("words"), words}
    }).toJson(QJsonDocument::Compact);
    QSaveFile result(output);
    if (!result.open(QIODevice::WriteOnly) || result.write(document) != document.size() || !result.commit())
        return externalFailure(result.errorString(), QObject::tr("Could not write the recognized words."));
    return {};
}
} // namespace

QtTranscription::QtTranscription(QObject *parent) : QObject(parent)
{
    connect(&m_extract, &QFutureWatcher<Extraction>::finished, this, &QtTranscription::extractionFinished);
    connect(&m_whisper, &QProcess::readyReadStandardError, this, &QtTranscription::readProgress);
    connect(&m_whisper, &QProcess::readyReadStandardOutput, this, [this] {
        m_whisper.readAllStandardOutput();
    });
    connect(&m_whisper, &QProcess::finished, this, &QtTranscription::recognitionFinished);
    connect(&m_whisper, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (m_stage == Stage::Recognizing && error == QProcess::FailedToStart)
            finish(externalFailure(m_whisper.errorString(), tr("Could not start whisper.cpp.")));
    });
}

QtTranscription::~QtTranscription()
{
    const QSignalBlocker silence(this);
    m_stage = Stage::Idle;
    if (m_cancel)
        g_cancellable_cancel(m_cancel.get());
    if (m_whisper.state() != QProcess::NotRunning) {
        m_whisper.kill();
        m_whisper.waitForFinished();
    }
    m_extract.waitForFinished();
}

bool QtTranscription::busy() const { return m_stage != Stage::Idle; }
int QtTranscription::progress() const { return m_progress; }
QString QtTranscription::status() const { return m_status; }
bool QtTranscription::unsupportedLanguage() const { return m_unsupportedLanguage; }

bool QtTranscription::start(const QString &sourcePath, const QString &whisperExecutable,
                            const QString &modelPath, const QString &language, QString *error)
{
    if (error)
        error->clear();
    const auto reject = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (busy())
        return reject(tr("A transcription is already running."));
    const QFileInfo source(sourcePath), cli(whisperExecutable), model(modelPath);
    if (sourcePath.isEmpty() || !source.isFile())
        return reject(tr("The original media file is unavailable."));
    if (whisperExecutable.isEmpty() || !cli.isFile() || !cli.isExecutable())
        return reject(tr("Choose a working whisper.cpp command-line executable."));
    if (modelPath.isEmpty() || !model.isFile() || model.size() <= 0)
        return reject(tr("Choose a whisper.cpp model file."));
    const QString locale = language.trimmed().toLower();
    const static QRegularExpression languageCode(QStringLiteral("^(auto|[a-z]{2,3})$"));
    if (!locale.isEmpty() && !languageCode.match(locale).hasMatch())
        return reject(tr("Use Auto or a whisper.cpp language code such as en or zh."));

    auto workspace = std::make_unique<QTemporaryDir>(QDir::temp().filePath(QStringLiteral("editroom-asr-XXXXXX")));
    if (!workspace->isValid())
        return reject(tr("Could not create a temporary transcription directory."));
    m_source = source.absoluteFilePath();
    m_sourceSize = source.size();
    m_sourceModified = source.lastModified();
    m_program = cli.absoluteFilePath();
    const QString modelAbsolute = model.absoluteFilePath();
    const QString staged = needsLocalModel(modelAbsolute) ? workspace->filePath(alternateModel) : QString{};
    m_model = staged.isEmpty() ? modelAbsolute : alternateModel;
    m_language = locale.isEmpty() ? QStringLiteral("auto") : locale;
    m_diagnostics.clear();
    m_unsupportedLanguage = false;
    m_cancel = std::shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
    m_workspace = std::move(workspace);
    m_cancelled = false;
    m_stage = Stage::Extracting;
    m_sourceOffset = 0;

    const QString wav = m_workspace->filePath(inputFile);
    m_extract.setFuture(QtConcurrent::run([source = m_source, wav, modelAbsolute, staged, cancel = m_cancel] {
        const QString modelError = stageModel(modelAbsolute, staged, cancel.get());
        if (!modelError.isEmpty())
            return Extraction{modelError, 0};
        GError *failure = nullptr;
        double offset = 0;
        const bool ok = er_transcription_extract_audio(source.toUtf8().constData(), wav.toUtf8().constData(),
                                                        &offset, cancel.get(), &failure);
        const CoreError detail(failure);
        return Extraction{ok ? QString{} : coreFailure(detail.get(),
            QObject::tr("Could not prepare the source audio.")), offset};
    }));
    show(tr("Preparing source audio…"), -1);
    return true;
}

bool QtTranscription::sourceUnchanged() const
{
    const QFileInfo source(m_source);
    return source.isFile() && source.size() == m_sourceSize && source.lastModified() == m_sourceModified;
}

void QtTranscription::extractionFinished()
{
    if (m_stage != Stage::Extracting || !m_extract.isFinished())
        return;
    if (m_cancelled) {
        finish();
        return;
    }
    const Extraction extracted = m_extract.result();
    if (!extracted.error.isEmpty()) {
        finish(extracted.error);
        return;
    }
    if (!sourceUnchanged()) {
        finish(tr("The source file changed during transcription."));
        return;
    }

    m_sourceOffset = extracted.sourceOffset;
    m_stage = Stage::Recognizing;
    m_whisper.setWorkingDirectory(m_workspace->path());
    m_whisper.setProgram(m_program);
    const int threads = qBound(1, QThread::idealThreadCount() / 2, 8);
    m_whisper.setArguments({
        QStringLiteral("-m"), QDir::toNativeSeparators(m_model),
        QStringLiteral("-f"), inputFile,
        QStringLiteral("-l"), m_language,
        QStringLiteral("-t"), QString::number(threads),
        QStringLiteral("-ng"), QStringLiteral("-pp"),
        QStringLiteral("-oj"), QStringLiteral("-of"), whisperPrefix,
        QStringLiteral("-ml"), QStringLiteral("1"), QStringLiteral("-sow")
    });
    m_whisper.start();
    if (m_stage == Stage::Recognizing)
        show(tr("Recognizing speech locally…"), 0);
}

void QtTranscription::readProgress()
{
    m_diagnostics.append(m_whisper.readAllStandardError());
    constexpr qsizetype tailLimit = 12 * 1024;
    if (m_diagnostics.size() > tailLimit)
        m_diagnostics = m_diagnostics.right(tailLimit);
    if (m_stage != Stage::Recognizing || m_cancelled)
        return;
    const static QRegularExpression pattern(QStringLiteral("progress\\s*=\\s*(\\d{1,3})\\s*%"));
    QRegularExpressionMatchIterator matches = pattern.globalMatch(QString::fromUtf8(m_diagnostics));
    int value = m_progress;
    while (matches.hasNext())
        value = qMax(value, qBound(0, matches.next().captured(1).toInt(), 100));
    if (value != m_progress)
        show(m_status, value);
}

void QtTranscription::recognitionFinished(int code, QProcess::ExitStatus state)
{
    if (m_stage != Stage::Recognizing)
        return;
    readProgress();
    if (m_cancelled) {
        finish();
        return;
    }
    const auto diagnostic = m_diagnostics.toLower();
    m_unsupportedLanguage = diagnostic.contains("unknown language") || diagnostic.contains("unsupported language");
    // Some whisper.cpp versions print usage and exit successfully for an unknown language.
    if (state != QProcess::NormalExit || code != 0 || m_unsupportedLanguage) {
        const QByteArray details = m_diagnostics.trimmed().right(600);
        finish(externalFailure(QString::fromUtf8(details), m_unsupportedLanguage
            ? tr("The speech model does not support the selected language.")
            : tr("The local recognition process failed.")));
        return;
    }
    if (!sourceUnchanged()) {
        finish(tr("The source file changed during transcription."));
        return;
    }
    const QString transcript = m_workspace->filePath(transcriptFile);
    const QString error = convertTranscript(m_workspace->filePath(whisperPrefix + QStringLiteral(".json")),
                                            transcript, m_sourceOffset);
    finish(error, error.isEmpty() ? transcript : QString{});
}

void QtTranscription::cancel()
{
    if (!busy() || m_cancelled)
        return;
    m_cancelled = true;
    g_cancellable_cancel(m_cancel.get());
    if (m_whisper.state() != QProcess::NotRunning)
        m_whisper.kill();
    if (busy())
        show(tr("Cancelling transcription…"), -1);
}

void QtTranscription::finish(const QString &error, const QString &transcript)
{
    if (!busy())
        return;
    auto workspace = std::move(m_workspace);
    const bool cancelled = m_cancelled;
    m_stage = Stage::Idle;
    m_cancel.reset();
    m_cancelled = false;
    if (cancelled) {
        show(tr("Transcription cancelled"), 0);
    } else if (!error.isEmpty()) {
        show(error, 0);
        Q_EMIT failed(error);
    } else {
        show(tr("Transcription complete"), 100);
        Q_EMIT ready(transcript);
    }
    Q_EMIT finished();
}

void QtTranscription::show(const QString &status, int progress)
{
    m_status = status;
    m_progress = progress;
    Q_EMIT changed();
}
