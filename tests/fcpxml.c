#include "fcpxml.h"
#include "clip_time.h"

#include <gio/gio.h>
#include <glib/gstdio.h>

typedef struct {
    guint formats, gaps, primary, overlay, audio, markers;
    gboolean recognized_media;
} XmlResult;

static const char *attr(const char **keys, const char **values, const char *name)
{
    for (guint i = 0; keys[i]; i++)
        if (g_str_equal(keys[i], name))
            return values[i];
    return NULL;
}

static void start_element(GMarkupParseContext *parser, const char *name, const char **keys,
                          const char **values, gpointer data, GError **error)
{
    XmlResult *parsed = data;
    if (g_str_equal(name, "fcpxml")) {
        g_assert_cmpstr(attr(keys, values, "version"), ==, "1.10");
    } else if (g_str_equal(name, "format")) {
        parsed->formats++;
        if (g_str_equal(attr(keys, values, "id"), "r1")) {
            g_assert_cmpstr(attr(keys, values, "frameDuration"), ==, "1001/30000s");
            g_assert_cmpstr(attr(keys, values, "width"), ==, "160");
            g_assert_cmpstr(attr(keys, values, "height"), ==, "90");
        } else {
            g_assert_cmpstr(attr(keys, values, "width"), ==, "320");
        }
    } else if (g_str_equal(name, "sequence")) {
        g_assert_cmpstr(attr(keys, values, "duration"), ==, "1001/200s");
        g_assert_cmpstr(attr(keys, values, "format"), ==, "r1");
    } else if (g_str_equal(name, "gap")) {
        if (!parsed->gaps) {
            g_assert_cmpstr(attr(keys, values, "offset"), ==, "0s");
            g_assert_cmpstr(attr(keys, values, "duration"), ==, "1001/1000s");
        } else {
            g_assert_cmpstr(attr(keys, values, "offset"), ==, "3003/1000s");
            g_assert_cmpstr(attr(keys, values, "duration"), ==, "1001/500s");
        }
        parsed->gaps++;
    } else if (g_str_equal(name, "media-rep")) {
        const char *src = attr(keys, values, "src");
        g_assert_true(src && g_str_has_prefix(src, "file://"));
        g_assert_cmpstr(attr(keys, values, "kind"), ==, "original-media");
        if (g_str_has_suffix(src, "/%E7%89%87%20%26.mp4")) {
#ifdef G_OS_WIN32
            g_assert_true(g_ascii_isalpha(src[8]) && src[9] == ':');
#endif
            parsed->recognized_media = TRUE;
        }
    } else if (g_str_equal(name, "asset-clip")) {
        const char *lane = attr(keys, values, "lane");
        if (!lane) {
            parsed->primary++;
            g_assert_cmpstr(attr(keys, values, "name"), ==, "片段 & \"A\"");
            g_assert_cmpstr(attr(keys, values, "offset"), ==, "1001/1000s");
            g_assert_cmpstr(attr(keys, values, "start"), ==, "1001/1000s");
            g_assert_cmpstr(attr(keys, values, "duration"), ==, "1001/500s");
            g_assert_null(attr(keys, values, "srcEnable"));
        } else if (g_str_equal(lane, "1")) {
            parsed->overlay++;
            g_assert_cmpstr(attr(keys, values, "enabled"), ==, "0");
            g_assert_cmpstr(attr(keys, values, "offset"), ==, "3003/2000s");
            g_assert_cmpstr(attr(keys, values, "duration"), ==, "1001/400s");
        } else {
            parsed->audio++;
            g_assert_cmpstr(lane, ==, "-2");
            g_assert_cmpstr(attr(keys, values, "audioRole"), ==, "dialogue");
            g_assert_cmpstr(attr(keys, values, "offset"), ==, "1001/3000s");
            g_assert_cmpstr(attr(keys, values, "enabled"), ==, "0");
        }
    } else if (g_str_equal(name, "marker")) {
        if (!parsed->markers) {
            g_assert_cmpstr(attr(keys, values, "start"), ==, "1001/600s");
            g_assert_cmpstr(attr(keys, values, "value"), ==, "切点 & \"test\"");
        } else {
            g_assert_cmpstr(attr(keys, values, "start"), ==, "59059/30000s");
        }
        g_assert_cmpstr(attr(keys, values, "duration"), ==, "1001/30000s");
        parsed->markers++;
    }
    (void)parser;
    (void)error;
}

