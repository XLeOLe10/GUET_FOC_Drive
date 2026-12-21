#include "open_foc.h"
#include "tim.h"
#include "motor_config.h"
#include "Xmath.h"
#include <stdint.h>

#define FOC_POLE_PAIR_RATIO           (MOTOR_POLE_PAIRS / RESOLVER_POLE_PAIRS)

#define FOC_CURRENT_TS                0.00005f
#define FOC_SPEED_TS                  0.001f
#define FOC_ALIGN_U_DEFAULT           0.05f
#define FOC_ALIGN_U_MAX               0.05f
#define FOC_ALIGN_TIME_MS             1200U
#define FOC_SPEED_RAMP_RPM_PER_MS     0.20f  /* 200 rpm/s: 0 -> 100 rpm in about 0.5 s */

#define FOC_U_LIMIT                   1.0f
#define FOC_CURRENT_PI_U_LIMIT_DEFAULT 0.50f
#define FOC_CURRENT_PI_I_LIMIT_DEFAULT 0.50f
#define FOC_CURRENT_TEST_REF_LIMIT_A   0.30f
#define FOC_DUTY_MIN                  0.05f
#define FOC_DUTY_MAX                  0.95f

#define FOC_POLE_EST_MIN_SPEED_RPM    5.0f
#define FOC_POLE_EST_TARGET_BAND_RPM  0.5f
#define FOC_POLE_EST_SPEED_STEP_RPM   2.0f
#define FOC_POLE_EST_INTEGER_BAND     0.25f
#define FOC_POLE_EST_FILTER_ALPHA     0.01f
#define FOC_POLE_EST_VALID_TIME_MS    1000U

/* Private single-axis state. Only the command adapter installs run targets.
 * After startup these objects belong to TIM1, never to the background task. */
typedef struct
{
    float speed_rpm;
    float iq_limit_a;
    uint8_t run;
} FOC_Command;

typedef struct
{
    float resolver_angle_rad;
    float resolver_speed_rpm;
    float id_a;
    float iq_a;
    uint8_t motion_valid;
    uint8_t current_valid;
} FOC_Feedback;

typedef struct
{
    float theta_e;
    float open_loop_theta_e;
    float ramped_speed_ref_rpm;
    float pole_estimate_last_speed_rpm;
    uint32_t align_ms_left;
    uint16_t pole_estimate_stable_ms;
    uint8_t enable;
    uint8_t run_was_requested;
} FOC_Runtime;

/* Local to one fast tick. The PI controllers never write PWM registers. */
typedef struct
{
    float ud;
    float uq;
} FOC_DqVoltage;

typedef struct
{
    float u;
    float v;
    float w;
} FOC_PhaseDuty;

static FOC_Command command;
static FOC_Feedback feedback;
static FOC_Runtime runtime;

/* Tuning defaults live with the algorithm. Reset clears only integral/output. */
volatile FOC_Controllers foc_control = {
    .d     = { .kp = 0.30f, .ki = 0.01f },
    .q     = { .kp = 0.35f, .ki = 0.08f },
    .speed = { .kp = 0.15f, .ki = 0.08f }
};

/* Command mirrors are diagnostic only. */
volatile uint8_t foc_run_request = 0U;
volatile FOC_ControlState foc_control_state_request = FOC_CONTROL_CURRENT_LOOP;
volatile FOC_ControlState foc_control_state_active = FOC_CONTROL_CURRENT_LOOP;

volatile float foc_du = 0.5f;
volatile float foc_dv = 0.5f;
volatile float foc_dw = 0.5f;
volatile float foc_theta = 0.0f;
volatile float foc_current_rpm = 0.0f;
volatile uint8_t foc_aligning = 0U;
/* Adjustable in Keil Watch.  Start conservatively at 24 V because the former
   fixed 0.04 command caused an AD2S1210 input-clipping fault during alignment. */
