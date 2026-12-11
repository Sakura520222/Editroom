#include "clip_grade.h"

#include <float.h>
#include <gio/gio.h>
#include <math.h>
#include <string.h>

typedef struct { double channels[3]; } Rgb;
typedef Rgb (*CustomLook)(Rgb);
typedef struct {
    double exposure, contrast, saturation, temperature, tint, fade;
    Rgb shadows, midtones, highlights, lift;
    CustomLook custom;
} GradeRecipe;

struct ErGradeLut {
    guint size;
    float *values;
    guint axis[256];
    float weight[256];
};

static double unit(double value) { return CLAMP(value, 0.0, 1.0); }

static double luma(Rgb rgb)
{
    return 0.2126 * rgb.channels[0] + 0.7152 * rgb.channels[1] + 0.0722 * rgb.channels[2];
}

static Rgb saturate(Rgb rgb, double amount, gboolean clip_result)
{
    const double y = luma(rgb);
    for (guint c = 0; c < 3; c++) {
        double value = y + (rgb.channels[c] - y) * amount;
        rgb.channels[c] = clip_result ? unit(value) : value;
    }
    return rgb;
}

static Rgb add_tint(Rgb rgb, Rgb tint, double weight)
{
    for (guint c = 0; c < 3; c++)
        rgb.channels[c] = unit(rgb.channels[c] + tint.channels[c] * weight);
    return rgb;
}

static Rgb split_tone(Rgb rgb, Rgb shadows, Rgb highlights)
{
    const double y = unit(luma(rgb));
    return add_tint(add_tint(rgb, shadows, (1 - y) * (1 - y)), highlights, y * y);
}

static Rgb curve_contrast(Rgb rgb, double strength)
{
    for (guint c = 0; c < 3; c++) {
        const double x = unit(rgb.channels[c]);
        const double s = x * x * (3 - 2 * x);
        rgb.channels[c] = unit(x + strength * (s - x) * 2);
    }
    return rgb;
}

static Rgb curve_fade(Rgb rgb, double amount)
{
    for (guint c = 0; c < 3; c++)
        rgb.channels[c] = amount + (1 - amount) * rgb.channels[c];
    return rgb;
}

static Rgb hue_band(Rgb rgb, double center, double width, double shift, double saturation, double brightness)
{
    const double r = rgb.channels[0], g = rgb.channels[1], b = rgb.channels[2];
    const double high = MAX(r, MAX(g, b)), low = MIN(r, MIN(g, b)), delta = high - low;
    double h = 0, s = high > 0 ? delta / high : 0, v = high;
    if (delta > 1e-6) {
        if (high == r)
            h = 60 * fmod((g - b) / delta, 6);
        else if (high == g)
            h = 60 * ((b - r) / delta + 2);
        else
            h = 60 * ((r - g) / delta + 4);
    }
    if (h < 0)
        h += 360;
    double distance = fabs(h - center);
    if (distance > 180)
        distance = 360 - distance;
    if (distance >= width)
        return rgb;
    const double weight = (0.5 + 0.5 * cos(distance / width * G_PI)) * MIN(1, s * 2.5);
    h = fmod(h + shift * weight + 360, 360);
    s = unit(s * (1 + (saturation - 1) * weight));
    v = unit(v * (1 + (brightness - 1) * weight));
    const double c = v * s, x = c * (1 - fabs(fmod(h / 60, 2) - 1)), m = v - c;
    switch ((int)(h / 60)) {
    case 0: return (Rgb){{ c + m, x + m, m }};
    case 1: return (Rgb){{ x + m, c + m, m }};
    case 2: return (Rgb){{ m, c + m, x + m }};
    case 3: return (Rgb){{ m, x + m, c + m }};
    case 4: return (Rgb){{ x + m, m, c + m }};
    default: return (Rgb){{ c + m, m, x + m }};
    }
}

