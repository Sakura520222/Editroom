#include "hdr_preview.h"

#include <framework/mlt_image.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_pool.h>
#include <math.h>
#include <string.h>

enum { cube_size = 33 };
static guint8 tone_cube[cube_size][cube_size][cube_size][3];

static double hlg_decode(double value)
{
    double linear = value <= 0.5 ? value * value / 3 :
        (exp((value - 0.55991073) / 0.17883277) + 0.28466892) / 12;
    return linear / 0.2647;
}

static const double to709[3][3] = {
    {1.660491, -0.587641, -0.072850},
    {-0.124550, 1.132900, -0.008350},
    {-0.018151, -0.100579, 1.118730},
};

static void transform_rgb(const double matrix[3][3], const double input[3], double output[3])
{
    for (unsigned c = 0; c < 3; ++c)
        output[c] = MAX(0, matrix[c][0] * input[0] + matrix[c][1] * input[1] + matrix[c][2] * input[2]);
}

static double encode_709(double value)
{
    return value < 0.018 ? 4.5 * value : 1.099 * pow(value, 0.45) - 0.099;
}

static void tone_709(double linear[3])
{
    /* Match the Swift SourceColor SDR fallback. */
    double y = 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];
    if (y > 1e-6) {
        double target = 0.317 * pow(y, 0.88) + 0.0143 * MIN(1, y / 0.02);
        for (int i = 0; i < 3; i++)
            linear[i] = target + (linear[i] * target / y - target) * 0.88;
    }
    double peak = MAX(linear[0], MAX(linear[1], linear[2]));
    double rolloff = peak > 0.85 ? (0.85 + 0.15 * (1 - exp(-(peak - 0.85) / 0.15))) / peak : 1;
    for (int i = 0; i < 3; i++)
        linear[i] *= rolloff;
}

static void preview_tone(double r, double g, double b, guint8 *output)
{
    const double source[3] = {hlg_decode(r), hlg_decode(g), hlg_decode(b)};
    double linear[3];
    transform_rgb(to709, source, linear);
    tone_709(linear);
    for (int i = 0; i < 3; ++i)
        output[i] = (guint8)lround(CLAMP(encode_709(linear[i]), 0, 1) * 255);
}

static void prepare_cube(void)
{
    static gsize initialized;
    if (g_once_init_enter(&initialized)) {
        double max = cube_size - 1;
        for (int r = 0; r < cube_size; r++)
            for (int g = 0; g < cube_size; g++)
                for (int b = 0; b < cube_size; b++)
                    preview_tone(r / max, g / max, b / max, tone_cube[r][g][b]);
        g_once_init_leave(&initialized, 1);
    }
}

static double interpolate(double first, double last, double amount)
{
    return first + (last - first) * amount;
}

static void tone_sample(int y, int cb, int cr, guint8 *destination)
{
    /* Non-constant-luminance BT.2020 with limited-range ten-bit Y'CbCr. */
    double luma = (y - 64) / 876.0;
    double u = (cb - 512) / 896.0, v = (cr - 512) / 896.0;
    double r = luma + 1.4746 * v, b = luma + 1.8814 * u;
    double g = (luma - 0.2627 * r - 0.0593 * b) / 0.6780;
    double position[] = {CLAMP(r, 0, 1) * (cube_size - 1), CLAMP(g, 0, 1) * (cube_size - 1),
                         CLAMP(b, 0, 1) * (cube_size - 1)};
    int ri = MIN((int)position[0], cube_size - 2);
    int gi = MIN((int)position[1], cube_size - 2);
    int bi = MIN((int)position[2], cube_size - 2);
    double dr = position[0] - ri, dg = position[1] - gi, db = position[2] - bi;
    for (int channel = 0; channel < 3; channel++) {
        double a = interpolate(tone_cube[ri][gi][bi][channel], tone_cube[ri][gi][bi + 1][channel], db);
        double b = interpolate(tone_cube[ri][gi + 1][bi][channel], tone_cube[ri][gi + 1][bi + 1][channel], db);
        double c = interpolate(tone_cube[ri + 1][gi][bi][channel], tone_cube[ri + 1][gi][bi + 1][channel], db);
        double d = interpolate(tone_cube[ri + 1][gi + 1][bi][channel], tone_cube[ri + 1][gi + 1][bi + 1][channel], db);
        destination[channel] = (guint8)round(interpolate(interpolate(a, b, dg), interpolate(c, d, dg), dr));
    }
    destination[3] = 255;
}

