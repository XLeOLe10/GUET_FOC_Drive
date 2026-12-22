#include "foc_identify.h"
#include "foc_method.h"
#include "foc_config.h"
#include "Xmath.h"

/* Commissioning only. No new command mode is accepted. */
void FOC_ResetPolePairEstimator(FOC_Handle *f)
{
    f->identify.stable_ms = 0U;
    f->identify.last_speed_rpm = 0.0f;
    f->identify.estimate_raw = 0.0f;
    f->identify.estimate = 0.0f;
    f->identify.valid = 0U;
}

static void FOC_UpdatePolePairEstimator(FOC_Handle *f)
{
    float mechanical_rpm = Value_fabsf(f->feedback.speed_rpm);
    float electrical_rpm = Value_fabsf(f->identify.electrical_rpm);
    float target_error = Value_fabsf(f->runtime.ramped_speed_ref_rpm -
                                     f->identify.test_speed_rpm);
    float speed_step = Value_fabsf(mechanical_rpm -
                                   f->identify.last_speed_rpm);
    float estimate;
    uint16_t nearest_integer;

    f->identify.last_speed_rpm = mechanical_rpm;

    if ((f->feedback.motion_valid == 0U) ||
        (mechanical_rpm < FOC_POLE_EST_MIN_SPEED_RPM) ||
        (target_error > FOC_POLE_EST_TARGET_BAND_RPM) ||
        ((f->identify.stable_ms != 0U) &&
         (speed_step > FOC_POLE_EST_SPEED_STEP_RPM)))
    {
        f->identify.stable_ms = 0U;
        f->identify.valid = 0U;
        return;
    }

    /* p_motor = electrical speed / mechanical speed.  For the default test:
       50 rpm * 4 candidate pole pairs = 200 electrical rpm; 200 / 50 = 4. */
    estimate = electrical_rpm / mechanical_rpm;
    f->identify.estimate_raw = estimate;

    if (f->identify.stable_ms == 0U)
    {
        f->identify.estimate = estimate;
    }
    else
    {
        f->identify.estimate += FOC_POLE_EST_FILTER_ALPHA *
                                (estimate - f->identify.estimate);
    }

    if (f->identify.stable_ms < FOC_POLE_EST_VALID_TIME_MS)
    {
        f->identify.stable_ms++;
    }
    if (f->identify.stable_ms >= FOC_POLE_EST_VALID_TIME_MS)
    {
        nearest_integer = (uint16_t)(f->identify.estimate + 0.5f);
        f->identify.valid =
            (Value_fabsf(f->identify.estimate - (float)nearest_integer) <=
             FOC_POLE_EST_INTEGER_BAND) ? 1U : 0U;
    }
}

void FOC_RunResolverTest(FOC_Handle *f)
{
    FOC_RampSpeed(f, f->identify.test_speed_rpm);
    f->identify.electrical_rpm = f->runtime.ramped_speed_ref_rpm *
                                Value_fabsf(f->identify.test_pole_pairs);
    f->reference.iq_a = 0.0f;
    f->reference.uq_ff = f->identify.open_loop_uq;
    FOC_ResetCurrentPI(f);
    FOC_ResetSpeedPI(f);
    FOC_UpdatePolePairEstimator(f);
}

void FOC_SetTestCurrent(FOC_Handle *f)
{
    float limit = Value_fabsf(f->identify.current_limit_a);
    FOC_ResetSpeedPI(f);
    f->reference.speed_rpm = 0.0f;
    f->identify.electrical_rpm = 0.0f;
    f->reference.iq_a = Value_Limit(f->identify.test_iq_a, limit, -limit);
    f->reference.uq_ff = f->identify.test_uq_ff;
}

void FOC_OpenLoopVoltage(FOC_Handle *f, FOC_DqVoltage *voltage)
{
    FOC_ResetCurrentPI(f);
    f->runtime.open_loop_theta_e = Value_normalize(
        f->runtime.open_loop_theta_e + f->identify.electrical_rpm *
        (XMATH_TWO_PI / 60.0f) * FOC_CURRENT_TS);
    f->runtime.theta_e = f->runtime.open_loop_theta_e;
    voltage->ud = 0.0f;
    voltage->uq = f->identify.open_loop_uq;
}
