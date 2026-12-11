#include "mcp_server.h"
#include "mcp_tools.h"

#include <gio/gio.h>
#include <stdio.h>
#include <string.h>

enum {
    max_header = 16 * 1024,
    max_request = 1024 * 1024,
    max_response = 32 * 1024 * 1024,
    max_connections = 12,
    max_waits = 8,
    max_sessions = 128,
    socket_timeout = 4,
    wait_poll_ms = 100,
};

typedef struct {
    char *line;
    GHashTable *headers;
    GBytes *body;
} WireMessage;

static void wire_free(WireMessage *message)
{
    if (!message)
        return;
    g_free(message->line);
    g_hash_table_unref(message->headers);
    g_clear_pointer(&message->body, g_bytes_unref);
    g_free(message);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(WireMessage, wire_free)

static const char *header(const WireMessage *message, const char *name)
{
    return g_hash_table_lookup(message->headers, name);
}

static gboolean decimal(const char *text, guint64 maximum, guint64 *result)
{
    if (!text || !*text)
        return FALSE;
    guint64 value = 0;
    for (const char *p = text; *p; p++) {
        if (!g_ascii_isdigit(*p))
            return FALSE;
        unsigned digit = (unsigned)(*p - '0');
        if (value > maximum / 10 || (value == maximum / 10 && digit > maximum % 10))
            return FALSE;
        value = value * 10 + digit;
    }
    *result = value;
    return TRUE;
}

static gboolean tokenize_headers(WireMessage *message, const guint8 *data, gsize length, int *status)
{
    if (memchr(data, '\0', length)) {
        *status = 400;
        return FALSE;
    }
    g_autofree char *text = g_strndup((const char *)data, length);
    g_auto(GStrv) lines = g_strsplit(text, "\r\n", -1);
    message->line = g_strdup(lines[0]);
    for (guint i = 1; lines[i]; i++) {
        char *line = lines[i];
        char *colon = strchr(line, ':');
        if (!colon || colon == line) {
            *status = 400;
            return FALSE;
        }
        for (const char *p = line; p < colon; p++) {
            if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_') {
                *status = 400;
                return FALSE;
            }
        }
        for (const unsigned char *p = (const unsigned char *)(colon + 1); *p; p++) {
            if ((*p < 0x20 && *p != '\t') || *p == 0x7f) {
                *status = 400;
                return FALSE;
            }
        }
        g_autofree char *name = g_ascii_strdown(line, colon - line);
        if (g_hash_table_contains(message->headers, name)) {
            *status = 400;
            return FALSE;
        }
        g_hash_table_insert(message->headers, g_steal_pointer(&name), g_strdup(g_strstrip(colon + 1)));
    }
    if (header(message, "transfer-encoding")) {
        *status = 400;
        return FALSE;
    }
    return TRUE;
}

static WireMessage *read_wire(GInputStream *stream, gsize limit, GCancellable *cancel, int *status)
{
    g_autoptr(GByteArray) buffer = g_byte_array_new();
    g_autoptr(WireMessage) message = g_new0(WireMessage, 1);
    message->headers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    guint8 chunk[4096];
    gint64 until = g_get_monotonic_time() + socket_timeout * G_TIME_SPAN_SECOND;
    gsize body_at = 0;
    guint64 body_length = 0;
    while (!body_at || buffer->len < body_at + body_length) {
        if (g_get_monotonic_time() >= until) {
            *status = 408;
            return NULL;
        }
        g_autoptr(GError) error = NULL;
        gssize received = g_input_stream_read(stream, chunk, sizeof(chunk), cancel, &error);
        if (received <= 0) {
            *status = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT) ? 408 : 400;
            return NULL;
        }
        gsize start = buffer->len > 3 ? buffer->len - 3 : 0;
        g_byte_array_append(buffer, chunk, (guint)received);
        if (body_at)
            continue;
        for (gsize i = start; i + 4 <= buffer->len; i++) {
            if (memcmp(buffer->data + i, "\r\n\r\n", 4) == 0) {
                body_at = i + 4;
                break;
            }
        }
        if ((!body_at && buffer->len > max_header) || body_at > max_header) {
            *status = 431;
            return NULL;
        }
        if (body_at) {
            if (!tokenize_headers(message, buffer->data, body_at - 4, status))
                return NULL;
            const char *length = header(message, "content-length");
            if (length && !decimal(length, G_MAXUINT64, &body_length)) {
                *status = 400;
                return NULL;
            }
            if (body_length > limit) {
                *status = 413;
                return NULL;
            }
        }
    }
    if (buffer->len != body_at + body_length) {
        *status = 400;
        return NULL;
    }
    message->body = g_bytes_new(buffer->data + body_at, (gsize)body_length);
    return g_steal_pointer(&message);
}

