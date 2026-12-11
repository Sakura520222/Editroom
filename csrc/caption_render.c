#include "caption_render.h"

#include "captions.h"
#include "hdr_preview.h"

#include <math.h>
#include <pango/pangocairo.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(cairo_surface_t, cairo_surface_destroy)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(cairo_t, cairo_destroy)

typedef struct {
    const ErTimelineCaption *caption;
    gint highlighted;
    int width, height, left, top;
    cairo_surface_t *surface;
} CaptionRaster;

typedef struct {
    GPtrArray *layout;
    ErCaptionStyle style;
    double fps;
    int visible_width, visible_height;
    gboolean hlg;
    gint *failed;
    GMutex lock;
    CaptionRaster raster;
} CaptionPlan;

static void free_plan(void *value)
{
    CaptionPlan *plan = value;
    g_clear_pointer(&plan->raster.surface, cairo_surface_destroy);
    g_mutex_clear(&plan->lock);
    g_ptr_array_unref(plan->layout);
    g_free(plan);
}

static const ErTimelineCaption *caption_at(const CaptionPlan *plan, double time)
{
    guint lo = 0, hi = plan->layout->len;
    while (lo < hi) {
        guint middle = lo + (hi - lo) / 2;
        const ErTimelineCaption *caption = plan->layout->pdata[middle];
        if (caption->start <= time)
            lo = middle + 1;
        else
            hi = middle;
    }
    if (!lo)
        return NULL;
    const ErTimelineCaption *caption = plan->layout->pdata[lo - 1];
    return time < caption->end ? caption : NULL;
}

static gint highlighted_word(const ErCaptionStyle *style, const ErTimelineCaption *caption, double time)
{
    if (!style->highlight)
        return -1;
    for (guint i = 0; i < caption->word_spans->len; i++) {
        ErCaptionWordSpan word = g_array_index(caption->word_spans, ErCaptionWordSpan, i);
        if (time >= word.start && time < word.end)
            return (gint)i;
    }
    return -1;
}

static guint16 channel(double value)
{
    return (guint16)lround(value * 65535);
}

static void paint_color(cairo_t *canvas, ErColor color)
{
    cairo_set_source_rgba(canvas, color.r, color.g, color.b, color.a);
}

static void highlight_range(PangoLayout *layout, const ErCaptionStyle *style, ErCaptionWordSpan word)
{
    g_autoptr(PangoAttrList) attributes = pango_attr_list_new();
    ErColor color = style->highlight_color;
    PangoAttribute *foreground = pango_attr_foreground_new(channel(color.r), channel(color.g), channel(color.b));
    PangoAttribute *alpha = pango_attr_foreground_alpha_new(channel(color.a));
    foreground->start_index = alpha->start_index = word.start_byte;
    foreground->end_index = alpha->end_index = word.end_byte;
    pango_attr_list_insert(attributes, foreground);
    pango_attr_list_insert(attributes, alpha);
    pango_layout_set_attributes(layout, attributes);
}

static gboolean build_raster(CaptionPlan *plan, const ErTimelineCaption *caption,
                              gint highlighted, int width, int height)
{
    CaptionRaster *raster = &plan->raster;
    if (raster->caption == caption && raster->highlighted == highlighted &&
        raster->width == width && raster->height == height)
        return TRUE;

    const ErCaptionStyle *style = &plan->style;
    g_autoptr(cairo_surface_t) dummy = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    g_autoptr(cairo_t) reference = cairo_create(dummy);
    g_autoptr(PangoLayout) layout = pango_cairo_create_layout(reference);
    g_autoptr(PangoFontDescription) font = pango_font_description_new();
    double size = MAX(1, style->size * MIN(width, height) / 1080);
    double stroke = style->outline ? MAX(0.8, size * 0.12) : 0;
    int wrap_width = MAX(1, (int)floor(width * 0.92));
    pango_font_description_set_family(font, "Sans");
    pango_font_description_set_weight(font, PANGO_WEIGHT_BOLD);
    pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, caption->text, -1);
    pango_layout_set_width(layout, wrap_width * PANGO_SCALE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    if (highlighted >= 0)
        highlight_range(layout, style, g_array_index(caption->word_spans, ErCaptionWordSpan, highlighted));

    PangoRectangle ink, logical;
    pango_layout_get_pixel_extents(layout, &ink, &logical);
    double x = round((width - wrap_width) / 2.0);
    double y = round(height * style->y - logical.y - logical.height / 2.0);
    double margin = ceil(stroke) + 2.0;
    int left = (int)CLAMP(floor(x + ink.x - margin), 0, width);
    int top = (int)CLAMP(floor(y + ink.y - margin), 0, height);
    int right = (int)CLAMP(ceil(x + ink.x + ink.width + margin), 0, width);
    int bottom = (int)CLAMP(ceil(y + ink.y + ink.height + margin), 0, height);

    g_clear_pointer(&raster->surface, cairo_surface_destroy);
    *raster = (CaptionRaster){.caption = caption, .highlighted = highlighted, .width = width,
                              .height = height, .left = left, .top = top};
    if (right <= left || bottom <= top)
        return TRUE;

    g_autoptr(cairo_surface_t) surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, right - left, bottom - top);
    g_autoptr(cairo_t) canvas = cairo_create(surface);
    cairo_move_to(canvas, x - left, y - top);
    if (stroke) {
        pango_cairo_layout_path(canvas, layout);
        paint_color(canvas, style->outline_color);
        cairo_set_line_join(canvas, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_width(canvas, stroke);
        cairo_stroke(canvas);
        cairo_move_to(canvas, x - left, y - top);
    }
    paint_color(canvas, style->text_color);
    pango_cairo_show_layout(canvas, layout);
    if (cairo_status(canvas) != CAIRO_STATUS_SUCCESS || cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        raster->caption = NULL;
        return FALSE;
    }
    cairo_surface_flush(surface);
    raster->surface = g_steal_pointer(&surface);
    return TRUE;
}

