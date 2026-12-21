#ifndef AXIS_STATE_MACHINE_H
#define AXIS_STATE_MACHINE_H

#include "axis_command_core.h"
#include "axis_status.h"

/* Share the observation codes, never read the status word as a control input. */
typedef enum {
    AXIS_STATE_BOOT        = AXIS_OBS_BOOT,
    AXIS_STATE_CALIBRATING = AXIS_OBS_CALIBRATING,
    AXIS_STATE_IDLE        = AXIS_OBS_IDLE,
    AXIS_STATE_ALIGNING    = AXIS_OBS_ALIGNING,
    AXIS_STATE_RUNNING     = AXIS_OBS_RUNNING,
    AXIS_STATE_FAULT       = AXIS_OBS_FAULT
} AxisState;

/* Init once before enabling TIM1. TaskStep runs with TIM1 excluded. */
void AxisMachine_Init(void);
void AxisMachine_TaskStep(void);
AxisState AxisMachine_State(void);

/* TIM1 only. frame is the command port's validated active frame, never a queued request.
 * The board and the command port retain their independent vetoes. */
void AxisMachine_BeginCycle(const AxisCommandFrame *frame, uint8_t calibrated,
                            uint32_t faults);
void AxisMachine_RunSlow(void);
void AxisMachine_RunFast(void);
void AxisMachine_Disarm(uint8_t calibrated, uint32_t faults);
void AxisMachine_EndCycle(uint8_t permit, uint8_t calibrated, uint32_t faults);
uint8_t AxisMachine_IsActive(void);
uint8_t AxisMachine_IsAligning(void);

#endif
