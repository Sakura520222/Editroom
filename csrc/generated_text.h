#ifndef EDITROOM_GENERATED_TEXT_H
#define EDITROOM_GENERATED_TEXT_H

#include "project.h"

#include <framework/mlt_repository.h>

void er_text_register(mlt_repository repository);
mlt_producer er_text_producer(mlt_profile profile, const ErTextStyle *style);

#endif
