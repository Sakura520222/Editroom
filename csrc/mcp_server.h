#ifndef EDITROOM_MCP_SERVER_H
#define EDITROOM_MCP_SERVER_H

#include "media.h"

#define ER_MCP_PORT 47920

typedef struct ErMcpServer ErMcpServer;

typedef struct {
    ErProject *project;
    const char *title, *path, *selection;
    double time;
    gboolean playing, editable;
    gpointer editor;
} ErMcpState;

typedef enum {
    ER_MCP_CMD_PLAY,
    ER_MCP_CMD_PAUSE,
    ER_MCP_CMD_SEEK,
    ER_MCP_CMD_UNDO,
    ER_MCP_CMD_REDO,
    ER_MCP_CMD_SAVE,
} ErMcpCommandKind;

typedef struct {
    ErMcpCommandKind kind;
    double time; /* Nonnegative timeline seconds for seek. */
} ErMcpCommand;

typedef struct {
    ErExportOptions options;
    const char *name; /* Borrowed, optional basename. */
    gboolean range_only;
} ErMcpExportRequest;

typedef struct {
    char *id, *file; /* The tool layer frees both with g_free. */
    int width, height; /* Zero for audio-only output. */
} ErMcpExportStarted;

typedef enum {
    ER_MCP_EXPORT_WAITING,
    ER_MCP_EXPORT_RUNNING,
    ER_MCP_EXPORT_DONE,
    ER_MCP_EXPORT_FAILED,
    ER_MCP_EXPORT_CANCELLED,
} ErMcpExportState;

typedef struct {
    const char *id, *file, *message;
    ErMcpExportState state;
    gboolean has_progress;
    double progress; /* [0, 1] */
    gboolean has_loudness;
    double loudness_lufs, true_peak_dbtp, target_lufs;
} ErMcpExportJob;

/* The job and its strings are borrowed for the duration of the visit. */
typedef void (*ErMcpExportVisit)(const ErMcpExportJob *job, gpointer data);

enum { ER_MCP_MAX_IMAGE_TIMES = 12 };

typedef struct {
    const ErAsset *asset; /* NULL for the timeline. Borrowed during start. */
    double time; /* Requested timeline seconds. */
    guint count;
    double times[ER_MCP_MAX_IMAGE_TIMES]; /* Sorted source seconds; empty for photos. */
} ErMcpImageRequest;

typedef struct {
    const char *url, *name, *source_page, *licence; /* Borrowed during start; name optional. */
} ErMcpDownloadRequest;

typedef struct {
    const char *const *clip_ids; /* Borrowed, NULL-terminated. NULL for the default targets. */
    JsonArray *edits; /* Borrowed array of {at: timeline seconds, text: replacement}. */
    gboolean remove;
    double size, position; /* NAN when not requested. */
    gint has_highlight; gboolean highlight;
    gint has_hidden; gboolean hidden;
} ErMcpCaptionsRequest;

typedef struct {
    GBytes *image; /* Transfer full. PNG for timeline, JPEG for source media. */
    guint count;
    double times[ER_MCP_MAX_IMAGE_TIMES]; /* Label times for frames actually rendered. */
} ErMcpImageResult;

typedef gboolean (*ErMcpImagePoll)(gpointer job, ErMcpImageResult *result, GError **error);
typedef void (*ErMcpImageFree)(gpointer job);

typedef gboolean (*ErMcpTranscriptPoll)(gpointer job, JsonNode **result, GError **error);
typedef void (*ErMcpTranscriptFree)(gpointer job);
typedef gboolean (*ErMcpImportPoll)(gpointer job, JsonNode **result, GError **error);

