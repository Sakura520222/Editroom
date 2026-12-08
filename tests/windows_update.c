#include "windows_update.h"

#define REPOSITORY "Sakura520222/Editroom"
#define BASE "https://github.com/" REPOSITORY "/releases/download/"
#define ZIP(tag) "Editroom-" tag "-windows-x64.zip"
#define QT_ZIP(tag) "Editroom-" tag "-windows-qt-x64.zip"
#define ASSET(name, url, state, size) \
    "{\"name\":\"" name "\",\"browser_download_url\":\"" url "\",\"state\":\"" state "\",\"size\":" size "}"
#define PORTABLE(tag) ASSET(ZIP(tag), BASE tag "/" ZIP(tag), "uploaded", "50000000")
#define PORTABLE_QT(tag) ASSET(QT_ZIP(tag), BASE tag "/" QT_ZIP(tag), "uploaded", "80000000")
#define RELEASE(tag, draft, prerelease, assets) \
    "{\"tag_name\":\"" tag "\",\"draft\":" draft ",\"prerelease\":" prerelease ",\"assets\":[" assets "]}"

static ErWindowsUpdate *select_update(const char *fixture, const char *current, ErWindowsUpdateChannel channel)
{
    g_autoptr(GError) error = NULL;
    ErWindowsUpdate *update = NULL;
    g_assert_true(er_windows_update_select(fixture, -1, REPOSITORY, current, channel, &update, &error));
    g_assert_no_error(error);
    return update;
}

static void test_channels(void)
{
    static const char fixture[] = "["
        RELEASE("v1.11.0-beta.2", "false", "true", PORTABLE("v1.11.0-beta.2")) ","
        RELEASE("v2.0.0", "true", "false", PORTABLE("v2.0.0")) ","
        RELEASE("v1.11.0-beta.10", "false", "true", PORTABLE("v1.11.0-beta.10")) ","
        RELEASE("v1.11.0-beta.01", "false", "true", PORTABLE("v1.11.0-beta.01")) ","
        RELEASE("v1.10.0", "false", "false", PORTABLE("v1.10.0")) ","
        RELEASE("v1.9.9", "false", "false", PORTABLE("v1.9.9")) ","
        RELEASE("v99.0.0-rc.1", "false", "false", PORTABLE("v99.0.0-rc.1")) ","
        RELEASE("v100.0.0", "false", "false",
            ASSET("Editroom.dmg", BASE "v100.0.0/Editroom.dmg", "uploaded", "5000000")) "]";
    g_autoptr(ErWindowsUpdate) stable = select_update(fixture, "v1.9.0", ER_WINDOWS_UPDATE_STABLE);
    g_assert_nonnull(stable);
    g_assert_cmpstr(stable->tag, ==, "v1.10.0");
    g_assert_false(stable->prerelease);
    g_assert_cmpstr(stable->download_url, ==, BASE "v1.10.0/" ZIP("v1.10.0"));
    g_assert_cmpuint(stable->size, ==, 50000000);
    g_autoptr(ErWindowsUpdate) no_downgrade = select_update(fixture, "1.10.0+000000", ER_WINDOWS_UPDATE_STABLE);
    g_assert_null(no_downgrade);

    static const char versions[] = "["
        RELEASE("v1.11.0-beta.2", "false", "true", PORTABLE("v1.11.0-beta.2")) ","
        RELEASE("v1.11.0-beta.10", "false", "true", PORTABLE("v1.11.0-beta.10")) "]";
    g_autoptr(ErWindowsUpdate) beta = select_update(versions, "v1.10.0", ER_WINDOWS_UPDATE_BETA);
    g_assert_nonnull(beta);
    g_assert_cmpstr(beta->tag, ==, "v1.11.0-beta.10");
    g_assert_true(beta->prerelease);

    static const char graduation[] = "["
        RELEASE("v1.11.0-beta.10", "false", "true", PORTABLE("v1.11.0-beta.10")) ","
        RELEASE("v1.11.0", "false", "false", PORTABLE("v1.11.0")) "]";
    g_autoptr(ErWindowsUpdate) graduated = select_update(graduation, "1.11.0-beta.10", ER_WINDOWS_UPDATE_BETA);
    g_assert_nonnull(graduated);
    g_assert_cmpstr(graduated->tag, ==, "v1.11.0");
    g_assert_false(graduated->prerelease);
}

static void test_invalid_releases(void)
{
    static const char fixture[] = "[null,{},"
        RELEASE("v2.0.1", "\"false\"", "false", PORTABLE("v2.0.1")) ","
        RELEASE("v2.0.2", "false", "null", PORTABLE("v2.0.2")) ","
        RELEASE("v2.0.3", "false", "false", ASSET(ZIP("v2.0.3"), BASE "v2.0.3/" ZIP("v2.0.3"), "new", "500")) ","
        RELEASE("v2.0.4", "false", "false", ASSET(ZIP("v2.0.4"), BASE "v2.0.4/" ZIP("v2.0.4"), "uploaded", "0")) ","
        RELEASE("v02.0.5", "false", "false", PORTABLE("v02.0.5")) ","
        RELEASE("2.0.6", "false", "false", PORTABLE("2.0.6")) ","
        RELEASE("v2.0.7-", "false", "false", PORTABLE("v2.0.7-")) ","
        RELEASE("v2.0.8", "false", "false", ASSET(ZIP("v2.0.8"), BASE "v2.0.8/" ZIP("v2.0.8"), "uploaded", "\"500\"")) ","
        RELEASE("v2.0.9", "false", "false", "null,{}") "]";
    g_autoptr(ErWindowsUpdate) result = select_update(fixture, "1.0.0", ER_WINDOWS_UPDATE_BETA);
    g_assert_null(result);
}

