#include "mcp_server.h"
#include "captions.h"

#include <gio/gio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    ErProject *project;
    GMainLoop *loop;
    GThread *main_thread;
    const char *executable;
    char *clip_id;
    guint16 port;
    guint commits;
    gint editable;
} Test;

typedef struct {
    int status;
    char *session;
    JsonParser *parser;
} Response;

static void response_free(Response *response)
{
    g_free(response->session);
    g_clear_object(&response->parser);
    g_free(response);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(Response, response_free)

static gboolean state(gpointer data, ErMcpState *out)
{
    Test *test = data;
    g_assert_true(g_thread_self() == test->main_thread);
    *out = (ErMcpState){ .project = test->project, .title = "MCP 合成", .time = 1.5,
                        .editable = g_atomic_int_get(&test->editable) };
    return TRUE;
}

static void commit(gpointer data, const ErMcpState *current, ErProject *before, const char *description)
{
    Test *test = data;
    g_assert_true(g_thread_self() == test->main_thread);
    g_assert_true(current->project == test->project);
    g_assert_true(before != test->project);
    g_assert_nonnull(description);
    test->commits++;
    er_project_free(before);
}

static Response *request(guint16 port, const char *method, const char *session,
                         const char *host, const char *origin, const char *body)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_enable_proxy(client, FALSE);
    g_socket_client_set_timeout(client, 5);
    g_autoptr(GSocketConnection) connection =
        g_socket_client_connect_to_host(client, "127.0.0.1", port, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(connection);

    g_autoptr(GString) message = g_string_new(NULL);
    g_string_append_printf(message, "%s /mcp HTTP/1.1\r\nConnection: close\r\n", method);
    if (host)
        g_string_append_printf(message, "Host: %s\r\n", host);
    else
        g_string_append_printf(message, "Host: 127.0.0.1:%u\r\n", port);
    if (origin)
        g_string_append_printf(message, "Origin: %s\r\n", origin);
    if (session)
        g_string_append_printf(message, "Mcp-Session-Id: %s\r\n", session);
    if (body) {
        g_string_append_printf(message, "Content-Type: application/json\r\n"
                               "Accept: application/json, text/event-stream\r\n"
                               "Content-Length: %" G_GSIZE_FORMAT "\r\n", strlen(body));
    }
    g_string_append(message, "\r\n");
    if (body)
        g_string_append(message, body);
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    g_assert_true(g_output_stream_write_all(out, message->str, message->len, NULL, NULL, &error));
    g_assert_no_error(error);

    g_autoptr(GDataInputStream) input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    g_data_input_stream_set_newline_type(input, G_DATA_STREAM_NEWLINE_TYPE_CR_LF);
    g_autofree char *line = g_data_input_stream_read_line(input, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(line && g_str_has_prefix(line, "HTTP/1.1 "));
    g_autoptr(Response) response = g_new0(Response, 1);
    response->status = atoi(line + strlen("HTTP/1.1 "));
    gsize size = 0;
    for (;;) {
        g_autofree char *field = g_data_input_stream_read_line(input, NULL, NULL, &error);
        g_assert_no_error(error);
        g_assert_nonnull(field);
        if (!*field)
            break;
        if (g_str_has_prefix(field, "Content-Length: "))
            size = (gsize)g_ascii_strtoull(field + strlen("Content-Length: "), NULL, 10);
        if (g_str_has_prefix(field, "Mcp-Session-Id: "))
            response->session = g_strdup(field + strlen("Mcp-Session-Id: "));
    }
    if (size) {
        g_autofree char *bytes = g_malloc(size);
        gsize read;
        g_assert_true(g_input_stream_read_all(G_INPUT_STREAM(input), bytes, size, &read, NULL, &error));
        g_assert_no_error(error);
        g_assert_cmpuint(read, ==, size);
        response->parser = json_parser_new();
        g_assert_true(json_parser_load_from_data(response->parser, bytes, size, &error));
        g_assert_no_error(error);
    }
    return g_steal_pointer(&response);
}

static JsonObject *result(Response *response)
{
    g_assert_nonnull(response->parser);
    return json_object_get_object_member(json_node_get_object(json_parser_get_root(response->parser)), "result");
}

static gboolean has_tool(JsonArray *tools, const char *name)
{
    for (guint i = 0; i < json_array_get_length(tools); i++) {
        JsonObject *tool = json_array_get_object_element(tools, i);
        if (g_str_equal(json_object_get_string_member(tool, "name"), name))
            return TRUE;
    }
    return FALSE;
}

static const char hello[] =
    "{\"jsonrpc\":\"2.0\",\"id\":\"hello\",\"method\":\"initialize\","
    "\"params\":{\"protocolVersion\":\"2025-03-26\",\"clientInfo\":{\"name\":\"fixture\",\"version\":\"1\"}}}";
static const char ready[] = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
static const char list[] = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}";
static const char project_call[] =
    "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"get_project\"}}";
static const char add_track[] =
    "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\","
    "\"params\":{\"name\":\"add_track\",\"arguments\":{\"kind\":\"video\"}}}";

static void run_http(Test *test)
{
    g_autoptr(Response) rejected_origin = request(test->port, "POST", NULL, NULL, "https://example.org", hello);
    g_assert_cmpint(rejected_origin->status, ==, 403);
    g_autoptr(Response) rejected_host = request(test->port, "POST", NULL, "example.org", NULL, hello);
    g_assert_cmpint(rejected_host->status, ==, 403);
    g_autoptr(Response) unsupported_get = request(test->port, "GET", NULL, NULL, NULL, NULL);
    g_assert_cmpint(unsupported_get->status, ==, 405);
    g_autoptr(Response) no_session = request(test->port, "POST", NULL, NULL, NULL, list);
    g_assert_cmpint(no_session->status, ==, 400);

    g_autoptr(Response) initialized = request(test->port, "POST", NULL, NULL, NULL, hello);
    g_assert_cmpint(initialized->status, ==, 200);
    g_assert_true(initialized->session && g_uuid_string_is_valid(initialized->session));
    g_assert_cmpstr(json_object_get_string_member(result(initialized), "protocolVersion"), ==, "2025-03-26");
    const char *session = initialized->session;
    g_autoptr(Response) notification = request(test->port, "POST", session, NULL, NULL, ready);
    g_assert_cmpint(notification->status, ==, 202);
    g_assert_null(notification->parser);

    g_autoptr(Response) discovery = request(test->port, "POST", session, NULL, NULL, list);
    g_assert_cmpint(discovery->status, ==, 200);
    JsonArray *tools = json_object_get_array_member(result(discovery), "tools");
    g_assert_cmpuint(json_array_get_length(tools), ==, 30);
    g_assert_true(has_tool(tools, "set_sequence"));
    g_assert_true(has_tool(tools, "set_track"));
    g_assert_true(has_tool(tools, "add_clip"));
    g_assert_true(has_tool(tools, "delete_clips"));
    g_assert_true(has_tool(tools, "add_title"));
    g_assert_true(has_tool(tools, "list_looks"));
    g_assert_true(has_tool(tools, "set_effects"));
    /* The offline fixture has no download or caption channels, so those stay hidden. */
    g_assert_false(has_tool(tools, "download_media"));
    g_assert_false(has_tool(tools, "set_captions"));
    g_assert_false(has_tool(tools, "analyze_media"));
    g_assert_false(has_tool(tools, "auto_edit"));
    g_assert_false(has_tool(tools, "playback"));
    g_assert_false(has_tool(tools, "history"));

    g_autoptr(Response) project = request(test->port, "POST", session, NULL, NULL, project_call);
    JsonObject *content = json_object_get_object_member(result(project), "structuredContent");
    g_assert_cmpstr(json_object_get_string_member(content, "name"), ==, "MCP 合成");
    g_assert_cmpfloat(json_object_get_double_member(content, "playhead"), ==, 1.5);
    JsonArray *clips = json_object_get_array_member(content, "clips");
    g_assert_cmpuint(json_array_get_length(clips), ==, 2);
    JsonObject *captions = json_object_get_object_member(content, "captions");
    g_assert_nonnull(captions);
    g_assert_cmpfloat(json_object_get_double_member(captions, "size"), ==, 64);
    g_assert_true(json_object_get_boolean_member(captions, "highlight"));
    JsonArray *captioned = json_object_get_array_member(captions, "clip_ids");
    g_assert_cmpuint(json_array_get_length(captioned), ==, 1);
    const char *captioned_id = json_array_get_string_element(captioned, 0);
    guint audio_count = 0;
    for (guint i = 0; i < json_array_get_length(clips); i++) {
        JsonObject *clip = json_array_get_object_element(clips, i);
        if (g_str_equal(json_object_get_string_member(clip, "kind"), "audio")) {
            g_assert_cmpstr(json_object_get_string_member(clip, "id"), ==, captioned_id);
            audio_count++;
        }
    }
    g_assert_cmpuint(audio_count, ==, 1);

    const char sequence_call[] =
        "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"set_sequence\",\"arguments\":{}}}";
    g_autoptr(Response) sequence = request(test->port, "POST", session, NULL, NULL, sequence_call);
    JsonObject *sequence_settings = json_object_get_object_member(result(sequence), "structuredContent");
    JsonObject *current_settings = json_object_get_object_member(content, "sequence");
    g_assert_cmpint(json_object_get_int_member(sequence_settings, "width"), ==,
                    json_object_get_int_member(current_settings, "width"));
    g_assert_cmpint(json_object_get_int_member(sequence_settings, "height"), ==,
                    json_object_get_int_member(current_settings, "height"));
    g_assert_cmpfloat(json_object_get_double_member(sequence_settings, "fps"), ==,
                      json_object_get_double_member(current_settings, "fps"));
    g_assert_cmpint(json_object_get_boolean_member(sequence_settings, "hdr"), ==,
                    json_object_get_boolean_member(current_settings, "hdr"));

    const char bad_sequence_call[] =
        "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\","
        "\"params\":{\"name\":\"set_sequence\",\"arguments\":{\"width\":1,\"fps\":60}}}";
    g_autoptr(Response) bad_sequence = request(test->port, "POST", session, NULL, NULL, bad_sequence_call);
    g_assert_true(json_object_get_boolean_member(result(bad_sequence), "isError"));

    const char library_call[] =
        "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"list_media\"}}";
    g_autoptr(Response) library = request(test->port, "POST", session, NULL, NULL, library_call);
    JsonArray *items = json_object_get_array_member(result(library), "content");
    const char *text = json_object_get_string_member(json_array_get_object_element(items, 0), "text");
    g_assert_nonnull(strstr(text, "mcp-shot.mp4"));

    g_autofree char *split = g_strdup_printf(
        "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\","
        "\"params\":{\"name\":\"split_clip\",\"arguments\":{\"clip_id\":\"%s\",\"at\":2}}}", test->clip_id);
    g_autoptr(Response) changed = request(test->port, "POST", session, NULL, NULL, split);
    JsonObject *pieces = json_object_get_object_member(result(changed), "structuredContent");
    g_assert_cmpuint(json_array_get_length(json_object_get_array_member(pieces, "left")), ==, 1);
    g_assert_cmpuint(json_array_get_length(json_object_get_array_member(pieces, "right")), ==, 1);

    g_atomic_int_set(&test->editable, FALSE);
    g_autoptr(Response) busy = request(test->port, "POST", session, NULL, NULL, add_track);
    g_assert_true(json_object_get_boolean_member(result(busy), "isError"));
    g_atomic_int_set(&test->editable, TRUE);

    g_autoptr(Response) deleted = request(test->port, "DELETE", session, NULL, NULL, NULL);
    g_assert_cmpint(deleted->status, ==, 204);
    g_autoptr(Response) expired = request(test->port, "POST", session, NULL, NULL, list);
    g_assert_cmpint(expired->status, ==, 404);
}

static void run_stdio(Test *test)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *port = g_strdup_printf("%u", test->port);
    g_autoptr(GSubprocess) bridge = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDERR_PIPE,
                                                   &error, test->executable, "--mcp", "--mcp-port", port, NULL);
    g_assert_no_error(error);
    g_assert_nonnull(bridge);
    g_autofree char *messages = g_strjoin("\n", hello, ready, list, project_call, add_track, "", NULL);
    g_autofree char *out = NULL, *err = NULL;
    g_assert_true(g_subprocess_communicate_utf8(bridge, messages, NULL, &out, &err, &error));
    g_assert_no_error(error);
    g_assert_true(g_subprocess_get_successful(bridge));
    g_assert_cmpstr(err, ==, "");
    g_auto(GStrv) responses = g_strsplit(out, "\n", -1);
    g_assert_cmpuint(g_strv_length(responses), ==, 5);
    const char *const expected[] = {"protocolVersion", "\"tools\"", "MCP 合成", "V3"};
    for (guint i = 0; i < G_N_ELEMENTS(expected); i++) {
        g_autoptr(JsonParser) parser = json_parser_new();
        g_assert_true(json_parser_load_from_data(parser, responses[i], -1, &error));
        g_assert_no_error(error);
        g_assert_true(json_object_has_member(json_node_get_object(json_parser_get_root(parser)), "result"));
        g_assert_nonnull(strstr(responses[i], expected[i]));
    }
}