static void check_fixture(const char *target, const char *directory)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErProject) project = er_project_new();
    project->width = 160;
    project->height = 90;
    project->fps = 29.97;
    double one = 1 / project->fps;
    ErTrack *v1 = g_ptr_array_index(project->video_tracks, 0);
    ErTrack *v2 = g_ptr_array_index(project->video_tracks, 1);
    ErTrack *a1 = g_ptr_array_index(project->audio_tracks, 0);
    ErTrack *a2 = g_ptr_array_index(project->audio_tracks, 1);
    g_autofree char *video = g_build_filename(directory, "片 &.mp4", NULL);
    g_autofree char *image = g_build_filename(directory, "覆盖.png", NULL);
    g_autofree char *sound = g_build_filename(directory, "音乐.wav", NULL);
    const ErAsset movie = {.path = video, .name = "片段 & \"A\"", .kind = ER_MEDIA_VIDEO,
                           .duration = 6, .fps = project->fps, .width = 160, .height = 90,
                           .has_audio = TRUE};
    const ErAsset still = {.path = image, .name = "覆盖", .kind = ER_MEDIA_IMAGE,
                           .duration = 5, .width = 320, .height = 180};
    const ErAsset music = {.path = sound, .name = "音乐", .kind = ER_MEDIA_AUDIO,
                           .duration = 5, .has_audio = TRUE};
    const ErAsset *asset = er_project_add_asset(project, &movie, &error);
    g_assert_no_error(error);
    const ErClip *main = er_project_place(project, asset->id, v1->id, a1->id, 0, &error);
    g_assert_nonnull(main);
    g_assert_true(er_project_trim(project, main->id, 30 * one, 90 * one, &error));
    a1->gain_db = -6;
    a1->solo = TRUE;

    asset = er_project_add_asset(project, &still, &error);
    g_assert_no_error(error);
    const ErClip *overlay = er_project_place(project, asset->id, v2->id, NULL, 45 * one, &error);
    g_assert_nonnull(overlay);
    g_assert_true(er_project_trim(project, overlay->id, 45 * one, 120 * one, &error));
    v2->hidden = TRUE;

    asset = er_project_add_asset(project, &music, &error);
    g_assert_no_error(error);
    const ErClip *tail = er_project_place(project, asset->id, a2->id, NULL, 100 * one, &error);
    g_assert_nonnull(tail);
    g_assert_true(er_project_trim(project, tail->id, 100 * one, 150 * one, &error));

    const ErMarker *marker = er_project_add_marker(project, 50 * one);
    g_assert_true(er_project_update_marker(project, marker->id, marker->time, "切点 & \"test\"", ER_MARKER_BLUE));
    g_assert_nonnull(er_project_add_marker(project, 150 * one));
    g_assert_true(er_fcpxml_export(project, target, &error));
    g_assert_no_error(error);
    g_assert_false(er_fcpxml_export(project, video, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
    g_clear_error(&error);

    g_autofree char *xml = NULL;
    gsize length;
    g_assert_true(g_file_get_contents(target, &xml, &length, &error));
    g_assert_no_error(error);
    g_assert_nonnull(g_strstr_len(xml, (gssize)length, "<adjust-volume amount=\"-6.000dB\"/>"));
    XmlResult result = {0};
    const GMarkupParser callbacks = {.start_element = start_element};
    g_autoptr(GMarkupParseContext) parser = g_markup_parse_context_new(&callbacks, 0, &result, NULL);
    g_assert_true(g_markup_parse_context_parse(parser, xml, (gssize)length, &error));
    g_assert_true(g_markup_parse_context_end_parse(parser, &error));
    g_assert_no_error(error);
    g_assert_true(result.recognized_media);
    g_assert_cmpuint(result.formats, ==, 2);
    g_assert_cmpuint(result.gaps, ==, 2);
    g_assert_cmpuint(result.primary, ==, 1);
    g_assert_cmpuint(result.overlay, ==, 1);
    g_assert_cmpuint(result.audio, ==, 1);
    g_assert_cmpuint(result.markers, ==, 2);
}

static void check_retiming(const char *directory)
{
    g_autoptr(ErProject) project = er_project_new();
    const ErTrack *v1 = g_ptr_array_index(project->video_tracks, 0);
    const ErTrack *v2 = g_ptr_array_index(project->video_tracks, 1);
    const ErTrack *a1 = g_ptr_array_index(project->audio_tracks, 0);
    g_autofree char *source = g_build_filename(directory, "source.mp4", NULL);
    g_autofree char *still = g_build_filename(directory, "overlay.png", NULL);
    ErAsset movie = {.path = source, .name = "Camera", .kind = ER_MEDIA_VIDEO, .fps = 30,
                     .duration = 6, .width = 1920, .height = 1080, .has_audio = TRUE};
    ErAsset image = {.path = still, .name = "Overlay", .kind = ER_MEDIA_IMAGE,
                     .width = 1920, .height = 1080};
    g_autoptr(GError) error = NULL;
    const ErAsset *camera = er_project_add_asset(project, &movie, &error);
    g_assert_no_error(error);
    const ErAsset *overlay = er_project_add_asset(project, &image, &error);
    g_assert_no_error(error);
    const ErClip *primary = er_project_place(project, camera->id, v1->id, a1->id, 0, &error);
    g_assert_no_error(error);
    g_assert_true(er_project_trim(project, primary->id, 1, 5, &error));
    g_assert_true(er_project_set_speed(project, primary->id, 2, &error));
    g_autofree char *hold = er_project_insert_freeze(project, primary->id, 2, 1, &error);
    g_assert_no_error(error);
    g_assert_nonnull(hold);
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (g_str_equal(clip->track_id, v1->id) && clip->start == 3) {
            g_assert_true(er_project_reverse_clip(project, clip->id, &error));
            break;
        }
    }
    g_assert_no_error(error);
    g_assert_nonnull(er_project_place(project, overlay->id, v2->id, NULL, 1.5, &error));
    g_assert_no_error(error);
    g_assert_nonnull(er_project_add_marker(project, 1.5));

    g_autofree char *target = g_build_filename(directory, "retimed.fcpxml", NULL);
    g_assert_true(er_fcpxml_export(project, target, &error));
    g_assert_no_error(error);
    g_autofree char *xml = NULL;
    g_assert_true(g_file_get_contents(target, &xml, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(xml, "name=\"Camera\" offset=\"1s\" start=\"0s\" duration=\"1s\""));
    g_assert_nonnull(strstr(xml, "name=\"Camera\" offset=\"2s\" start=\"0s\" duration=\"1s\" srcEnable=\"video\""));
    g_assert_nonnull(strstr(xml, "name=\"Camera\" offset=\"3s\" start=\"0s\" duration=\"1s\""));
    g_assert_nonnull(strstr(xml, "time=\"0s\" value=\"1s\" interp=\"linear\""));
    g_assert_nonnull(strstr(xml, "time=\"0s\" value=\"3s\" interp=\"linear\""));
    g_assert_nonnull(strstr(xml, "time=\"0s\" value=\"5s\" interp=\"linear\""));
    g_assert_nonnull(strstr(xml, "time=\"1s\" value=\"3s\" interp=\"linear\""));
    g_assert_nonnull(strstr(xml, "name=\"Overlay\" offset=\"1/2s\""));
    g_assert_nonnull(strstr(xml, "<marker start=\"1/2s\""));
    g_assert_null(strstr(xml, "srcEnable=\"audio\""));

    const ErClip *first = NULL;
    for (guint i = 0; i < project->clips->len; i++) {
        const ErClip *clip = project->clips->pdata[i];
        if (g_str_equal(clip->track_id, v1->id) && clip->start == 1) {
            first = clip;
            break;
        }
    }
    g_assert_nonnull(first);
    const double points[] = {0, 0.5, 0.5, 1};
    g_assert_true(er_project_set_ramp(project, first->id, 2, points, 0.5, 1, &error));
    g_assert_no_error(error);
    g_assert_true(er_fcpxml_export(project, target, &error));
    g_assert_no_error(error);
    g_clear_pointer(&xml, g_free);
    g_assert_true(g_file_get_contents(target, &xml, NULL, &error));
    g_assert_no_error(error);
    g_auto(GStrv) time_points = g_strsplit(xml, "<timept ", -1);
    g_assert_cmpuint(g_strv_length(time_points), >, 7);
    const char *ramped = strstr(xml, "name=\"Camera\" offset=\"1s\" start=\"0s\"");
    g_assert_nonnull(ramped);
    const char *header_end = strchr(ramped, '>');
    g_assert_nonnull(header_end);
    g_assert_null(g_strstr_len(ramped, header_end - ramped, "srcEnable="));
    g_unlink(target);
}

static void check_generators(const char *directory)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(GError) error = NULL;
    const ErColor color = {0.125, 0.25, 0.5, 0.75};
    const ErClip *solid = er_project_add_solid(project, 1, 3, &color, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(solid);
    ErClipTransform geometry = er_clip_transform_default();
    geometry.scale = 0.5;
    geometry.x = 0.25;
    geometry.y = -0.25;
    g_assert_true(er_project_set_transform(project, solid->id, &geometry, &error));
    g_assert_no_error(error);
    ErTextStyle style = *er_text_style_default();
    style.string = "标题 & \"A\"\n第二行";
    style.font_name = "Example & Font";
    style.size = 42.5;
    style.bold = TRUE;
    style.color = (ErColor){0.25, 0.5, 0.75, 1};
    const ErClip *title = er_project_add_text(project, 2, 1, &style, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(title);
    ErTrack *overlay = project->video_tracks->pdata[1];
    g_assert_cmpstr(title->track_id, ==, overlay->id);
    overlay->hidden = TRUE;
    const ErClip *next = er_project_add_text(project, 4, 1, NULL, NULL, &error);
    g_assert_nonnull(next);
    g_assert_no_error(error);
    g_assert_true(er_project_set_transition(project, next->id, ER_TRANSITION_WIPE, 0.5, &error));
    g_assert_no_error(error);
    g_assert_nonnull(er_project_add_marker(project, 2.5));

    g_autofree char *target = g_build_filename(directory, "generators.fcpxml", NULL);
    g_assert_true(er_fcpxml_export(project, target, &error));
    g_assert_no_error(error);
    g_autofree char *xml = NULL;
    g_assert_true(g_file_get_contents(target, &xml, NULL, &error));
    g_assert_no_error(error);

    const GMarkupParser parser = {0};
    g_autoptr(GMarkupParseContext) context = g_markup_parse_context_new(&parser, 0, NULL, NULL);
    g_assert_true(g_markup_parse_context_parse(context, xml, -1, &error));
    g_assert_true(g_markup_parse_context_end_parse(context, &error));
    g_assert_no_error(error);
    g_assert_null(strstr(xml, "<asset "));
    g_assert_nonnull(strstr(xml, "<effect id=\"rSolid\" name=\"Custom\""));
    g_assert_nonnull(strstr(xml, "<effect id=\"rTitle\" name=\"Basic Title\""));
    g_assert_nonnull(strstr(xml, "Basic Title.localized/Basic Title.moti"));
    g_assert_nonnull(strstr(xml, "Custom.localized/Custom.motn"));
    g_assert_nonnull(strstr(xml, "<video ref=\"rSolid\" name=\"Solid\" offset=\"1s\" start=\"0s\" duration=\"3s\">"));
    g_assert_nonnull(strstr(xml, "key=\"9999/999166631/999166633/5/999166635\" value=\"0.125 0.250 0.500 0.750\""));
    g_assert_nonnull(strstr(xml, "<adjust-transform position=\"44.444 25.000\" scale=\"0.500 0.500\"/>"));
    g_assert_nonnull(strstr(xml, "<title ref=\"rTitle\" name=\"标题 &amp; &quot;A&quot;&#10;第二行\" offset=\"1s\" start=\"0s\" duration=\"1s\" lane=\"1\" enabled=\"0\">"));
    g_assert_nonnull(strstr(xml, "font=\"Example &amp; Font\" fontSize=\"42.500\" fontColor=\"0.250 0.500 0.750 1.000\" bold=\"1\" alignment=\"center\""));
    g_autofree char *text = g_strdup_printf("<text-style ref=\"ts_%s\">标题 &amp; &quot;A&quot;&#10;第二行</text-style>", title->id);
    g_autofree char *style_def = g_strdup_printf("<text-style-def id=\"ts_%s\">", title->id);
    g_assert_nonnull(strstr(xml, text));
    g_assert_nonnull(strstr(xml, style_def));
    g_assert_nonnull(strstr(xml, "<title ref=\"rTitle\" name=\"Text\" offset=\"4s\""));
    g_assert_nonnull(strstr(xml, "<transition name=\"Cross Dissolve\" offset=\"15/4s\" duration=\"1/2s\">"));
    g_assert_nonnull(strstr(xml, "uid=\"FxPlug:4731E73A-8DAC-4113-9A30-AE85B1761265\""));
    g_assert_nonnull(strstr(xml, "<marker start=\"3/2s\""));
    g_unlink(target);
}

int main(int argc, char **argv)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("editroom-fcpxml-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(directory);
    g_autofree char *path = argc == 2 ? g_strdup(argv[1]) : g_build_filename(directory, "mix & 例.fcpxml", NULL);
    check_fixture(path, directory);
    check_retiming(directory);
    check_generators(directory);
    if (argc != 2)
        g_unlink(path);
    g_rmdir(directory);
    g_print("Verified FCPXML lanes, gain, markers, time maps, generators and transitions.\n");
    return 0;
}