volatile float foc_align_u_norm = FOC_ALIGN_U_DEFAULT;
volatile uint8_t foc_auto_calibrate_offset = 1U;
volatile float foc_resolver_direction = MOTOR_ANGLE_DIRECTION;
/* Positive Iq drives this motor in the direction reported as negative by the
   raw AD2S speed.  Invert speed only so the outer speed loop is negative
   feedback; keep the already verified electrical-angle direction unchanged. */
volatile float foc_speed_feedback_direction = MOTOR_SPEED_DIRECTION;
volatile float foc_theta_offset_rad = 0.0f;

/* Current-loop values retain the user's present bring-up settings. */
volatile float foc_id_ref_a = 0.0f;
volatile float foc_current_loop_iq_ref_a = 0.0f;
volatile float foc_current_loop_uq_ff_norm = 0.0f;

volatile float foc_iq_ref_a = 0.0f;
volatile float foc_uq_ff = 0.0f;
volatile float foc_uq_open_loop_norm = 0.08f;
volatile float foc_current_pi_u_limit_norm = FOC_CURRENT_PI_U_LIMIT_DEFAULT;
volatile float foc_current_pi_i_limit_norm = FOC_CURRENT_PI_I_LIMIT_DEFAULT;
volatile float foc_current_test_ref_limit_a = FOC_CURRENT_TEST_REF_LIMIT_A;

/* Command mirrors; no default run target is installed. */
volatile float foc_speed_target_rpm = 0.0f;
volatile float foc_speed_ref_rpm = 0.0f;
volatile float foc_speed_feedback_rpm = 0.0f;
volatile float foc_speed_iq_limit_a = 0.0f;
/* Retained for old Watch layouts; ignored and cleared, never a command. */
volatile int8_t foc_speed_step_command = 0;

/* State 2 is a temporary resolver/pole-pair commissioning mode.  The
   electrical command is generated with the candidate pole-pair count while
   AD2S1210 supplies mechanical rpm (its 4X resolver ratio is already removed
   in AD2S1210_VelocityToMechanicalRPM). */
volatile float foc_open_loop_test_speed_rpm = 50.0f;
volatile float foc_open_loop_test_pole_pairs = MOTOR_POLE_PAIRS;
volatile float foc_open_loop_electrical_rpm = 0.0f;
volatile float foc_pole_pair_estimate_raw = 0.0f;
volatile float foc_pole_pair_estimate = 0.0f;
volatile uint8_t foc_pole_pair_estimate_valid = 0U;

static float FOC_Direction(void)
{
    return (foc_resolver_direction < 0.0f) ? -1.0f : 1.0f;
}

static float FOC_Abs(float value)
{
    return (value < 0.0f) ? -value : value;
}

static void FOC_ResetCurrentPI(void)
{
    FOC_PI_Reset(&foc_control.d);
    FOC_PI_Reset(&foc_control.q);
}

static void FOC_ResetSpeedPI(void)
{
    FOC_PI_Reset(&foc_control.speed);
}

static void FOC_ResetPolePairEstimator(void)
{
    runtime.pole_estimate_stable_ms = 0U;
    runtime.pole_estimate_last_speed_rpm = 0.0f;
    foc_pole_pair_estimate_raw = 0.0f;
    foc_pole_pair_estimate = 0.0f;
    foc_pole_pair_estimate_valid = 0U;
}

/* PWM output ------------------------------------------------------------ */

static void FOC_WriteDuty(float du, float dv, float dw)
{
    uint32_t arr = __HAL_TIM_GET_AUTORELOAD(&htim1);
    uint32_t ccr1;
    uint32_t ccr2;
    uint32_t ccr3;

    du = Value_Limit(du, FOC_DUTY_MAX, FOC_DUTY_MIN);
    dv = Value_Limit(dv, FOC_DUTY_MAX, FOC_DUTY_MIN);
    dw = Value_Limit(dw, FOC_DUTY_MAX, FOC_DUTY_MIN);

    ccr1 = (uint32_t)((float)(arr + 1U) * du);
    ccr2 = (uint32_t)((float)(arr + 1U) * dv);
    ccr3 = (uint32_t)((float)(arr + 1U) * dw);

    if (ccr1 > arr) ccr1 = arr;
    if (ccr2 > arr) ccr2 = arr;
    if (ccr3 > arr) ccr3 = arr;

    __HAL_TIM_SET_COMPARE(&htim1, TIM_CHANNEL_1, ccr1);
    __HAL_TIM_SET_COMPARE(&htim1, TIM_CHANNEL_2, ccr2);
    __HAL_TIM_SET_COMPARE(&htim1, TIM_CHANNEL_3, ccr3);
}

