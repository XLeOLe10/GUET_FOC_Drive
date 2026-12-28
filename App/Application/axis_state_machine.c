#include "axis_state_machine.h"
#include "open_foc.h"
#include <stddef.h>

#define AXIS_ALIGN_SLOW_TICKS 1200U

/* TIM1 selects a controller only after the task approved this epoch.
 * Waiting for approval is always disabled, even if axis.current lags. */
typedef enum {
    AXIS_CONTROL_DISABLED,
    AXIS_CONTROL_ALIGNMENT,
    AXIS_CONTROL_SPEED
} AxisControl;

typedef struct {
    AxisState current;
    AxisState previous;
    uint32_t approved_epoch;
} AxisStateMachine;

typedef struct {
    uint32_t requested_epoch;
    uint16_t alignment_ticks;
    uint8_t current_ready;
    uint8_t electrical_ready;
    AxisControl requested_control;
    uint8_t fault_latched;
} AxisProgress;

/* Task writes axis, TIM1 writes progress. The task excludes TIM1 for the
 * complete read/decision/publication. No RTOS calls or controller writes. */
static volatile AxisStateMachine axis;
static volatile AxisProgress progress;
static uint8_t start_speed_loop;
static AxisControl control; /* TIM1 only, never inferred from Watch mirrors. */

const FOC_PhaseDuty *AxisMachine_Init(void)
{
    axis.current = AXIS_STATE_BOOT;
    axis.previous = AXIS_STATE_BOOT;
    axis.approved_epoch = 0U;
    progress.requested_epoch = 0U;
    progress.alignment_ticks = 0U;
    progress.current_ready = 0U;
    progress.electrical_ready = 0U;
    progress.requested_control = AXIS_CONTROL_DISABLED;
    progress.fault_latched = 0U;
    control = AXIS_CONTROL_DISABLED;
    start_speed_loop = 0U;
    return OpenFOC_Init();
}

void AxisMachine_TaskStep(void)
{
    AxisState next;
    uint32_t approval = 0U;
    if (progress.fault_latched != 0U)
        next = AXIS_STATE_FAULT;
    else if (progress.current_ready == 0U)
        next = AXIS_STATE_CALIBRATING;
    else if (progress.requested_epoch == 0U)
        next = AXIS_STATE_IDLE;
    else if (progress.requested_control == AXIS_CONTROL_ALIGNMENT)
    {
        approval = progress.requested_epoch;
        next = AXIS_STATE_ELECTRICAL_CALIBRATION;
    }
    else if ((progress.requested_control == AXIS_CONTROL_SPEED) && progress.electrical_ready)
    {
        approval = progress.requested_epoch;
        next = AXIS_STATE_RUNNING;
    }
    else
        next = AXIS_STATE_IDLE;
    if (axis.current != next)
    {
        axis.previous = axis.current;
        axis.current = next;
    }
    axis.approved_epoch = approval;
}

AxisState AxisMachine_State(void)
{
    return axis.current;
}

uint8_t AxisMachine_ElectricalReady(void)
{
    return progress.electrical_ready;
}

/* TIM1 admission checks only. No inputs, writes or hardware. Return the
 * state-owned prerequisites before considering external readiness. */
static AxisCommandReadiness StateReadiness(void)
{
    AxisCommandReadiness ready;
    uint8_t available = (uint8_t)(progress.current_ready && !progress.fault_latched);
    ready.idle = (uint8_t)((axis.current == AXIS_STATE_IDLE) && !progress.requested_epoch);
    ready.speed = (uint8_t)(available && progress.electrical_ready);
    ready.calibration = available;
    return ready;
}

AxisCommandReadiness AxisMachine_Readiness(uint8_t common_ok, uint8_t sensor_clear)
{
    AxisCommandReadiness ready = StateReadiness();
    ready.speed = (uint8_t)(ready.speed && common_ok);
    ready.calibration = (uint8_t)(ready.calibration && common_ok && sensor_clear);
    return ready;
}

uint8_t AxisMachine_CanRequest(uint32_t opcode)
{
    /* The port has already checked this tick's sensor and board inputs.
     * Recheck the state-owned prerequisites before requesting approval. */
    AxisCommandReadiness ready = StateReadiness();
    return (uint8_t)(ready.idle &&
        (((opcode == AXIS_CMD_CALIBRATE_ELECTRICAL) && ready.calibration) ||
         ((opcode == AXIS_CMD_START) && ready.speed)));
}

/* TIM1 only, no inputs, writes or hardware. An alignment due for closure
 * cannot request drive or reach either PI on its terminal tick. */
static uint8_t AlignmentDue(void)
{
    return (uint8_t)((control == AXIS_CONTROL_ALIGNMENT) &&
                     (progress.alignment_ticks >= AXIS_ALIGN_SLOW_TICKS));
}

uint8_t AxisMachine_IsAligning(void)
{
    return AxisMachine_OutputDecision().aligning;
}

uint8_t AxisMachine_IsActive(void)
{
    return AxisMachine_OutputDecision().drive;
}

