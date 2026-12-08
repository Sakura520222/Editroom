#ifndef EDITROOM_AUDIO_RETIME_H
#define EDITROOM_AUDIO_RETIME_H

#include "project.h"
#include <framework/mlt_producer.h>

/* A pitch-preserving producer on the clip's warped clock. Curves use clip-local frames. */
mlt_producer er_audio_retime_producer(mlt_profile profile, const char *resource, double duration,
                                      const ErClip *clip, mlt_position frames, GError **error);

#endif
