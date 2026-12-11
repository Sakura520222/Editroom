#include "clip_effects.h"
#include "hdr_preview.h"
#include "clip_grade.h"

#include <cairo.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <gio/gio.h>
#include <math.h>
#include <string.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC(cairo_surface_t, cairo_surface_destroy)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(cairo_t, cairo_destroy)

ErClipMask er_clip_mask_default(void)
{
    return (ErClipMask){.present = TRUE, .on = TRUE, .x = 0.5, .y = 0.5,
                        .width = 0.6, .height = 0.6};
}

ErChromaKey er_chroma_key_default(void)
{
    return (ErChromaKey){.present = TRUE, .on = TRUE, .threshold = 40, .feather = 10};
}

ErTextShadow er_clip_shadow_default(void)
{
    return (ErTextShadow){.present = TRUE, .on = TRUE, .color.a = 1,
                          .opacity = 0.6, .blur = 14, .distance = 5};
}

static gboolean between(double value, double minimum, double maximum)
{
    return value >= minimum && value <= maximum;
}

static gboolean mask_valid(ErClipMask mask)
{
    return !mask.present || (between(mask.x, -1, 2) && between(mask.y, -1, 2) &&
        between(mask.width, 0.02, 2) && between(mask.height, 0.02, 2) &&
        isfinite(mask.rotation) && between(mask.feather, 0, 200) &&
        between(mask.corners, 0, 100) && between(mask.shadow, 0, 100));
}

static gboolean key_valid(ErChromaKey key)
{
    return !key.present || (between(key.threshold, 0, 100) && between(key.feather, 0, 100));
}

static gboolean shadow_valid(ErTextShadow shadow)
{
    ErColor color = shadow.color;
    return !shadow.present || (between(color.r, 0, 1) && between(color.g, 0, 1) &&
        between(color.b, 0, 1) && between(color.a, 0, 1) && between(shadow.opacity, 0, 1) &&
        between(shadow.blur, 0, 60) && between(shadow.distance, 0, 60));
}

gboolean er_clip_hue_saturation_valid(const ErHueSaturation *value)
{
    if (!value->present)
        return TRUE;
    for (guint i = 0; i < ER_HUE_RANGE_COUNT; i++) {
        const ErHueShift *shift = &value->shifts[i];
        if (!shift->present)
            continue;
        if (!between(shift->hue, -180, 180) || !between(shift->saturation, -100, 100) ||
            !between(shift->lightness, -100, 100))
            return FALSE;
    }
    return TRUE;
}

gboolean er_clip_levels_valid(const ErLevelsAdjust *value)
{
    return !value->present || (between(value->black, 0, 254) && between(value->white, 1, 255) &&
        value->white > value->black && between(value->gamma, 0.01, 9.99));
}

gboolean er_clip_effects_valid(const ErClip *clip, ErTrackKind track_kind)
{
    if (!clip->mask.present && !clip->chroma_key.present && !clip->drop_shadow.present &&
        !clip->hue_saturation.present && !clip->levels.present)
        return TRUE;
    if (track_kind != ER_VIDEO || clip->kind == ER_CLIP_TEXT)
        return FALSE;
    if ((clip->hue_saturation.present || clip->levels.present) && clip->kind != ER_CLIP_MEDIA)
        return FALSE;
    return mask_valid(clip->mask) && key_valid(clip->chroma_key) && shadow_valid(clip->drop_shadow) &&
           er_clip_hue_saturation_valid(&clip->hue_saturation) && er_clip_levels_valid(&clip->levels);
}

static ErClip *editable_picture(ErProject *project, const char *clip_id, GError **error)
{
    ErClip *clip = (ErClip *)er_project_clip(project, clip_id);
    const ErTrack *track = clip ? er_project_track(project, clip->track_id) : NULL;
    if (track && track->kind == ER_VIDEO && !track->locked && clip->kind != ER_CLIP_TEXT)
        return clip;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "请在未锁定的视频、图片或纯色片段上设置效果。");
    return NULL;
}

