#include "open_foc.h"
#include "foc_config.h"
#include "foc_method.h"
#include "foc_identify.h"
#include "motor_config.h"
#include <float.h>
#include <stddef.h>

/* One motor. No writable handle escapes to the RTOS tasks. */
static FOC_Handle foc = {
    .config = {
        .align_u = FOC_ALIGN_U_DEFAULT,
        .voltage_limit = FOC_PI_U_LIMIT,
        .integral_limit = FOC_PI_I_LIMIT,
        .angle_direction = MOTOR_ANGLE_DIRECTION,
        .speed_direction = MOTOR_SPEED_DIRECTION,
        .auto_calibrate_offset = 1U
    },
    .control = {
        .d = { .kp = FOC_ID_KP, .ki = FOC_ID_KI },
        .q = { .kp = FOC_IQ_KP, .ki = FOC_IQ_KI },
        .speed = { .kp = FOC_SPEED_KP, .ki = FOC_SPEED_KI }
    },
    .identify = {
        .test_speed_rpm = FOC_TEST_SPEED_RPM,
        .test_pole_pairs = MOTOR_POLE_PAIRS,
        .current_limit_a = FOC_TEST_CURRENT_LIMIT_A,
        .test_uq_ff = FOC_TEST_UQ_FF,
        .open_loop_uq = FOC_TEST_OPEN_LOOP_UQ
    }
};

const FOC_PhaseDuty *OpenFOC_Init(void)
{
    const FOC_Feedback empty = { .current_valid = 0U };
    foc.feedback = empty;
    foc.runtime.theta_e = 0.0f;
    foc.runtime.open_loop_theta_e = 0.0f;
    foc.runtime.mode = FOC_CONTROL_CURRENT_LOOP;
#if DRIVE_DIAGNOSTICS_ENABLE
    OpenFOC_MirrorControl(0U, 0U);
#endif
    OpenFOC_ApplyCommand(NULL);
    OpenFOC_ResetMotion();
    FOC_ResetPolePairEstimator(&foc);
    return OpenFOC_NeutralDuty();
}

void OpenFOC_ResetMotion(void)
{
    foc.runtime.ramped_speed_ref_rpm = 0.0f;
    foc.reference.speed_rpm = 0.0f;
    foc.identify.electrical_rpm = 0.0f;
    foc.reference.iq_a = 0.0f;
    foc.reference.uq_ff = 0.0f;
    FOC_ResetCurrentPI(&foc);
    FOC_ResetSpeedPI(&foc);
}

const FOC_PhaseDuty *OpenFOC_Stop(void)
{
    OpenFOC_ApplyCommand(NULL);
    OpenFOC_ResetMotion();
    return OpenFOC_NeutralDuty();
}

#if DRIVE_DIAGNOSTICS_ENABLE
void OpenFOC_MirrorControl(uint8_t running, uint8_t aligning)
{
    foc.debug.run_request = running;
    foc.debug.aligning = aligning;
    foc.debug.speed_step = 0;
}

#endif
void OpenFOC_ApplyCommand(const FOC_Command *command)
{
    if (command == NULL)
    {
        foc.command.speed_rpm = 0.0f;
        foc.command.iq_limit_a = 0.0f;
    }
    else
    {
        foc.command = *command;
        foc.runtime.mode = FOC_CONTROL_SPEED_CURRENT_LOOP;
    }
#if DRIVE_DIAGNOSTICS_ENABLE
    foc.debug.mode_request = FOC_CONTROL_SPEED_CURRENT_LOOP;
    foc.debug.speed_target_rpm = foc.command.speed_rpm;
    foc.debug.iq_limit_a = foc.command.iq_limit_a;
    foc.debug.speed_step = 0;
#endif
}

void OpenFOC_SetRotorFeedback(float angle_rad, float rpm, uint8_t valid)
{
    FOC_SetRotor(&foc, angle_rad, rpm, valid);
}

void OpenFOC_SetPhaseCurrent(const FOC_PhaseCurrent *sample)
{
    FOC_TransformCurrent(&foc, sample);
}

void OpenFOC_GetSpeed(volatile float *reference, volatile float *measured)
{
    *reference = foc.reference.speed_rpm;
    *measured = foc.feedback.speed_rpm;
}

void OpenFOC_BeginAlignment(void)
{
    FOC_BeginAlignment(&foc);
}

void OpenFOC_StepAlignment(void)
{
    foc.reference.iq_a = 0.0f;
    foc.reference.uq_ff = 0.0f;
    foc.identify.electrical_rpm = 0.0f;
}

uint8_t OpenFOC_FinishAlignment(void)
{
    return FOC_FinishAlignment(&foc);
}

void OpenFOC_BeginSpeedLoop(void)
{
    /* The current loop may already have executed between START and the
     * first slow tick. Keep its integrators continuous. */
    FOC_ResetSpeedPI(&foc);
    foc.runtime.ramped_speed_ref_rpm = foc.feedback.speed_rpm;
}

void OpenFOC_Ramp_1ms(void)
{
    FOC_RunSpeedLoop(&foc);
}

/* EnforceCommandLimit only, TIM1. Signed current and magnitude in A.
 * Return the bounded value, or zero for a negative limit or nonfinite
 * operand. Pure calculation, no state, synchronization or hardware. */
static float ClampIq(float value, float limit)
{
    if (!(limit >= 0.0f && limit <= FLT_MAX &&
          value >= -FLT_MAX && value <= FLT_MAX)) return 0.0f;
    if (value > limit) return limit;
    if (value < -limit) return -limit;
    return value;
}

void OpenFOC_EnforceCommandLimit(void)
{
    /* Called each fast cycle AFTER the optional slow PI, BEFORE current PI.
     * This clamps requested Iq, not measured phase current or alignment Id. */
    float limit = foc.command.iq_limit_a;
    foc.reference.iq_a = ClampIq(foc.reference.iq_a, limit);
    foc.control.speed.output = ClampIq(foc.control.speed.output, limit);
    foc.control.speed.integral = ClampIq(foc.control.speed.integral, limit);
}

const FOC_PhaseDuty *OpenFOC_NeutralDuty(void)
{
    foc.output.u = 0.5f;
    foc.output.v = 0.5f;
    foc.output.w = 0.5f;
    return &foc.output;
}

const FOC_PhaseDuty *OpenFOC_Run_20kHz(uint8_t align)
{
    if (!foc.feedback.current_valid)
    {
        return OpenFOC_NeutralDuty();
    }

    FOC_CalculateDuty(&foc, align);
    return &foc.output;
}
