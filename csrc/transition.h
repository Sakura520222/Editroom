#ifndef EDITROOM_TRANSITION_H
#define EDITROOM_TRANSITION_H

#include "project.h"

typedef struct {
    ErTransitionKind kind;
    double start, end;
} ErTransitionEdge;

typedef struct {
    double lead_in, tail_out;
    ErTransitionEdge reveal, conceal;
} ErTransitionPlan;

ErTransitionPlan er_picture_transition(const ErProject *project, const ErClip *clip,
                                        const ErClip *previous, const ErClip *next);
ErTransitionPlan er_audio_transition(const ErProject *project, const ErClip *clip);
double er_transition_progress(const ErTransitionEdge *edge, double time);
double er_transition_audio_gain(const ErTransitionPlan *plan, double time);

#endif