typedef struct {
    const char *version;
    gint64 last_seen;
    gboolean initialized;
} Session;

struct ErMcpServer {
    grefcount refs;
    GSocketService *listener;
    GCancellable *cancel;
    GHashTable *sessions;
    GMainContext *context;
    GPtrArray *waiting;
    ErMcpActions actions;
    gpointer user;
    char *path;
    guint16 port;
    guint connections;
};

typedef struct {
    ErMcpServer *server;
    GSocketConnection *socket;
    WireMessage *request;
    int status;
    char *session_id;
    char *reply;
    gsize reply_size;
    ErMcpDeferred *deferred;
    GSource *wait_source, *peer_source;
    char *wait_session;
    gint64 wait_until;
} Connection;

static void server_unref(ErMcpServer *server)
{
    if (g_ref_count_dec(&server->refs)) {
        g_object_unref(server->listener);
        g_object_unref(server->cancel);
        g_hash_table_unref(server->sessions);
        g_main_context_unref(server->context);
        g_ptr_array_unref(server->waiting);
        g_free(server->path);
        g_free(server);
    }
}

static void free_source(GSource *source)
{
    g_source_destroy(source);
    g_source_unref(source);
}

static void clear_wait(Connection *connection)
{
    if (!connection->deferred)
        return;
    g_ptr_array_remove_fast(connection->server->waiting, connection);
    g_clear_pointer(&connection->wait_source, free_source);
    g_clear_pointer(&connection->peer_source, free_source);
    g_clear_pointer(&connection->wait_session, g_free);
    g_clear_pointer(&connection->deferred, er_mcp_deferred_free);
}

static void connection_free(Connection *connection)
{
    clear_wait(connection);
    g_io_stream_close(G_IO_STREAM(connection->socket), NULL, NULL);
    g_object_unref(connection->socket);
    wire_free(connection->request);
    g_free(connection->reply);
    g_free(connection->session_id);
    connection->server->connections--;
    server_unref(connection->server);
    g_free(connection);
}

static void close_waits(ErMcpServer *server, const char *session)
{
    for (guint i = 0; i < server->waiting->len;) {
        Connection *waiting = g_ptr_array_index(server->waiting, i);
        if (!session || g_str_equal(waiting->wait_session, session))
            connection_free(waiting);
        else
            i++;
    }
}

static const char *status_text(int status)
{
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 431: return "Request Header Fields Too Large";
    default: return "Service Unavailable";
    }
}

static gboolean write_all(GOutputStream *stream, const void *data, gsize length, GCancellable *cancel)
{
    return g_output_stream_write_all(stream, data, length, NULL, cancel, NULL);
}

static void read_connection(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    Connection *connection = data;
    GInputStream *stream = g_io_stream_get_input_stream(G_IO_STREAM(connection->socket));
    connection->request = read_wire(stream, max_request, cancel, &connection->status);
    g_task_return_boolean(task, TRUE);
    (void)source;
}

static void write_connection(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    Connection *connection = data;
    GOutputStream *stream = g_io_stream_get_output_stream(G_IO_STREAM(connection->socket));
    g_autoptr(GString) fields = g_string_new(NULL);
    g_string_append_printf(fields, "HTTP/1.1 %d %s\r\nConnection: close\r\nContent-Length: %" G_GSIZE_FORMAT "\r\n",
                           connection->status, status_text(connection->status), connection->reply_size);
    if (connection->reply)
        g_string_append(fields, "Content-Type: application/json\r\nCache-Control: no-store\r\n");
    if (connection->session_id)
        g_string_append_printf(fields, "Mcp-Session-Id: %s\r\n", connection->session_id);
    if (connection->status == 405)
        g_string_append(fields, "Allow: POST, DELETE\r\n");
    g_string_append(fields, "\r\n");
    gboolean sent = write_all(stream, fields->str, fields->len, cancel);
    if (sent && connection->reply_size)
        sent = write_all(stream, connection->reply, connection->reply_size, cancel);
    g_task_return_boolean(task, sent);
    (void)source;
}