GBytes *er_hdr_preview_frame(mlt_frame frame, int *width, int *height)
{
    int out_w = *width, out_h = *height, in_w = *width, in_h = *height;
    uint8_t *pixels = NULL;
    mlt_image_format format = mlt_image_yuv420p10;
    if (mlt_frame_get_image(frame, &pixels, &format, &in_w, &in_h, 0) || !pixels ||
        format != mlt_image_yuv420p10 || in_w < 2 || in_h < 2 ||
        out_w < 2 || out_h < 2 || in_w > 8192 || in_h > 8192)
        return NULL;
    struct mlt_image_s image;
    mlt_image_set_values(&image, pixels, format, in_w, in_h);
    guint8 *output = g_try_malloc_n((gsize)out_w * 4, out_h);
    if (!output)
        return NULL;
    prepare_cube();
    guint8 *destination = output;
    for (int y = 0; y < out_h; y++) {
        int row = y * in_h / out_h;
        const guint16 *luma = (const guint16 *)(image.planes[0] + (gsize)row * image.strides[0]);
        const guint16 *cb = (const guint16 *)(image.planes[1] + (gsize)(row / 2) * image.strides[1]);
        const guint16 *cr = (const guint16 *)(image.planes[2] + (gsize)(row / 2) * image.strides[2]);
        for (int x = 0; x < out_w; x++, destination += 4) {
            int column = x * in_w / out_w;
            tone_sample(GUINT16_FROM_LE(luma[column]), GUINT16_FROM_LE(cb[column / 2]),
                        GUINT16_FROM_LE(cr[column / 2]), destination);
        }
    }
    return g_bytes_new_take(output, (gsize)out_w * out_h * 4);
}

typedef struct {
    ErTimelineColor input;
    double kr, kb;
    gboolean hlg, working;
    gint *failed;
} TimelineConversion;

static double decode_pq(double encoded)
{
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 32;
    const double c1 = 3424.0 / 4096, c2 = 2413.0 / 128, c3 = 2392.0 / 128;
    double p = pow(encoded, 1 / m2);
    return 10000 * pow(MAX(0, p - c1) / (c2 - c3 * p), 1 / m1);
}

static double decode_sdr(enum AVColorTransferCharacteristic transfer, double signal)
{
    if (transfer == AVCOL_TRC_IEC61966_2_1)
        return signal <= 0.04045 ? signal / 12.92 : pow((signal + 0.055) / 1.055, 2.4);
    if (transfer == AVCOL_TRC_GAMMA22 || transfer == AVCOL_TRC_GAMMA28)
        return pow(signal, transfer == AVCOL_TRC_GAMMA22 ? 2.2 : 2.8);
    return signal <= 0.081 ? signal / 4.5 : pow((signal + 0.099) / 1.099, 1 / 0.45);
}

static double hlg_oetf(double scene)
{
    scene = CLAMP(scene, 0, 1);
    return scene <= 1.0 / 12 ? sqrt(3 * scene) :
           0.17883277 * log(12 * scene - 0.28466892) + 0.55991073;
}

double er_hlg_decode16(guint16 code)
{
    return hlg_decode(code / 65535.0);
}

guint16 er_hlg_encode16(double light)
{
    return (guint16)lround(65535 * hlg_oetf(light * 0.2647));
}

static void linear_to_hlg(double rgb[3])
{
    /* Invert the BT.2100 reference-display OOTF (1000 cd/m², gamma 1.2).
     * BT.2408 nominal reference white is 203 cd/m², or 75% HLG. */
    double luminance = 0.2627 * rgb[0] + 0.6780 * rgb[1] + 0.0593 * rgb[2];
    double scale = luminance > 0 ? pow(luminance, -1.0 / 6) : 0;
    for (unsigned c = 0; c < 3; ++c)
        rgb[c] = hlg_oetf(rgb[c] * scale);
}

