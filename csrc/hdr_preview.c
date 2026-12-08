#include "hdr_preview.h"

#include <framework/mlt_image.h>
#include <math.h>

enum { cube_size = 33 };
static guint8 tone_cube[cube_size][cube_size][cube_size][3];

static double hlg_decode(double value)
{
    double linear = value <= 0.5 ? value * value / 3 :
        (exp((value - 0.55991073) / 0.17883277) + 0.28466892) / 12;
    return linear / 0.2647;
}

static void preview_tone(double r, double g, double b, guint8 *output)
{
    /* The Swift SourceColor fallback maps diffuse white and rolls off highlights.
     * Qt's eight-bit viewer cannot present a Main10 HLG surface directly. */
    r = hlg_decode(r);
    g = hlg_decode(g);
    b = hlg_decode(b);
    double linear[3] = {
        MAX(0, 1.660491 * r - 0.587641 * g - 0.072850 * b),
        MAX(0, -0.124550 * r + 1.132900 * g - 0.008350 * b),
        MAX(0, -0.018151 * r - 0.100579 * g + 1.118730 * b),
    };
    double y = 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];
    if (y > 1e-6) {
        double target = 0.317 * pow(y, 0.88) + 0.0143 * MIN(1, y / 0.02);
        for (int i = 0; i < 3; i++)
            linear[i] = target + (linear[i] * target / y - target) * 0.88;
    }
    double peak = MAX(linear[0], MAX(linear[1], linear[2]));
    double rolloff = peak > 0.85 ? (0.85 + 0.15 * (1 - exp(-(peak - 0.85) / 0.15))) / peak : 1;
    for (int i = 0; i < 3; i++) {
        double value = linear[i] * rolloff;
        double gamma = value < 0.018 ? 4.5 * value : 1.099 * pow(value, 0.45) - 0.099;
        output[i] = (guint8)round(CLAMP(gamma, 0, 1) * 255);
    }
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
