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
    AXIS_STATE_ELECTRICAL_CALIBRATION = AXIS_OBS_ALIGNING,
    AXIS_STATE_RUNNING     = AXIS_OBS_RUNNING,
    AXIS_STATE_FAULT       = AXIS_OBS_FAULT
} AxisState;

/* One TIM1 iteration. A drive request never overrides a board veto.
 * finish requests one final feedback check with the outputs going off.
 * aligning is only for AxisStatus, never an authorization input. */
typedef struct {
    uint8_t drive;
    uint8_t finish;
    uint8_t aligning;
} AxisOutputDecision;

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
 * calibrated means ADC offsets ready. permit is Boolean. Any fault latches.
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

/* Runtime in TIM1 before command consumption. common_ok covers external
 * prerequisites, sensor_clear means no device fault. Both are Booleans for
 * this tick. Return separate admission/continuation flags by value. No
 * controller or hardware writes. No authorization beyond this tick. */
AxisCommandReadiness AxisMachine_Readiness(uint8_t common_ok, uint8_t sensor_clear);

/* TIM1 only, read-only queries. CanRequest checks an opcode against Axis
 * state before seeking approval. ElectricalReady reports RAM validity.
 * After RunFast (or a fault skip) read OutputDecision before the hardware
 * gate. Valid until EndCycle, no retained pointer or hardware access. */
uint8_t AxisMachine_CanRequest(uint32_t opcode);
uint8_t AxisMachine_ElectricalReady(void);
AxisOutputDecision AxisMachine_OutputDecision(void);

/* Runtime in TIM1, only on finish with a live final permit, after hardware
 * shutdown and outside PRIMASK. Inputs are final checks (Boolean), previous
 * software enable (Boolean) and live fault bits. Updates the controller's
 * RAM result on success only. Return the command closure reason, NOT_READY
 * if not due or vetoed. No hardware. Caller closes the command and calls
 * EndCycle with permit=0 before the next tick, even on failure. */
uint32_t AxisMachine_CompleteOperation(uint8_t checks_ok, uint8_t was_enabled, uint32_t faults);

#endif