static void blend(uint8_t *image, int width, const CaptionRaster *raster, gboolean hlg)
{
    if (!raster->surface)
        return;
    cairo_surface_t *surface = raster->surface;
    const guint8 *data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    for (int y = 0; y < cairo_image_surface_get_height(surface); y++) {
        const guint32 *source = (const guint32 *)(data + stride * y);
        uint8_t *target = image + ((gsize)(raster->top + y) * width + raster->left) * (hlg ? 8 : 4);
        for (int x = 0; x < cairo_image_surface_get_width(surface); x++) {
            guint32 pixel = source[x];
            unsigned alpha = pixel >> 24;
            if (!alpha)
                continue;
            if (hlg) {
                double rgb[] = {((pixel >> 16) & 255) / (double)alpha,
                                ((pixel >> 8) & 255) / (double)alpha, (pixel & 255) / (double)alpha};
                er_hlg_blend_srgb((guint16 *)target + 4 * x, rgb, alpha / 255.0);
                continue;
            }
            unsigned inverse = 255 - alpha;
            uint8_t *p = &target[4 * x];
            p[0] = ((pixel >> 16) & 255) + (p[0] * inverse + 127) / 255;
            p[1] = ((pixel >> 8) & 255) + (p[1] * inverse + 127) / 255;
            p[2] = (pixel & 255) + (p[2] * inverse + 127) / 255;
            p[3] = alpha + (p[3] * inverse + 127) / 255;
        }
    }
}

static int caption_image(mlt_frame frame, uint8_t **image, mlt_image_format *format,
                          int *width, int *height, int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    CaptionPlan *plan = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-captions", NULL);
    double time = mlt_filter_get_position(filter, frame) / plan->fps;
    const ErTimelineCaption *caption = caption_at(plan, time);
    if (!caption)
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    const mlt_image_format working = plan->hlg ? mlt_image_rgba64 : mlt_image_rgba;
    *format = working;
    int result = mlt_frame_get_image(frame, image, format, width, height, 1);
    if (!result && *image && *format == working && *width > 0 && *height > 0) {
        int visible_width = plan->visible_width > 0 ? MIN(*width, plan->visible_width) : *width;
        int visible_height = plan->visible_height > 0 ? MIN(*height, plan->visible_height) : *height;
        gint highlighted = highlighted_word(&plan->style, caption, time);
        g_mutex_lock(&plan->lock);
        gboolean ready = build_raster(plan, caption, highlighted, visible_width, visible_height);
        if (ready)
            blend(*image, *width, &plan->raster, plan->hlg);
        g_mutex_unlock(&plan->lock);
        if (ready)
            return 0;
    }
    if (plan->failed)
        g_atomic_int_set(plan->failed, TRUE);
    return result ? result : 1;
}

static mlt_frame caption_frame(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, caption_image);
    return frame;
}

gboolean er_caption_attach(mlt_service output, const ErProject *project, int visible_width,
                            int visible_height, gboolean hlg, gint *failed, GError **error)
{
    ErCaptionStyle style;
    if (!er_project_get_caption_style(project, &style) || style.hidden)
        return TRUE;
    g_autoptr(GPtrArray) layout = er_project_caption_layout(project);
    if (!layout->len)
        return TRUE;
    mlt_filter filter = mlt_filter_new();
    if (filter) {
        CaptionPlan *plan = g_new0(CaptionPlan, 1);
        plan->layout = g_steal_pointer(&layout);
        plan->style = style;
        plan->fps = project->fps;
        plan->visible_width = visible_width;
        plan->visible_height = visible_height;
        plan->hlg = hlg;
        plan->failed = failed;
        g_mutex_init(&plan->lock);
        filter->process = caption_frame;
        mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-captions", plan, 0, free_plan, NULL);
        int result = mlt_service_attach(output, filter);
        mlt_filter_close(filter);
        if (!result)
            return TRUE;
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立字幕合成滤镜。");
    return FALSE;
}