static void write_done(GObject *source, GAsyncResult *result, gpointer data)
{
    connection_free(data);
    (void)source;
    (void)result;
}

static void start_write(Connection *connection)
{
    ErMcpServer *server = connection->server;
    g_socket_set_timeout(g_socket_connection_get_socket(connection->socket), socket_timeout);
    g_main_context_push_thread_default(server->context);
    g_autoptr(GTask) task = g_task_new(NULL, server->cancel, write_done, connection);
    g_main_context_pop_thread_default(server->context);
    g_task_set_task_data(task, connection, NULL);
    g_task_run_in_thread(task, write_connection);
}

static void set_reply(Connection *connection, int status, JsonNode *reply)
{
    g_autoptr(JsonNode) payload = reply;
    connection->status = status;
    if (payload)
        connection->reply = er_mcp_json(payload, &connection->reply_size);
}

static gboolean poll_wait(gpointer data)
{
    Connection *connection = data;
    ErMcpServer *server = connection->server;
    gboolean timed_out = g_get_monotonic_time() >= connection->wait_until;
    JsonNode *reply = er_mcp_deferred_poll(&server->actions, server->user,
                                         connection->deferred, timed_out);
    if (!reply && !timed_out)
        return G_SOURCE_CONTINUE;
    clear_wait(connection);
    set_reply(connection, reply ? 200 : 408, reply);
    start_write(connection);
    return G_SOURCE_REMOVE;
}

static gboolean peer_ready(GSocket *socket, GIOCondition condition, gpointer data)
{
    /* Further input or EOF ends a wait on this single-request connection. */
    connection_free(data);
    (void)socket;
    (void)condition;
    return G_SOURCE_REMOVE;
}

static void wait_for_reply(Connection *connection, const char *session_id, guint seconds)
{
    ErMcpServer *server = connection->server;
    connection->wait_session = g_strdup(session_id);
    connection->wait_until = g_get_monotonic_time() + seconds * G_TIME_SPAN_SECOND;
    g_ptr_array_add(server->waiting, connection);
    g_clear_pointer(&connection->request, wire_free);
    GSocket *socket = g_socket_connection_get_socket(connection->socket);
    g_socket_set_timeout(socket, 0);
    connection->peer_source = g_socket_create_source(socket, G_IO_IN | G_IO_HUP | G_IO_ERR, NULL);
    g_source_set_callback(connection->peer_source, G_SOURCE_FUNC(peer_ready), connection, NULL);
    g_source_attach(connection->peer_source, server->context);
    connection->wait_source = g_timeout_source_new(wait_poll_ms);
    g_source_set_callback(connection->wait_source, poll_wait, connection, NULL);
    g_source_attach(connection->wait_source, server->context);
}

static gboolean authority_allowed(const char *authority, guint16 port, gboolean origin)
{
    if (!authority)
        return !origin;
    g_autofree char *ipv4 = g_strdup_printf("%s127.0.0.1:%u", origin ? "http://" : "", port);
    g_autofree char *localhost = g_strdup_printf("%slocalhost:%u", origin ? "http://" : "", port);
    if (g_ascii_strcasecmp(authority, ipv4) == 0 || g_ascii_strcasecmp(authority, localhost) == 0)
        return TRUE;
    return !origin && (g_ascii_strcasecmp(authority, "127.0.0.1") == 0 ||
                       g_ascii_strcasecmp(authority, "localhost") == 0);
}

static gboolean json_type(const char *value)
{
    if (!value)
        return FALSE;
    const char *semicolon = strchr(value, ';');
    g_autofree char *type = semicolon ? g_strndup(value, semicolon - value) : g_strdup(value);
    return g_ascii_strcasecmp(g_strstrip(type), "application/json") == 0;
}

