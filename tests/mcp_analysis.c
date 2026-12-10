#include "mcp_tools.h"

#include <string.h>

/* Contract-only jobs test timeout/free paths deterministically. Real decoder,
 * FFT, face detection and both transports are covered by Qt media tests. */
typedef struct { ErProject *project; guint starts, frees; gboolean ready, fail; } Fixture;

static gboolean state(gpointer user, ErMcpState *out)
{
    Fixture *f = user;
    *out = (ErMcpState){.project = f->project, .editable = FALSE};
    return TRUE;
}

static gpointer start(gpointer user, const ErMcpState *current, const ErAsset *asset,
                       double length, GError **error)
{
    Fixture *f = user;
    g_assert_true(current->project == f->project);
    g_assert_cmpstr(asset->name, ==, "真实素材");
    g_assert_cmpfloat(length, ==, 2);
    f->starts++;
    (void)error;
    return f;
}

static gboolean poll(gpointer user, JsonNode **out, GError **error)
{
    Fixture *f = user;
    if (f->fail) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Analysis fixture failure.");
        return FALSE;
    }
    if (!f->ready) return FALSE;
    JsonObject *object = json_object_new();
    json_object_set_double_member(object, "bpm", 132);
    *out = json_node_init_object(json_node_alloc(), object);
    json_object_unref(object);
    return TRUE;
}

static void release(gpointer user) { ((Fixture *)user)->frees++; }

static gboolean tool_error(JsonNode *reply)
{
    JsonObject *result = json_object_get_object_member(json_node_get_object(reply), "result");
    return json_object_has_member(result, "isError") && json_object_get_boolean_member(result, "isError");
}

static void lifecycle(void)
{
    Fixture f = {.project = er_project_new()};
    ErAsset asset = {.id = "11111111-1111-4111-8111-111111111111", .name = "真实素材",
        .path = "C:/fixture.wav", .kind = ER_MEDIA_AUDIO, .duration = 16, .has_audio = TRUE};
    g_assert_nonnull(er_project_add_asset(f.project, &asset, NULL));
    ErMcpActions actions = {.state = state, .analysis_start = start, .analysis_poll = poll, .analysis_free = release};
    g_autoptr(JsonParser) parser = json_parser_new();
    g_assert_true(json_parser_load_from_data(parser,
        "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{"
        "\"name\":\"analyze_media\",\"arguments\":{\"asset_id\":\"真实素材\"}}}", -1, NULL));
    JsonObject *request = json_node_get_object(json_parser_get_root(parser));
    g_assert_cmpuint(er_mcp_reply_timeout(request), ==, 240);
    for (int scenario = 0; scenario < 4; ++scenario) {
        f.ready = FALSE; f.fail = FALSE;
        ErMcpDeferred *deferred = NULL;
        g_assert_null(er_mcp_handle_deferred(&actions, &f, request, FALSE, 0, &deferred));
        g_assert_nonnull(deferred);
        g_assert_null(er_mcp_deferred_poll(&actions, &f, deferred, FALSE));
        if (scenario == 0) {
            g_autoptr(JsonNode) timeout = er_mcp_deferred_poll(&actions, &f, deferred, TRUE);
            g_assert_true(tool_error(timeout));
        } else if (scenario == 1) {
            f.ready = TRUE;
            g_autoptr(JsonNode) done = er_mcp_deferred_poll(&actions, &f, deferred, FALSE);
            g_assert_false(tool_error(done));
            g_assert_cmpint(json_object_get_int_member(json_node_get_object(done), "id"), ==, 7);
            JsonObject *result = json_object_get_object_member(json_node_get_object(done), "result");
            g_assert_cmpfloat(json_object_get_double_member(
                json_object_get_object_member(result, "structuredContent"), "bpm"), ==, 132);
        } else if (scenario == 2) {
            f.fail = TRUE;
            g_autoptr(JsonNode) failed = er_mcp_deferred_poll(&actions, &f, deferred, FALSE);
            g_assert_true(tool_error(failed));
        } /* scenario 3: disconnect/stop releases a still-pending request. */
        er_mcp_deferred_free(deferred);
        g_assert_cmpuint(f.starts, ==, scenario + 1);
        g_assert_cmpuint(f.frees, ==, f.starts);
    }
    er_project_free(f.project);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/mcp-analysis/lifecycle", lifecycle);
    return g_test_run();
}