static Rgb film_print(Rgb rgb)
{
    for (guint c = 0; c < 3; c++)
        rgb.channels[c] = unit(rgb.channels[c]);
    rgb = add_tint(rgb, (Rgb){{0.1260, 0.0872, 0.1130}}, 1);
    for (guint c = 0; c < 3; c++)
        rgb.channels[c] = pow(unit(rgb.channels[c]), 0.9273);
    rgb = hue_band(rgb, 28, 22, 4.3723, 1.1754, 1);
    rgb = hue_band(rgb, 110, 60, -6.7912, 0.8993, 1);
    rgb = hue_band(rgb, 210, 45, -3.0058, 1.0943, 1);
    rgb = split_tone(rgb, (Rgb){{-0.2338, -0.1982, -0.2908}}, (Rgb){{-0.1016, -0.0275, -0.0710}});
    rgb = curve_contrast(rgb, 0.1846);
    rgb = saturate(rgb, 0.8248, TRUE);
    rgb = hue_band(rgb, 356, 20, 0, 1.0324, 1.0304);
    return curve_fade(rgb, 0.035);
}

static Rgb golden_hour(Rgb rgb)
{
    rgb = split_tone(rgb, (Rgb){{-0.012, 0, 0.03}}, (Rgb){{0.085, 0.04, -0.06}});
    return saturate(curve_contrast(rgb, 0.08), 1.08, TRUE);
}

static Rgb bleach_bypass(Rgb rgb)
{
    for (guint c = 0; c < 3; c++)
        rgb.channels[c] = unit(rgb.channels[c]);
    rgb = curve_contrast(saturate(rgb, 0.42, TRUE), 0.42);
    return add_tint(rgb, (Rgb){{-0.01, 0, 0.008}}, 1);
}

static Rgb pastel(Rgb rgb)
{
    for (guint c = 0; c < 3; c++)
        rgb.channels[c] = pow(unit(rgb.channels[c]), 0.8);
    rgb = curve_fade(curve_contrast(rgb, -0.36), 0.14);
    rgb = split_tone(rgb, (Rgb){{0.03, 0, 0.05}}, (Rgb){{0.01, 0, 0.012}});
    return saturate(rgb, 0.8, TRUE);
}

static const char *const look_names[] = {
    "Warm film", "Golden hour", "Film print", "Teal and orange", "Pastel", "Bleach bypass", "Mono", "Cool night", "Faded", NULL
};

static const GradeRecipe look_recipes[] = {
    {.contrast = 8, .saturation = -8, .temperature = 18, .lift = {{0.02, 0, -0.02}}, .fade = 0.03},
    {.custom = golden_hour},
    {.custom = film_print},
    {.contrast = 12, .saturation = 10, .shadows = {{-0.05, 0.01, 0.05}}, .highlights = {{0.06, 0.01, -0.05}}},
    {.custom = pastel},
    {.custom = bleach_bypass},
    {.contrast = 14, .saturation = -100},
    {.exposure = -0.25, .contrast = 6, .saturation = -15, .temperature = -22},
    {.contrast = -18, .saturation = -20, .fade = 0.07},
};

const char *const *er_color_grade_looks(void) { return look_names; }

static const GradeRecipe *lookup_builtin(const char *name)
{
    for (guint i = 0; name && look_names[i]; i++)
        if (g_str_equal(name, look_names[i]))
            return &look_recipes[i];
    return NULL;
}

static Rgb apply_recipe(const GradeRecipe *recipe, Rgb rgb)
{
    if (recipe->custom)
        return recipe->custom(rgb);
    const double gain = exp2(recipe->exposure);
    const double warmth = recipe->temperature / 50 * 0.12, tint = recipe->tint / 50 * 0.1;
    rgb.channels[0] = gain * rgb.channels[0] + warmth;
    rgb.channels[1] = gain * rgb.channels[1] - tint;
    rgb.channels[2] = gain * rgb.channels[2] - warmth;
    const double y = unit(luma(rgb)), weight = 4 * y * (1 - y), contrast = 1 + recipe->contrast / 50 * 0.6;
    for (guint c = 0; c < 3; c++) {
        const double shifted = rgb.channels[c] + recipe->shadows.channels[c] * (1 - y) +
            recipe->midtones.channels[c] * weight + recipe->highlights.channels[c] * y + recipe->lift.channels[c];
        rgb.channels[c] = 0.5 + (shifted - 0.5) * contrast;
    }
    return saturate(curve_fade(rgb, recipe->fade), 1 + recipe->saturation / 100, FALSE);
}