gboolean er_project_set_mask(ErProject *project, const char *clip_id, const ErClipMask *mask, GError **error)
{
    ErClip *clip = editable_picture(project, clip_id, error);
    if (!clip)
        return FALSE;
    ErClipMask next = mask && mask->present ? *mask : (ErClipMask){0};
    if (!mask_valid(next)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "蒙版参数超出范围。");
        return FALSE;
    }
    ErClipMask current = clip->mask;
    if (current.present == next.present && (!next.present ||
        (current.on == next.on && current.keep_outside == next.keep_outside &&
         current.x == next.x && current.y == next.y && current.width == next.width &&
         current.height == next.height && current.rotation == next.rotation &&
         current.feather == next.feather && current.corners == next.corners && current.shadow == next.shadow)))
        return FALSE;
    clip->mask = next;
    return TRUE;
}

gboolean er_project_set_chroma_key(ErProject *project, const char *clip_id, const ErChromaKey *key, GError **error)
{
    ErClip *clip = editable_picture(project, clip_id, error);
    if (!clip)
        return FALSE;
    ErChromaKey next = key && key->present ? *key : (ErChromaKey){0};
    if (!key_valid(next)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "色键参数超出范围。");
        return FALSE;
    }
    ErChromaKey current = clip->chroma_key;
    if (current.present == next.present && (!next.present ||
        (current.on == next.on && current.blue == next.blue &&
         current.threshold == next.threshold && current.feather == next.feather)))
        return FALSE;
    clip->chroma_key = next;
    return TRUE;
}

gboolean er_project_set_drop_shadow(ErProject *project, const char *clip_id,
                                    const ErTextShadow *shadow, GError **error)
{
    ErClip *clip = editable_picture(project, clip_id, error);
    if (!clip)
        return FALSE;
    ErTextShadow next = shadow && shadow->present ? *shadow : (ErTextShadow){0};
    if (!shadow_valid(next)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "阴影参数超出范围。");
        return FALSE;
    }
    ErTextShadow current = clip->drop_shadow;
    ErColor a = current.color, b = next.color;
    if (current.present == next.present && (!next.present ||
        (current.on == next.on && current.opacity == next.opacity && current.blur == next.blur &&
         current.distance == next.distance && a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a)))
        return FALSE;
    clip->drop_shadow = next;
    return TRUE;
}

static ErClip *editable_footage(ErProject *project, const char *clip_id, GError **error)
{
    ErClip *clip = (ErClip *)er_project_clip(project, clip_id);
    const ErTrack *track = clip ? er_project_track(project, clip->track_id) : NULL;
    if (track && track->kind == ER_VIDEO && !track->locked && clip->kind == ER_CLIP_MEDIA)
        return clip;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "请在未锁定的视频或图片片段上设置色彩效果。");
    return NULL;
}

static gboolean same_hue_saturation(const ErHueSaturation *a, const ErHueSaturation *b)
{
    if (a->present != b->present || !a->present)
        return a->present == b->present;
    if (a->on != b->on)
        return FALSE;
    for (guint i = 0; i < ER_HUE_RANGE_COUNT; i++) {
        const ErHueShift *x = &a->shifts[i], *y = &b->shifts[i];
        if (x->present != y->present || (x->present &&
            (x->hue != y->hue || x->saturation != y->saturation || x->lightness != y->lightness)))
            return FALSE;
    }
    return TRUE;
}

gboolean er_project_set_hue_saturation(ErProject *project, const char *clip_id,
                                       const ErHueSaturation *value, GError **error)
{
    ErClip *clip = editable_footage(project, clip_id, error);
    if (!clip)
        return FALSE;
    ErHueSaturation next = value && value->present ? *value : (ErHueSaturation){0};
    if (!er_clip_hue_saturation_valid(&next)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Hue/Saturation 参数超出范围。");
        return FALSE;
    }
    if (same_hue_saturation(&clip->hue_saturation, &next))
        return FALSE;
    clip->hue_saturation = next;
    return TRUE;
}