typedef struct {
    /* Callbacks run on the main context that starts the listener. */
    gboolean (*state)(gpointer user, ErMcpState *state);
    /* Takes ownership of before, the project snapshot before the committed edit. */
    void (*commit)(gpointer user, const ErMcpState *state, ErProject *before, const char *description);
    /* Optional asynchronous export queue. Start returns the detached job's identity. */
    gboolean (*export_start)(gpointer user, const ErMcpState *state, const ErMcpExportRequest *request,
                             ErMcpExportStarted *started, GError **error);
    /* Visits the session's jobs synchronously, including jobs from closed tabs. */
    void (*export_jobs)(gpointer user, ErMcpExportVisit visit, gpointer data);
    gboolean (*export_cancel)(gpointer user, const char *id, GError **error);
    /* Capture the snapshot now and return a detached worker handle. */
    gpointer (*image_start)(gpointer user, const ErMcpState *state, const ErMcpImageRequest *request,
                            GError **error);
    /* FALSE without an error means pending. Any error is terminal. */
    ErMcpImagePoll image_poll;
    /* Releases a completed handle or cancels and releases pending work. */
    ErMcpImageFree image_free;
    /* The project and asset are borrowed only during start. Returns a detached job. */
    gpointer (*transcript_start)(gpointer user, const ErMcpState *state, const ErAsset *asset,
                                 gboolean words, GError **error);
    /* FALSE without an error means pending. On completion transfers a JSON object to the caller. */
    ErMcpTranscriptPoll transcript_poll;
    /* Releases the caller's job reference. Other users may still be waiting on shared work. */
    ErMcpTranscriptFree transcript_free;
    /* Searches cached data without starting recognition. Arguments are borrowed during start. */
    gpointer (*search_media)(gpointer user, const ErMcpState *state, const char *shows,
                              const char *said, GError **error);
    /* Runs a synchronous editor command and transfers a JSON string containing its text reply. */
    gboolean (*editor_command)(gpointer user, const ErMcpState *state, const ErMcpCommand *command,
                               JsonNode **result, GError **error);
    /* Paths is a borrowed, NULL-terminated vector of absolute UTF-8 paths. */
    gpointer (*import_start)(gpointer user, const ErMcpState *state, const char *const *paths, GError **error);
    /* FALSE without an error means pending. On completion transfers a JSON object. */
    ErMcpImportPoll import_poll;
    /* Releases the request handle after completion, timeout or connection close. */
    GDestroyNotify import_free;
    /* Downloads one audio file into the project's folder and adds it to the library.
     * The request strings are borrowed only during start. Returns a detached job. */
    gpointer (*download_start)(gpointer user, const ErMcpState *state,
                               const ErMcpDownloadRequest *request, GError **error);
    /* FALSE without an error means pending. On completion transfers a JSON object. */
    ErMcpImportPoll download_poll;
    /* Releases the handle; cancels any transfer still running. */
    GDestroyNotify download_free;
    /* Captions: resolves targets, waits for the local recognition and applies style and flags.
     * Request strings are borrowed only during start. Returns a detached job. */
    gpointer (*captions_start)(gpointer user, const ErMcpState *state,
                               const ErMcpCaptionsRequest *request, GError **error);
    /* FALSE without an error means pending. On completion transfers a JSON object. */
    ErMcpImportPoll captions_poll;
    /* Releases the handle. */
    GDestroyNotify captions_free;
    /* Read-only source analysis. The asset is borrowed only during start. */
    gpointer (*analysis_start)(gpointer user, const ErMcpState *state, const ErAsset *asset,
                               double moment_length, GError **error);
    ErMcpImportPoll analysis_poll;
    /* Cancels and releases unfinished work on timeout, disconnect or server stop. */
    GDestroyNotify analysis_free;
    /* Auto edit owns an isolated project until completion; cancelling must not commit it. */
    gpointer (*auto_edit_start)(gpointer user, const ErMcpState *state, GError **error);
    ErMcpImportPoll auto_edit_poll;
    GDestroyNotify auto_edit_free;
    /* Optional enrichment of a library array with cached visual and speech data. Arrays are borrowed at start. */
    gpointer (*library_start)(gpointer user, const ErMcpState *state, JsonNode *library, GError **error);
    /* Draft sessions expose project edits without filesystem/queue side effects. */
    gboolean draft_only;
} ErMcpActions;

/* Returns a new object containing the asset's MCP representation. */
JsonObject *er_mcp_asset_json(const ErProject *project, const ErAsset *asset);
JsonNode *er_mcp_project_json(const ErMcpState *state);

/* Pass port=0 for an ephemeral IPv4 loopback port. */
ErMcpServer *er_mcp_start(guint16 port, const ErMcpActions *actions, gpointer user, GError **error);
/* An ephemeral listener reachable only at the supplied private URL path. */
ErMcpServer *er_mcp_start_draft(const char *path, const ErMcpActions *actions, gpointer user, GError **error);
guint16 er_mcp_port(const ErMcpServer *server);
void er_mcp_stop(ErMcpServer *server);

/* Run the stdio bridge before starting the UI. The Qt variant knows about
 * its editor, export, imagery, analysis, speech, import and download tools while the editor is closed. */
int er_mcp_bridge(int argc, char **argv);
int er_mcp_bridge_for_qt(int argc, char **argv);

#endif
