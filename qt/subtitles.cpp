#include "editor.hpp"
#include "mcp.hpp"
#include "speech_library.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryFile>

#include <QColor>

namespace {
QColor color(const ErColor &value)
{
    return QColor::fromRgbF(value.r, value.g, value.b, value.a);
}

void editColor(const QVariantMap &settings, const QString &name, ErColor &value)
{
    if (settings.contains(name)) {
        const QColor selected = settings.value(name).value<QColor>();
        if (selected.isValid())
            value = {selected.redF(), selected.greenF(), selected.blueF(), selected.alphaF()};
    }
}
} // namespace

QVariantMap EditorController::captionPanel(const QString &clipId) const
{
    const auto id = clipId.toUtf8();
    const ErAsset *source = er_project_caption_asset(m_project.get(), id.constData());
    ErCaptionStyle style{};
    const bool active = er_project_get_caption_style(m_project.get(), &style);
    QVariantList cues;
    if (source) {
        const GPtrArray *data = er_project_caption_cues(m_project.get(), source->id);
        for (guint i = 0; data && i < data->len; i++) {
            const auto *cue = static_cast<const ErCaptionCue *>(data->pdata[i]);
            const char *text = er_project_caption_cue_text(m_project.get(), source->id, cue);
            cues.append(QVariantMap{{QStringLiteral("start"), cue->start}, {QStringLiteral("end"), cue->end},
                                    {QStringLiteral("text"), QString::fromUtf8(text)}});
        }
    }
    return {
        {QStringLiteral("assetId"), source ? QString::fromUtf8(source->id) : QString{}},
        {QStringLiteral("name"), source ? QString::fromUtf8(source->name) : QString{}},
        {QStringLiteral("enabled"), bool(er_project_clip_has_captions(m_project.get(), id.constData()))},
        {QStringLiteral("cues"), cues},
        {QStringLiteral("style"), QVariantMap{
            {QStringLiteral("active"), active}, {QStringLiteral("hidden"), bool(style.hidden)},
            {QStringLiteral("highlight"), bool(style.highlight)}, {QStringLiteral("outline"), bool(style.outline)},
            {QStringLiteral("size"), style.size}, {QStringLiteral("y"), style.y},
            {QStringLiteral("textColor"), color(style.text_color)},
            {QStringLiteral("highlightColor"), color(style.highlight_color)},
            {QStringLiteral("outlineColor"), color(style.outline_color)}}}
    };
}

QVariantList EditorController::captionTimeline() const
{
    std::unique_ptr<GPtrArray, decltype(&g_ptr_array_unref)> captions(
        er_project_caption_layout(m_project.get()), g_ptr_array_unref);
    QVariantList result;
    for (guint i = 0; i < captions->len; i++) {
        const auto *caption = static_cast<const ErTimelineCaption *>(captions->pdata[i]);
        result.append(QVariantMap{{QStringLiteral("start"), caption->start},
            {QStringLiteral("end"), caption->end}, {QStringLiteral("text"), QString::fromUtf8(caption->text)}});
    }
    return result;
}

void EditorController::importCaptionSource(const QUrl &file, const QString &clipId, bool words)
{
    if (m_importing || !file.isLocalFile() || file.toLocalFile().isEmpty())
        return;
    const QByteArray id = clipId.toUtf8();
    const QByteArray path = file.toLocalFile().toUtf8();
    mutate(tr("Captions imported"), [&](GError **error) {
        return words ? er_project_import_caption_words(m_project.get(), id.constData(), path.constData(), error)
                     : er_project_import_srt(m_project.get(), id.constData(), path.constData(), error);
    });
}

void EditorController::setCaptionsForClip(const QString &clipId, bool enabled)
{
    const QByteArray id = clipId.toUtf8();
    mutate(enabled ? tr("Clip captions enabled") : tr("Clip captions disabled"), [&](GError **error) {
        return er_project_set_captioned(m_project.get(), id.constData(), enabled, error);
    });
}

void EditorController::editCaptionCue(const QString &assetId, double sourceStart, const QString &value)
{
    const QByteArray id = assetId.toUtf8();
    const QByteArray text = value.toUtf8();
    mutate(tr("Caption corrected"), [&](GError **error) {
        return er_project_set_caption_cue_text(m_project.get(), id.constData(), sourceStart, text.constData(), error);
    });
}