static const double to2020[3][3] = {
    {0.627404, 0.329283, 0.043313},
    {0.069097, 0.919540, 0.011362},
    {0.016391, 0.088013, 0.895595},
};

static void convert_signal(const TimelineConversion *conversion, const double source[3], double rgb[3])
{
    const ErTimelineColor *input = &conversion->input;
    if (conversion->hlg && input->transfer == AVCOL_TRC_ARIB_STD_B67) {
        for (unsigned c = 0; c < 3; ++c)
            rgb[c] = source[c];
        return;
    }
    const gboolean hdr = input->transfer == AVCOL_TRC_ARIB_STD_B67 || input->transfer == AVCOL_TRC_SMPTE2084;
    double linear[3];
    if (input->log != ER_LOG_NONE) {
        er_apple_log_rgb709(input->log, source, linear);
    } else {
        for (unsigned c = 0; c < 3; ++c) {
            if (input->transfer == AVCOL_TRC_ARIB_STD_B67)
                linear[c] = hlg_decode(source[c]);
            else if (input->transfer == AVCOL_TRC_SMPTE2084)
                linear[c] = decode_pq(source[c]) / 203;
            else
                linear[c] = decode_sdr(input->transfer, source[c]);
        }
    }
    const gboolean rec2020 = input->log == ER_LOG_NONE && input->primaries == AVCOL_PRI_BT2020;
    if (conversion->hlg) {
        if (rec2020)
            for (unsigned c = 0; c < 3; ++c)
                rgb[c] = linear[c];
        else
            transform_rgb(to2020, linear, rgb);
        for (unsigned c = 0; c < 3; ++c)
            rgb[c] *= 203.0 / 1000;
        if (input->transfer == AVCOL_TRC_SMPTE2084) {
            double peak = MAX(rgb[0], MAX(rgb[1], rgb[2]));
            if (peak > 0.75) {
                double scale = (0.75 + 0.25 * (1 - exp(-(peak - 0.75) / 0.25))) / peak;
                for (unsigned c = 0; c < 3; ++c)
                    rgb[c] *= scale;
            }
        }
        linear_to_hlg(rgb);
    } else {
        if (rec2020)
            transform_rgb(to709, linear, rgb);
        else
            for (unsigned c = 0; c < 3; ++c)
                rgb[c] = linear[c];
        if (hdr)
            tone_709(rgb);
        for (unsigned c = 0; c < 3; ++c)
            rgb[c] = encode_709(CLAMP(rgb[c], 0, 1));
    }
}

static void read_signal(const TimelineConversion *conversion, const struct mlt_image_s *image,
                         int x, int y, double source[3])
{
    const guint16 *luma = (const guint16 *)(image->planes[0] + (gsize)y * image->strides[0]);
    const guint16 *cb = (const guint16 *)(image->planes[1] + (gsize)y * image->strides[1]);
    const guint16 *cr = (const guint16 *)(image->planes[2] + (gsize)y * image->strides[2]);
    double yy = (GUINT16_FROM_LE(luma[x]) - (conversion->input.full ? 0 : 64)) /
                (conversion->input.full ? 1023.0 : 876.0);
    double u = (GUINT16_FROM_LE(cb[x]) - 512) / (conversion->input.full ? 1023.0 : 896.0);
    double v = (GUINT16_FROM_LE(cr[x]) - 512) / (conversion->input.full ? 1023.0 : 896.0);
    double r = yy + (2 - 2 * conversion->kr) * v;
    double b = yy + (2 - 2 * conversion->kb) * u;
    double g = (yy - conversion->kr * r - conversion->kb * b) / (1 - conversion->kr - conversion->kb);
    source[0] = CLAMP(r, 0, 1);
    source[1] = CLAMP(g, 0, 1);
    source[2] = CLAMP(b, 0, 1);
}