gboolean er_project_set_levels(ErProject *project, const char *clip_id,
                               const ErLevelsAdjust *value, GError **error)
{
    ErClip *clip = editable_footage(project, clip_id, error);
    if (!clip)
        return FALSE;
    ErLevelsAdjust next = value && value->present ? *value : (ErLevelsAdjust){0};
    if (!er_clip_levels_valid(&next)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Levels 参数超出范围。");
        return FALSE;
    }
    const ErLevelsAdjust current = clip->levels;
    if (current.present == next.present && (!next.present ||
        (current.on == next.on && current.black == next.black && current.white == next.white &&
         current.gamma == next.gamma)))
        return FALSE;
    clip->levels = next;
    return TRUE;
}

typedef struct {
    ErHueSaturation hue_saturation;
    ErLevelsAdjust levels;
} AdjustEffect;

static double hue_distance(double a, double b)
{
    double d = fmod(a - b + 540, 360) - 180;
    return fabs(d);
}

static void rgb_to_hsl(double r, double g, double b, double *h, double *s, double *l)
{
    const double maximum = MAX(r, MAX(g, b)), minimum = MIN(r, MIN(g, b));
    *l = (maximum + minimum) / 2;
    const double delta = maximum - minimum;
    if (delta < 1e-9) {
        *h = 0;
        *s = 0;
        return;
    }
    *s = *l > 0.5 ? delta / (2 - maximum - minimum) : delta / (maximum + minimum);
    if (maximum == r)
        *h = (g - b) / delta + (g < b ? 6 : 0);
    else if (maximum == g)
        *h = (b - r) / delta + 2;
    else
        *h = (r - g) / delta + 4;
    *h *= 60;
}

static double hue_to_rgb(double p, double q, double t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 1.0 / 2) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
}

static void hsl_to_rgb(double h, double s, double l, double *r, double *g, double *b)
{
    if (s < 1e-9) {
        *r = *g = *b = l;
        return;
    }
    const double q = l < 0.5 ? l * (1 + s) : l + s - l * s;
    const double p = 2 * l - q;
    const double unit_hue = h / 360;
    *r = hue_to_rgb(p, q, unit_hue + 1.0 / 3);
    *g = hue_to_rgb(p, q, unit_hue);
    *b = hue_to_rgb(p, q, unit_hue - 1.0 / 3);
}

static double adjust_range_weight(double hue, ErHueRange range)
{
    static const double centres[] = {NAN, 0, 60, 120, 180, 240, 300};
    if (range == ER_HUE_MASTER)
        return 1;
    const double distance = hue_distance(hue, centres[range]);
    return distance <= 15 ? 1 : distance >= 45 ? 0 : 1 - (distance - 15) / 30;
}

static void adjust_rgb(double rgb[3], gconstpointer data)
{
    const AdjustEffect *effect = data;
    double r = rgb[0], g = rgb[1], b = rgb[2];
    if (effect->hue_saturation.present && effect->hue_saturation.on) {
        double h, s, l;
        rgb_to_hsl(r, g, b, &h, &s, &l);
        double dh = 0, ds = 0, dl = 0;
        for (guint i = 0; i < ER_HUE_RANGE_COUNT; i++) {
            const ErHueShift *shift = &effect->hue_saturation.shifts[i];
            if (!shift->present)
                continue;
            const double weight = adjust_range_weight(h, (ErHueRange)i);
            dh += shift->hue * weight;
            ds += shift->saturation / 100 * weight;
            dl += shift->lightness / 100 * weight;
        }
        ds = CLAMP(ds, -1, 1);
        dl = CLAMP(dl, -1, 1);
        h = fmod(h + dh + 720, 360);
        s = ds < 0 ? s * (1 + ds) : s + (1 - s) * ds;
        l = dl < 0 ? l * (1 + dl) : l + (1 - l) * dl;
        hsl_to_rgb(h, CLAMP(s, 0, 1), CLAMP(l, 0, 1), &r, &g, &b);
    }
    if (effect->levels.present && effect->levels.on) {
        const double low = effect->levels.black / 255;
        const double high = MAX(low + 1.0 / 255, effect->levels.white / 255);
        const double power = 1 / effect->levels.gamma;
        r = pow(CLAMP((r - low) / (high - low), 0, 1), power);
        g = pow(CLAMP((g - low) / (high - low), 0, 1), power);
        b = pow(CLAMP((b - low) / (high - low), 0, 1), power);
    }
    rgb[0] = r;
    rgb[1] = g;
    rgb[2] = b;
}

