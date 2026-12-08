#ifndef EDITROOM_FCPXML_H
#define EDITROOM_FCPXML_H

#include "project.h"

gboolean er_fcpxml_export(const ErProject *project, const char *path, GError **error);

#endif