static void convert_image(const TimelineConversion *conversion, const struct mlt_image_s *source,
                          uint8_t *pixels, int width, int height)
{
    if (conversion->working) {
        guint16 *output = (guint16 *)pixels;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x, output += 4) {
                double input[3], rgb[3];
                read_signal(conversion, source, x, y, input);
                convert_signal(conversion, input, rgb);
                for (unsigned c = 0; c < 3; ++c)
                    output[c] = (guint16)lround(65535 * CLAMP(rgb[c], 0, 1));
                output[3] = G_MAXUINT16;
            }
        return;
    }
    if (!conversion->hlg) {
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x, pixels += 4) {
                double input[3], rgb[3];
                read_signal(conversion, source, x, y, input);
                convert_signal(conversion, input, rgb);
                for (unsigned c = 0; c < 3; ++c)
                    pixels[c] = (guint8)lround(255 * rgb[c]);
                pixels[3] = 255;
            }
        return;
    }
    struct mlt_image_s output;
    mlt_image_set_values(&output, pixels, mlt_image_yuv420p10, width, height);
    for (int y = 0; y < height; y += 2) {
        guint16 *cb = (guint16 *)(output.planes[1] + (gsize)(y / 2) * output.strides[1]);
        guint16 *cr = (guint16 *)(output.planes[2] + (gsize)(y / 2) * output.strides[2]);
        for (int x = 0; x < width; x += 2) {
            double u = 0, v = 0;
            for (int row = 0; row < 2; ++row) {
                guint16 *luma = (guint16 *)(output.planes[0] + (gsize)(y + row) * output.strides[0]);
                for (int col = 0; col < 2; ++col) {
                    double input[3], rgb[3];
                    read_signal(conversion, source, x + col, y + row, input);
                    convert_signal(conversion, input, rgb);
                    double yy = 0.2627 * rgb[0] + 0.6780 * rgb[1] + 0.0593 * rgb[2];
                    luma[x + col] = GUINT16_TO_LE((guint16)lround(64 + 876 * yy));
                    u += (rgb[2] - yy) / 1.8814;
                    v += (rgb[0] - yy) / 1.4746;
                }
            }
            cb[x / 2] = GUINT16_TO_LE((guint16)lround(512 + 224 * u));
            cr[x / 2] = GUINT16_TO_LE((guint16)lround(512 + 224 * v));
        }
    }
}

static void tag_hlg(mlt_properties properties, gboolean rgb)
{
    mlt_properties_set_int(properties, "colorspace", mlt_colorspace_bt2020_ncl);
    mlt_properties_set_int(properties, "color_primaries", AVCOL_PRI_BT2020);
    mlt_properties_set_int(properties, "color_trc", mlt_color_trc_arib_std_b67);
    mlt_properties_set_int(properties, "full_range", rgb);
    mlt_properties_set_int(properties, "full_luma", rgb);
}

static int color_get_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                           int *width, int *height, int writable)
{
    (void)writable;
    const TimelineConversion *conversion = mlt_frame_pop_service(frame);
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    const char *range = mlt_properties_get(properties, "consumer.color_range");
    g_autofree char *restore_range = g_strdup(range);
    mlt_properties_set(properties, "consumer.color_range", conversion->input.full ? "full" : "tv");
    uint8_t *decoded = NULL;
    mlt_image_format input = mlt_image_yuv444p10;
    int status = mlt_frame_get_image(frame, &decoded, &input, width, height, 0);
    mlt_properties_set(properties, "consumer.color_range", restore_range);
    if (status || !decoded || input != mlt_image_yuv444p10 || mlt_frame_is_test_card(frame) ||
        *width < 2 || *width > 8192 || *height < 2 || *height > 8192 ||
        (conversion->hlg && ((*width | *height) & 1))) {
        g_atomic_int_set(conversion->failed, TRUE);
        return 1;
    }
    int size = *width * *height * (conversion->working ? 8 : conversion->hlg ? 3 : 4);
    *pixels = mlt_pool_alloc(size);
    if (!*pixels) {
        g_atomic_int_set(conversion->failed, TRUE);
        return 1;
    }
    struct mlt_image_s source;
    mlt_image_set_values(&source, decoded, input, *width, *height);
    convert_image(conversion, &source, *pixels, *width, *height);
    *format = conversion->working ? mlt_image_rgba64 :
              conversion->hlg ? mlt_image_yuv420p10 : mlt_image_rgba;
    mlt_frame_set_image(frame, *pixels, size, mlt_pool_release);
    if (conversion->hlg) {
        tag_hlg(properties, conversion->working);
    } else {
        mlt_properties_set_int(properties, "colorspace", mlt_colorspace_bt709);
        mlt_properties_set_int(properties, "color_primaries", AVCOL_PRI_BT709);
        mlt_properties_set_int(properties, "color_trc", mlt_color_trc_bt709);
        mlt_properties_set_int(properties, "full_range", 1);
        mlt_properties_set_int(properties, "full_luma", 1);
    }
    return 0;
}