static void reap_sessions(ErMcpServer *server)
{
    gint64 oldest = g_get_monotonic_time() - 12 * G_TIME_SPAN_HOUR;
    const char *least_recent = NULL;
    gint64 earliest = G_MAXINT64;
    GHashTableIter iterator;
    gpointer key, value;
    g_hash_table_iter_init(&iterator, server->sessions);
    while (g_hash_table_iter_next(&iterator, &key, &value)) {
        const Session *session = value;
        if (session->last_seen < oldest) {
            close_waits(server, key);
            g_hash_table_iter_remove(&iterator);
        } else if (session->last_seen < earliest) {
            earliest = session->last_seen;
            least_recent = key;
        }
    }
    if (least_recent && g_hash_table_size(server->sessions) >= max_sessions) {
        close_waits(server, least_recent);
        g_hash_table_remove(server->sessions, least_recent);
    }
}

static void dispatch(Connection *connection)
{
    ErMcpServer *server = connection->server;
    WireMessage *wire = connection->request;
    g_auto(GStrv) request_line = g_strsplit(wire->line, " ", -1);
    if (g_strv_length(request_line) != 3 || !g_str_equal(request_line[2], "HTTP/1.1")) {
        connection->status = 400;
        return;
    }
    const char *host = header(wire, "host"), *origin = header(wire, "origin");
    if (!host || !authority_allowed(host, server->port, FALSE) ||
        (origin && !authority_allowed(origin, server->port, TRUE))) {
        connection->status = 403;
        return;
    }
    if (!g_str_equal(request_line[1], server->path)) {
        connection->status = 404;
        return;
    }
    const char *session_id = header(wire, "mcp-session-id");
    if (g_str_equal(request_line[0], "DELETE")) {
        connection->status = !session_id ? 400 :
                             g_hash_table_remove(server->sessions, session_id) ? 204 : 404;
        if (connection->status == 204)
            close_waits(server, session_id);
        return;
    }
    if (!g_str_equal(request_line[0], "POST")) {
        connection->status = 405;
        return;
    }
    if (!header(wire, "content-length")) {
        connection->status = 411;
        return;
    }
    if (!json_type(header(wire, "content-type"))) {
        connection->status = 415;
        return;
    }

    gsize length;
    const char *data = g_bytes_get_data(wire->body, &length);
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!length || !g_utf8_validate(data, length, NULL) || !json_parser_load_from_data(parser, data, length, NULL)) {
        set_reply(connection, 400, er_mcp_error(NULL, -32700, "Parse error"));
        return;
    }
    JsonObject *request = er_mcp_object(json_parser_get_root(parser));
    JsonNode *id = request ? json_object_get_member(request, "id") : NULL;
    const char *method = er_mcp_string(request, "method");
    if (!request || !method || !er_mcp_valid_id(id) || g_strcmp0(er_mcp_string(request, "jsonrpc"), "2.0") != 0) {
        set_reply(connection, 400, er_mcp_error(NULL, -32600, "Invalid Request"));
        return;
    }
    if (g_str_equal(method, "initialize") && id) {
        JsonNode *reply = er_mcp_handle(&server->actions, server->user, request, server->actions.commit != NULL);
        JsonObject *envelope = er_mcp_object(reply);
        if (envelope && json_object_has_member(envelope, "result")) {
            reap_sessions(server);
            Session *session = g_new0(Session, 1);
            JsonObject *parameters = er_mcp_object(json_object_get_member(request, "params"));
            session->version = er_mcp_negotiate(er_mcp_string(parameters, "protocolVersion"));
            session->last_seen = g_get_monotonic_time();
            connection->session_id = g_uuid_string_random();
            g_hash_table_insert(server->sessions, g_strdup(connection->session_id), session);
        }
        set_reply(connection, 200, reply);
        return;
    }

    Session *session = session_id ? g_hash_table_lookup(server->sessions, session_id) : NULL;
    if (!session) {
        set_reply(connection, session_id ? 404 : 400, er_mcp_error(id, -32001, "MCP session is required or has expired"));
        return;
    }
    const char *version = header(wire, "mcp-protocol-version");
    if (version && !g_str_equal(version, session->version)) {
        set_reply(connection, 400, er_mcp_error(id, -32600, "MCP protocol version does not match the session"));
        return;
    }
    session->last_seen = g_get_monotonic_time();
    if (!id) {
        if (g_str_equal(method, "notifications/initialized"))
            session->initialized = TRUE;
        connection->status = 202;
        return;
    }
    if (!session->initialized && !g_str_equal(method, "ping")) {
        set_reply(connection, 200, er_mcp_error(id, -32002, "MCP session has not finished initializing"));
        return;
    }
    ErMcpDeferred **deferred = server->waiting->len < max_waits ? &connection->deferred : NULL;
    JsonNode *reply = er_mcp_handle_deferred(&server->actions, server->user, request,
                                            server->actions.commit != NULL, 0, deferred);
    if (connection->deferred)
        wait_for_reply(connection, session_id, er_mcp_reply_timeout(request));
    else
        set_reply(connection, 200, reply);
}