AxisOutputDecision AxisMachine_OutputDecision(void)
{
    AxisOutputDecision decision;
    decision.finish = AlignmentDue();
    decision.drive = (uint8_t)((control == AXIS_CONTROL_SPEED) ||
                       ((control == AXIS_CONTROL_ALIGNMENT) && !decision.finish));
    decision.aligning = (uint8_t)(decision.drive && (control == AXIS_CONTROL_ALIGNMENT));
    return decision;
}

uint32_t AxisMachine_CompleteOperation(uint8_t checks_ok, uint8_t was_enabled, uint32_t faults)
{
    if (!AlignmentDue()) return AXIS_CMD_NOT_READY;
    progress.electrical_ready = (uint8_t)(checks_ok && was_enabled && !faults &&
                                         OpenFOC_FinishAlignment());
    return progress.electrical_ready ? AXIS_CMD_CALIBRATED : AXIS_CMD_NOT_READY;
}

const FOC_PhaseDuty *AxisMachine_Disarm(uint8_t calibrated, uint32_t faults)
{
    const FOC_PhaseDuty *duty = NULL;
    if (control != AXIS_CONTROL_DISABLED) duty = OpenFOC_Stop();
    else OpenFOC_ApplyCommand(NULL);
    control = AXIS_CONTROL_DISABLED;
    start_speed_loop = 0U;
    progress.requested_control = AXIS_CONTROL_DISABLED;
    progress.requested_epoch = 0U;
    progress.alignment_ticks = 0U;
    progress.current_ready = calibrated;
    if (faults != 0U) progress.fault_latched = 1U;
#if DRIVE_DIAGNOSTICS_ENABLE
    OpenFOC_MirrorControl(0U, 0U);
#endif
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

    /* The port retires every finished epoch. The task approves only one
     * operation per epoch. UPDATE may refresh an existing speed command. */
    if (progress.requested_epoch != frame->run_epoch)
    {
        duty = AxisMachine_Disarm(calibrated, 0U);
        if (!AxisMachine_CanRequest(frame->opcode)) return duty;
        progress.requested_control = (frame->opcode == AXIS_CMD_CALIBRATE_ELECTRICAL)
                                   ? AXIS_CONTROL_ALIGNMENT : AXIS_CONTROL_SPEED;
        if (progress.requested_control == AXIS_CONTROL_ALIGNMENT)
            progress.electrical_ready = 0U;
        progress.requested_epoch = frame->run_epoch;
    }
    if (axis.approved_epoch != frame->run_epoch) return duty;

    switch (progress.requested_control)
    {
    case AXIS_CONTROL_ALIGNMENT:
        if ((axis.current != AXIS_STATE_ELECTRICAL_CALIBRATION) ||
            (frame->opcode != AXIS_CMD_CALIBRATE_ELECTRICAL))
            return AxisMachine_Disarm(calibrated, 0U);
        if (control == AXIS_CONTROL_DISABLED) OpenFOC_BeginAlignment();
        break;

    case AXIS_CONTROL_SPEED:
    {
        const FOC_Command command = {
            .speed_rpm = frame->speed_target_rpm,
            .iq_limit_a = frame->iq_limit_a
        };
        if ((axis.current != AXIS_STATE_RUNNING) || !progress.electrical_ready ||
            ((frame->opcode != AXIS_CMD_START) && (frame->opcode != AXIS_CMD_UPDATE)))
            return AxisMachine_Disarm(calibrated, 0U);
        if (control == AXIS_CONTROL_DISABLED) start_speed_loop = 1U;
        OpenFOC_ApplyCommand(&command);
        break;
    }
    default:
        return AxisMachine_Disarm(calibrated, 0U);
    }
    control = progress.requested_control;
#if DRIVE_DIAGNOSTICS_ENABLE
    OpenFOC_MirrorControl(1U, AxisMachine_IsAligning());
#endif
    return duty;
}

void AxisMachine_RunSlow(void)
{
    switch (control)
    {
    case AXIS_CONTROL_ALIGNMENT:
        if (!AlignmentDue())
        {
            OpenFOC_StepAlignment();
            progress.alignment_ticks++;
        }
        break;
    case AXIS_CONTROL_SPEED:
        if (start_speed_loop)
        {
            OpenFOC_BeginSpeedLoop();
            start_speed_loop = 0U;
        }
        OpenFOC_Ramp_1ms();
        break;
    default:
        if (!progress.fault_latched) OpenFOC_ResetMotion();
        break;
    }
}

const FOC_PhaseDuty *AxisMachine_RunFast(void)
{
    OpenFOC_EnforceCommandLimit();
    switch (control)
    {
    case AXIS_CONTROL_ALIGNMENT:
        return AlignmentDue() ? OpenFOC_NeutralDuty() : OpenFOC_Run_20kHz(1U);
    case AXIS_CONTROL_SPEED:
        return OpenFOC_Run_20kHz(0U);
    default:
        return OpenFOC_NeutralDuty();
    }
}

/* The board has already applied the final veto. Cancel pending requests too. */
const FOC_PhaseDuty *AxisMachine_EndCycle(uint8_t permit, uint8_t calibrated, uint32_t faults)
{
    progress.current_ready = calibrated;
    if (((permit == 0U || calibrated == 0U) && (progress.requested_epoch != 0U)) ||
        ((faults != 0U) && (progress.fault_latched == 0U)))
        return AxisMachine_Disarm(calibrated, faults);
    return NULL;
}