static mlt_frame color_process(mlt_filter filter, mlt_frame frame)
{
    void *conversion = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-color", NULL);
    mlt_frame_push_service(frame, conversion);
    mlt_frame_push_get_image(frame, color_get_image);
    return frame;
}

gboolean er_timeline_color_attach(mlt_producer producer, const ErTimelineColor *input,
                                  gboolean hlg, gboolean working, gint *failed)
{
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    TimelineConversion *conversion = g_new0(TimelineConversion, 1);
    *conversion = (TimelineConversion){.input = *input, .kr = 0.2126, .kb = 0.0722,
                                       .hlg = hlg, .working = working, .failed = failed};
    if (input->matrix == AVCOL_SPC_BT2020_NCL) {
        conversion->kr = 0.2627;
        conversion->kb = 0.0593;
    } else if (input->matrix == AVCOL_SPC_SMPTE170M || input->matrix == AVCOL_SPC_BT470BG) {
        conversion->kr = 0.299;
        conversion->kb = 0.114;
    }
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-color", conversion, 0, g_free, NULL);
    filter->process = color_process;
    mlt_service service = MLT_PRODUCER_SERVICE(producer);
    int count = mlt_service_filter_count(service);
    int status = mlt_service_attach(service, filter);
    if (!status && count > 0)
        status = mlt_service_move_filter(service, count, 0);
    mlt_filter_close(filter);
    return !status;
}

static void graphic_signal(const double srgb[3], double rgb[3])
{
    double linear[3];
    for (unsigned c = 0; c < 3; ++c)
        linear[c] = decode_sdr(AVCOL_TRC_IEC61966_2_1, CLAMP(srgb[c], 0, 1)) * (203.0 / 1000);
    transform_rgb(to2020, linear, rgb);
    linear_to_hlg(rgb);
}

typedef struct {
    gboolean graphic;
    int width, height;
    gint *failed;
} HlgLayer;

static int layer_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                       int *width, int *height, int writable)
{
    (void)writable;
    const HlgLayer *layer = mlt_frame_pop_service(frame);
    mlt_image_format input = layer->graphic ? mlt_image_rgba : mlt_image_yuv420p10;
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    g_autofree char *range = g_strdup(mlt_properties_get(props, "consumer.color_range"));
    mlt_properties_set(props, "consumer.color_range", layer->graphic ? "full" : "tv");
    uint8_t *source = NULL;
    int error = mlt_frame_get_image(frame, &source, &input, width, height, 0);
    mlt_properties_set(props, "consumer.color_range", range);
    if (error || !source ||
        input != (layer->graphic ? mlt_image_rgba : mlt_image_yuv420p10) ||
        (!layer->graphic && mlt_frame_is_test_card(frame)) ||
        *width < 2 || *height < 2 || *width > 8192 || *height > 8192)
        goto failure;
    int size = *width * *height * 8;
    guint16 *out = mlt_pool_alloc(size);
    if (!out)
        goto failure;
    if (layer->graphic) {
        guint32 last = G_MAXUINT32;
        guint16 signal[3] = {0};
        for (gsize i = 0; i < (gsize)*width * *height; ++i) {
            const uint8_t *pixel = source + 4 * i;
            guint32 color = (guint32)pixel[0] << 16 | (guint32)pixel[1] << 8 | pixel[2];
            if (color != last) {
                double srgb[] = {pixel[0] / 255.0, pixel[1] / 255.0, pixel[2] / 255.0}, hlg[3];
                graphic_signal(srgb, hlg);
                for (int c = 0; c < 3; ++c)
                    signal[c] = (guint16)lround(65535 * hlg[c]);
                last = color;
            }
            memcpy(out + 4 * i, signal, sizeof signal);
            out[4 * i + 3] = pixel[3] * 257;
        }
    } else {
        struct mlt_image_s yuv;
        mlt_image_set_values(&yuv, source, mlt_image_yuv420p10, *width, *height);
        for (int y = 0; y < *height; ++y) {
            const guint16 *yy = (const guint16 *)(yuv.planes[0] + (gsize)y * yuv.strides[0]);
            const guint16 *cb = (const guint16 *)(yuv.planes[1] + (gsize)(y / 2) * yuv.strides[1]);
            const guint16 *cr = (const guint16 *)(yuv.planes[2] + (gsize)(y / 2) * yuv.strides[2]);
            guint16 *row = out + (gsize)y * *width * 4;
            for (int x = 0; x < *width; ++x, row += 4) {
                double luma = (GUINT16_FROM_LE(yy[x]) - 64) / 876.0;
                double r = luma + 1.4746 * (GUINT16_FROM_LE(cr[x / 2]) - 512) / 896.0;
                double b = luma + 1.8814 * (GUINT16_FROM_LE(cb[x / 2]) - 512) / 896.0;
                double g = (luma - 0.2627 * r - 0.0593 * b) / 0.6780;
                row[0] = (guint16)lround(65535 * CLAMP(r, 0, 1));
                row[1] = (guint16)lround(65535 * CLAMP(g, 0, 1));
                row[2] = (guint16)lround(65535 * CLAMP(b, 0, 1));
                row[3] = G_MAXUINT16;
            }
        }
    }
    *format = mlt_image_rgba64;
    *pixels = (uint8_t *)out;
    tag_hlg(props, TRUE);
    mlt_frame_set_image(frame, *pixels, size, mlt_pool_release);
    return 0;

failure:
    g_atomic_int_set(layer->failed, TRUE);
    return 1;
}