static Rgb wheel_tint(ErGradeWheel point, double level)
{
    const double length = MIN(1.0, hypot(point.x, point.y)) * 0.22;
    const double angle = atan2(point.y, point.x);
    const double offset = CLAMP(level, -100, 100) * 0.002;
    const double third = 2 * G_PI / 3;
    return (Rgb){{offset + length * cos(angle), offset + length * cos(angle - third),
                   offset + length * cos(angle + third)}};
}

ErColorGrade er_color_grade_default(void) { return (ErColorGrade){.look_intensity = 1}; }

ErColorGrade *er_color_grade_copy(const ErColorGrade *source)
{
    if (!source)
        return NULL;
    ErColorGrade *grade = g_new(ErColorGrade, 1);
    *grade = *source;
    grade->look = g_strdup(source->look);
    return grade;
}

void er_color_grade_free(ErColorGrade *grade)
{
    if (!grade)
        return;
    g_free(grade->look);
    g_free(grade);
}

static const char *const wheel_names[] = {"shadows", "midtones", "highlights"};
static const char *const level_names[] = {"shadowsLevel", "midtonesLevel", "highlightsLevel"};

static gboolean number(JsonObject *object, const char *key, double *value)
{
    JsonNode *node = json_object_get_member(object, key);
    if (!node || JSON_NODE_HOLDS_NULL(node))
        return TRUE;
    if (!JSON_NODE_HOLDS_VALUE(node) ||
        (json_node_get_value_type(node) != G_TYPE_DOUBLE && json_node_get_value_type(node) != G_TYPE_INT64))
        return FALSE;
    *value = json_node_get_double(node);
    return isfinite(*value);
}

static gboolean range_valid(double value, double low, double high)
{
    return value >= low && value <= high;
}

static gboolean valid_grade(const ErColorGrade *grade)
{
    if ((grade->look && !g_utf8_validate(grade->look, -1, NULL)) ||
        !range_valid(grade->look_intensity, 0, 1) || !range_valid(grade->exposure, -2, 2) ||
        !range_valid(grade->contrast, -50, 50) || !range_valid(grade->saturation, -100, 100) ||
        !range_valid(grade->temperature, -50, 50) || !range_valid(grade->tint, -50, 50))
        return FALSE;
    for (guint i = 0; i < 3; i++) {
        if (!range_valid(grade->wheels[i].x, -1, 1) || !range_valid(grade->wheels[i].y, -1, 1) ||
            !range_valid(grade->levels[i], -100, 100))
            return FALSE;
    }
    return TRUE;
}

gboolean er_color_grade_read(JsonNode *node, ErColorGrade **grade, GError **error)
{
    *grade = NULL;
    if (!node || JSON_NODE_HOLDS_NULL(node))
        return TRUE;
    if (!JSON_NODE_HOLDS_OBJECT(node))
        goto invalid;
    JsonObject *object = json_node_get_object(node);
    ErColorGrade result = er_color_grade_default();
    JsonNode *look = json_object_get_member(object, "look");
    JsonNode *off = json_object_get_member(object, "off");
    if (look && !JSON_NODE_HOLDS_NULL(look)) {
        if (!JSON_NODE_HOLDS_VALUE(look) || json_node_get_value_type(look) != G_TYPE_STRING)
            goto invalid;
        result.look = (char *)json_node_get_string(look);
    }
    if (off && !JSON_NODE_HOLDS_NULL(off)) {
        if (!JSON_NODE_HOLDS_VALUE(off) || json_node_get_value_type(off) != G_TYPE_BOOLEAN)
            goto invalid;
        result.off = json_node_get_boolean(off);
    }
    if (!number(object, "lookIntensity", &result.look_intensity) || !number(object, "exposure", &result.exposure) ||
        !number(object, "contrast", &result.contrast) || !number(object, "saturation", &result.saturation) ||
        !number(object, "temperature", &result.temperature) || !number(object, "tint", &result.tint))
        goto invalid;
    for (guint i = 0; i < 3; i++) {
        if (!number(object, level_names[i], &result.levels[i]))
            goto invalid;
        JsonNode *wheel = json_object_get_member(object, wheel_names[i]);
        if (!wheel || JSON_NODE_HOLDS_NULL(wheel))
            continue;
        if (!JSON_NODE_HOLDS_OBJECT(wheel))
            goto invalid;
        JsonObject *axes = json_node_get_object(wheel);
        if (!number(axes, "x", &result.wheels[i].x) || !number(axes, "y", &result.wheels[i].y))
            goto invalid;
    }
    if (!valid_grade(&result))
        goto invalid;
    *grade = er_color_grade_copy(&result);
    return TRUE;

invalid:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "片段调色数据无效。");
    return FALSE;
}

