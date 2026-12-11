#include "render_grade.h"

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>

static int graded_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                        int *width, int *height, int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    gboolean hlg = mlt_properties_get_int(properties, "editroom-hlg");
    *format = hlg ? mlt_image_rgba64 : mlt_image_rgba;
    const int result = mlt_frame_get_image(frame, pixels, format, width, height, 1);
    if (!result && *pixels && *width > 0 && *height > 0) {
        const ErGradeLut *lut = mlt_properties_get_data(properties, "editroom-grade", NULL);
        if (hlg && *format == mlt_image_rgba64)
            er_grade_apply_rgba16(lut, (guint16 *)*pixels, (gsize)*width * *height);
        else if (!hlg && *format == mlt_image_rgba)
            er_grade_apply_rgba(lut, *pixels, (gsize)*width * *height);
    }
    (void)writable;
    return result;
}

static mlt_frame grade_process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, graded_image);
    return frame;
}

gboolean er_grade_attach(mlt_producer producer, const ErColorGrade *grade, const char *directory,
                         gboolean hlg)
{
    g_autoptr(ErGradeLut) lut = er_grade_bake(grade, directory);
    if (!lut)
        return TRUE;
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    filter->process = grade_process;
    mlt_properties_set_int(MLT_FILTER_PROPERTIES(filter), "editroom-hlg", hlg);
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-grade", g_steal_pointer(&lut), 0,
                            (mlt_destructor)er_grade_lut_free, NULL);
    const int status = mlt_producer_attach(producer, filter);
    mlt_filter_close(filter);
    return status == 0;
}
