#include "axis_state_machine.h"
#include "open_foc.h"
#include <stddef.h>

#define AXIS_ALIGN_SLOW_TICKS 1200U

typedef struct {
    AxisState current;
    AxisState previous;
    uint16_t alignment_ticks;
} AxisStateMachine;

static AxisStateMachine axis;

uint8_t AxisMachine_IsActive(void)
{
    return (uint8_t)((axis.current == AXIS_STATE_ALIGNING) ||
                     (axis.current == AXIS_STATE_RUNNING));
}

static void TransitionTo(AxisState next)
{
    if (axis.current != next)
    {
        axis.previous = axis.current;
        axis.current = next;
        axis.alignment_ticks = 0U;
    }
    /* Legacy Watch values are projections, never transition requests. */
    foc_aligning = (uint8_t)(axis.current == AXIS_STATE_ALIGNING);
    foc_run_request = AxisMachine_IsActive();
}

void AxisMachine_Init(void)
{
    axis.current = AXIS_STATE_BOOT;
    axis.previous = AXIS_STATE_BOOT;
    axis.alignment_ticks = 0U;
    foc_run_request = 0U;
    foc_aligning = 0U;
    OpenFOC_Init();
    OpenFOC_ApplyCommand(NULL);
}

AxisState AxisMachine_State(void)
{
    return axis.current;
}

void AxisMachine_Disarm(uint8_t calibrated, uint32_t faults)
{
    /* Hardware shutdown is handled independently, before the control reset.
     * Repeated idle ticks must not repeatedly perform STOP or write CCR here. */
    if (AxisMachine_IsActive() != 0U)
    {
        OpenFOC_Stop();
    }
    OpenFOC_ApplyCommand(NULL);
    if ((faults != 0U) || (axis.current == AXIS_STATE_FAULT))
        TransitionTo(AXIS_STATE_FAULT);
    else
        TransitionTo(calibrated ? AXIS_STATE_IDLE : AXIS_STATE_CALIBRATING);
}

void AxisMachine_BeginCycle(const AxisCommandFrame *frame, uint8_t calibrated,
                            uint32_t faults)
{
    if ((faults != 0U) || (axis.current == AXIS_STATE_FAULT) ||
        (calibrated == 0U) || (frame == NULL))
    {
        AxisMachine_Disarm(calibrated, faults);
        return;
    }

    /* An UPDATE alone can never start a disarmed axis. */
    if ((AxisMachine_IsActive() == 0U) && (frame->opcode != AXIS_CMD_START))
    {
        AxisMachine_Disarm(calibrated, faults);
        return;
    }

    /* The port checks START/UPDATE ordering. A repeated active frame or an
     * UPDATE must never restart the counter. START can precede a slow tick. */
    OpenFOC_ApplyCommand(frame);
    TransitionTo(axis.current == AXIS_STATE_RUNNING ? AXIS_STATE_RUNNING : AXIS_STATE_ALIGNING);
}

void AxisMachine_RunSlow(void)
{
    foc_speed_step_command = 0; /* Ignore the legacy Watch request in all phases. */
    switch (axis.current)
    {
        case AXIS_STATE_ALIGNING:
            if (axis.alignment_ticks == 0U) OpenFOC_BeginAlignment();
            OpenFOC_StepAlignment();
            axis.alignment_ticks++;
            if (axis.alignment_ticks == AXIS_ALIGN_SLOW_TICKS)
            {
                OpenFOC_FinishAlignment();
                TransitionTo(AXIS_STATE_RUNNING);
            }
            /* Current PI can run this tick. Speed PI waits until the next. */
            break;
        case AXIS_STATE_RUNNING:
            OpenFOC_Ramp_1ms();
            break;
        case AXIS_STATE_CALIBRATING:
        case AXIS_STATE_IDLE:
            OpenFOC_ResetMotion();
            break;
        default:
            break;
    }
}

void AxisMachine_RunFast(void)
{
    OpenFOC_EnforceCommandLimit();
    switch (axis.current)
    {
        case AXIS_STATE_ALIGNING:
            OpenFOC_Run_20kHz(1U);
            break;
        case AXIS_STATE_RUNNING:
            OpenFOC_Run_20kHz(0U);
            break;
        default:
            OpenFOC_WriteNeutral();
            break;
    }
}

/* The board has already applied the final veto. Never restart here. */
void AxisMachine_EndCycle(uint8_t permit, uint8_t calibrated, uint32_t faults)
{
    if (((permit == 0U) && (AxisMachine_IsActive() != 0U)) ||
        ((axis.current == AXIS_STATE_CALIBRATING) && (calibrated != 0U)) ||
        ((faults != 0U) && (axis.current != AXIS_STATE_FAULT)))
    {
        AxisMachine_Disarm(calibrated, faults);
    }
}