static int adjust_get_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                            int *width, int *height, int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    mlt_properties props = MLT_FILTER_PROPERTIES(filter);
    mlt_image_format working = mlt_properties_get_int(props, "editroom-hlg") ? mlt_image_rgba64 : mlt_image_rgba;
    *format = working;
    const int result = mlt_frame_get_image(frame, pixels, format, width, height, 1);
    if (!result && *pixels && *format == working && *width > 0 && *height > 0) {
        const ErGradeLut *lut = mlt_properties_get_data(props, "editroom-adjust", NULL);
        if (working == mlt_image_rgba64)
            er_grade_apply_rgba16(lut, (guint16 *)*pixels, (gsize)*width * *height);
        else
            er_grade_apply_rgba(lut, *pixels, (gsize)*width * *height);
    }
    (void)writable;
    return result;
}

static mlt_frame adjust_process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, adjust_get_image);
    return frame;
}

gboolean er_clip_attach_adjust(mlt_producer source, const ErClip *clip, gboolean hlg)
{
    gboolean hue_changes = FALSE;
    for (guint i = 0; clip->hue_saturation.present && clip->hue_saturation.on && i < ER_HUE_RANGE_COUNT; i++) {
        const ErHueShift *shift = &clip->hue_saturation.shifts[i];
        hue_changes |= shift->present && (shift->hue != 0 || shift->saturation != 0 || shift->lightness != 0);
    }
    const gboolean levels_change = clip->levels.present && clip->levels.on &&
        (clip->levels.black > 0 || clip->levels.white < 255 || fabs(clip->levels.gamma - 1) >= 0.005);
    if (!hue_changes && !levels_change)
        return TRUE;
    AdjustEffect effect = {clip->hue_saturation, clip->levels};
    effect.hue_saturation.present = hue_changes;
    effect.levels.present = levels_change;
    g_autoptr(ErGradeLut) lut = er_grade_lut_generate(32, adjust_rgb, &effect);
    if (!lut)
        return FALSE;
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    mlt_properties_set_int(MLT_FILTER_PROPERTIES(filter), "editroom-hlg", hlg);
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-adjust", g_steal_pointer(&lut), 0,
                            (mlt_destructor)er_grade_lut_free, NULL);
    filter->process = adjust_process;
    const gboolean attached = !mlt_producer_attach(source, filter);
    mlt_filter_close(filter);
    return attached;
}

ErTextShadow er_clip_effective_shadow(const ErClip *clip)
{
    if (clip->mask.present && clip->mask.on && clip->mask.shadow > 0) {
        double amount = clip->mask.shadow / 100;
        ErTextShadow shadow = er_clip_shadow_default();
        shadow.opacity = 0.8 * amount;
        shadow.blur = 12 + 48 * amount;
        shadow.distance = 4 + 14 * amount;
        return shadow;
    }
    ErTextShadow shadow = clip->drop_shadow;
    return shadow.present && shadow.on && shadow.opacity > 0 ? shadow : (ErTextShadow){0};
}