static void test_editions(void)
{
    static const char fixture[] = "["
        RELEASE("v2.0.0", "false", "false", PORTABLE("v2.0.0")) ","
        RELEASE("v1.3.0-beta.10", "false", "true", PORTABLE_QT("v1.3.0-beta.10")) ","
        RELEASE("v9.0.0", "true", "false", PORTABLE_QT("v9.0.0")) ","
        RELEASE("v1.2.5", "false", "false", PORTABLE_QT("v1.2.5")) "]";
    g_autoptr(GError) error = NULL;
    g_autoptr(ErWindowsUpdate) qt = NULL;
    g_assert_true(er_windows_update_select_for_edition(fixture, -1, REPOSITORY, "1.2.4",
        ER_WINDOWS_UPDATE_STABLE, ER_WINDOWS_UPDATE_QT, &qt, &error));
    g_assert_no_error(error);
    g_assert_nonnull(qt);
    g_assert_cmpstr(qt->tag, ==, "v1.2.5");
    g_assert_cmpstr(qt->download_url, ==, BASE "v1.2.5/" QT_ZIP("v1.2.5"));
    g_assert_cmpuint(qt->size, ==, 80000000);
    g_clear_pointer(&qt, er_windows_update_free);

    g_assert_true(er_windows_update_select_for_edition(fixture, -1, REPOSITORY, "1.2.4",
        ER_WINDOWS_UPDATE_BETA, ER_WINDOWS_UPDATE_QT, &qt, &error));
    g_assert_no_error(error);
    g_assert_nonnull(qt);
    g_assert_cmpstr(qt->tag, ==, "v1.3.0-beta.10");
    g_clear_pointer(&qt, er_windows_update_free);

    g_assert_true(er_windows_update_select_for_edition(fixture, -1, REPOSITORY, "1.3.0",
        ER_WINDOWS_UPDATE_BETA, ER_WINDOWS_UPDATE_QT, &qt, &error));
    g_assert_no_error(error);
    g_assert_null(qt);
    g_autoptr(ErWindowsUpdate) gtk = select_update(fixture, "1.2.4", ER_WINDOWS_UPDATE_BETA);
    g_assert_nonnull(gtk);
    g_assert_cmpstr(gtk->tag, ==, "v2.0.0");
}

static void test_large_versions(void)
{
    static const char fixture[] = "["
        RELEASE("v18446744073709551616.0.0", "false", "false", PORTABLE_QT("v18446744073709551616.0.0")) "]";
    g_autoptr(GError) error = NULL;
    g_autoptr(ErWindowsUpdate) update = NULL;
    g_assert_true(er_windows_update_select_for_edition(fixture, -1, REPOSITORY, "18446744073709551615.0.0",
        ER_WINDOWS_UPDATE_STABLE, ER_WINDOWS_UPDATE_QT, &update, &error));
    g_assert_no_error(error);
    g_assert_nonnull(update);
    g_assert_cmpstr(update->tag, ==, "v18446744073709551616.0.0");
}

static void test_urls(void)
{
    static const char fixture[] = "["
        RELEASE("v1.0.1", "false", "false",
            ASSET(ZIP("v1.0.1"), "https://github.com/OtherOwner/Editroom/releases/download/v1.0.1/" ZIP("v1.0.1"),
                "uploaded", "2048")) ","
        RELEASE("v1.0.2", "false", "false",
            ASSET(ZIP("v1.0.2"), "https://github.com.attacker.example/" REPOSITORY "/releases/download/v1.0.2/" ZIP("v1.0.2"),
                "uploaded", "2048")) ","
        RELEASE("v1.0.3", "false", "false",
            ASSET(ZIP("v1.0.3"), "http://github.com/" REPOSITORY "/releases/download/v1.0.3/" ZIP("v1.0.3"),
                "uploaded", "2048")) ","
        RELEASE("v1.0.4", "false", "false",
            ASSET(ZIP("v1.0.4"), BASE "v1.0.4/" ZIP("v1.0.4") "?download=true", "uploaded", "2048")) ","
        RELEASE("v1.0.5", "false", "false",
            ASSET(ZIP("v1.0.5"), BASE "v1.0.6/" ZIP("v1.0.5"), "uploaded", "2048")) "]";
    g_autoptr(ErWindowsUpdate) result = select_update(fixture, "1.0.0", ER_WINDOWS_UPDATE_BETA);
    g_assert_null(result);
}

