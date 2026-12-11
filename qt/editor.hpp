#ifndef EDITROOM_QT_EDITOR_HPP
#define EDITROOM_QT_EDITOR_HPP

#include "core.hpp"
#include "export_queue.hpp"
#include "transcription.hpp"
#include "timeline_preview.hpp"

#include <QDeadlineTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QSet>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <deque>
#include <functional>
#include <vector>

class PreviewStore;
class PreviewRegistry;
class PreviewThread;
class PreviewWorker;
class QtScrubCache;
class QtMediaWatch;
class QtAudioAnalysis;
class QtSourcePreview;
class QtMcp;
#ifdef Q_OS_WIN
class MagicController;
#endif
class SceneLibrary;
struct SceneEntry;
class QtWorkspaceRecovery;
class EditorSessions;
struct TranscriptKey;

class EditorClipboard final : public QObject {
    Q_OBJECT

Q_SIGNALS:
    void changed();

private:
    friend class EditorController;
    ClipClipboard contents;
    QUuid origin;
};

struct EditorServices {
    std::shared_ptr<QtExportQueue> exports;
    std::shared_ptr<QtMcp> mcp;
    std::shared_ptr<EditorClipboard> clipboard;
    std::shared_ptr<PreviewThread> previewThread;
    std::shared_ptr<QtScrubCache> scrubCache;
};

struct ImportedMedia {
    std::vector<std::shared_ptr<ErAsset>> assets;
    QStringList folders;
    QStringList errors;
};

struct MediaReplacement {
    QString id;
    QString originalPath;
    std::shared_ptr<ErAsset> media;
    bool required = false;
};

struct MediaRepair {
    QUuid document;
    QString oldFolder;
    QString newFolder;
    QList<MediaReplacement> replacements;
    QString error;
    bool reload = false;
};

class EditorController final : public QObject {
    Q_OBJECT
    Q_MOC_INCLUDE("source_preview.hpp")
    Q_PROPERTY(QString title READ title NOTIFY documentChanged FINAL)
    Q_PROPERTY(QUrl projectUrl READ projectUrl NOTIFY documentChanged FINAL)
    Q_PROPERTY(bool dirty READ dirty NOTIFY documentChanged FINAL)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY documentChanged FINAL)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY documentChanged FINAL)
    Q_PROPERTY(bool canPaste READ canPaste NOTIFY clipboardChanged FINAL)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged FINAL)
    Q_PROPERTY(QString selectedClipId READ selectedClipId NOTIFY selectionChanged FINAL)
    Q_PROPERTY(QString selectedAssetId READ selectedAssetId NOTIFY selectionChanged FINAL)
    Q_PROPERTY(QVariantList assets READ assets NOTIFY modelsChanged FINAL)
    Q_PROPERTY(QVariantList mediaFolders READ mediaFolders NOTIFY modelsChanged FINAL)
    Q_PROPERTY(quint64 sceneIndexRevision READ sceneIndexRevision NOTIFY sceneIndexChanged FINAL)
    Q_PROPERTY(QVariantList tracks READ tracks NOTIFY modelsChanged FINAL)
    Q_PROPERTY(QVariantList markers READ markers NOTIFY modelsChanged FINAL)
    Q_PROPERTY(QVariantList captionTimeline READ captionTimeline NOTIFY modelsChanged FINAL)
    Q_PROPERTY(double duration READ duration NOTIFY modelsChanged FINAL)
    Q_PROPERTY(double fps READ fps NOTIFY modelsChanged FINAL)
    Q_PROPERTY(int frameWidth READ frameWidth NOTIFY modelsChanged FINAL)
    Q_PROPERTY(int frameHeight READ frameHeight NOTIFY modelsChanged FINAL)
    Q_PROPERTY(bool hdrEnabled READ hdrEnabled NOTIFY modelsChanged FINAL)
    Q_PROPERTY(bool hdrExportAvailable READ hdrExportAvailable CONSTANT FINAL)
    Q_PROPERTY(double inPoint READ inPoint NOTIFY modelsChanged FINAL)
    Q_PROPERTY(double outPoint READ outPoint NOTIFY modelsChanged FINAL)
    Q_PROPERTY(bool hasRange READ hasRange NOTIFY modelsChanged FINAL)
    Q_PROPERTY(double time READ time NOTIFY timeChanged FINAL)
    Q_PROPERTY(QVariantMap audioMeters READ audioMeters NOTIFY audioMetersChanged FINAL)
    Q_PROPERTY(double skimTime READ skimTime NOTIFY skimTimeChanged FINAL)
    Q_PROPERTY(bool skimming READ skimming WRITE setSkimming NOTIFY scrubPreferencesChanged FINAL)
    Q_PROPERTY(bool audioScrubbing READ audioScrubbing WRITE setAudioScrubbing NOTIFY scrubPreferencesChanged FINAL)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged FINAL)
    Q_PROPERTY(bool loopPlayback READ loopPlayback NOTIFY loopPlaybackChanged FINAL)
    Q_PROPERTY(bool importing READ importing NOTIFY importingChanged FINAL)
    Q_PROPERTY(bool exporting READ exporting NOTIFY exportingChanged FINAL)
    Q_PROPERTY(QtExportQueue *exportQueue READ exportQueue CONSTANT FINAL)
    Q_PROPERTY(QUrl previewSource READ previewSource NOTIFY previewChanged FINAL)
    Q_PROPERTY(bool previewIsProxy READ previewIsProxy NOTIFY previewChanged FINAL)
    Q_PROPERTY(bool previewIsRendered READ previewIsRendered NOTIFY previewChanged FINAL)
    Q_PROPERTY(bool playbackPreviewPreparing READ playbackPreviewPreparing NOTIFY playbackPreviewChanged FINAL)
    Q_PROPERTY(bool playbackPreviewReady READ playbackPreviewReady NOTIFY playbackPreviewChanged FINAL)
    Q_PROPERTY(QtSourcePreview *sourcePreview READ sourcePreview CONSTANT FINAL)
    Q_PROPERTY(bool playbackProxiesEnabled READ playbackProxiesEnabled WRITE setPlaybackProxiesEnabled
               NOTIFY playbackProxiesChanged FINAL)
    Q_PROPERTY(QString viewIdentity READ viewIdentity CONSTANT FINAL)
    Q_PROPERTY(bool mcpEnabled READ mcpEnabled NOTIFY mcpChanged FINAL)