static void FOC_WritePhaseDuty(const FOC_PhaseDuty *duty)
{
    /* Watch shows logical U/V/W before board mapping and CCR limits. */
    foc_du = duty->u;
    foc_dv = duty->v;
    foc_dw = duty->w;
#if MOTOR_SWAP_VW
    FOC_WriteDuty(duty->u, duty->w, duty->v);
#else
    FOC_WriteDuty(duty->u, duty->v, duty->w);
#endif
}

/* Startup and disarm ----------------------------------------------------- */

static void FOC_ClearCommand(void)
{
    command.run = 0U;
    command.speed_rpm = 0.0f;
    command.iq_limit_a = 0.0f;
    foc_run_request = 0U;
}

/* Shared by init, STOP and idle slow ticks. An idle tick does not write CCR. */
static void FOC_ResetMotion(void)
{
    runtime.run_was_requested = 0U;
    runtime.align_ms_left = FOC_ALIGN_TIME_MS;
    runtime.ramped_speed_ref_rpm = 0.0f;
    foc_aligning = 0U;
    foc_speed_ref_rpm = 0.0f;
    foc_current_rpm = 0.0f;
    foc_open_loop_electrical_rpm = 0.0f;
    foc_iq_ref_a = 0.0f;
    foc_uq_ff = 0.0f;
    FOC_ResetCurrentPI();
    FOC_ResetSpeedPI();
}

void OpenFOC_Init(void)
{
    feedback.resolver_angle_rad = 0.0f;
    feedback.resolver_speed_rpm = 0.0f;
    feedback.id_a = 0.0f;
    feedback.iq_a = 0.0f;
    feedback.motion_valid = 0U;
    feedback.current_valid = 0U;
    runtime.theta_e = 0.0f;
    runtime.open_loop_theta_e = 0.0f;
    runtime.enable = 1U;
    foc_control_state_request = FOC_CONTROL_CURRENT_LOOP;
    foc_control_state_active = FOC_CONTROL_CURRENT_LOOP;
    FOC_ClearCommand();
    FOC_ResetMotion();
    FOC_ResetPolePairEstimator();
    FOC_WriteDuty(0.5f, 0.5f, 0.5f);
}

void OpenFOC_Stop(void)
{
    /* Restartable disarm, including when STOP falls between two slow ticks. */
    FOC_ClearCommand();
    foc_speed_target_rpm = 0.0f;
    foc_speed_iq_limit_a = 0.0f;
    foc_speed_step_command = 0;
    FOC_ResetMotion();
    FOC_WriteDuty(0.5f, 0.5f, 0.5f);
}

/* Command and feedback handoff ------------------------------------------ */

FOC_RunPhase OpenFOC_GetRunPhase(void)
{
    /* A preloaded alignment duration while idle is not active alignment.
     * No second writable state is introduced; TIM1 owns both private inputs. */
    if (command.run == 0U) return FOC_PHASE_IDLE;
    return (runtime.align_ms_left != 0U) ? FOC_PHASE_ALIGNING : FOC_PHASE_CLOSED_LOOP;
}

