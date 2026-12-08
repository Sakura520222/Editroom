#include "generated_text.h"

#include <cairo.h>
#include <framework/mlt_cache.h>
#include <framework/mlt_factory.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_pool.h>
#include <framework/mlt_producer.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <string.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(cairo_surface_t, cairo_surface_destroy)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(cairo_t, cairo_destroy)

typedef struct {
    int width, height;
    guint8 pixels[];
} TextImage;

static const char text_cache[] = "editroom.text.image";

static void blur_line(const guint8 *input, guint8 *output, int length, int step, int radius)
{
    int count = 2 * radius + 1;
    int sum = 0;
    for (int i = 0; i < MIN(length, radius + 1); i++)
        sum += input[i * step];
    for (int i = 0; i < length; i++) {
        output[i * step] = (sum + count / 2) / count;
        if (i >= radius)
            sum -= input[(i - radius) * step];
        if (i + radius + 1 < length)
            sum += input[(i + radius + 1) * step];
    }
}

static gboolean soften_mask(cairo_surface_t *mask, int width, int height, int radius)
{
    if (!radius)
        return TRUE;
    cairo_surface_flush(mask);
    guint8 *alpha = cairo_image_surface_get_data(mask);
    int stride = cairo_image_surface_get_stride(mask);
    g_autofree guint8 *work = g_try_malloc_n(stride, height);
    if (!work)
        return FALSE;
    /* Three separable box passes approximate the soft shadow with bounded work per pixel. */
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < height; y++)
            blur_line(alpha + y * stride, work + y * stride, width, 1, radius);
        for (int x = 0; x < width; x++)
            blur_line(work + x, alpha + x, height, stride, radius);
    }
    cairo_surface_mark_dirty(mask);
    return TRUE;
}