static mlt_frame layer_process(mlt_filter filter, mlt_frame frame)
{
    const HlgLayer *layer = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-hlg-layer", NULL);
    if (layer->graphic)
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), ER_HLG_ALPHA_PROPERTY, 1);
    mlt_frame_push_service(frame, (void *)layer);
    mlt_frame_push_get_image(frame, layer_image);
    return frame;
}

static gboolean attach_hlg_filter(mlt_service service, HlgLayer plan, mlt_frame (*process)(mlt_filter, mlt_frame))
{
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    filter->process = process;
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter), "editroom-hlg-layer", g_memdup2(&plan, sizeof plan),
                            0, g_free, NULL);
    int status = mlt_service_attach(service, filter);
    mlt_filter_close(filter);
    return !status;
}

gboolean er_hlg_layer_attach(mlt_producer producer, gboolean sdr_graphic, gint *failed)
{
    return attach_hlg_filter(MLT_PRODUCER_SERVICE(producer),
                             (HlgLayer){.graphic = sdr_graphic, .failed = failed}, layer_process);
}

static void blend_pixel(guint16 *base, const double hlg[3], double alpha)
{
    double below = (base[3] / 65535.0) * (1 - alpha);
    double total = below + alpha;
    if (total <= 0)
        return;
    for (int c = 0; c < 3; ++c) {
        double light = (hlg_decode(hlg[c]) * alpha + er_hlg_decode16(base[c]) * below) / total;
        base[c] = er_hlg_encode16(light);
    }
    base[3] = (guint16)lround(65535 * total);
}

void er_hlg_blend_srgb(guint16 *base, const double rgb[3], double alpha)
{
    double hlg[3];
    graphic_signal(rgb, hlg);
    blend_pixel(base, hlg, alpha);
}

static int composite_image(mlt_frame above, uint8_t **pixels, mlt_image_format *format,
                           int *width, int *height, int writable)
{
    (void)writable;
    mlt_frame below = mlt_frame_pop_frame(above);
    gint *failed = mlt_frame_pop_service(above);
    int w = *width, h = *height;
    uint8_t *background = NULL;
    mlt_image_format lower_format = mlt_image_rgba64;
    *format = mlt_image_rgba64;
    if (mlt_frame_get_image(above, pixels, format, width, height, 1) ||
        mlt_frame_get_image(below, &background, &lower_format, &w, &h, 0) ||
        *format != mlt_image_rgba64 || lower_format != mlt_image_rgba64 ||
        !*pixels || !background || w != *width || h != *height) {
        g_atomic_int_set(failed, TRUE);
        return 1;
    }
    guint16 *fg = (guint16 *)*pixels;
    const guint16 *bg = (const guint16 *)background;
    for (gsize i = 0; i < (gsize)w * h; ++i, fg += 4, bg += 4) {
        if (fg[3] == G_MAXUINT16)
            continue;
        double rgb[] = {fg[0] / 65535.0, fg[1] / 65535.0, fg[2] / 65535.0};
        double alpha = fg[3] / 65535.0;
        memcpy(fg, bg, 8);
        if (alpha > 0)
            blend_pixel(fg, rgb, alpha);
    }
    return 0;
}

