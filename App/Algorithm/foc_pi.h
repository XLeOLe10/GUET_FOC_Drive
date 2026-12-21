#ifndef FOC_PI_H
#define FOC_PI_H

/* One instance per loop. Integral and output use the same units. */
typedef struct
{
    float kp;
    float ki;
    float integral;
    float output;
} FOC_PI;

void FOC_PI_Reset(volatile FOC_PI *pi);

/* The caller supplies the period in seconds and nonnegative limits for
 * this sample. Changing the limit must not change any other controller. */
void FOC_PI_Run(volatile FOC_PI *pi, float error, float dt_s,
                float output_limit, float integral_limit);

#endif