static JsonObject *copy_object(JsonObject *parent, const char *key)
{
    JsonObject *copy = json_object_new();
    JsonNode *node = parent ? json_object_get_member(parent, key) : NULL;
    if (node && JSON_NODE_HOLDS_OBJECT(node)) {
        JsonObjectIter iter;
        const char *name;
        JsonNode *value;
        json_object_iter_init(&iter, json_node_get_object(node));
        while (json_object_iter_next(&iter, &name, &value))
            json_object_set_member(copy, name, json_node_copy(value));
    }
    return copy;
}

void er_color_grade_write(const ErColorGrade *grade, JsonObject *clip)
{
    if (!grade) {
        json_object_remove_member(clip, "grade");
        return;
    }
    JsonObject *object = copy_object(clip, "grade");
    if (grade->look)
        json_object_set_string_member(object, "look", grade->look);
    else
        json_object_remove_member(object, "look");
    json_object_set_double_member(object, "lookIntensity", grade->look_intensity);
    json_object_set_double_member(object, "exposure", grade->exposure);
    json_object_set_double_member(object, "contrast", grade->contrast);
    json_object_set_double_member(object, "saturation", grade->saturation);
    json_object_set_double_member(object, "temperature", grade->temperature);
    json_object_set_double_member(object, "tint", grade->tint);
    json_object_set_boolean_member(object, "off", grade->off);
    for (guint i = 0; i < 3; i++) {
        JsonObject *axes = copy_object(object, wheel_names[i]);
        json_object_set_double_member(axes, "x", grade->wheels[i].x);
        json_object_set_double_member(axes, "y", grade->wheels[i].y);
        json_object_set_object_member(object, wheel_names[i], axes);
        json_object_set_double_member(object, level_names[i], grade->levels[i]);
    }
    json_object_set_object_member(clip, "grade", object);
}

static gboolean equal_grade(const ErColorGrade *a, const ErColorGrade *b)
{
    if (!a || !b)
        return a == b;
    if (g_strcmp0(a->look, b->look) != 0 || a->look_intensity != b->look_intensity ||
        a->exposure != b->exposure || a->contrast != b->contrast || a->saturation != b->saturation ||
        a->temperature != b->temperature || a->tint != b->tint || a->off != b->off)
        return FALSE;
    for (guint i = 0; i < 3; i++)
        if (a->levels[i] != b->levels[i] || a->wheels[i].x != b->wheels[i].x || a->wheels[i].y != b->wheels[i].y)
            return FALSE;
    return TRUE;
}

gboolean er_project_set_grade(ErProject *project, const char *clip_id, const ErColorGrade *grade, GError **error)
{
    ErClip *clip = (ErClip *)er_project_clip(project, clip_id);
    const ErTrack *track = clip ? er_project_track(project, clip->track_id) : NULL;
    if (!track || track->kind != ER_VIDEO || track->locked || clip->kind == ER_CLIP_TEXT ||
        (grade && !valid_grade(grade))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "调色参数无效，或片段无法调色。");
        return FALSE;
    }
    if (equal_grade(clip->grade, grade))
        return FALSE;
    ErColorGrade *copy = er_color_grade_copy(grade);
    er_color_grade_free(clip->grade);
    clip->grade = copy;
    return TRUE;
}

static ErGradeLut *new_lut(guint size)
{
    ErGradeLut *lut = g_new0(ErGradeLut, 1);
    lut->size = size;
    lut->values = g_try_new(float, (gsize)size * size * size * 3);
    if (!lut->values) {
        g_free(lut);
        return NULL;
    }
    for (guint i = 0; i < 256; i++) {
        const double position = i * (size - 1) / 255.0;
        lut->axis[i] = MIN(size - 2, (guint)position);
        lut->weight[i] = (float)(position - lut->axis[i]);
    }
    return lut;
}