static void read_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Connection *connection = data;
    if (!g_task_propagate_boolean(G_TASK(result), NULL)) {
        connection_free(connection);
        return;
    }
    if (connection->request)
        dispatch(connection);
    if (!connection->deferred)
        start_write(connection);
    (void)source;
}

static gboolean incoming(GSocketService *service, GSocketConnection *socket,
                          GObject *source, gpointer data)
{
    ErMcpServer *server = data;
    if (server->connections >= max_connections) {
        g_io_stream_close(G_IO_STREAM(socket), NULL, NULL);
        return TRUE;
    }
    Connection *connection = g_new0(Connection, 1);
    g_ref_count_inc(&server->refs);
    server->connections++;
    connection->server = server;
    connection->socket = g_object_ref(socket);
    g_socket_set_timeout(g_socket_connection_get_socket(socket), socket_timeout);
    g_autoptr(GTask) task = g_task_new(NULL, server->cancel, read_done, connection);
    g_task_set_task_data(task, connection, NULL);
    g_task_run_in_thread(task, read_connection);
    (void)service;
    (void)source;
    return TRUE;
}

static ErMcpServer *start_at(guint16 port, const char *path, const ErMcpActions *actions, gpointer user, GError **error)
{
    g_autoptr(GSocketService) listener = g_socket_service_new();
    g_autoptr(GInetAddress) loopback = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    g_autoptr(GSocketAddress) local = g_inet_socket_address_new(loopback, port);
    g_autoptr(GSocketAddress) bound = NULL;
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(listener), local, G_SOCKET_TYPE_STREAM,
                                       G_SOCKET_PROTOCOL_TCP, NULL, &bound, error))
        return NULL;
    ErMcpServer *server = g_new0(ErMcpServer, 1);
    g_ref_count_init(&server->refs);
    server->listener = g_steal_pointer(&listener);
    server->cancel = g_cancellable_new();
    server->sessions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    server->context = g_main_context_ref_thread_default();
    server->waiting = g_ptr_array_new();
    if (actions)
        server->actions = *actions;
    server->user = user;
    server->path = g_strdup(path);
    server->port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(bound));
    g_signal_connect(server->listener, "incoming", G_CALLBACK(incoming), server);
    g_socket_service_start(server->listener);
    return server;
}

ErMcpServer *er_mcp_start(guint16 port, const ErMcpActions *actions, gpointer user, GError **error)
{
    return start_at(port, "/mcp", actions, user, error);
}

ErMcpServer *er_mcp_start_draft(const char *path, const ErMcpActions *actions, gpointer user, GError **error)
{
    if (!path || !g_str_has_prefix(path, "/mcp/") || !g_uuid_string_is_valid(path + 5) || !actions) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid private MCP draft path.");
        return NULL;
    }
    ErMcpActions draft = *actions;
    draft.draft_only = TRUE;
    return start_at(0, path, &draft, user, error);
}

guint16 er_mcp_port(const ErMcpServer *server)
{
    return server ? server->port : 0;
}

void er_mcp_stop(ErMcpServer *server)
{
    if (!server)
        return;
    g_socket_service_stop(server->listener);
    g_socket_listener_close(G_SOCKET_LISTENER(server->listener));
    g_signal_handlers_disconnect_by_data(server->listener, server);
    g_cancellable_cancel(server->cancel);
    close_waits(server, NULL);
    server_unref(server);
}

typedef struct {
    guint16 port;
    const char *executable;
    char *hello;
    char *session;
    gboolean launched;
    GCancellable *cancel;
    GMutex output;
    GCond settled;
    gint waiting;
    gint output_failed;
} Bridge;