void OpenFOC_ApplyCommand(const AxisCommandFrame *frame)
{
    if (frame == NULL)
    {
        if (command.run != 0U) OpenFOC_Stop();
    }
    else
    {
        if (command.run == 0U)
        {
            /* START immediately establishes a fresh alignment, even if the
             * next 1 ms divider boundary has not arrived yet. */
            runtime.run_was_requested = 0U;
            runtime.align_ms_left = FOC_ALIGN_TIME_MS;
        }
        command.speed_rpm = frame->speed_target_rpm;
        command.iq_limit_a = frame->iq_limit_a;
        command.run = 1U;
        foc_control_state_active = FOC_CONTROL_SPEED_CURRENT_LOOP;
    }
    foc_run_request = command.run;
    foc_control_state_request = FOC_CONTROL_SPEED_CURRENT_LOOP;
    foc_speed_target_rpm = command.speed_rpm;
    foc_speed_iq_limit_a = command.iq_limit_a;
    foc_speed_step_command = 0;
    /* Also refresh an already-idle NULL command; Watch is not the authority. */
    foc_aligning = (uint8_t)(OpenFOC_GetRunPhase() == FOC_PHASE_ALIGNING);
}

void OpenFOC_EnforceCommandLimit(void)
{
    /* Called each fast cycle AFTER the optional slow PI, BEFORE current PI.
     * This clamps requested Iq, not measured phase current or alignment Id. */
    float limit = command.run != 0U ? command.iq_limit_a : 0.0f;
    foc_iq_ref_a = AxisCommand_ClampIq(foc_iq_ref_a, limit);
    foc_control.speed.output = AxisCommand_ClampIq(foc_control.speed.output, limit);
    foc_control.speed.integral = AxisCommand_ClampIq(foc_control.speed.integral, limit);
}

void OpenFOC_SetVoltageNorm(float voltage_norm)
{
    OpenFOC_SetUqVoltageNorm(voltage_norm);
}

void OpenFOC_SetUqVoltageNorm(float uq_norm)
{
    foc_current_loop_uq_ff_norm = Value_Limit(uq_norm, FOC_U_LIMIT, 0.0f);
    foc_uq_open_loop_norm = foc_current_loop_uq_ff_norm;
}

static void FOC_UpdateElectricalAngle(void)
{
    runtime.theta_e = Value_normalize(FOC_Direction() * feedback.resolver_angle_rad *
                                      FOC_POLE_PAIR_RATIO + foc_theta_offset_rad);
    foc_theta = runtime.theta_e;
}

