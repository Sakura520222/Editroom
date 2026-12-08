#include "clip_grade.h"
#include "media.h"

#include <glib/gstdio.h>
#include <math.h>

static void verify_math(const char *cube)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(ErGradeLut) swap = er_grade_lut_load(cube, &error);
    g_assert_no_error(error);
    g_assert_nonnull(swap);
    const double input[] = {0.1, 0.2, 0.35};
    double output[3];
    er_grade_lut_sample(swap, input, output);
    g_assert_cmpfloat_with_epsilon(output[0], 0.35, 0.001);
    g_assert_cmpfloat_with_epsilon(output[1], 0.2, 0.001);
    g_assert_cmpfloat_with_epsilon(output[2], 0.1, 0.001);

    ErColorGrade grade = er_color_grade_default();
    g_assert_null(er_grade_bake(&grade, NULL));
    grade.look = (char *)cube;
    grade.look_intensity = 0.5;
    grade.exposure = 1;
    g_autoptr(ErGradeLut) baked = er_grade_bake(&grade, NULL);
    g_assert_nonnull(baked);
    er_grade_lut_sample(baked, input, output);
    g_assert_cmpfloat_with_epsilon(output[0], 0.45, 0.002);
    g_assert_cmpfloat_with_epsilon(output[1], 0.4, 0.002);
    g_assert_cmpfloat_with_epsilon(output[2], 0.45, 0.002);
    guint8 pixel[] = {26, 51, 89, 117};
    er_grade_apply_rgba(baked, pixel, 1);
    g_assert_cmpint(pixel[0], >=, 114);
    g_assert_cmpint(pixel[1], ==, 102);
    g_assert_cmpint(pixel[2], >=, 114);
    g_assert_cmpint(pixel[3], ==, 117);
    grade.off = TRUE;
    g_assert_null(er_grade_bake(&grade, NULL));
    grade.off = FALSE;
    grade.look_intensity = 1.0;
    grade.exposure = 0;
    for (const char *const *name = er_color_grade_looks(); *name; name++) {
        grade.look = (char *)*name;
        g_autoptr(ErGradeLut) look = er_grade_bake(&grade, NULL);
        g_assert_nonnull(look);
    }
}

static void assert_pixel(const guint8 *pixel, int tolerance)
{
    g_assert_cmpint(abs(pixel[0] - 115), <=, tolerance);
    g_assert_cmpint(abs(pixel[1] - 102), <=, tolerance);
    g_assert_cmpint(abs(pixel[2] - 115), <=, tolerance);
}

static void verify_render(const char *ffmpeg, const char *temp, const char *cube)
{
    g_autofree char *room = g_build_filename(temp, "调色.room", NULL);
    g_autofree char *movie = g_build_filename(temp, "调色.mp4", NULL);
    g_autofree char *rgb = g_build_filename(temp, "decoded.rgb", NULL);
    g_autoptr(ErProject) project = er_project_new();
    project->width = 160;
    project->height = 90;
    g_autoptr(GError) error = NULL;
    ErColor fill = {.r = 0.1, .g = 0.2, .b = 0.35, .a = 1};
    const ErClip *clip = er_project_add_solid(project, 0, 1, &fill, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(clip);
    ErColorGrade grade = er_color_grade_default();
    grade.look = (char *)cube;
    grade.look_intensity = 0.5;
    grade.exposure = 1;
    g_assert_true(er_project_set_grade(project, clip->id, &grade, &error));
    g_assert_no_error(error);
    g_assert_true(er_project_save(project, room, &error));
    g_assert_no_error(error);
    g_autoptr(ErProject) reopened = er_project_load(room, &error);
    g_assert_no_error(error);
    const ErClip *restored = er_project_clip(reopened, clip->id);
    g_assert_nonnull(restored);
    g_assert_nonnull(restored->grade);
    g_assert_cmpstr(restored->grade->look, ==, cube);
    g_assert_cmpfloat(restored->grade->exposure, ==, 1);

    g_autoptr(ErMedia) media = er_media_new(reopened, &error);
    g_assert_no_error(error);
    g_assert_nonnull(media);
    const double seek_times[] = {0.7, 0.2, 0.7, 0.1};
    for (guint i = 0; i < G_N_ELEMENTS(seek_times); i++) {
        int width, height;
        g_autoptr(GBytes) frame = er_media_seek(media, seek_times[i], i % 2 ? 80 : 160, 90, &width, &height, &error);
        g_assert_no_error(error);
        g_assert_nonnull(frame);
        const guint8 *pixels = g_bytes_get_data(frame, NULL);
        assert_pixel(pixels + 4 * (width * (height / 2) + width / 2), 4);
    }
    const ErExportOptions options = {.format = ER_EXPORT_H264, .quality = ER_EXPORT_HIGH};
    g_assert_true(er_media_export_with_options(reopened, movie, &options, NULL, &error));
    g_assert_no_error(error);
    const char *argv[] = {ffmpeg, "-nostdin", "-v", "error", "-i", movie, "-frames:v", "1",
                          "-pix_fmt", "rgb24", "-f", "rawvideo", rgb, NULL};
    int status;
    g_autofree char *detail = NULL;
    g_assert_true(g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_DEFAULT,
                               NULL, NULL, NULL, &detail, &status, &error));
    if (status != 0)
        g_printerr("%s\n", detail);
    g_assert_true(g_spawn_check_wait_status(status, &error));
    g_assert_no_error(error);
    g_autofree gchar *pixels = NULL;
    gsize count;
    g_assert_true(g_file_get_contents(rgb, &pixels, &count, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(count, ==, 160 * 90 * 3);
    assert_pixel((guint8 *)pixels + 3 * (160 * 45 + 80), 11);
    g_unlink(rgb);
    g_unlink(movie);
    g_unlink(room);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    g_autoptr(GError) error = NULL;
    g_autofree char *temp = g_dir_make_tmp("editroom-color-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *cube = g_build_filename(temp, "互换颜色.cube", NULL);
    const char *text =
        "TITLE \"Red / Blue\"\r\n# comments before size\nLUT_3D_SIZE   2\nDOMAIN_MIN 0 0 0\n"
        "0 0 0\n0\t0\t1 # inline comment\n0 1 0\n0 1 1\n"
        "1 0 0\n1 0 1\n1 1 0\n1 1 1\n";
    g_assert_true(g_file_set_contents(cube, text, -1, &error));
    g_assert_no_error(error);
    verify_math(cube);
    verify_render(argv[1], temp, cube);
    g_unlink(cube);
    g_rmdir(temp);
    g_print("Verified grade defaults, built-ins, .cube interpolation, retained alpha, .room, preview and H.264 pixels.\n");
    return 0;
}