static WireMessage *bridge_request(const Bridge *bridge, const char *method, const char *body,
                                   int *status, gboolean *sent, guint wait_seconds)
{
    *status = 0;
    if (sent)
        *sent = FALSE;
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_enable_proxy(client, FALSE);
    g_socket_client_set_timeout(client, socket_timeout);
    g_autoptr(GInetAddress) loopback = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    g_autoptr(GSocketAddress) address = g_inet_socket_address_new(loopback, bridge->port);
    g_autoptr(GSocketConnection) socket = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address),
                                                                 bridge->cancel, NULL);
    if (!socket)
        return NULL;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(socket));
    g_autoptr(GString) request = g_string_new(NULL);
    g_string_append_printf(request, "%s /mcp HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n",
                           method, bridge->port);
    if (body)
        g_string_append_printf(request,
                               "Content-Type: application/json\r\nAccept: application/json, text/event-stream\r\nContent-Length: %" G_GSIZE_FORMAT "\r\n",
                               strlen(body));
    if (bridge->session)
        g_string_append_printf(request, "Mcp-Session-Id: %s\r\n", bridge->session);
    g_string_append(request, "\r\n");
    if (!write_all(out, request->str, request->len, bridge->cancel))
        return NULL;
    if (body) {
        if (sent)
            *sent = TRUE;
        if (!write_all(out, body, strlen(body), bridge->cancel))
            return NULL;
    }
    /* Deferred tools delay the first response byte. Connection setup, request
     * transmission and response parsing still use the normal socket timeout. */
    if (wait_seconds) {
        GSocket *peer = g_socket_connection_get_socket(socket);
        g_socket_set_timeout(peer, 0);
        if (!g_socket_condition_timed_wait(peer, G_IO_IN,
                                           (wait_seconds + socket_timeout) * G_TIME_SPAN_SECOND,
                                           bridge->cancel, NULL))
            return NULL;
        g_socket_set_timeout(peer, socket_timeout);
    }
    GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(socket));
    int failure = 0;
    g_autoptr(WireMessage) response = read_wire(in, max_response, bridge->cancel, &failure);
    if (!response)
        return NULL;
    g_auto(GStrv) fields = g_strsplit(response->line, " ", 3);
    guint64 code;
    if (!fields[0] || !g_str_equal(fields[0], "HTTP/1.1") ||
        !decimal(fields[1], 599, &code) || code < 100)
        return NULL;
    *status = (int)code;
    return g_steal_pointer(&response);
}

static gboolean launch_application(Bridge *bridge)
{
    if (bridge->launched || bridge->port != ER_MCP_PORT)
        return FALSE;
    bridge->launched = TRUE;
    g_autofree char *program = g_path_is_absolute(bridge->executable) ?
        g_strdup(bridge->executable) : g_find_program_in_path(bridge->executable);
    if (!program)
        return FALSE;
    g_autoptr(GSubprocess) app = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
                                                G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                                NULL, program, NULL);
    return app != NULL;
}

static gboolean join_session(Bridge *bridge, int *status)
{
    if (bridge->session)
        return TRUE;
    *status = 0;
    int attempts = 1;
    for (int i = 0; i < attempts; i++) {
        g_autoptr(WireMessage) response = bridge_request(bridge, "POST", bridge->hello, status, NULL, 0);
        if (*status == 200 && response) {
            const char *id = header(response, "mcp-session-id");
            if (!id || !g_uuid_string_is_valid(id))
                return FALSE;
            bridge->session = g_strdup(id);
            g_autoptr(WireMessage) initialized = bridge_request(bridge, "POST",
                "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}", status, NULL, 0);
            if (*status == 202)
                return TRUE;
            g_clear_pointer(&bridge->session, g_free);
            return FALSE;
        }
        if (*status)
            return FALSE;
        if (launch_application(bridge))
            attempts = 40;
        if (i + 1 < attempts)
            g_usleep(250 * 1000);
    }
    return FALSE;
}

static JsonNode *bridge_response(const WireMessage *response, int status, JsonNode *id)
{
    if (status == 200 && response) {
        gsize length;
        const char *body = g_bytes_get_data(response->body, &length);
        g_autoptr(JsonParser) parser = json_parser_new();
        if (length && json_parser_load_from_data(parser, body, length, NULL))
            return json_node_copy(json_parser_get_root(parser));
    }
    return er_mcp_error(id, -32000, "Editroom did not return a tool response.");
}

