#include "transcription.hpp"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <cstdlib>

extern "C" {
#include "transcription_audio.h"
#include "captions.h"
}

namespace {
void require(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
}

void checkPcm(const QString &source, const QString &wav)
{
    GError *failure = nullptr;
    const bool ok = er_transcription_extract_audio(source.toUtf8().constData(), wav.toUtf8().constData(),
                                                   nullptr, nullptr, &failure);
    const CoreError error(failure);
    require(ok, error ? error->message : "Extracting source PCM failed");
    QFile file(wav);
    require(file.open(QIODevice::ReadOnly), "Cannot open extracted PCM");
    const QByteArray bytes = file.readAll();
    require(bytes.startsWith("RIFF") && bytes.mid(8, 8) == "WAVEfmt " && bytes.mid(36, 4) == "data"
         && bytes.size() > 96044 && quint8(bytes[22]) == 1 && quint8(bytes[24]) == 0x80 &&
            quint8(bytes[25]) == 0x3e && quint8(bytes[34]) == 16, "Expected a 16 kHz mono PCM WAV");
    require(bytes.mid(44, 32000) == QByteArray(32000, '\0'), "The original one-second lead was not preserved");
    int voiced = 0;
    for (int i = 32000; i < 48000; i++) {
        unsigned raw = quint8(bytes[44 + i * 2]) | (quint8(bytes[45 + i * 2]) << 8);
        voiced += std::abs(raw > 32767 ? int(raw) - 65536 : int(raw)) > 250;
    }
    require(voiced > 300, "Decoded WAV does not contain actual speech");
}

void checkResult(const QString &result, const QString &source)
{
    QFile transcript(result);
    require(transcript.open(QIODevice::ReadOnly), "Result unavailable during direct ready callback");
    const QJsonObject data = QJsonDocument::fromJson(transcript.readAll()).object();
    const QJsonArray words = data.value(QStringLiteral("words")).toArray();
    require(words.size() >= 10 && data.value(QStringLiteral("language")).toString() == QStringLiteral("en"),
            "Expected timestamped English speech");
    QString text;
    double last = 0;
    for (const QJsonValue &entry : words) {
        const QJsonObject word = entry.toObject();
        const double start = word.value(QStringLiteral("start")).toDouble(-1);
        const double end = word.value(QStringLiteral("end")).toDouble(-1);
        if (start < 1.1 || start < last || end <= start)
            qInfo() << "Unexpected source interval:" << word << "previous start" << last;
        require(start >= 1.1 && start >= last && end > start, "Recognizer did not preserve source offsets");
        last = start;
        text += word.value(QStringLiteral("text")).toString() + u' ';
    }
    require(text.contains(QStringLiteral("apple"), Qt::CaseInsensitive) &&
            text.contains(QStringLiteral("window"), Qt::CaseInsensitive) &&
            text.contains(QStringLiteral("door"), Qt::CaseInsensitive), "Expected spoken words not detected");

    GError *failure = nullptr;
    Asset input(er_media_probe(source.toUtf8().constData(), &failure));
    require(bool(input) && !failure, failure ? failure->message : "Could not probe actual speech fixture");
    Project project(er_project_new());
    const ErAsset *asset = er_project_add_asset(project.get(), input.get(), &failure);
    require(asset && !failure, "Could not add actual speech fixture");
    const auto *v = static_cast<const ErTrack *>(project->video_tracks->pdata[0]);
    const auto *a = static_cast<const ErTrack *>(project->audio_tracks->pdata[0]);
    const ErClip *clip = er_project_place(project.get(), asset->id, v->id, a->id, 0, &failure);
    require(clip && !failure, "Could not place linked sound");
    const bool imported = er_project_import_caption_words(project.get(), clip->id, result.toUtf8().constData(), &failure);
    const CoreError error(failure);
    require(imported, error ? error->message : "Could not apply real recognized words");
    require(er_project_clip_has_captions(project.get(), clip->id), "Captioned clip did not retain captions");
    const auto *cues = er_project_caption_cues(project.get(), asset->id);
    require(cues && cues->len == guint(words.size()), "Whisper words lost during import");
    const auto *first = static_cast<const ErCaptionCue *>(cues->pdata[0]);
    qInfo() << "Real recognition:" << text.trimmed() << "first word offset" << first->start << "seconds";
}

enum class Run { Success, Cancel, Changed, Unsupported };

void exercise(const QString &exe, const QString &model, const QString &source, Run expected)
{
    QtTranscription transcription;
    QEventLoop loop;
    bool ready = false, failed = false, action = false, finished = false, progressed = false;
    QObject::connect(&transcription, &QtTranscription::ready, &loop, [&](const QString &path) {
        ready = true;
        require(expected == Run::Success, "Unexpected words after cancellation or media replacement");
        checkResult(path, source);
    });
    QObject::connect(&transcription, &QtTranscription::failed, &loop, [&](const QString &error) {
        failed = true;
        require((expected == Run::Changed && error.contains(QStringLiteral("source file changed"))) ||
                (expected == Run::Unsupported && transcription.unsupportedLanguage() &&
                 error == QStringLiteral("The speech model does not support the selected language.")), qPrintable(error));
    });
    QObject::connect(&transcription, &QtTranscription::changed, &loop, [&] {
        if (!transcription.busy())
            return;
        if (transcription.progress() > 0)
            progressed = true;
        if (action || !transcription.status().contains(QStringLiteral("Recognizing")))
            return;
        action = true;
        if (expected == Run::Cancel) {
            QTimer::singleShot(10, &transcription, &QtTranscription::cancel);
        } else if (expected == Run::Changed) {
            QFile media(source);
            require(media.open(QIODevice::ReadWrite) &&
                    media.setFileTime(QDateTime::currentDateTime().addSecs(8), QFileDevice::FileModificationTime),
                    "Could not simulate a source edit");
        }
    });
    QObject::connect(&transcription, &QtTranscription::finished, &loop, [&] {
        finished = true;
        loop.quit();
    });
    QTimer::singleShot(35000, &loop, &QEventLoop::quit);
    QString error;
    require(transcription.start(source, exe, model, expected == Run::Unsupported ? QStringLiteral("zz")
                                                                              : QStringLiteral("en"), &error), qPrintable(error));
    loop.exec();
    require(finished && !transcription.busy() && action, "Offline recognition did not settle");
    if (expected == Run::Success)
        require(ready && !failed && progressed && transcription.progress() == 100, "Real recognition status failed");
    else if (expected == Run::Changed || expected == Run::Unsupported)
        require(failed && !ready, "Changed media produced stale captions");
    else
        require(!ready && !failed && transcription.status() == QStringLiteral("Transcription cancelled"),
                "Cancelled recognition changed the output");
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() != 4) {
        fputs("Usage: qt_transcription_test whisper-cli model delayed-speech.mp4\n", stderr);
        return 2;
    }
    QTemporaryDir temp;
    require(temp.isValid(), "Could not create offline ASR fixture directory");
    checkPcm(args[3], temp.filePath(QStringLiteral("extracted.wav")));
    exercise(args[1], args[2], args[3], Run::Success);
    exercise(args[1], args[2], args[3], Run::Cancel);
    const QString changed = temp.filePath(QStringLiteral("changed.mp4"));
    require(QFile::copy(args[3], changed), "Could not copy stale-input fixture");
    exercise(args[1], args[2], changed, Run::Changed);
    exercise(args[1], args[2], args[3], Run::Unsupported);
    puts("Offline speech, PCM timing, cancellation and stale-source detection passed.");
    return 0;
}
