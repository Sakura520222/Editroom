#ifndef EDITROOM_RENDER_GRADE_H
#define EDITROOM_RENDER_GRADE_H

#include <framework/mlt_producer.h>

#include "clip_grade.h"

gboolean er_grade_attach(mlt_producer producer, const ErColorGrade *grade, const char *directory,
                         gboolean hlg);

#endif