ErGradeLut *er_grade_lut_generate(guint size, ErGradeLutTransform transform, gconstpointer data)
{
    g_return_val_if_fail(size >= 2 && size <= 256 && transform, NULL);
    ErGradeLut *lut = new_lut(size);
    if (!lut)
        return NULL;
    float *values = lut->values;
    for (guint b = 0; b < size; b++)
        for (guint g = 0; g < size; g++)
            for (guint r = 0; r < size; r++) {
                double rgb[] = {r / (double)(size - 1), g / (double)(size - 1), b / (double)(size - 1)};
                transform(rgb, data);
                for (guint c = 0; c < 3; c++)
                    *values++ = (float)unit(rgb[c]);
            }
    return lut;
}

void er_grade_lut_free(ErGradeLut *lut)
{
    if (lut) {
        g_free(lut->values);
        g_free(lut);
    }
}

ErGradeLut *er_grade_lut_load(const char *path, GError **error)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFileInfo) info = g_file_query_info(file, "standard::type,standard::size", G_FILE_QUERY_INFO_NONE, NULL, error);
    if (!info)
        return NULL;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
        g_file_info_get_size(info) > ((goffset)1024 * 1024 * 1024)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, ".cube 文件格式或大小无效。");
        return NULL;
    }
    g_autoptr(GFileInputStream) input = g_file_read(file, NULL, error);
    if (!input)
        return NULL;
    g_autoptr(GDataInputStream) stream = g_data_input_stream_new(G_INPUT_STREAM(input));
    g_data_input_stream_set_newline_type(stream, G_DATA_STREAM_NEWLINE_TYPE_ANY);
    g_autoptr(ErGradeLut) lut = NULL;
    gsize count = 0, capacity = 0;
    for (;;) {
        g_autoptr(GError) io_error = NULL;
        g_autofree char *line = g_data_input_stream_read_line(stream, NULL, NULL, &io_error);
        if (io_error) {
            g_propagate_error(error, g_steal_pointer(&io_error));
            return NULL;
        }
        if (!line)
            break;
        char *hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        const char *start = g_strstrip(line);
        if (g_str_has_prefix(start, "\357\273\277"))
            start += 3;
        if (g_str_has_prefix(start, "LUT_3D_SIZE") && g_ascii_isspace(start[11])) {
            const char *size = start + 11;
            char *after;
            guint64 n = g_ascii_strtoull(size, &after, 10);
            if (lut || n < 2 || n > 256 || *g_strstrip(after))
                goto invalid;
            lut = new_lut((guint)n);
            if (!lut) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, ".cube 查找表无法分配内存。");
                return NULL;
            }
            capacity = (gsize)n * n * n * 3;
        } else if (g_ascii_isdigit(*start) || *start == '-' || *start == '+' || *start == '.') {
            if (!lut || count + 3 > capacity)
                goto invalid;
            for (guint c = 0; c < 3; c++) {
                char *after;
                const double value = g_ascii_strtod(start, &after);
                if (after == start || !isfinite(value) || fabs(value) > FLT_MAX)
                    goto invalid;
                lut->values[count++] = (float)value;
                start = after;
                if (c < 2 && !g_ascii_isspace(*start))
                    goto invalid;
            }
            if (*g_strstrip((char *)start))
                goto invalid;
        }
    }
    if (lut && count == capacity)
        return g_steal_pointer(&lut);

invalid:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, ".cube 三维查找表无效。");
    return NULL;
}

static double lerp(double a, double b, double weight)
{
    return a + (b - a) * weight;
}

static void sample_cube(const ErGradeLut *lut, const guint index[3], const float weight[3], double out[3])
{
    const gsize n = lut->size;
    const float *cube = lut->values + (index[0] + n * (index[1] + n * index[2])) * 3;
    for (guint c = 0; c < 3; c++) {
        const double top_near = lerp(cube[c], cube[c + 3], weight[0]);
        const double bottom_near = lerp(cube[c + n * 3], cube[c + (n + 1) * 3], weight[0]);
        const double top_far = lerp(cube[c + n * n * 3], cube[c + (n * n + 1) * 3], weight[0]);
        const double bottom_far = lerp(cube[c + (n * n + n) * 3], cube[c + (n * n + n + 1) * 3], weight[0]);
        out[c] = lerp(lerp(top_near, bottom_near, weight[1]), lerp(top_far, bottom_far, weight[1]), weight[2]);
    }
}

