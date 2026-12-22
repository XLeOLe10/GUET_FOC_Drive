#include "foc_pi.h"
#include "Xmath.h"

void FOC_PI_Reset(volatile FOC_PI *pi)
{
    pi->integral = 0.0f;
    pi->output = 0.0f;
}

void FOC_PI_Run(volatile FOC_PI *pi, float error, float dt_s,
                float output_limit, float integral_limit)
{
    float output = pi->kp * error + pi->integral;

    /* Preserve conditional integration, including equality at each rail.
     * An error that drives a saturated output back inside may integrate. */
    if ((output < output_limit && output > -output_limit) ||
        (output >= output_limit && error < 0.0f) ||
        (output <= -output_limit && error > 0.0f))
    {
        pi->integral += pi->ki * dt_s * error;
        pi->integral = Value_Limit(pi->integral, integral_limit, -integral_limit);
        output = pi->kp * error + pi->integral;
    }

    pi->output = Value_Limit(output, output_limit, -output_limit);
}
