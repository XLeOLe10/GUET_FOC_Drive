#ifndef OPEN_FOC_H
#define OPEN_FOC_H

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

/* Axis after approval in TIM1, or Init/Stop to clear. Copy the caller's
 * finite signed rpm and nonnegative Iq magnitude [A] within validated
 * limits. NULL clears both targets. No retained pointer, return value,
 * command validation, permission or hardware access. Only the private
 * command, speed-control mode (on input) and Watch fields are updated. */
void OpenFOC_ApplyCommand(const FOC_Command *command);
#if DRIVE_DIAGNOSTICS_ENABLE
/* Init or Axis in TIM1. Copy active and alignment flags (0/1) into Watch
 * only. No return, failure path, control-state changes or hardware access. */
void OpenFOC_MirrorControl(uint8_t running, uint8_t aligning);
#endif
void OpenFOC_SetRotorFeedback(float angle_rad, float rpm, uint8_t valid);

/* Runtime only, once per TIM1 tick. Borrow this tick's finite signed U/V
 * currents [A] for the call. Zero is valid. NULL invalidates current and
 * skips the transform. Only TIM1 writes private FOC feedback. No retained
 * pointer, return value, hardware access or output permission. */
void OpenFOC_SetPhaseCurrent(const FOC_PhaseCurrent *sample);

void OpenFOC_GetSpeed(volatile float *reference, volatile float *measured);

/* Axis only in TIM1. BeginAlignment resets PI, Step holds zero Iq. Finish
 * uses this tick's rotor [rad] and current validity, returns 1 on a new
 * RAM offset or 0 without writing. BeginSpeedLoop starts a separate run
 * from the latest speed [rpm]. No arguments, outputs or hardware access
 * except for the Finish result and private single-owner controller state. */
void OpenFOC_BeginAlignment(void);
void OpenFOC_StepAlignment(void);
uint8_t OpenFOC_FinishAlignment(void);
void OpenFOC_BeginSpeedLoop(void);
void OpenFOC_Ramp_1ms(void);
/* Axis in TIM1 after the optional speed PI, before the current PI.
 * No arguments or return. Clamp Iq reference, speed output and integral
 * to the current command limit in A. Invalid values map to zero. Only
 * TIM1 owns these fields. No hardware or measured-current protection. */
void OpenFOC_EnforceCommandLimit(void);
const FOC_PhaseDuty *OpenFOC_Run_20kHz(uint8_t align);
const FOC_PhaseDuty *OpenFOC_NeutralDuty(void);

#endif