static void draw_glyphs(cairo_t *canvas, PangoLayout *layout, const ErTextStyle *style,
                        double x, double y, double scale)
{
    if (style->outline.present && style->outline.on && style->outline.width > 0) {
        cairo_move_to(canvas, x, y);
        pango_cairo_layout_path(canvas, layout);
        ErColor outline = style->outline.color;
        cairo_set_source_rgba(canvas, outline.r, outline.g, outline.b, outline.a);
        cairo_set_line_join(canvas, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_width(canvas, 2 * style->outline.width * scale);
        cairo_stroke(canvas);
    }
    ErColor color = style->color;
    cairo_move_to(canvas, x, y);
    cairo_set_source_rgba(canvas, color.r, color.g, color.b, color.a);
    pango_cairo_show_layout(canvas, layout);
}

static gboolean draw_shadow(cairo_t *canvas, PangoLayout *layout, const ErTextStyle *style,
                            double x, double y, double scale, int width, int height)
{
    const ErTextShadow *shadow = &style->shadow;
    if (!shadow->present || !shadow->on || shadow->opacity <= 0)
        return TRUE;
    double blur = shadow->blur * scale / 2;
    int radius = (int)round(CLAMP(blur, 0, MAX(width, height)));
    g_autoptr(cairo_surface_t) mask = cairo_image_surface_create(CAIRO_FORMAT_A8, width, height);
    g_autoptr(cairo_t) mask_canvas = cairo_create(mask);
    draw_glyphs(mask_canvas, layout, style, x, y + shadow->distance * scale, scale);
    if (cairo_status(mask_canvas) != CAIRO_STATUS_SUCCESS || !soften_mask(mask, width, height, radius))
        return FALSE;
    cairo_set_source_rgba(canvas, shadow->color.r, shadow->color.g, shadow->color.b, shadow->opacity);
    cairo_mask_surface(canvas, mask, 0, 0);
    return cairo_status(canvas) == CAIRO_STATUS_SUCCESS;
}

static TextImage *render_text(const ErTextStyle *style, int width, int height)
{
    g_autoptr(cairo_surface_t) surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    g_autoptr(cairo_t) canvas = cairo_create(surface);
    if (cairo_status(canvas) != CAIRO_STATUS_SUCCESS)
        return NULL;
    const double scale = height / 1080.0;
    if (style->string && *style->string && style->size * scale < 16384 &&
        fabs(style->x * width) < width + 16384 && fabs(style->y * height) < height + 16384) {
        const double wrap = width * 0.94;
        PangoLayout *layout = pango_cairo_create_layout(canvas);
        PangoFontDescription *font = pango_font_description_new();
        PangoFontMap *fonts = pango_context_get_font_map(pango_layout_get_context(layout));
        const char *family = style->font_name && *style->font_name &&
            pango_font_map_get_family(fonts, style->font_name) ? style->font_name : "Sans";
        pango_font_description_set_family(font, family);
        pango_font_description_set_weight(font, style->bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
        pango_font_description_set_absolute_size(font, style->size * scale * PANGO_SCALE);
        pango_layout_set_font_description(layout, font);
        pango_font_description_free(font);
        pango_layout_set_text(layout, style->string, -1);
        pango_layout_set_width(layout, (int)round(wrap * PANGO_SCALE));
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
        PangoRectangle logical;
        pango_layout_get_pixel_extents(layout, NULL, &logical);
        double x = round(style->x * width - wrap / 2);
        double y = round(style->y * height - logical.y - logical.height / 2.0);
        gboolean shadow_ok = draw_shadow(canvas, layout, style, x, y, scale, width, height);
        draw_glyphs(canvas, layout, style, x, y, scale);
        g_object_unref(layout);
        if (!shadow_ok || cairo_status(canvas) != CAIRO_STATUS_SUCCESS)
            return NULL;
    }

    cairo_surface_flush(surface);
    const guint8 *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    const gsize size = (gsize)width * height * 4;
    TextImage *image = g_try_malloc(sizeof(*image) + size);
    if (!image)
        return NULL;
    image->width = width;
    image->height = height;
    guint8 *dest = image->pixels;
    for (int row = 0; row < height; row++) {
        const guint32 *src = (const guint32 *)(data + row * stride);
        for (int col = 0; col < width; col++) {
            guint32 pixel = src[col], a = pixel >> 24;
            /* Cairo's native ARGB32 is premultiplied. MLT's RGBA uses straight alpha. */
            dest[0] = a ? ((pixel >> 16) & 255) * 255 / a : 0;
            dest[1] = a ? ((pixel >> 8) & 255) * 255 / a : 0;
            dest[2] = a ? (pixel & 255) * 255 / a : 0;
            dest[3] = a;
            dest += 4;
        }
    }
    return image;
}

static int text_get_image(mlt_frame frame, uint8_t **buffer, mlt_image_format *format,
                          int *width, int *height, int writable)
{
    (void)writable;
    mlt_service service = mlt_frame_pop_service(frame);
    mlt_profile profile = mlt_service_profile(service);
    *width = *width > 0 ? *width : profile->width;
    *height = *height > 0 ? *height : profile->height;
    if (*width < 1 || *height < 1 || *width > 8192 || *height > 8192)
        return 1;
    mlt_cache_item item = mlt_service_cache_get(service, text_cache);
    TextImage *image = item ? mlt_cache_item_data(item, NULL) : NULL;
    if (image && (image->width != *width || image->height != *height))
        image = NULL;
    if (!image) {
        if (item)
            mlt_cache_item_close(item);
        item = NULL;
        ErTextStyle *style = mlt_properties_get_data(MLT_SERVICE_PROPERTIES(service), "editroom-style", NULL);
        image = style ? render_text(style, *width, *height) : NULL;
        if (!image)
            return 1;
    }
    int size = *width * *height * 4;
    *buffer = mlt_pool_alloc(size);
    if (*buffer)
        memcpy(*buffer, image->pixels, size);
    if (item)
        mlt_cache_item_close(item);
    else
        mlt_service_cache_put(service, text_cache, image, 0, g_free);
    if (!*buffer)
        return 1;
    *format = mlt_image_rgba;
    mlt_frame_set_image(frame, *buffer, size, mlt_pool_release);
    return 0;
}

static int text_get_frame(mlt_producer producer, mlt_frame_ptr frame, int index)
{
    (void)index;
    mlt_service service = MLT_PRODUCER_SERVICE(producer);
    *frame = mlt_frame_init(service);
    if (!*frame)
        return 1;
    mlt_frame_set_position(*frame, mlt_producer_position(producer));
    mlt_profile profile = mlt_service_profile(service);
    mlt_properties properties = MLT_FRAME_PROPERTIES(*frame);
    mlt_properties_set_int(properties, "format", mlt_image_rgba);
    mlt_properties_set_int(properties, "progressive", 1);
    mlt_properties_set_int(properties, "full_range", 1);
    mlt_properties_set_int(properties, "colorspace", mlt_colorspace_rgb);
    mlt_properties_set_int(properties, "color_trc", mlt_color_trc_iec61966_2_1);
    mlt_properties_set_int(properties, "color_primaries", mlt_color_pri_bt709);
    mlt_properties_set_int(properties, "meta.media.width", profile->width);
    mlt_properties_set_int(properties, "meta.media.height", profile->height);
    mlt_frame_set_aspect_ratio(*frame, mlt_profile_sar(profile));
    mlt_frame_push_service(*frame, service);
    mlt_frame_push_get_image(*frame, text_get_image);
    mlt_producer_prepare_next(producer);
    return 0;
}

static void *new_text(mlt_profile profile, mlt_service_type type, const char *id, const void *resource)
{
    (void)type;
    (void)id;
    mlt_producer producer = mlt_producer_new(profile);
    if (producer) {
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "resource", resource);
        producer->get_frame = text_get_frame;
    }
    return producer;
}

void er_text_register(mlt_repository repository)
{
    mlt_repository_register(repository, mlt_service_producer_type, "editroom_text", new_text);
    mlt_service_cache_set_size(NULL, text_cache, 4);
}

static void free_style(void *data)
{
    ErTextStyle *style = data;
    g_free(style->string);
    g_free(style->font_name);
    g_free(style);
}

mlt_producer er_text_producer(mlt_profile profile, const ErTextStyle *style)
{
    mlt_producer producer = mlt_factory_producer(profile, "loader-nogl", "editroom_text:text");
    if (producer) {
        ErTextStyle *copy = g_memdup2(style, sizeof(*style));
        copy->string = g_strdup(style->string);
        copy->font_name = g_strdup(style->font_name);
        mlt_properties_set_data(MLT_PRODUCER_PROPERTIES(producer), "editroom-style",
                                copy, 0, free_style, NULL);
    }
    return producer;
}