static void test_metadata(void)
{
    static const char fixture[] = "[{"
        "\"tag_name\":\"v1.2.5\",\"draft\":false,\"prerelease\":false,"
        "\"body\":\"# Changes\\n\\n- Added Windows builds.\",\"assets\":["
        "{\"name\":\"" ZIP("v1.2.5") "\",\"browser_download_url\":\"" BASE "v1.2.5/" ZIP("v1.2.5") "\","
        "\"state\":\"uploaded\",\"size\":54652915,"
        "\"digest\":\"sha256:0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF\"},"
        ASSET("SHA256SUMS.txt", BASE "v1.2.5/SHA256SUMS.txt", "uploaded", "214") "]}]";
    g_autoptr(ErWindowsUpdate) update = select_update(fixture, "1.2.4", ER_WINDOWS_UPDATE_STABLE);
    g_assert_nonnull(update);
    g_assert_cmpstr(update->tag, ==, "v1.2.5");
    g_assert_cmpstr(update->sha256, ==, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    g_assert_cmpstr(update->checksums_url, ==, BASE "v1.2.5/SHA256SUMS.txt");
    g_assert_cmpstr(update->release_notes, ==, "# Changes\n\n- Added Windows builds.");
}

static void test_response_errors(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErWindowsUpdate) result = NULL;
    const char buffered[] = {'[', ']', 'x'};
    g_assert_true(er_windows_update_select(buffered, 2, REPOSITORY, "1.2.4",
        ER_WINDOWS_UPDATE_STABLE, &result, &error));
    g_assert_null(result);
    g_assert_no_error(error);
    g_assert_false(er_windows_update_select("{}", -1, REPOSITORY, "1.2.4",
        ER_WINDOWS_UPDATE_STABLE, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);
    g_assert_false(er_windows_update_select("[", -1, REPOSITORY, "1.2.4",
        ER_WINDOWS_UPDATE_STABLE, &result, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_false(er_windows_update_select("[]", -1, "Owner/../other", "1.2.4",
        ER_WINDOWS_UPDATE_STABLE, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_false(er_windows_update_select("[]", -1, REPOSITORY, "dev-commit",
        ER_WINDOWS_UPDATE_STABLE, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
}

static void test_preferences(void)
{
    g_autoptr(GKeyFile) settings = g_key_file_new();
    ErWindowsUpdatePreferences preferences = {0};
    er_windows_update_preferences_read(&preferences, settings);
    g_assert_false(preferences.automatic);
    g_assert_cmpint(preferences.channel, ==, ER_WINDOWS_UPDATE_STABLE);
    g_assert_false(er_windows_update_automatic_due(&preferences, 1234));

    preferences.automatic = TRUE;
    preferences.channel = ER_WINDOWS_UPDATE_BETA;
    preferences.last_check = 1234;
    preferences.remind_after = 100000;
    preferences.skip_tag = g_strdup("v1.2.5-beta.10");
    er_windows_update_preferences_write(&preferences, settings);
    er_windows_update_preferences_clear(&preferences);
    er_windows_update_preferences_read(&preferences, settings);

    g_assert_true(preferences.automatic);
    g_assert_cmpint(preferences.channel, ==, ER_WINDOWS_UPDATE_BETA);
    g_assert_cmpint(preferences.last_check, ==, 1234);
    g_assert_cmpint(preferences.remind_after, ==, 100000);
    g_assert_cmpstr(preferences.skip_tag, ==, "v1.2.5-beta.10");
    g_assert_false(er_windows_update_automatic_due(&preferences, 99999));
    g_assert_true(er_windows_update_automatic_due(&preferences, 100000));
    preferences.remind_after = 0;
    g_assert_false(er_windows_update_automatic_due(&preferences, 1234 + 86399));
    g_assert_true(er_windows_update_automatic_due(&preferences, 1234 + 86400));

    g_clear_pointer(&preferences.skip_tag, g_free);
    er_windows_update_preferences_write(&preferences, settings);
    g_assert_false(g_key_file_has_key(settings, "Updates", "skip-tag", NULL));
    er_windows_update_preferences_clear(&preferences);
}

static void async_cancelled(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErWindowsUpdate) update = NULL;
    g_assert_nonnull(source);
    g_assert_false(er_windows_update_check_finish(result, &update, &error));
    g_assert_null(update);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_main_loop_quit(data);
}

static void test_async_cancellation(void)
{
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_autoptr(GObject) source = g_object_new(G_TYPE_OBJECT, NULL);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    er_windows_update_check_async(source, ER_WINDOWS_UPDATE_STABLE, NULL, cancel, async_cancelled, loop);
    g_main_loop_run(loop);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/windows-update/channels", test_channels);
    g_test_add_func("/windows-update/invalid-releases", test_invalid_releases);
    g_test_add_func("/windows-update/editions", test_editions);
    g_test_add_func("/windows-update/large-versions", test_large_versions);
    g_test_add_func("/windows-update/urls", test_urls);
    g_test_add_func("/windows-update/metadata", test_metadata);
    g_test_add_func("/windows-update/response-errors", test_response_errors);
    g_test_add_func("/windows-update/preferences", test_preferences);
    g_test_add_func("/windows-update/cancellation", test_async_cancellation);
    return g_test_run();
}