#ifdef Q_OS_WIN
    Q_MOC_INCLUDE("magic_controller.hpp")
    Q_PROPERTY(MagicController *magic READ magic CONSTANT FINAL)
#endif
    Q_PROPERTY(bool autosaveEnabled READ autosaveEnabled NOTIFY autosaveChanged FINAL)
    Q_PROPERTY(QtTranscription *transcription READ transcription CONSTANT FINAL)
    Q_PROPERTY(QUrl transcriptionCli READ transcriptionCli NOTIFY transcriptionRuntimeChanged FINAL)
    Q_PROPERTY(QUrl transcriptionModel READ transcriptionModel NOTIFY transcriptionRuntimeChanged FINAL)
    Q_PROPERTY(QString transcriptionLanguage READ transcriptionLanguage NOTIFY transcriptionRuntimeChanged FINAL)
    Q_PROPERTY(QStringList recentProjects READ recentProjects NOTIFY recentProjectsChanged FINAL)

public:
    explicit EditorController(std::shared_ptr<PreviewStore> preview, QObject *parent = nullptr,
                              const EditorServices &services = {});
    ~EditorController() override;

    QString title() const;
    QUrl projectUrl() const;
    bool dirty() const;
    bool canUndo() const;
    bool canRedo() const;
    static constexpr size_t historyLimit = 200;
    static constexpr size_t historyBudget = 256 * 1024 * 1024;
    size_t historyBytes() const { return m_historyBytes; }
    size_t undoSteps() const { return m_undo.size(); }
    size_t redoSteps() const { return m_redo.size(); }
    bool canPaste() const;
    QString status() const;
    QString selectedClipId() const;
    QString selectedAssetId() const;
    QVariantList assets() const;
    QVariantList mediaFolders() const;
    QVariantList tracks() const;
    QVariantList markers() const;
    QVariantList captionTimeline() const;
    double duration() const;
    double fps() const;
    int frameWidth() const;
    int frameHeight() const;
    bool hdrEnabled() const;
    bool hdrExportAvailable() const;
    double inPoint() const;
    double outPoint() const;
    bool hasRange() const;
    double time() const;
    bool playing() const;
    bool loopPlayback() const;
    bool importing() const;
    bool exporting() const;
    QtExportQueue *exportQueue() const;
    QUrl previewSource() const;
    bool previewIsProxy() const;
    bool previewIsRendered() const;
    bool playbackPreviewPreparing() const;
    bool playbackPreviewReady() const;
    QVariantMap audioMeters() const;
    Q_INVOKABLE QVariantList clipWaveform(const QString &id, double from, double to, int columns) const;
    double skimTime() const;
    bool skimming() const;
    bool audioScrubbing() const;
    QtSourcePreview *sourcePreview() const;
    bool playbackProxiesEnabled() const;
    QString viewIdentity() const;
    bool mcpEnabled() const;
