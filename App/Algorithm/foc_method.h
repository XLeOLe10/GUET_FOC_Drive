#ifndef FOC_METHOD_H
#define FOC_METHOD_H

#include "foc_types.h"
#include "current_feedback.h"

void FOC_ResetCurrentPI(FOC_Handle *f);
void FOC_ResetSpeedPI(FOC_Handle *f);
void FOC_SetRotor(FOC_Handle *f, float angle, float rpm, uint8_t valid);
void FOC_TransformCurrent(FOC_Handle *f, const CurrentFeedback *sample);
void FOC_BeginAlignment(FOC_Handle *f);
void FOC_FinishAlignment(FOC_Handle *f);
void FOC_RampSpeed(FOC_Handle *f, float target_rpm);
void FOC_RunSpeedLoop(FOC_Handle *f);
void FOC_CalculateDuty(FOC_Handle *f, uint8_t align);

#endif