ErFittedPicture er_clip_fitted_picture(double aspect, double width, double height)
{
    double w = MIN(width, height * aspect), h = MIN(height, width / aspect);
    return (ErFittedPicture){(width - w) / 2, (height - h) / 2, w, h};
}

static void blur_line(const guint8 *input, guint8 *output, int length, int step,
                      int radius, gboolean clamp_edge)
{
    int count = 2 * radius + 1, sum = 0;
    if (clamp_edge)
        sum = radius * input[0] + MAX(0, radius - length + 1) * input[(length - 1) * step];
    for (int i = 0; i <= radius && i < length; i++)
        sum += input[i * step];
    for (int i = 0; i < length; i++) {
        output[i * step] = (sum + count / 2) / count;
        int drop = i - radius, add = i + radius + 1;
        if (drop >= 0 || clamp_edge)
            sum -= input[MAX(0, drop) * step];
        if (add < length || clamp_edge)
            sum += input[MIN(length - 1, add) * step];
    }
}

static void blur_radii(double sigma, int radius[3])
{
    int lower = (int)floor(sqrt(4 * sigma * sigma + 1));
    if (lower % 2 == 0)
        lower--;
    int exact = CLAMP((int)round((12 * sigma * sigma - 3 * lower * lower - 12 * lower - 9) /
                                  (-4 * lower - 4)), 0, 3);
    for (int i = 0; i < 3; i++)
        radius[i] = (lower - 1) / 2 + (i >= exact);
}

static gboolean blur_alpha(guint8 *alpha, int width, int height, double sigma_x, double sigma_y,
                            gboolean clamp_x, gboolean clamp_y)
{
    int horizontal[3], vertical[3];
    blur_radii(CLAMP(sigma_x, 0, width), horizontal);
    blur_radii(CLAMP(sigma_y, 0, height), vertical);
    if (!horizontal[2] && !vertical[2])
        return TRUE;
    g_autofree guint8 *work = g_try_malloc_n(width, height);
    if (!work)
        return FALSE;
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < height; y++)
            blur_line(alpha + y * width, work + y * width, width, 1, horizontal[pass], clamp_x);
        for (int x = 0; x < width; x++)
            blur_line(work + x, alpha + x, height, width, vertical[pass], clamp_y);
    }
    return TRUE;
}

static double rounded_rect_distance(double x, double y, double half_width, double half_height, double radius)
{
    double a = fabs(x) - (half_width - radius), b = fabs(y) - (half_height - radius);
    return hypot(MAX(a, 0), MAX(b, 0)) + MIN(MAX(a, b), 0) - radius;
}

typedef struct {
    ErClipMask mask;
    ErChromaKey key;
    int canvas_width, canvas_height;
    double fitted_aspect;
    GMutex mutex;
    GBytes *alpha;
    int width, height;
    double aspect;
    gboolean hlg;
} KeyMask;

static GBytes *draw_mask(const KeyMask *effect, int width, int height, double aspect)
{
    const ErClipMask *mask = &effect->mask;
    ErFittedPicture fit = er_clip_fitted_picture(aspect, effect->canvas_width, effect->canvas_height);
    double w = MAX(1, mask->width * effect->canvas_width), h = MAX(1, mask->height * effect->canvas_height);
    double cx = mask->x * effect->canvas_width, cy = mask->y * effect->canvas_height;
    double radius = MIN(w, h) * mask->corners / 200;
    double angle = remainder(mask->rotation, 360) * G_PI / 180, s = sin(angle), c = cos(angle);
    double dx = fit.width / width, dy = fit.height / height;
    double soft = mask->feather * effect->canvas_height / 1080;
    double inset = soft > 0.5 ? soft : 0;
    double antialias = MAX(dx, dy);
    gboolean clamp_x = fit.x < 1e-6, clamp_y = fit.y < 1e-6;
    guint8 *alpha = g_try_malloc_n(width, height);
    if (!alpha)
        return NULL;
    for (int y = 0; y < height; y++) {
        double py = (y + 0.5) * dy + fit.y;
        for (int x = 0; x < width; x++) {
            double px = (x + 0.5) * dx + fit.x;
            double rx = px - cx, ry = py - cy;
            double distance = rounded_rect_distance(c * rx + s * ry, c * ry - s * rx, w / 2, h / 2, radius);
            distance = mask->keep_outside ? distance : -distance;
            if (!clamp_x)
                distance = MIN(distance, MIN(px - fit.x, fit.x + fit.width - px));
            if (!clamp_y)
                distance = MIN(distance, MIN(py - fit.y, fit.y + fit.height - py));
            alpha[y * width + x] = (guint8)round(255 * CLAMP(0.5 + (distance - inset) / antialias, 0, 1));
        }
    }
    if (inset && !blur_alpha(alpha, width, height, soft / (2 * dx), soft / (2 * dy), clamp_x, clamp_y)) {
        g_free(alpha);
        return NULL;
    }
    return g_bytes_new_take(alpha, (gsize)width * height);
}