#ifdef Q_OS_WIN
    MagicController *magic();
#endif
    QUrl mcpEndpoint() const;
    bool autosaveEnabled() const;
    QStringList recentProjects() const;
    void startMcp();
    void enableWorkspace(const QString &directory = {}, bool reopen = true);
    void setForeground(bool foreground);
    QtTranscription *transcription() const;
    QUrl transcriptionCli() const;
    QUrl transcriptionModel() const;
    QString transcriptionLanguage() const;

    Q_INVOKABLE void newProject();
    Q_INVOKABLE bool openProject(const QUrl &file);
    Q_INVOKABLE bool saveProject(const QUrl &file);
    Q_INVOKABLE void importMedia(const QVariantList &urls);
    Q_INVOKABLE QVariantList mediaEntries(const QString &folder, const QString &search) const;
    quint64 sceneIndexRevision() const;
    const SceneEntry *sceneEntry(const QString &path) const;
    Q_INVOKABLE QVariantMap mediaForClip(const QString &id) const;
    Q_INVOKABLE void refreshMedia();
    Q_INVOKABLE void relinkMedia(const QString &id, const QUrl &replacement);
    Q_INVOKABLE void reloadMedia(const QString &id);
    Q_INVOKABLE void relinkMediaFolder(const QString &path, const QUrl &folder);
    Q_INVOKABLE int mediaUses(const QString &id, const QString &folder = {}) const;
    Q_INVOKABLE void removeMedia(const QString &id, const QString &folder = {});
    Q_INVOKABLE void revealMedia(const QString &path) const;
    Q_INVOKABLE void selectAsset(const QString &id);
    Q_INVOKABLE void selectClip(const QString &id);
    Q_INVOKABLE void placeSelected(const QString &trackId = {});
    Q_INVOKABLE void seek(double seconds);
    Q_INVOKABLE void scrubTo(double seconds);
    Q_INVOKABLE void finishScrub();
    Q_INVOKABLE void skimTo(double seconds);
    Q_INVOKABLE void finishSkim();
    Q_INVOKABLE void setSkimming(bool enabled);
    Q_INVOKABLE void setAudioScrubbing(bool enabled);
    Q_INVOKABLE void togglePlayback();
    Q_INVOKABLE void setPlaybackProxiesEnabled(bool enabled);
    Q_INVOKABLE void preparePlaybackPreview();
    Q_INVOKABLE void cancelPlaybackPreview();
    Q_INVOKABLE bool openSourcePreview(const QString &id);
    Q_INVOKABLE void setLoopPlayback(bool enabled);
    Q_INVOKABLE void splitSelected();
    Q_INVOKABLE void removeSelected();
    Q_INVOKABLE void rippleDelete();
    Q_INVOKABLE void rippleTrim(bool trimStart);
    Q_INVOKABLE void closeGap(const QString &trackId);
    Q_INVOKABLE void closeAllGaps(const QString &trackId = {});
    Q_INVOKABLE void detachAudio();
    Q_INVOKABLE void copySelection(bool cut);
    Q_INVOKABLE void pasteAtPlayhead();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void moveClip(const QString &clipId, const QString &trackId, double start);
    Q_INVOKABLE void trimClip(const QString &clipId, double start, double end);
    Q_INVOKABLE void addMarker();
    Q_INVOKABLE void setRangePoint(bool isIn);
    Q_INVOKABLE void clearRange();
    Q_INVOKABLE void addTrack(const QString &kind);
    Q_INVOKABLE void setTrackFlag(const QString &trackId, const QString &flag, bool enabled);
    Q_INVOKABLE void setTrackGain(const QString &trackId, double db);
    Q_INVOKABLE bool setTrackDucking(const QString &trackId, const QString &keyTrackId, double db);
    Q_INVOKABLE void moveTrack(const QString &trackId, bool up);
    Q_INVOKABLE void removeTrack(const QString &trackId);
    Q_INVOKABLE void reverseSelected();
    Q_INVOKABLE void freezeSelected();
    Q_INVOKABLE void exportProject(const QUrl &file, int format, bool includeAudio = true, bool rangeOnly = false);
    Q_INVOKABLE QVariantMap exportLayout(const QVariantMap &settings) const;
    Q_INVOKABLE void exportWithSettings(const QUrl &file, const QVariantMap &settings);
    Q_INVOKABLE void cancelExport();
    Q_INVOKABLE QVariantMap clipProperties(const QString &clipId) const;
    Q_INVOKABLE QStringList gradeLooks() const;
    Q_INVOKABLE QVariantMap motionPreset(int mode, double from, double duration) const;
    Q_INVOKABLE bool applyClipProperties(const QString &clipId, const QVariantMap &settings);
    Q_INVOKABLE void addGeneratedClip(bool title);
    Q_INVOKABLE void setMcpEnabled(bool enabled);
    Q_INVOKABLE void copyMcpEndpoint();
    Q_INVOKABLE QVariantList agentConnections() const;
    Q_INVOKABLE QString configureAgent(const QString &client, bool enabled) const;
    Q_INVOKABLE void setAutosaveEnabled(bool enabled);
    Q_INVOKABLE void clearRecentProjects();
    Q_INVOKABLE QUrl localFileUrl(const QString &path) const;
    Q_INVOKABLE void discardRecovery();
    Q_INVOKABLE QVariantMap captionPanel(const QString &clipId) const;
    Q_INVOKABLE void importCaptionSource(const QUrl &file, const QString &clipId, bool words);
    Q_INVOKABLE void setCaptionsForClip(const QString &clipId, bool enabled);
    Q_INVOKABLE void editCaptionCue(const QString &assetId, double sourceStart, const QString &value);
    Q_INVOKABLE void editCaptionStyle(const QVariantMap &values);
    Q_INVOKABLE void removeCaptionTrack();
    Q_INVOKABLE bool setSequenceProfile(int width, int height, double fps, bool hdr);
    Q_INVOKABLE void transcribeCaptions(const QString &clipId, const QUrl &cliFile, const QUrl &modelFile,
                                        const QString &language);
    Q_INVOKABLE bool setTranscriptionRuntime(const QUrl &cliFile, const QUrl &modelFile, const QString &language);