static void exercise(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    Test *test = data;
    run_http(test);
    if (test->executable)
        run_stdio(test);
    g_task_return_boolean(task, TRUE);
    (void)source;
    (void)cancel;
}

static void exercised(GObject *source, GAsyncResult *result, gpointer data)
{
    Test *test = data;
    g_assert_true(g_task_propagate_boolean(G_TASK(result), NULL));
    g_main_loop_quit(test->loop);
    (void)source;
}

int main(int argc, char **argv)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_autofree char *source = g_build_filename(g_get_tmp_dir(), "mcp-shot.mp4", NULL);
    ErAsset asset = {.path = source, .kind = ER_MEDIA_VIDEO, .duration = 8, .fps = 30,
                     .width = 160, .height = 90, .has_audio = TRUE};
    const ErAsset *added = er_project_add_asset(project, &asset, &error);
    g_assert_no_error(error);
    g_assert_nonnull(added);
    const ErTrack *sound = project->audio_tracks->pdata[0];
    const ErClip *speech = er_project_place(project, added->id, sound->id, NULL, 0, &error);
    g_assert_no_error(error);
    g_assert_nonnull(speech);
    g_assert_true(er_project_set_captioned(project, speech->id, TRUE, &error));
    g_assert_no_error(error);
    ErTextStyle style = *er_text_style_default();
    style.string = "MCP 标题";
    const ErClip *clip = er_project_add_text(project, 0, 4, &style, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    g_autofree char *id = g_strdup(clip->id);
    Test test = {.project = project, .loop = loop, .main_thread = g_thread_self(),
                 .executable = argc > 1 ? argv[1] : NULL, .clip_id = id, .editable = TRUE};
    const ErMcpActions actions = {.state = state, .commit = commit};
    ErMcpServer *server = er_mcp_start(0, &actions, &test, &error);
    g_assert_no_error(error);
    g_assert_nonnull(server);
    test.port = er_mcp_port(server);
    g_assert_cmpuint(test.port, >, 0);
    g_autoptr(GTask) task = g_task_new(NULL, NULL, exercised, &test);
    g_task_set_task_data(task, &test, NULL);
    g_task_run_in_thread(task, exercise);
    g_main_loop_run(loop);
    g_assert_cmpuint(test.commits, ==, test.executable ? 2 : 1);
    g_assert_cmpuint(project->clips->len, ==, 3);
    g_assert_cmpuint(project->video_tracks->len, ==, test.executable ? 3 : 2);
    er_mcp_stop(server);
    g_print("Live MCP HTTP and stdio passed.\n");
    return 0;
}
