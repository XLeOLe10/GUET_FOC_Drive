#ifndef OPEN_FOC_H
#define OPEN_FOC_H

#include "axis_command_core.h"
#include "current_feedback.h"

/* Startup, then TIM1 only. Axis owns run permission. */
void OpenFOC_Init(void);
void OpenFOC_Stop(void);
void OpenFOC_ResetMotion(void);
void OpenFOC_ApplyCommand(const AxisCommandFrame *frame);
void OpenFOC_MirrorAxis(uint8_t running, uint8_t aligning);
void OpenFOC_SetRotorFeedback(float angle_rad, float rpm, uint8_t valid);
void OpenFOC_SetPhaseCurrent(const CurrentFeedback *sample);
void OpenFOC_GetSpeed(volatile float *reference, volatile float *measured);

void OpenFOC_BeginAlignment(void);
void OpenFOC_StepAlignment(void);
void OpenFOC_FinishAlignment(void);
void OpenFOC_Ramp_1ms(void);
void OpenFOC_EnforceCommandLimit(void);
void OpenFOC_Run_20kHz(uint8_t align);
void OpenFOC_WriteNeutral(void);

#endif