Q_SIGNALS:
    void sceneIndexChanged();
    void documentChanged();
    void clipboardChanged();
    void statusChanged();
    void selectionChanged();
    void modelsChanged();
    void timeChanged();
    void skimTimeChanged();
    void scrubPreferencesChanged();
    void waveformsChanged();
    void transcriptionRuntimeChanged();
    void audioMetersChanged();
    void playingChanged();
    void previewFailed(const QString &error);
    void loopPlaybackChanged();
    void importingChanged();
    void exportingChanged();
    void previewChanged();
    void playbackProxiesChanged();
    void playbackPreviewChanged();
    void mcpChanged();
    void autosaveChanged();
    void recentProjectsChanged();

private:
    friend class QtMcp;
#ifdef Q_OS_WIN
    friend class MagicController;
#endif
    friend class EditorSessions;
    struct Snapshot {
        Project project;
        quint64 revision;
        QSet<QString> knownAssets;
        size_t bytes = 0;
    };
    struct ScrubAudioResult {
        std::shared_ptr<GBytes> pcm;
        QString error;
        bool failed = false;
    };
    using ImportCompletion = std::function<void(const ErProject *, const std::vector<const ErAsset *> &, qsizetype)>;
    struct ImportRequest {
        QStringList paths;
        ImportCompletion completion;
    };

    void replaceProject(Project project, const QString &path);
    void mutate(const QString &message, const std::function<bool(GError **)> &operation);
    void commit(Project before, const QString &message);
    void commitLibraryChange(const QString &message, bool clearHistory = false);
    void clearHistory();
    void commitMediaUpdate(Project update, bool resetHistory, const QString &message);
    void trimHistory();
    void restore(std::vector<Snapshot> &from, std::vector<Snapshot> &to, const QString &message, bool redo);
    void refreshProject();
    void queueImport(ImportRequest request);
    void importFinished();
    void startImport(ImportRequest request);
    void finishImportChain();
    void startMediaRepair(const QString &id, const QString &folder, const QString &destination, bool reload);
    void finishMediaRepair();
    void syncMediaWatch();
    void applyMediaChanges();
    void setStatus(const QString &message);
    void setTime(double seconds);
    double frameTime(double seconds) const;
    void setPlaying(bool playing);
    void setTimelinePlayback(bool playing);
    void setPreviewReserved(bool reserved);
    void updateMagicHistory(JsonArray *entries);
    void playbackSpan(double &start, double &end) const;
    void requestPreview();
    void submitPreview();
    void startPreviewWorker();
    void finishPlaybackPreview();
    void invalidatePlaybackPreview(bool keepReusable = false);
    void attachSourcePreview(const std::shared_ptr<PreviewRegistry> &registry);
    void syncScrubSources();
    bool refreshScrubPaths();
    void updateRecovery();
    QString enqueueExport(const QString &path, const ErExportOptions &options, bool rangeOnly,
                          ErExportLayout *layout, QString *error);
    bool clearSkim();
    void setScrubPreferences(bool audio, bool skim);
    void prepareScrubAudio();
    void finishScrubAudio();
    void invalidateScrubAudio();
    void silenceScrubAudio(bool releaseDevice = false);
    void audition(double seconds);
    void playPendingAudition();
    void updateAudioMeters();
    void resetAudioMeters();

    Project m_project;
    QString m_projectPath;
    QString m_status;
    QString m_selectedAsset;
    QString m_selectedClip;
    std::vector<Snapshot> m_undo;
    std::vector<Snapshot> m_redo;
    size_t m_historyBytes = 0;
    quint64 m_revision = 0;
    quint64 m_savedRevision = 0;
    quint64 m_lastRevision = 0;
    QUuid m_documentToken = QUuid::createUuid();
    std::shared_ptr<EditorClipboard> m_clipboard;
    double m_time = 0;
    bool m_playing = false;
    bool m_loop = false;
    bool m_importing = false;
    QFutureWatcher<ImportedMedia> m_importJob;
    ImportCompletion m_importCompletion;
    std::deque<ImportRequest> m_pendingImports;
    QFutureWatcher<MediaRepair> m_mediaRepair;
    std::unique_ptr<QtMediaWatch> m_mediaWatch;
    std::unique_ptr<QtAudioAnalysis> m_audioAnalysis;
    QHash<QString, QString> m_unavailableAssets;
    QSet<QString> m_unavailableFolders;
    std::shared_ptr<QtExportQueue> m_exports;
    std::shared_ptr<PreviewStore> m_preview;
    std::weak_ptr<PreviewRegistry> m_previewRegistry;
    const QString m_previewId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::shared_ptr<PreviewThread> m_previewThread;
    std::unique_ptr<QtSourcePreview> m_sourcePreview;
    PreviewWorker *m_previewWorker = nullptr;
    ProjectSnapshot m_previewSnapshot;
    QFutureWatcher<TimelinePreviewResult> m_renderJob;
    std::shared_ptr<GCancellable> m_renderCancel;
    std::shared_ptr<const RenderedTimelinePreview> m_renderedPlayback;
    std::shared_ptr<const RenderedTimelinePreview> m_reusablePlayback;
    quint64 m_renderGeneration = 0;
    std::shared_ptr<QtScrubCache> m_scrubCache;
    QHash<QString, QString> m_scrubSources;
    QHash<QString, QString> m_scrubPaths;
    quint64 m_modelGeneration = 0;
    quint64 m_requestId = 0;
    quint64 m_frameSerial = 0;
    quint64 m_firstScrubRequest = 0;
    quint64 m_displayedRequest = 0;
    QFutureWatcher<ScrubAudioResult> m_scrubAudioJob;
    std::shared_ptr<GCancellable> m_scrubAudioCancel;
    ScrubAudioResult m_scrubAudio;
    QByteArray m_pendingAudition;
    QDeadlineTimer m_auditionDeadline;
    double m_pendingAuditionTime = 0;
    QTimer m_audioMeterTimer;
    QDeadlineTimer m_auditionMeterUntil;
    double m_auditionMeterTime = 0;
    double m_skimTime = -1;
    bool m_skimming = true;
    bool m_audioScrubbing = false;
    bool m_hasFrame = false;
    bool m_proxyFrame = false;
    bool m_renderedFrame = false;
    bool m_playbackProxiesEnabled = true;
    bool m_scrubbing = false;
    bool m_previewPending = false;
    bool m_previewBusy = false;
    bool m_foreground = true;
    bool m_previewReserved = false;
    bool m_draftPreview = false;
    double m_monitorVolume = 1;
    std::shared_ptr<QtMcp> m_mcp;
#ifdef Q_OS_WIN
    std::unique_ptr<MagicController> m_magic;
#endif
    std::unique_ptr<SceneLibrary> m_scenes;
    std::unique_ptr<QtWorkspaceRecovery> m_workspace;
    std::unique_ptr<QtTranscription> m_transcription;
    QUuid m_recognitionDocument;
    QString m_recognitionClip;
    QString m_recognitionAsset;
    QString m_recognitionPath;
    std::unique_ptr<TranscriptKey> m_recognitionKey;
};

#endif
