#ifndef FOC_IDENTIFY_H
#define FOC_IDENTIFY_H

#include "foc_types.h"

#define FOC_POLE_EST_MIN_SPEED_RPM    5.0f
#define FOC_POLE_EST_TARGET_BAND_RPM  0.5f
#define FOC_POLE_EST_SPEED_STEP_RPM   2.0f
#define FOC_POLE_EST_INTEGER_BAND     0.25f
#define FOC_POLE_EST_FILTER_ALPHA     0.01f
#define FOC_POLE_EST_VALID_TIME_MS    1000U

void FOC_ResetPolePairEstimator(FOC_Handle *f);
void FOC_RunResolverTest(FOC_Handle *f);
void FOC_SetTestCurrent(FOC_Handle *f);
void FOC_OpenLoopVoltage(FOC_Handle *f, FOC_DqVoltage *voltage);

#endif