static JsonNode *bridge_tool(Bridge *bridge, const char *line, JsonNode *id)
{
    if (!bridge->hello)
        return er_mcp_error(id, -32002, "Initialize the Editroom connection first.");
    for (int attempt = 0; attempt < 2; attempt++) {
        int status;
        if (!join_session(bridge, &status))
            return er_mcp_error(id, -32000, "The Editroom loopback endpoint is unavailable.");
        gboolean sent;
        g_autoptr(WireMessage) response = bridge_request(bridge, "POST", line, &status, &sent, 0);
        if (status == 404 || (!status && !sent)) {
            g_clear_pointer(&bridge->session, g_free);
            continue;
        }
        return bridge_response(response, status, id);
    }
    return er_mcp_error(id, -32000, "The Editroom session disconnected.");
}

static gboolean bridge_output(Bridge *bridge, JsonNode *reply)
{
    if (!reply)
        return !g_atomic_int_get(&bridge->output_failed);
    g_autofree char *output = er_mcp_json(reply, NULL);
    g_mutex_lock(&bridge->output);
    if (!g_atomic_int_get(&bridge->output_failed) &&
        !g_cancellable_is_cancelled(bridge->cancel) &&
        (printf("%s\n", output) < 0 || fflush(stdout) != 0))
        g_atomic_int_set(&bridge->output_failed, TRUE);
    g_mutex_unlock(&bridge->output);
    return !g_atomic_int_get(&bridge->output_failed);
}

typedef struct {
    Bridge *bridge;
    char *session, *line;
    JsonNode *id;
    guint seconds;
} BridgeWait;

static void bridge_wait_free(BridgeWait *wait)
{
    g_free(wait->session);
    g_free(wait->line);
    json_node_unref(wait->id);
    g_free(wait);
}

static gpointer bridge_wait_reply(gpointer data)
{
    BridgeWait *wait = data;
    Bridge *bridge = wait->bridge;
    Bridge endpoint = {.port = bridge->port, .session = wait->session, .cancel = bridge->cancel};
    int status;
    g_autoptr(WireMessage) response = bridge_request(&endpoint, "POST", wait->line,
                                                     &status, NULL, wait->seconds);
    g_autoptr(JsonNode) reply = bridge_response(response, status, wait->id);
    bridge_output(bridge, reply);
    bridge_wait_free(wait);
    g_mutex_lock(&bridge->output);
    g_atomic_int_add(&bridge->waiting, -1);
    g_cond_signal(&bridge->settled);
    g_mutex_unlock(&bridge->output);
    return NULL;
}

static JsonNode *bridge_start_wait(Bridge *bridge, const char *line, JsonNode *id, guint seconds)
{
    if (!bridge->hello)
        return er_mcp_error(id, -32002, "Initialize the Editroom connection first.");
    if (g_atomic_int_get(&bridge->waiting) >= max_waits)
        return er_mcp_error(id, -32000, "Too many Editroom tool responses are pending.");
    int status;
    if (!join_session(bridge, &status))
        return er_mcp_error(id, -32000, "The Editroom loopback endpoint is unavailable.");
    BridgeWait *wait = g_new0(BridgeWait, 1);
    wait->bridge = bridge;
    wait->session = g_strdup(bridge->session);
    wait->line = g_strdup(line);
    wait->id = json_node_copy(id);
    wait->seconds = seconds;
    g_atomic_int_inc(&bridge->waiting);
    GThread *thread = g_thread_try_new("mcp-tool-wait", bridge_wait_reply, wait, NULL);
    if (!thread) {
        g_atomic_int_add(&bridge->waiting, -1);
        bridge_wait_free(wait);
        return er_mcp_error(id, -32000, "Could not wait for the Editroom tool reply.");
    }
    g_thread_unref(thread);
    return NULL;
}

static void end_bridge_session(Bridge *bridge)
{
    if (bridge->session) {
        int status;
        Bridge endpoint = {.port = bridge->port, .session = bridge->session};
        g_autoptr(WireMessage) ignored = bridge_request(&endpoint, "DELETE", NULL, &status, NULL, 0);
        g_clear_pointer(&bridge->session, g_free);
    }
}

