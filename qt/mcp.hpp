#ifndef EDITROOM_QT_MCP_HPP
#define EDITROOM_QT_MCP_HPP

#include "core.hpp"

extern "C" {
#include "mcp_server.h"
}

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSemaphore>
#include <QString>
#include <QThreadPool>
#include <QTimer>

class EditorController;
class MagicController;
class QtExportQueue;
class SpeechLibrary;

class QtMcp
{
public:
    explicit QtMcp(EditorController &editor);
    explicit QtMcp(EditorController *editor);
    ~QtMcp();

    bool start(quint16 port, QString *error, const QByteArray &draftPath = {});
    void stop();
    quint16 port() const;
    void setEditor(EditorController *editor);
    SpeechLibrary &speechLibrary() const;

private:
    friend class MagicController;
    static gboolean readState(gpointer self, ErMcpState *state);
    static void commitEdit(gpointer self, const ErMcpState *state,
                           ErProject *before, const char *message);
    static gboolean exportStart(gpointer self, const ErMcpState *state, const ErMcpExportRequest *request,
                                ErMcpExportStarted *started, GError **error);
    static void exportJobs(gpointer self, ErMcpExportVisit visit, gpointer data);
    static gboolean exportCancel(gpointer self, const char *id, GError **error);
    static gpointer imageStart(gpointer self, const ErMcpState *state, const ErMcpImageRequest *request,
                               GError **error);
    static gboolean imagePoll(gpointer job, ErMcpImageResult *result, GError **error);
    static void imageFree(gpointer job);
    static gpointer transcriptStart(gpointer self, const ErMcpState *state, const ErAsset *asset,
                                    gboolean words, GError **error);
    static gpointer searchMedia(gpointer self, const ErMcpState *state, const char *shows,
                                 const char *said, GError **error);
    static gpointer libraryStart(gpointer self, const ErMcpState *state, JsonNode *library, GError **error);
    static gboolean transcriptPoll(gpointer job, JsonNode **result, GError **error);
    static void transcriptFree(gpointer job);
    static gpointer importStart(gpointer self, const ErMcpState *state, const char *const *paths, GError **error);
    static gboolean importPoll(gpointer job, JsonNode **result, GError **error);
    static void importFree(gpointer job);
    static gpointer downloadStart(gpointer self, const ErMcpState *state,
                                  const ErMcpDownloadRequest *request, GError **error);
    static gboolean downloadPoll(gpointer job, JsonNode **result, GError **error);
    static void downloadFree(gpointer job);
    static gpointer captionsStart(gpointer self, const ErMcpState *state,
                                  const ErMcpCaptionsRequest *request, GError **error);
    static gboolean captionsPoll(gpointer job, JsonNode **result, GError **error);
    static void captionsFree(gpointer job);
    static gpointer analysisStart(gpointer self, const ErMcpState *state, const ErAsset *asset,
                                   double momentLength, GError **error);
    static gboolean analysisPoll(gpointer job, JsonNode **result, GError **error);
    static void analysisFree(gpointer job);
    static gpointer autoEditStart(gpointer self, const ErMcpState *state, GError **error);
    static gboolean autoEditPoll(gpointer job, JsonNode **result, GError **error);
    static void autoEditFree(gpointer job);
    static gboolean timelineCommand(gpointer self, const ErMcpState *state, const ErMcpCommand *command,
                                     JsonNode **result, GError **error);
    void pump();

    EditorController *m_editor;
    std::weak_ptr<QtExportQueue> m_exports;
    std::unique_ptr<SpeechLibrary> m_speech;
    std::unique_ptr<GMainContext, decltype(&g_main_context_unref)> m_context;
    ErMcpServer *m_server = nullptr;
    QTimer m_timer;
    QByteArray m_title;
    QByteArray m_draftTitle;
    QPointer<EditorController> m_draftIndexSource;
    QByteArray m_path;
    QByteArray m_selection;
    QSemaphore m_imageSlots{8};
    QThreadPool m_imagePool;
    QSemaphore m_analysisSlots{8};
    QThreadPool m_analysisPool;
    QSemaphore m_autoEditSlots{1};
    QNetworkAccessManager m_network;
};

#endif