void OpenFOC_SetRotorFeedback(float resolver_angle_rad,
                              float resolver_speed_rpm,
                              uint8_t valid)
{
    float speed_direction =
        (foc_speed_feedback_direction < 0.0f) ? -1.0f : 1.0f;

    feedback.resolver_angle_rad = resolver_angle_rad;
    feedback.resolver_speed_rpm = resolver_speed_rpm;
    feedback.motion_valid = valid;
    foc_speed_feedback_rpm = speed_direction * feedback.resolver_speed_rpm;

    /* In state 2, foc_theta must remain the commanded open-loop field angle;
       resolver position is observed only and must not overwrite that angle. */
    if (foc_control_state_active != FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
    {
        FOC_UpdateElectricalAngle();
    }
}

void OpenFOC_SetIdFeedback(float id_a, uint8_t valid)
{
    feedback.id_a = id_a;
    feedback.current_valid = valid;
}

void OpenFOC_SetCurrentFeedback(float id_a, float iq_a, uint8_t valid)
{
    feedback.id_a = id_a;
    feedback.iq_a = iq_a;
    feedback.current_valid = valid;
}

/* Slow control: every 20 TIM1 ticks ------------------------------------ */

static void FOC_EnterMode(FOC_ControlState mode, float initial_angle)
{
    foc_control_state_active = mode;
    FOC_ResetCurrentPI();
    FOC_ResetSpeedPI();
    if (mode == FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
    {
        runtime.ramped_speed_ref_rpm = 0.0f;
        runtime.open_loop_theta_e = 0.0f;
        FOC_ResetPolePairEstimator();
    }
    else
    {
        runtime.ramped_speed_ref_rpm = foc_speed_feedback_rpm;
        runtime.open_loop_theta_e = initial_angle;
    }
}

static void FOC_BeginRun(FOC_ControlState mode)
{
    runtime.run_was_requested = 1U;
    FOC_EnterMode(mode, 0.0f);
    /* Only the legacy open-loop test skips alignment. */
    runtime.align_ms_left = (mode == FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST) ?
                            0U : FOC_ALIGN_TIME_MS;
}

static void FOC_FinishAlignment(void)
{
    if (foc_control_state_active == FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
    {
        runtime.theta_e = 0.0f;
        foc_theta = 0.0f;
        runtime.ramped_speed_ref_rpm = 0.0f;
    }
    else
    {
        if (foc_auto_calibrate_offset != 0U)
        {
            foc_theta_offset_rad = Value_normalize(
                -FOC_Direction() * feedback.resolver_angle_rad * FOC_POLE_PAIR_RATIO);
        }
        FOC_UpdateElectricalAngle();
        runtime.ramped_speed_ref_rpm = foc_speed_feedback_rpm;
    }
    runtime.open_loop_theta_e = 0.0f;
    foc_aligning = 0U;
}

static void FOC_StepAlignment(void)
{
    runtime.align_ms_left--;
    foc_aligning = 1U;
    foc_iq_ref_a = 0.0f;
    foc_uq_ff = 0.0f;
    foc_open_loop_electrical_rpm = 0.0f;
    if (runtime.align_ms_left == 0U)
    {
        FOC_FinishAlignment();
    }
}

static void FOC_RampSpeed(float target_rpm)
{
    if (runtime.ramped_speed_ref_rpm < target_rpm)
    {
        runtime.ramped_speed_ref_rpm += FOC_SPEED_RAMP_RPM_PER_MS;
        if (runtime.ramped_speed_ref_rpm > target_rpm)
        {
            runtime.ramped_speed_ref_rpm = target_rpm;
        }
    }
    else if (runtime.ramped_speed_ref_rpm > target_rpm)
    {
        runtime.ramped_speed_ref_rpm -= FOC_SPEED_RAMP_RPM_PER_MS;
        if (runtime.ramped_speed_ref_rpm < target_rpm)
        {
            runtime.ramped_speed_ref_rpm = target_rpm;
        }
    }
    foc_speed_ref_rpm = runtime.ramped_speed_ref_rpm;
    foc_current_rpm = runtime.ramped_speed_ref_rpm;
}

static void FOC_RunSpeedLoop(void)
{
    float iq_limit = FOC_Abs(command.iq_limit_a);

    FOC_RampSpeed(command.speed_rpm);
    foc_open_loop_electrical_rpm = 0.0f;
    if (iq_limit <= 0.0f)
    {
        FOC_ResetSpeedPI();
    }
    else
    {
        FOC_PI_Run(&foc_control.speed, foc_speed_ref_rpm - foc_speed_feedback_rpm,
                   FOC_SPEED_TS, iq_limit, iq_limit);
    }
    foc_iq_ref_a = foc_control.speed.output;
    foc_uq_ff = 0.0f;
}

/* Legacy commissioning paths. No new command or mode selection is exposed. */
static void FOC_UpdatePolePairEstimator(void)
{
    float mechanical_rpm = FOC_Abs(foc_speed_feedback_rpm);
    float electrical_rpm = FOC_Abs(foc_open_loop_electrical_rpm);
    float target_error = FOC_Abs(runtime.ramped_speed_ref_rpm -
                                 foc_open_loop_test_speed_rpm);
    float speed_step = FOC_Abs(mechanical_rpm -
                               runtime.pole_estimate_last_speed_rpm);
    float estimate;
    uint16_t nearest_integer;

    runtime.pole_estimate_last_speed_rpm = mechanical_rpm;

    if ((feedback.motion_valid == 0U) ||
        (mechanical_rpm < FOC_POLE_EST_MIN_SPEED_RPM) ||
        (target_error > FOC_POLE_EST_TARGET_BAND_RPM) ||
        ((runtime.pole_estimate_stable_ms != 0U) &&
         (speed_step > FOC_POLE_EST_SPEED_STEP_RPM)))
    {
        runtime.pole_estimate_stable_ms = 0U;
        foc_pole_pair_estimate_valid = 0U;
        return;
    }

    /* p_motor = electrical speed / mechanical speed.  For the default test:
       50 rpm * 4 candidate pole pairs = 200 electrical rpm; 200 / 50 = 4. */
    estimate = electrical_rpm / mechanical_rpm;
    foc_pole_pair_estimate_raw = estimate;

    if (runtime.pole_estimate_stable_ms == 0U)
    {
        foc_pole_pair_estimate = estimate;
    }
    else
    {
        foc_pole_pair_estimate += FOC_POLE_EST_FILTER_ALPHA *
                                  (estimate - foc_pole_pair_estimate);
    }

    if (runtime.pole_estimate_stable_ms < FOC_POLE_EST_VALID_TIME_MS)
    {
        runtime.pole_estimate_stable_ms++;
    }
    if (runtime.pole_estimate_stable_ms >= FOC_POLE_EST_VALID_TIME_MS)
    {
        nearest_integer = (uint16_t)(foc_pole_pair_estimate + 0.5f);
        foc_pole_pair_estimate_valid =
            (FOC_Abs(foc_pole_pair_estimate - (float)nearest_integer) <=
             FOC_POLE_EST_INTEGER_BAND) ? 1U : 0U;
    }
}

static void FOC_RunResolverTest(void)
{
    FOC_RampSpeed(foc_open_loop_test_speed_rpm);
    foc_open_loop_electrical_rpm = runtime.ramped_speed_ref_rpm *
                                   FOC_Abs(foc_open_loop_test_pole_pairs);
    foc_iq_ref_a = 0.0f;
    foc_uq_ff = foc_uq_open_loop_norm;
    FOC_ResetCurrentPI();
    FOC_ResetSpeedPI();
    FOC_UpdatePolePairEstimator();
}

static void FOC_SetTestCurrent(void)
{
    float limit = FOC_Abs(foc_current_test_ref_limit_a);
    FOC_ResetSpeedPI();
    foc_speed_ref_rpm = 0.0f;
    foc_current_rpm = 0.0f;
    foc_open_loop_electrical_rpm = 0.0f;
    foc_iq_ref_a = Value_Limit(foc_current_loop_iq_ref_a, limit, -limit);
    foc_uq_ff = foc_current_loop_uq_ff_norm;
}

void OpenFOC_Ramp_1ms(void)
{
    /* Validated frames currently select only the cascaded speed/current loop. */
    const FOC_ControlState requested_state = FOC_CONTROL_SPEED_CURRENT_LOOP;
    if (runtime.enable == 0U) return;
    foc_speed_step_command = 0;

    if (command.run == 0U)
    {
        FOC_ResetMotion();
        return;
    }
    if (runtime.run_was_requested == 0U)
    {
        FOC_BeginRun(requested_state);
    }
    if (runtime.align_ms_left > 0U)
    {
        FOC_StepAlignment();
        /* The last alignment tick releases fast PI. Speed PI waits one tick. */
        return;
    }

    foc_aligning = 0U;
    if (requested_state != foc_control_state_active)
    {
        FOC_EnterMode(requested_state, runtime.theta_e);
    }
    switch (foc_control_state_active)
    {
        case FOC_CONTROL_SPEED_CURRENT_LOOP:      FOC_RunSpeedLoop();    break;
        case FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST: FOC_RunResolverTest(); break;
        default:                                  FOC_SetTestCurrent();  break;
    }
}

void OpenFOC_Run_1ms(void)
{
    OpenFOC_Ramp_1ms();
}

/* Fast control: produce one normalized dq voltage per valid TIM1 tick. */

static void FOC_AlignmentVoltage(FOC_DqVoltage *voltage)
{
    FOC_ResetCurrentPI();
    runtime.theta_e = 0.0f;
    foc_theta = 0.0f;
    voltage->ud = Value_Limit(foc_align_u_norm, FOC_ALIGN_U_MAX, 0.0f);
    voltage->uq = 0.0f;
}

static void FOC_OpenLoopVoltage(FOC_DqVoltage *voltage)
{
    FOC_ResetCurrentPI();
    runtime.open_loop_theta_e = Value_normalize(
        runtime.open_loop_theta_e + foc_open_loop_electrical_rpm *
        (XMATH_TWO_PI / 60.0f) * FOC_CURRENT_TS);
    runtime.theta_e = runtime.open_loop_theta_e;
    foc_theta = runtime.theta_e;
    voltage->ud = 0.0f;
    voltage->uq = foc_uq_open_loop_norm;
}

/* The fast entry has already checked this tick's current feedback. */
static void FOC_RunCurrentLoop(FOC_DqVoltage *voltage)
{
    float u_limit = Value_Limit(FOC_Abs(foc_current_pi_u_limit_norm),
                                FOC_U_LIMIT, 0.0f);
    float i_limit = Value_Limit(FOC_Abs(foc_current_pi_i_limit_norm),
                                FOC_U_LIMIT, 0.0f);
    float id_reference = foc_id_ref_a;

    if (foc_control_state_active == FOC_CONTROL_CURRENT_LOOP)
    {
        float limit = FOC_Abs(foc_current_test_ref_limit_a);
        id_reference = Value_Limit(id_reference, limit, -limit);
    }
    FOC_PI_Run(&foc_control.d, id_reference - feedback.id_a,
               FOC_CURRENT_TS, u_limit, i_limit);
    FOC_PI_Run(&foc_control.q, foc_iq_ref_a - feedback.iq_a,
               FOC_CURRENT_TS, u_limit, i_limit);
    voltage->ud = foc_control.d.output;
    voltage->uq = foc_uq_ff + foc_control.q.output;
}

/* Inverse Park and centered three-phase modulation. No register access. */
static void FOC_DqToDuty(const FOC_DqVoltage *voltage, float angle,
                         FOC_PhaseDuty *duty)
{
    float ud = Value_Limit(voltage->ud, FOC_U_LIMIT, -FOC_U_LIMIT);
    float uq = Value_Limit(voltage->uq, FOC_U_LIMIT, -FOC_U_LIMIT);
    float sin_e;
    float cos_e;
    float u_alpha;
    float u_beta;
    float ua;
    float ub;
    float uc;
    float u_max;
    float u_min;
    float offset;

    fast_sin_cos(angle, &sin_e, &cos_e);
    ipark(&u_alpha, &u_beta, ud, uq, sin_e, cos_e);

    ua = u_alpha;
    ub = -0.5f * u_alpha + XMATH_SQRT3_BY_2 * u_beta;
    uc = -0.5f * u_alpha - XMATH_SQRT3_BY_2 * u_beta;

    u_max = ua;
    if (ub > u_max) u_max = ub;
    if (uc > u_max) u_max = uc;
    u_min = ua;
    if (ub < u_min) u_min = ub;
    if (uc < u_min) u_min = uc;

    offset = 0.5f - 0.5f * (u_max + u_min);
    duty->u = ua + offset;
    duty->v = ub + offset;
    duty->w = uc + offset;
}

void OpenFOC_Run_20kHz(void)
{
    FOC_DqVoltage voltage;
    FOC_PhaseDuty duty;

    if ((runtime.enable == 0U) || (command.run == 0U) ||
        (feedback.current_valid == 0U))
    {
        foc_du = 0.5f;
        foc_dv = 0.5f;
        foc_dw = 0.5f;
        FOC_WriteDuty(0.5f, 0.5f, 0.5f);
        return;
    }

    if (runtime.align_ms_left > 0U)
    {
        FOC_AlignmentVoltage(&voltage);
    }
    else if (foc_control_state_active == FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
    {
        FOC_OpenLoopVoltage(&voltage);
    }
    else
    {
        FOC_UpdateElectricalAngle();
        FOC_RunCurrentLoop(&voltage);
    }

    FOC_DqToDuty(&voltage, runtime.theta_e, &duty);
    FOC_WritePhaseDuty(&duty);
}