static char *read_stdio_line(gboolean *invalid)
{
    g_autoptr(GString) line = g_string_new(NULL);
    int character;
    *invalid = FALSE;
    while ((character = getchar()) != EOF && character != '\n') {
        if (line->len >= max_request || character == '\0')
            *invalid = TRUE;
        if (!*invalid)
            g_string_append_c(line, (char)character);
    }
    if (character == EOF && line->len == 0 && !*invalid)
        return NULL;
    return g_string_free(g_steal_pointer(&line), FALSE);
}

static int run_bridge(int argc, char **argv, guint offline_features)
{
    Bridge bridge = {.port = ER_MCP_PORT, .executable = argv[0]};
    for (int i = 2; i < argc; i++) {
        if (g_str_equal(argv[i], "--mcp-port")) {
            guint64 port;
            if (++i >= argc || !decimal(argv[i], G_MAXUINT16, &port) || !port) {
                fputs("Invalid Editroom MCP port.\n", stderr);
                return 2;
            }
            bridge.port = (guint16)port;
        }
    }
    bridge.cancel = g_cancellable_new();
    g_mutex_init(&bridge.output);
    g_cond_init(&bridge.settled);
    for (;;) {
        gboolean invalid;
        g_autofree char *line = read_stdio_line(&invalid);
        if (!line)
            break;
        g_strstrip(line);
        if (!*line && !invalid)
            continue;
        g_autoptr(JsonParser) parser = json_parser_new();
        g_autoptr(JsonNode) reply = NULL;
        if (invalid || !g_utf8_validate(line, -1, NULL) || !json_parser_load_from_data(parser, line, -1, NULL)) {
            reply = er_mcp_error(NULL, -32700, "Parse error");
        } else {
            JsonObject *request = er_mcp_object(json_parser_get_root(parser));
            const char *method = er_mcp_string(request, "method");
            JsonNode *id = request ? json_object_get_member(request, "id") : NULL;
            if (!request || !method || !er_mcp_valid_id(id) ||
                g_strcmp0(er_mcp_string(request, "jsonrpc"), "2.0") != 0) {
                reply = er_mcp_error(NULL, -32600, "Invalid Request");
            } else if (g_str_equal(method, "tools/call") && id) {
                const guint seconds = er_mcp_reply_timeout(request);
                reply = seconds
                      ? bridge_start_wait(&bridge, line, id, seconds)
                      : bridge_tool(&bridge, line, id);
            } else {
                reply = er_mcp_handle_deferred(NULL, NULL, request, TRUE, offline_features, NULL);
                JsonObject *envelope = er_mcp_object(reply);
                if (g_str_equal(method, "initialize") && envelope && json_object_has_member(envelope, "result")) {
                    end_bridge_session(&bridge);
                    g_free(bridge.hello);
                    bridge.hello = g_strdup(line);
                }
            }
        }
        if (!bridge_output(&bridge, reply))
            break;
    }
    g_cancellable_cancel(bridge.cancel);
    end_bridge_session(&bridge);
    g_mutex_lock(&bridge.output);
    while (g_atomic_int_get(&bridge.waiting))
        g_cond_wait(&bridge.settled, &bridge.output);
    g_mutex_unlock(&bridge.output);
    g_cond_clear(&bridge.settled);
    g_mutex_clear(&bridge.output);
    g_object_unref(bridge.cancel);
    g_free(bridge.hello);
    return ferror(stdin) || ferror(stdout) ? 1 : 0;
}

int er_mcp_bridge(int argc, char **argv)
{
    return run_bridge(argc, argv, 0);
}

int er_mcp_bridge_for_qt(int argc, char **argv)
{
    return run_bridge(argc, argv, ER_MCP_FEATURE_EXPORT | ER_MCP_FEATURE_IMAGERY |
                                 ER_MCP_FEATURE_TRANSCRIPT | ER_MCP_FEATURE_EDITOR_COMMAND |
                                 ER_MCP_FEATURE_IMPORT | ER_MCP_FEATURE_DOWNLOAD |
                                 ER_MCP_FEATURE_CAPTIONS | ER_MCP_FEATURE_ANALYSIS | ER_MCP_FEATURE_AUTO_EDIT);
}
