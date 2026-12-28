#include "axis_state_machine.h"
#include "open_foc.h"
#include <stddef.h>

#define AXIS_ALIGN_SLOW_TICKS 1200U

typedef struct {
    AxisState current;
    AxisState previous;
    uint32_t approved_epoch;
    uint16_t align_until;
} AxisStateMachine;

typedef struct {
    uint32_t requested_epoch;
    uint16_t alignment_ticks;
    uint8_t calibrated;
    uint8_t fault_latched;
} AxisProgress;

/* Task writes axis, TIM1 writes progress. The task excludes TIM1 for the
 * complete read/decision/publication. No RTOS calls or controller writes. */
static volatile AxisStateMachine axis;
static volatile AxisProgress progress;
static uint8_t executing; /* TIM1 only, never inferred from Watch mirrors. */

const FOC_PhaseDuty *AxisMachine_Init(void)
{
    axis.current = AXIS_STATE_BOOT;
    axis.previous = AXIS_STATE_BOOT;
    axis.approved_epoch = 0U;
    axis.align_until = 0U;
    progress.requested_epoch = 0U;
    progress.alignment_ticks = 0U;
    progress.calibrated = 0U;
    progress.fault_latched = 0U;
    executing = 0U;
    return OpenFOC_Init();
}

void AxisMachine_TaskStep(void)
{
    AxisState next;
    uint32_t approval = 0U;
    if (progress.fault_latched != 0U)
        next = AXIS_STATE_FAULT;
    else if (progress.calibrated == 0U)
        next = AXIS_STATE_CALIBRATING;
    else if (progress.requested_epoch == 0U)
        next = AXIS_STATE_IDLE;
    else
    {
        /* Authorize a fixed alignment followed by closed loop for ONE run.
         * TIM1 executes the boundary without waiting for another task wake. */
        approval = progress.requested_epoch;
        next = (progress.alignment_ticks < AXIS_ALIGN_SLOW_TICKS)
             ? AXIS_STATE_ALIGNING : AXIS_STATE_RUNNING;
    }
    if (axis.current != next)
    {
        axis.previous = axis.current;
        axis.current = next;
    }
    axis.align_until = AXIS_ALIGN_SLOW_TICKS;
    axis.approved_epoch = approval;
}

AxisState AxisMachine_State(void)
{
    return axis.current;
}

uint8_t AxisMachine_IsActive(void)
{
    return executing;
}

uint8_t AxisMachine_IsAligning(void)
{
    return (uint8_t)(executing && (progress.alignment_ticks < axis.align_until));
}

const FOC_PhaseDuty *AxisMachine_Disarm(uint8_t calibrated, uint32_t faults)
{
    const FOC_PhaseDuty *duty = NULL;
    if (executing != 0U) duty = OpenFOC_Stop();
    else OpenFOC_ApplyCommand(NULL);
    executing = 0U;
    progress.requested_epoch = 0U;
    progress.alignment_ticks = 0U;
    progress.calibrated = calibrated;
    if (faults != 0U) progress.fault_latched = 1U;
    OpenFOC_MirrorControl(0U, 0U);
    return duty;
}

const FOC_PhaseDuty *AxisMachine_BeginCycle(const AxisCommandFrame *frame, uint8_t calibrated,
                                            uint32_t faults)
{
    const FOC_PhaseDuty *duty = NULL;
    if ((faults != 0U) || (progress.fault_latched != 0U) ||
        (calibrated == 0U) || (frame == NULL) || (frame->run_epoch == 0U))
    {
        return AxisMachine_Disarm(calibrated, faults);
    }

    /* The command port advances run_epoch on revocation, never reuses it.
     * Only START can open a request. UPDATE may refresh that same run. */
    if (progress.requested_epoch != frame->run_epoch)
    {
        duty = AxisMachine_Disarm(calibrated, 0U);
        if (frame->opcode != AXIS_CMD_START) return duty;
        progress.requested_epoch = frame->run_epoch;
    }
    if (axis.approved_epoch != frame->run_epoch) return duty;

    /* Only control data crosses this boundary, after the live epoch check. */
    const FOC_Command command = {
        .speed_rpm = frame->speed_target_rpm,
        .iq_limit_a = frame->iq_limit_a
    };
    OpenFOC_ApplyCommand(&command);
    executing = 1U;
    OpenFOC_MirrorControl(1U, AxisMachine_IsAligning());
    return duty;
}

void AxisMachine_RunSlow(void)
{
    OpenFOC_MirrorControl(executing, AxisMachine_IsAligning());
    if (executing == 0U)
    {
        if (progress.fault_latched == 0U) OpenFOC_ResetMotion();
        return;
    }
    if (AxisMachine_IsAligning() != 0U)
    {
        if (progress.alignment_ticks == 0U) OpenFOC_BeginAlignment();
        OpenFOC_StepAlignment();
        progress.alignment_ticks++;
        if (progress.alignment_ticks == axis.align_until)
        {
            OpenFOC_FinishAlignment();
            OpenFOC_MirrorControl(1U, 0U);
        }
        /* Current PI can run this tick. Speed PI waits until the next. */
        return;
    }
    OpenFOC_Ramp_1ms();
}

const FOC_PhaseDuty *AxisMachine_RunFast(void)
{
    OpenFOC_EnforceCommandLimit();
    if (executing != 0U)
        return OpenFOC_Run_20kHz(AxisMachine_IsAligning());
    return OpenFOC_NeutralDuty();
}

/* The board has already applied the final veto. Cancel pending requests too. */
const FOC_PhaseDuty *AxisMachine_EndCycle(uint8_t permit, uint8_t calibrated, uint32_t faults)
{
    progress.calibrated = calibrated;
    if (((permit == 0U || calibrated == 0U) && (progress.requested_epoch != 0U)) ||
        ((faults != 0U) && (progress.fault_latched == 0U)))
        return AxisMachine_Disarm(calibrated, faults);
    return NULL;
}
