#include "foc_method.h"
#include "foc_config.h"
#include "foc_identify.h"
#include "motor_config.h"
#include "Xmath.h"
#include <stddef.h>

static float FOC_Direction(FOC_Handle *f)
{
    return (f->config.angle_direction < 0.0f) ? -1.0f : 1.0f;
}

void FOC_ResetCurrentPI(FOC_Handle *f)
{
    FOC_PI_Reset(&f->control.d);
    FOC_PI_Reset(&f->control.q);
}

void FOC_ResetSpeedPI(FOC_Handle *f)
{
    FOC_PI_Reset(&f->control.speed);
}

static void FOC_UpdateElectricalAngle(FOC_Handle *f)
{
    f->runtime.theta_e = Value_normalize(
        FOC_Direction(f) * f->feedback.resolver_angle_rad * FOC_POLE_PAIR_RATIO
        + f->config.theta_offset_rad);
}

void FOC_SetRotor(FOC_Handle *f, float angle, float rpm, uint8_t valid)
{
    float direction = (f->config.speed_direction < 0.0f) ? -1.0f : 1.0f;
    f->feedback.resolver_angle_rad = angle;
    f->feedback.speed_rpm = direction * rpm;
    f->feedback.motion_valid = valid;
    if (f->runtime.mode != FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
        FOC_UpdateElectricalAngle(f);
}

void FOC_TransformCurrent(FOC_Handle *f, const CurrentFeedback *sample)
{
    FOC_Feedback *fb = &f->feedback;
    fb->current_valid = (uint8_t)(sample != NULL);
    if (sample == NULL) return;

    fb->sample_angle = f->runtime.theta_e;
    clarke(&fb->alpha_a, &fb->beta_a, sample->ia, sample->ib);
    fast_sin_cos(fb->sample_angle, &fb->sine, &fb->cosine);
    park(&fb->id_a, &fb->iq_a, fb->alpha_a, fb->beta_a, fb->sine, fb->cosine);
}

static void FOC_EnterSpeedMode(FOC_Handle *f, float initial_angle)
{
    f->runtime.mode = FOC_CONTROL_SPEED_CURRENT_LOOP;
    FOC_ResetCurrentPI(f);
    FOC_ResetSpeedPI(f);
    f->runtime.ramped_speed_ref_rpm = f->feedback.speed_rpm;
    f->runtime.open_loop_theta_e = initial_angle;
}

void FOC_BeginAlignment(FOC_Handle *f)
{
    FOC_EnterSpeedMode(f, 0.0f);
}

void FOC_FinishAlignment(FOC_Handle *f)
{
    if (f->runtime.mode == FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
    {
        f->runtime.theta_e = 0.0f;
        f->runtime.ramped_speed_ref_rpm = 0.0f;
    }
    else
    {
        if (f->config.auto_calibrate_offset != 0U)
        {
            f->config.theta_offset_rad = Value_normalize(
                -FOC_Direction(f) * f->feedback.resolver_angle_rad * FOC_POLE_PAIR_RATIO);
        }
        FOC_UpdateElectricalAngle(f);
        f->runtime.ramped_speed_ref_rpm = f->feedback.speed_rpm;
    }
    f->runtime.open_loop_theta_e = 0.0f;
}

void FOC_RampSpeed(FOC_Handle *f, float target_rpm)
{
    if (f->runtime.ramped_speed_ref_rpm < target_rpm)
    {
        f->runtime.ramped_speed_ref_rpm += FOC_SPEED_STEP_RPM;
        if (f->runtime.ramped_speed_ref_rpm > target_rpm)
        {
            f->runtime.ramped_speed_ref_rpm = target_rpm;
        }
    }
    else if (f->runtime.ramped_speed_ref_rpm > target_rpm)
    {
        f->runtime.ramped_speed_ref_rpm -= FOC_SPEED_STEP_RPM;
        if (f->runtime.ramped_speed_ref_rpm < target_rpm)
        {
            f->runtime.ramped_speed_ref_rpm = target_rpm;
        }
    }
    f->reference.speed_rpm = f->runtime.ramped_speed_ref_rpm;
}

void FOC_RunSpeedLoop(FOC_Handle *f)
{
    float iq_limit = Value_fabsf(f->command.iq_limit_a);

    /* The command port authorizes speed mode only. */
    if (f->runtime.mode != FOC_CONTROL_SPEED_CURRENT_LOOP)
        FOC_EnterSpeedMode(f, f->runtime.theta_e);
    FOC_RampSpeed(f, f->command.speed_rpm);
    f->identify.electrical_rpm = 0.0f;
    if (iq_limit <= 0.0f)
    {
        FOC_ResetSpeedPI(f);
    }
    else
    {
        FOC_PI_Run(&f->control.speed, f->reference.speed_rpm - f->feedback.speed_rpm,
                   FOC_SPEED_TS, iq_limit, iq_limit);
    }
    f->reference.iq_a = f->control.speed.output;
    f->reference.uq_ff = 0.0f;
}

static void FOC_AlignmentVoltage(FOC_Handle *f, FOC_DqVoltage *voltage)
{
    FOC_ResetCurrentPI(f);
    f->runtime.theta_e = 0.0f;
    voltage->ud = Value_Limit(f->config.align_u, FOC_ALIGN_U_MAX, 0.0f);
    voltage->uq = 0.0f;
}

static void FOC_RunCurrentLoop(FOC_Handle *f, FOC_DqVoltage *voltage)
{
    float u_limit = Value_Limit(Value_fabsf(f->config.voltage_limit),
                                FOC_U_LIMIT, 0.0f);
    float i_limit = Value_Limit(Value_fabsf(f->config.integral_limit),
                                FOC_U_LIMIT, 0.0f);
    float id_reference = f->reference.id_a;

    if (f->runtime.mode == FOC_CONTROL_CURRENT_LOOP)
    {
        float limit = Value_fabsf(f->identify.current_limit_a);
        id_reference = Value_Limit(id_reference, limit, -limit);
    }
    FOC_PI_Run(&f->control.d, id_reference - f->feedback.id_a,
               FOC_CURRENT_TS, u_limit, i_limit);
    FOC_PI_Run(&f->control.q, f->reference.iq_a - f->feedback.iq_a,
               FOC_CURRENT_TS, u_limit, i_limit);
    voltage->ud = f->control.d.output;
    voltage->uq = f->reference.uq_ff + f->control.q.output;
}

/* TIM1 supplies a fresh sample before every active fast tick. Alignment
 * and resolver commissioning can use a different output angle. */
void FOC_CalculateDuty(FOC_Handle *f, uint8_t align)
{
    FOC_DqVoltage voltage;
    float alpha, beta;
    float sine = f->feedback.sine;
    float cosine = f->feedback.cosine;

    if (align != 0U)
        FOC_AlignmentVoltage(f, &voltage);
    else if (f->runtime.mode == FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST)
        FOC_OpenLoopVoltage(f, &voltage);
    else
        FOC_RunCurrentLoop(f, &voltage);

    if (f->runtime.theta_e != f->feedback.sample_angle)
        fast_sin_cos(f->runtime.theta_e, &sine, &cosine);
    voltage.ud = Value_Limit(voltage.ud, FOC_U_LIMIT, -FOC_U_LIMIT);
    voltage.uq = Value_Limit(voltage.uq, FOC_U_LIMIT, -FOC_U_LIMIT);
    ipark(&alpha, &beta, voltage.ud, voltage.uq, sine, cosine);
    SVPWM(alpha, beta, &f->output.u, &f->output.v, &f->output.w);
}