void er_grade_lut_sample(const ErGradeLut *lut, const double in[3], double out[3])
{
    guint index[3];
    float weights[3];
    for (guint c = 0; c < 3; c++) {
        const double position = unit(in[c]) * (lut->size - 1);
        index[c] = MIN(lut->size - 2, (guint)position);
        weights[c] = (float)(position - index[c]);
    }
    sample_cube(lut, index, weights, out);
}

ErGradeLut *er_grade_bake(const ErColorGrade *grade, const char *project_directory)
{
    if (!grade || grade->off)
        return NULL;
    ErColorGrade neutral = er_color_grade_default();
    ErColorGrade effective = *grade;
    if (!effective.look || effective.look_intensity == 0) {
        effective.look = NULL;
        effective.look_intensity = 1;
    }
    if (equal_grade(&effective, &neutral))
        return NULL;
    const GradeRecipe *builtin = lookup_builtin(effective.look);
    g_autoptr(ErGradeLut) custom = NULL;
    if (effective.look && !builtin) {
        g_autofree char *path = g_canonicalize_filename(effective.look, project_directory);
        custom = er_grade_lut_load(path, NULL);
        if (!custom) {
            effective.look = NULL;
            effective.look_intensity = 1;
            if (equal_grade(&effective, &neutral))
                return NULL;
        }
    }
    const GradeRecipe user = {.exposure = grade->exposure, .contrast = grade->contrast,
        .saturation = grade->saturation, .temperature = grade->temperature, .tint = grade->tint,
        .shadows = wheel_tint(grade->wheels[0], grade->levels[0]),
        .midtones = wheel_tint(grade->wheels[1], grade->levels[1]),
        .highlights = wheel_tint(grade->wheels[2], grade->levels[2])};
    const guint size = 32;
    ErGradeLut *result = new_lut(size);
    if (!result)
        return NULL;
    float *values = result->values;
    for (guint b = 0; b < size; b++)
        for (guint g = 0; g < size; g++)
            for (guint r = 0; r < size; r++) {
                Rgb color = {{r / 31.0, g / 31.0, b / 31.0}};
                if (builtin || custom) {
                    Rgb looked;
                    if (builtin)
                        looked = apply_recipe(builtin, color);
                    else
                        er_grade_lut_sample(custom, color.channels, looked.channels);
                    for (guint c = 0; c < 3; c++)
                        color.channels[c] = lerp(color.channels[c], looked.channels[c], effective.look_intensity);
                }
                color = apply_recipe(&user, color);
                for (guint c = 0; c < 3; c++)
                    *values++ = (float)unit(color.channels[c]);
            }
    return result;
}

void er_grade_apply_rgba16(const ErGradeLut *lut, guint16 *pixels, gsize count)
{
    for (gsize i = 0; i < count; ++i, pixels += 4) {
        const double input[] = {pixels[0] / 65535.0, pixels[1] / 65535.0, pixels[2] / 65535.0};
        double output[3];
        er_grade_lut_sample(lut, input, output);
        for (unsigned c = 0; c < 3; ++c)
            pixels[c] = (guint16)lround(CLAMP(output[c], 0, 1) * 65535);
    }
}

void er_grade_apply_rgba(const ErGradeLut *lut, guint8 *pixels, gsize count)
{
    for (gsize i = 0; i < count; i++, pixels += 4) {
        const guint index[] = {lut->axis[pixels[0]], lut->axis[pixels[1]], lut->axis[pixels[2]]};
        const float weight[] = {lut->weight[pixels[0]], lut->weight[pixels[1]], lut->weight[pixels[2]]};
        double values[3];
        sample_cube(lut, index, weight, values);
        for (guint c = 0; c < 3; c++)
            pixels[c] = (guint8)round(unit(values[c]) * 255);
    }
}
