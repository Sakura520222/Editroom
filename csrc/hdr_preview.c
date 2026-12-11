#include "hdr_preview.h"

#include <framework/mlt_image.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_pool.h>
#include <math.h>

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
    gboolean hlg;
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

static void linear_to_hlg(double rgb[3])
{
    /* Invert the BT.2100 reference-display OOTF (1000 cd/m², gamma 1.2).
     * BT.2408 nominal reference white is 203 cd/m², or 75% HLG. */
    double luminance = 0.2627 * rgb[0] + 0.6780 * rgb[1] + 0.0593 * rgb[2];
    double scale = luminance > 0 ? pow(luminance, -1.0 / 6) : 0;
    for (unsigned c = 0; c < 3; ++c) {
        double scene = CLAMP(rgb[c] * scale, 0, 1);
        rgb[c] = scene <= 1.0 / 12 ? sqrt(3 * scene) :
            0.17883277 * log(12 * scene - 0.28466892) + 0.55991073;
    }
}

static void convert_signal(const TimelineConversion *conversion, const double source[3], double rgb[3])
{
    static const double to2020[3][3] = {
        {0.627404, 0.329283, 0.043313},
        {0.069097, 0.919540, 0.011362},
        {0.016391, 0.088013, 0.895595},
    };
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
    int size = *width * *height * (conversion->hlg ? 3 : 4);
    *pixels = mlt_pool_alloc(size);
    if (!*pixels) {
        g_atomic_int_set(conversion->failed, TRUE);
        return 1;
    }
    struct mlt_image_s source;
    mlt_image_set_values(&source, decoded, input, *width, *height);
    convert_image(conversion, &source, *pixels, *width, *height);
    *format = conversion->hlg ? mlt_image_yuv420p10 : mlt_image_rgba;
    mlt_frame_set_image(frame, *pixels, size, mlt_pool_release);
    mlt_properties_set_int(properties, "colorspace", conversion->hlg ? mlt_colorspace_bt2020_ncl : mlt_colorspace_bt709);
    mlt_properties_set_int(properties, "color_primaries", conversion->hlg ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709);
    mlt_properties_set_int(properties, "color_trc", conversion->hlg ? mlt_color_trc_arib_std_b67 : mlt_color_trc_bt709);
    mlt_properties_set_int(properties, "full_range", !conversion->hlg);
    mlt_properties_set_int(properties, "full_luma", !conversion->hlg);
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
                                  gboolean hlg, gint *failed)
{
    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return FALSE;
    TimelineConversion *conversion = g_new0(TimelineConversion, 1);
    *conversion = (TimelineConversion){.input = *input, .kr = 0.2126, .kb = 0.0722,
                                       .hlg = hlg, .failed = failed};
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
