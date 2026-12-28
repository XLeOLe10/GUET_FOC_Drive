#ifndef OPEN_FOC_H
#define OPEN_FOC_H

#include "axis_command_core.h"
#include "current_feedback.h"
#include "foc_types.h"

/* Axis only. Init once at startup, then Stop/NeutralDuty/Run only in TIM1.
 * No hardware access. Mutates the private controller, never the enable state.
 * Each duty result is a non-null borrowed U/V/W ratio before board mapping.
 * Consume immediately before the next control call, never retain or modify.
 * Init resets feedback and control, Stop clears the command and PI state.
 * Both take no input and produce 50% on all phases, as does NeutralDuty.
 * Run uses this tick's feedback and align (0 control, 1 alignment). Missing
 * current gives neutral ratios. Neutral duty alone does not turn power off. */
const FOC_PhaseDuty *OpenFOC_Init(void);
const FOC_PhaseDuty *OpenFOC_Stop(void);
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
const FOC_PhaseDuty *OpenFOC_Run_20kHz(uint8_t align);
const FOC_PhaseDuty *OpenFOC_NeutralDuty(void);

#endif