static GBytes *cached_mask(KeyMask *effect, int width, int height, double aspect)
{
    GBytes *result;
    g_mutex_lock(&effect->mutex);
    if (!effect->alpha || effect->width != width || effect->height != height ||
        fabs(effect->aspect - aspect) > 1e-6) {
        g_clear_pointer(&effect->alpha, g_bytes_unref);
        effect->alpha = draw_mask(effect, width, height, aspect);
        effect->width = width;
        effect->height = height;
        effect->aspect = aspect;
    }
    result = effect->alpha ? g_bytes_ref(effect->alpha) : NULL;
    g_mutex_unlock(&effect->mutex);
    return result;
}

static double smooth_step(double low, double high, double at)
{
    double t = CLAMP((at - low) / (high - low), 0, 1);
    return t * t * (3 - 2 * t);
}

static int key_mask_get_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                              int *width, int *height, int writable)
{
    (void)writable;
    mlt_filter filter = mlt_frame_pop_service(frame);
    KeyMask *effect = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-key-mask", NULL);
    double aspect = effect->fitted_aspect;
    mlt_properties metadata = MLT_FRAME_PROPERTIES(frame);
    int natural_w = mlt_properties_get_int(metadata, "meta.media.width");
    int natural_h = mlt_properties_get_int(metadata, "meta.media.height");
    double sar = mlt_frame_get_aspect_ratio(frame);
    if (natural_w > 0 && natural_h > 0 && sar > 0)
        aspect = natural_w * sar / natural_h;
    const mlt_image_format working = effect->hlg ? mlt_image_rgba64 : mlt_image_rgba;
    *format = working;
    int result = mlt_frame_get_image(frame, pixels, format, width, height, 1);
    if (result || !*pixels || *format != working || *width < 1 || *height < 1)
        return result ? result : 1;
    const gboolean masked = effect->mask.present && effect->mask.on;
    const gboolean keyed = effect->key.present && effect->key.on;
    g_autoptr(GBytes) mask = masked ? cached_mask(effect, *width, *height, aspect) : NULL;
    if (masked && !mask)
        return 1;
    const guint8 *coverage = mask ? g_bytes_get_data(mask, NULL) : NULL;
    guint8 *pixel = *pixels;
    const int channel = effect->key.blue ? 2 : 1, other = 3 - channel;
    double low = 0.32 * (1 - effect->key.threshold / 100) + 0.02;
    double high = low + 0.01 + effect->key.feather * 0.003;
    gsize length = (gsize)*width * *height;
    if (effect->hlg) {
        guint16 *deep = (guint16 *)*pixels;
        for (gsize i = 0; i < length; ++i, deep += 4) {
            double alpha = coverage ? coverage[i] / 255.0 : 1;
            if (keyed) {
                /* The Swift HDR key is evaluated in linear Rec.2020 before
                 * the picture is converted to HLG for grading. */
                double screen = er_hlg_decode16(deep[channel]);
                double amount = screen - er_hlg_decode16(MAX(deep[0], deep[other]));
                if (amount > 0) {
                    alpha *= 1 - smooth_step(low, high, amount);
                    deep[channel] = er_hlg_encode16(screen - amount * smooth_step(0, high, amount));
                }
            }
            deep[3] = (guint16)lround(deep[3] * alpha);
        }
        return 0;
    }
    for (gsize i = 0; i < length; i++, pixel += 4) {
        double alpha = coverage ? coverage[i] / 255.0 : 1;
        if (keyed) {
            double amount = (pixel[channel] - MAX(pixel[0], pixel[other])) / 255.0;
            if (amount > 0) {
                alpha *= 1 - smooth_step(low, high, amount);
                pixel[channel] = (guint8)round(pixel[channel] - 255 * amount * smooth_step(0, high, amount));
            }
        }
        pixel[3] = (guint8)round(pixel[3] * alpha);
    }
    mlt_frame_set_alpha(frame, NULL, 0, NULL);
    return 0;
}