mlt_frame er_hlg_composite(mlt_transition transition, mlt_frame below, mlt_frame above)
{
    if (mlt_properties_get_int(MLT_FRAME_PROPERTIES(above), ER_HLG_ALPHA_PROPERTY)) {
        mlt_frame_push_service(above, mlt_properties_get_data(MLT_TRANSITION_PROPERTIES(transition),
                                                             "editroom-hlg-failed", NULL));
        mlt_frame_push_frame(above, below);
        mlt_frame_push_get_image(above, composite_image);
    }
    return above;
}

static int output_image(mlt_frame frame, uint8_t **pixels, mlt_image_format *format,
                        int *width, int *height, int writable)
{
    (void)writable;
    const HlgLayer *out = mlt_frame_pop_service(frame);
    *width = out->width;
    *height = out->height;
    uint8_t *rgb8 = NULL;
    mlt_image_format input = mlt_image_rgba64;
    if (mlt_frame_get_image(frame, &rgb8, &input, width, height, 0) || !rgb8 ||
        input != mlt_image_rgba64 || *width != out->width || *height != out->height)
        goto failure;
    int size = *width * *height * 3;
    *pixels = mlt_pool_alloc(size);
    if (!*pixels)
        goto failure;
    struct mlt_image_s yuv;
    mlt_image_set_values(&yuv, *pixels, mlt_image_yuv420p10, *width, *height);
    for (int y = 0; y < *height; y += 2) {
        guint16 *cb = (guint16 *)(yuv.planes[1] + (gsize)(y / 2) * yuv.strides[1]);
        guint16 *cr = (guint16 *)(yuv.planes[2] + (gsize)(y / 2) * yuv.strides[2]);
        for (int x = 0; x < *width; x += 2) {
            double u = 0, v = 0;
            for (int dy = 0; dy < 2; ++dy) {
                const guint16 *rgb = (const guint16 *)rgb8 + ((gsize)(y + dy) * *width + x) * 4;
                guint16 *luma = (guint16 *)(yuv.planes[0] + (gsize)(y + dy) * yuv.strides[0]);
                for (int dx = 0; dx < 2; ++dx, rgb += 4) {
                    double yy = (0.2627 * rgb[0] + 0.6780 * rgb[1] + 0.0593 * rgb[2]) / 65535.0;
                    luma[x + dx] = GUINT16_TO_LE((guint16)lround(64 + 876 * yy));
                    u += (rgb[2] / 65535.0 - yy) / 1.8814;
                    v += (rgb[0] / 65535.0 - yy) / 1.4746;
                }
            }
            cb[x / 2] = GUINT16_TO_LE((guint16)lround(512 + 224 * u));
            cr[x / 2] = GUINT16_TO_LE((guint16)lround(512 + 224 * v));
        }
    }
    *format = mlt_image_yuv420p10;
    tag_hlg(MLT_FRAME_PROPERTIES(frame), FALSE);
    mlt_frame_set_image(frame, *pixels, size, mlt_pool_release);
    return 0;

failure:
    g_atomic_int_set(out->failed, TRUE);
    return 1;
}

static mlt_frame output_process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter), "editroom-hlg-layer", NULL));
    mlt_frame_push_get_image(frame, output_image);
    return frame;
}

gboolean er_hlg_output_attach(mlt_service service, int width, int height, gint *failed, GError **error)
{
    if (attach_hlg_filter(service, (HlgLayer){.width = width, .height = height, .failed = failed}, output_process))
        return TRUE;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "无法建立 10 位 HDR 输出滤镜。");
    return FALSE;
}