void EditorController::editCaptionStyle(const QVariantMap &values)
{
    ErCaptionStyle style{};
    er_project_get_caption_style(m_project.get(), &style);
    style.size = values.value(QStringLiteral("size"), style.size).toDouble();
    style.y = values.value(QStringLiteral("y"), style.y).toDouble();
    style.hidden = values.value(QStringLiteral("hidden"), bool(style.hidden)).toBool();
    style.highlight = values.value(QStringLiteral("highlight"), bool(style.highlight)).toBool();
    style.outline = values.value(QStringLiteral("outline"), bool(style.outline)).toBool();
    editColor(values, QStringLiteral("textColor"), style.text_color);
    editColor(values, QStringLiteral("highlightColor"), style.highlight_color);
    editColor(values, QStringLiteral("outlineColor"), style.outline_color);
    mutate(tr("Caption style changed"), [&](GError **error) {
        return er_project_set_caption_style(m_project.get(), &style, error);
    });
}

void EditorController::removeCaptionTrack()
{
    mutate(tr("Caption track removed"), [this](GError **) {
        return er_project_remove_caption_track(m_project.get());
    });
}

QtTranscription *EditorController::transcription() const
{
    return m_transcription.get();
}

QUrl EditorController::transcriptionCli() const { return QUrl::fromLocalFile(SpeechRuntime::load().cli); }
QUrl EditorController::transcriptionModel() const { return QUrl::fromLocalFile(SpeechRuntime::load().model); }
QString EditorController::transcriptionLanguage() const { return SpeechRuntime::load().language; }

bool EditorController::setTranscriptionRuntime(const QUrl &cliFile, const QUrl &modelFile,
                                               const QString &language)
{
    if (!cliFile.isLocalFile() || !modelFile.isLocalFile() || cliFile.toLocalFile().isEmpty() ||
        modelFile.toLocalFile().isEmpty()) {
        setStatus(tr("Select a local whisper executable and a model."));
        return false;
    }
    QString code = language.trimmed().toLower();
    const SpeechRuntime runtime{QFileInfo(cliFile.toLocalFile()).absoluteFilePath(),
        QFileInfo(modelFile.toLocalFile()).absoluteFilePath(), code.isEmpty() ? QStringLiteral("auto") : code};
    if (!runtime.available()) {
        setStatus(tr("Choose a working whisper.cpp executable, a model and a language code."));
        return false;
    }
    runtime.save();
    Q_EMIT transcriptionRuntimeChanged();
    return true;
}

void EditorController::transcribeCaptions(const QString &clipId, const QUrl &cliFile, const QUrl &modelFile,
                                           const QString &language)
{
    if (m_transcription->busy())
        return;
    const QByteArray id = clipId.toUtf8();
    const ErAsset *asset = er_project_caption_asset(m_project.get(), id.constData());
    if (!asset) {
        setStatus(tr("Select a sound clip, a local whisper executable and a model."));
        return;
    }
    if (!setTranscriptionRuntime(cliFile, modelFile, language))
        return;
    const auto runtime = SpeechRuntime::load();
    m_recognitionDocument = m_documentToken;
    m_recognitionClip = clipId;
    m_recognitionAsset = QString::fromUtf8(asset->id);
    m_recognitionPath = QString::fromUtf8(asset->path);
    const auto key = transcriptKey(m_recognitionPath, runtime.cli, runtime.model, runtime.language);
    m_recognitionKey = key ? std::make_unique<TranscriptKey>(*key) : nullptr;
    if (key) {
        const auto transcript = m_mcp->speechLibrary().cache().lookup(*key);
        if (transcript) {
            if (transcript->words.isEmpty()) {
                setStatus(tr("No speech was recognized in the source."));
                return;
            }
            QJsonArray words;
            for (const auto &word : transcript->words) {
                words.append(QJsonObject{{QStringLiteral("start"), word.start}, {QStringLiteral("end"), word.end},
                                         {QStringLiteral("text"), word.text}});
            }
            const auto json = QJsonDocument(QJsonObject{{QStringLiteral("language"), transcript->language},
                                                       {QStringLiteral("words"), words}}).toJson(QJsonDocument::Compact);
            QTemporaryFile file;
            if (!file.open() || file.write(json) != json.size() || !file.flush()) {
                setStatus(tr("Could not prepare the cached transcript for captions."));
                return;
            }
            file.close();
            if (key->current()) {
                importCaptionSource(QUrl::fromLocalFile(file.fileName()), clipId, true);
                return;
            }
            setStatus(tr("The source or transcription runtime changed during recognition."));
            return;
        }
    }
    QString failure;
    if (!m_transcription->start(m_recognitionPath, runtime.cli, runtime.model, runtime.language, &failure))
        setStatus(failure);
}