static mlt_frame key_mask_process(mlt_filter filter, mlt_frame frame)
{
    const KeyMask *effect = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-key-mask", NULL);
    if (effect->hlg)
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), ER_HLG_ALPHA_PROPERTY, 1);
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, key_mask_get_image);
    return frame;
}

static void key_mask_free(void *data)
{
    KeyMask *effect = data;
    g_clear_pointer(&effect->alpha, g_bytes_unref);
    g_mutex_clear(&effect->mutex);
    g_free(effect);
}

gboolean er_clip_attach_key_mask(mlt_producer source, mlt_profile profile, const ErClip *clip, gboolean hlg)
{
    if (!(clip->mask.present && clip->mask.on) && !(clip->chroma_key.present && clip->chroma_key.on))
        return TRUE;
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    KeyMask *effect = g_new0(KeyMask, 1);
    effect->mask = clip->mask;
    effect->key = clip->chroma_key;
    effect->hlg = hlg;
    effect->canvas_width = profile->width;
    effect->canvas_height = profile->height;
    effect->fitted_aspect = (double)profile->width / profile->height;
    g_mutex_init(&effect->mutex);
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-key-mask", effect, 0, key_mask_free, NULL);
    filter->process = key_mask_process;
    gboolean attached = !mlt_producer_attach(source, filter);
    mlt_filter_close(filter);
    return attached;
}

