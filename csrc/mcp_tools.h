#ifndef EDITROOM_MCP_TOOLS_H
#define EDITROOM_MCP_TOOLS_H

#include "mcp_server.h"

typedef struct ErMcpDeferred ErMcpDeferred;

typedef enum {
    ER_MCP_FEATURE_EXPORT = 1 << 0,
    ER_MCP_FEATURE_IMAGERY = 1 << 1,
    ER_MCP_FEATURE_TRANSCRIPT = 1 << 2,
    ER_MCP_FEATURE_EDITOR_COMMAND = 1 << 3,
    ER_MCP_FEATURE_IMPORT = 1 << 4,
    ER_MCP_FEATURE_DOWNLOAD = 1 << 5,
    ER_MCP_FEATURE_CAPTIONS = 1 << 6,
    ER_MCP_FEATURE_ANALYSIS = 1 << 7,
    ER_MCP_FEATURE_AUTO_EDIT = 1 << 8,
} ErMcpFeature;

JsonObject *er_mcp_object(JsonNode *node);
const char *er_mcp_string(JsonObject *object, const char *key);
gboolean er_mcp_valid_id(JsonNode *id);
const char *er_mcp_negotiate(const char *requested);
JsonNode *er_mcp_error(JsonNode *id, int code, const char *message);
char *er_mcp_json(JsonNode *node, gsize *length);
JsonNode *er_mcp_handle(const ErMcpActions *actions, gpointer user, JsonObject *request, gboolean writable);
/* A null response with a non-null deferred value is a pending tool reply. */
JsonNode *er_mcp_handle_deferred(const ErMcpActions *actions, gpointer user, JsonObject *request,
                                 gboolean writable, guint offline_features, ErMcpDeferred **deferred);
/* Zero for immediate requests. */
guint er_mcp_reply_timeout(JsonObject *request);
/* The captions track as Swift's captionsJSON; a NULL node when the track is off. */
JsonNode *er_mcp_captions_json(const ErProject *project);
/* Returns a completed JSON-RPC reply, or NULL if the job is still pending. */
JsonNode *er_mcp_deferred_poll(const ErMcpActions *actions, gpointer user, const ErMcpDeferred *deferred,
                               gboolean timed_out);
void er_mcp_deferred_free(ErMcpDeferred *deferred);

#endif
