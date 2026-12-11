#ifndef EDITROOM_CLIP_GRADE_H
#define EDITROOM_CLIP_GRADE_H

#include "project.h"

typedef struct { double x, y; } ErGradeWheel;

struct ErColorGrade {
    char *look;
    double look_intensity;
    double exposure, contrast, saturation, temperature, tint;
    ErGradeWheel wheels[3]; /* Shadows, midtones, highlights. */
    double levels[3];
    gboolean off;
};

typedef struct ErGradeLut ErGradeLut;

ErColorGrade er_color_grade_default(void);
ErColorGrade *er_color_grade_copy(const ErColorGrade *grade);
void er_color_grade_free(ErColorGrade *grade);
gboolean er_color_grade_read(JsonNode *node, ErColorGrade **grade, GError **error);
void er_color_grade_write(const ErColorGrade *grade, JsonObject *clip);
const char *const *er_color_grade_looks(void);
gboolean er_project_set_grade(ErProject *project, const char *clip_id,
                              const ErColorGrade *grade, GError **error);

ErGradeLut *er_grade_lut_load(const char *path, GError **error);
ErGradeLut *er_grade_bake(const ErColorGrade *grade, const char *project_directory);
typedef void (*ErGradeLutTransform)(double rgb[3], gconstpointer data);
ErGradeLut *er_grade_lut_generate(guint size, ErGradeLutTransform transform, gconstpointer data);
void er_grade_lut_free(ErGradeLut *lut);
void er_grade_lut_sample(const ErGradeLut *lut, const double in[3], double out[3]);
void er_grade_apply_rgba(const ErGradeLut *lut, guint8 *pixels, gsize count);
void er_grade_apply_rgba16(const ErGradeLut *lut, guint16 *pixels, gsize count);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErColorGrade, er_color_grade_free)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(ErGradeLut, er_grade_lut_free)

#endif