static cairo_surface_t *premultiplied_image(const guint8 *pixels, int width, int height)
{
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS)
        return surface;
    guint8 *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    for (int y = 0; y < height; y++) {
        guint32 *row = (guint32 *)(data + (gsize)y * stride);
        for (int x = 0; x < width; x++, pixels += 4) {
            guint32 a = pixels[3];
            guint32 r = (pixels[0] * a + 127) / 255;
            guint32 g = (pixels[1] * a + 127) / 255;
            guint32 b = (pixels[2] * a + 127) / 255;
            row[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(surface);
    return surface;
}

guint8 *er_clip_render_shadow(const guint8 *pixels, int width, int height, double aspect,
                              int out_width, int out_height, ErTransformPose pose,
                              const ErTextShadow *shadow)
{
    double scale = out_height / 1080.0;
    double sigma = shadow->blur * scale / 2;
    double distance = shadow->distance * scale;
    /* Preserve the silhouette beyond the visible frame while its blur or
     * offset can still cast into the frame. */
    int padding = (int)ceil(3 * sigma + distance) + 2;
    int wide = out_width + 2 * padding, tall = out_height + 2 * padding;
    g_autoptr(cairo_surface_t) source = premultiplied_image(pixels, width, height);
    g_autoptr(cairo_surface_t) formatted = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, wide, tall);
    g_autoptr(cairo_t) canvas = cairo_create(formatted);
    ErFittedPicture fit = er_clip_fitted_picture(aspect, out_width, out_height);
    double x = (fit.x - out_width / 2.0) * pose.scale + (0.5 + CLAMP(pose.x, -8, 8)) * out_width;
    double y = (fit.y - out_height / 2.0) * pose.scale + (0.5 + CLAMP(pose.y, -8, 8)) * out_height;
    cairo_translate(canvas, padding + x, padding + y);
    cairo_scale(canvas, fit.width * pose.scale / width, fit.height * pose.scale / height);
    cairo_set_source_surface(canvas, source, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(canvas), CAIRO_FILTER_BILINEAR);
    cairo_paint(canvas);
    if (cairo_status(canvas) != CAIRO_STATUS_SUCCESS)
        return NULL;
    cairo_surface_flush(formatted);
    guint8 *data = cairo_image_surface_get_data(formatted);
    int stride = cairo_image_surface_get_stride(formatted);
    /* As in Swift, use a smaller silhouette for larger blurs. Keep the
     * finished image at output resolution throughout. */
    int downsample = sigma > 8 ? 4 : sigma > 3 ? 2 : 1;
    int mask_width = (wide + downsample - 1) / downsample;
    int mask_height = (tall + downsample - 1) / downsample;
    g_autofree guint8 *alpha = g_try_malloc_n(mask_width, mask_height);
    g_autofree guint8 *output = g_try_malloc_n((gsize)out_width * 4, out_height);
    if (!alpha || !output)
        return NULL;
    for (int row = 0; row < mask_height; row++) {
        for (int col = 0; col < mask_width; col++) {
            guint sum = 0;
            for (int y = row * downsample; y < (row + 1) * downsample && y < tall; y++) {
                const guint32 *line = (const guint32 *)(data + (gsize)y * stride);
                for (int x = col * downsample; x < (col + 1) * downsample && x < wide; x++)
                    sum += line[x] >> 24;
            }
            alpha[row * mask_width + col] = sum / (downsample * downsample);
        }
    }
    if (!blur_alpha(alpha, mask_width, mask_height, sigma / downsample, sigma / downsample, FALSE, FALSE))
        return NULL;

    ErColor color = shadow->color;
    const double amounts[] = {color.r, color.g, color.b};
    guint8 *pixel = output;
    for (int row = 0; row < out_height; row++) {
        int center = row + padding;
        double from = (center - distance + 0.5) / downsample - 0.5;
        int low = (int)floor(from);
        double fraction = from - low;
        const guint8 *blurred = alpha + (gsize)low * mask_width;
        const guint32 *picture = (const guint32 *)(data + (gsize)center * stride) + padding;
        for (int col = 0; col < out_width; col++, pixel += 4) {
            guint32 source_pixel = picture[col];
            if (source_pixel >> 24 == 255) {
                pixel[0] = (source_pixel >> 16) & 255;
                pixel[1] = (source_pixel >> 8) & 255;
                pixel[2] = source_pixel & 255;
                pixel[3] = 255;
                continue;
            }
            double self = (source_pixel >> 24) / 255.0;
            double x = (col + padding + 0.5) / downsample - 0.5;
            int left = (int)floor(x);
            double across = x - left;
            double top = (1 - across) * blurred[left] + across * blurred[left + 1];
            double bottom = (1 - across) * blurred[left + mask_width] + across * blurred[left + mask_width + 1];
            double shade = shadow->opacity * (1 - self) *
                ((1 - fraction) * top + fraction * bottom) / 255;
            double combined = self + shade;
            if (combined <= 0) {
                memset(pixel, 0, 4);
                continue;
            }
            for (int ch = 0; ch < 3; ch++) {
                double premultiplied = ((source_pixel >> ((2 - ch) * 8)) & 255) + 255 * shade * amounts[ch];
                pixel[ch] = (guint8)round(CLAMP(premultiplied / combined, 0, 255));
            }
            pixel[3] = (guint8)round(CLAMP(combined, 0, 1) * 255);
        }
    }
    return g_steal_pointer(&output);
}
