/* Regression for the release MLT normalizer patch, including lazy field flags. */
#include "media.h"
#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_pool.h>
#include <string.h>

static int input_format, input_width, input_height;

static int native_picture(mlt_frame frame, uint8_t **image, mlt_image_format *format,
                          int *width, int *height, int writable)
{
    (void)writable;
    input_format = *format;
    input_width = *width;
    input_height = *height;
    *width = 128;
    *height = 72;
    *format = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "test-format");
    int size = *format == mlt_image_yuv422p16 ? *width * *height * 4 : *width * *height * 3 / 2;
    *image = mlt_pool_alloc(size);
    memset(*image, 128, size);
    if (*format == mlt_image_yuv422p16) {
        uint16_t *planes = (uint16_t *)*image;
        for (int i = 0; i < size / 2; i++)
            planes[i] = 32768;
        for (int y = 0; y < *height; y++)
            for (int x = 0; x < *width; x++)
                planes[y * *width + x] = (y % 2 ? 192 : 32) << 8;
    } else {
        for (int y = 0; y < *height; y++)
            memset(*image + y * *width, y % 2 ? 192 : 32, *width);
    }
    mlt_frame_set_image(frame, *image, size, mlt_pool_release);
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "progressive",
                           mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "test-progressive"));
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "colorspace", 709);
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "full_range", 0);
    return 0;
}

static void check_normalizer(mlt_profile profile, gboolean progressive, gboolean deinterlace,
                              const char *scaler, mlt_image_format source_format)
{
    gboolean scale = scaler != NULL;
    g_print("normalizer progressive=%d deinterlace=%d scaler=%s\n", progressive, deinterlace,
            scaler ? scaler : "none");
    mlt_frame frame = mlt_frame_init(NULL);
    g_assert_nonnull(frame);
    /* A synthetic lazy source plus the real loader image converter. No source
     * service pointers may be left underneath the replacement callback. */
    mlt_frame_push_get_image(frame, native_picture);
    mlt_filter convert = mlt_factory_filter(profile, "avcolor_space", NULL);
    g_assert_nonnull(convert);
    mlt_filter_process(convert, frame);
    mlt_properties p = MLT_FRAME_PROPERTIES(frame);
    mlt_properties_set_int(p, "test-format", source_format);
    mlt_properties_set_int(p, "test-progressive", progressive);
    mlt_properties_set_int(p, "progressive", !progressive); /* deliberately stale */
    mlt_properties_set_int(p, "consumer.progressive", deinterlace);
    mlt_properties_set_int(p, "meta.media.width", 128);
    mlt_properties_set_int(p, "meta.media.height", 72);
    mlt_properties_set(p, "consumer.rescale", "bilinear");
    mlt_filter field = mlt_factory_filter(profile, "avdeinterlace", NULL);
    g_assert_nonnull(field);
    mlt_filter_process(field, frame);
    mlt_filter rescale = scale ? mlt_factory_filter(profile, scaler, NULL) : NULL;
    if (scale)
        g_assert_nonnull(rescale);
    if (rescale)
        mlt_filter_process(rescale, frame);
    mlt_image_format format = scale ? mlt_image_rgba : mlt_image_none;
    uint8_t *image = NULL;
    int width = scale ? 64 : 128, height = scale ? 36 : 72;
    g_assert_cmpint(mlt_frame_get_image(frame, &image, &format, &width, &height, 0), ==, 0);
    g_assert_nonnull(image);
    g_assert_cmpint(input_format, ==, mlt_image_none);
    g_assert_cmpint(input_width, ==, 128);
    g_assert_cmpint(input_height, ==, 72);
    g_assert_cmpint(format, ==, scale ? mlt_image_rgba :
                    deinterlace && !progressive ? mlt_image_yuv422 : source_format);
    g_assert_cmpint(width, ==, scale ? 64 : 128);
    g_assert_cmpint(height, ==, scale ? 36 : 72);
    /* Rescaling height with interpolation also requests deinterlacing. */
    g_assert_cmpint(mlt_properties_get_int(p, "progressive"), ==, progressive || deinterlace || scale);
    if (!scale && (progressive || !deinterlace)) {
        /* A progressive or unrequested interlaced picture must stay byte-exact. */
        for (int y = 0; y < height; y++) {
            if (source_format == mlt_image_yuv422p16)
                g_assert_cmpint(((uint16_t *)image)[y * width], ==, (y % 2 ? 192 : 32) << 8);
            else
                g_assert_cmpint(image[y * width], ==, y % 2 ? 192 : 32);
        }
    } else if (!scale) {
        /* Interior odd scanlines must actually be deinterlaced, not just relabelled. */
        g_assert_cmpint(image[3 * width * 2], !=, 192);
    }
    mlt_frame_close(frame);
    if (rescale)
        mlt_filter_close(rescale);
    mlt_filter_close(field);
    mlt_filter_close(convert);
}

static void check_background(void)
{
    g_autoptr(ErProject) project = er_project_new();
    project->width = 3840;
    project->height = 2160;
    project->fps = 60;
    g_autoptr(ErMedia) media = er_media_new(project, NULL);
    g_assert_nonnull(media);
    int width = 0, height = 0;
    g_autoptr(GBytes) bytes = er_media_seek(media, 0, 960, 540, &width, &height, NULL);
    g_assert_nonnull(bytes);
    g_assert_cmpint(width, ==, 960);
    g_assert_cmpint(height, ==, 540);
    gsize size = 0;
    const guint8 *pixels = g_bytes_get_data(bytes, &size);
    g_assert_cmpuint(size, ==, (gsize)width * height * 4);
    for (gsize i = 0; i < size; i += 4) {
        g_assert_cmpint(pixels[i], ==, 0);
        g_assert_cmpint(pixels[i + 1], ==, 0);
        g_assert_cmpint(pixels[i + 2], ==, 0);
        g_assert_cmpint(pixels[i + 3], ==, 255);
    }
}

int main(void)
{
    g_autoptr(ErProject) project = er_project_new();
    g_autoptr(ErMedia) media = er_media_new(project, NULL); /* initialize release modules */
    g_assert_nonnull(media);
    mlt_profile profile = mlt_profile_init(NULL);
    profile->width = 128;
    profile->height = 72;
    profile->colorspace = 709;
    const char *scalers[] = {NULL, "swscale", "gtkrescale"};
    for (int p = 0; p < 2; p++)
        for (int d = 0; d < 2; d++)
            for (guint s = 0; s < G_N_ELEMENTS(scalers); s++)
                check_normalizer(profile, p, d, scalers[s], mlt_image_yuv420p);
    for (int p = 0; p < 2; p++)
        for (int d = 0; d < 2; d++)
            for (int s = 0; s < 2; s++)
                check_normalizer(profile, p, d, scalers[s], mlt_image_yuv422p16);
    mlt_profile_close(profile);
    check_background();
    g_print("Native downscale, progressive passthrough and lazy interlaced deinterlace passed.\n");
    return 0;
}
