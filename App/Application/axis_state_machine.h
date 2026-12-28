#ifndef AXIS_STATE_MACHINE_H
#define AXIS_STATE_MACHINE_H

#include "axis_command_core.h"
#include "axis_status.h"
#include "foc_types.h"

/* Share the observation codes, never read the status word as a control input. */
typedef enum {
    AXIS_STATE_BOOT        = AXIS_OBS_BOOT,
    AXIS_STATE_CALIBRATING = AXIS_OBS_CALIBRATING,
    AXIS_STATE_IDLE        = AXIS_OBS_IDLE,
    AXIS_STATE_ALIGNING    = AXIS_OBS_ALIGNING,
    AXIS_STATE_RUNNING     = AXIS_OBS_RUNNING,
    AXIS_STATE_FAULT       = AXIS_OBS_FAULT
} AxisState;

/* Runtime only. Init at startup resets both owners and returns neutral duty.
 * Afterwards only TIM1 writes execution progress and FOC. TaskStep writes
 * approval with TIM1 excluded. No HAL, peripheral or RTOS calls here.
 * Duty pointers are read-only U/V/W ratios, consumed immediately by Runtime.
 * RunFast returns the current result or neutral on idle/invalid feedback.
 * BeginCycle, Disarm and EndCycle return neutral on leaving active control,
 * NULL if no CCR update is due. NULL never means permission to enable. */
const FOC_PhaseDuty *AxisMachine_Init(void);
void AxisMachine_TaskStep(void);
AxisState AxisMachine_State(void);

/* TIM1 only. frame is the validated frame borrowed for this tick or NULL.
 * calibrated and permit are booleans. Any bit in faults latches failure.
 * Missing calibration/command or revoked permission cancels the run.
 * BeginCycle passes only approved speed [rpm] and Iq magnitude [A] to
 * FOC, copied within the call. No frame metadata or pointer is retained.
 * The board and the command port retain their independent vetoes. */
const FOC_PhaseDuty *AxisMachine_BeginCycle(const AxisCommandFrame *frame, uint8_t calibrated,
                                            uint32_t faults);
void AxisMachine_RunSlow(void);
const FOC_PhaseDuty *AxisMachine_RunFast(void);
const FOC_PhaseDuty *AxisMachine_Disarm(uint8_t calibrated, uint32_t faults);
const FOC_PhaseDuty *AxisMachine_EndCycle(uint8_t permit, uint8_t calibrated, uint32_t faults);
uint8_t AxisMachine_IsActive(void);
uint8_t AxisMachine_IsAligning(void);

#endif
