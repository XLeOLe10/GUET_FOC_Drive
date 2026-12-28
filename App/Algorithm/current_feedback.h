#ifndef CURRENT_FEEDBACK_H
#define CURRENT_FEEDBACK_H

#include <stdint.h>
#include "drive_diagnostics.h"

typedef struct { uint16_t u, v, w, bus; } CurrentRaw;
typedef struct {
    float ia, ib, ic, vbus;
#if DRIVE_DIAGNOSTICS_ENABLE
    float ia_adc;
#endif
} CurrentFeedback;

void CurrentFeedback_Init(void);
uint8_t CurrentFeedback_IsReady(void);
/* Runtime in TIM1, one non-null borrowed frame of 12-bit ADC codes.
 * Update private calibration/current only, no hardware. NULL through the
 * last offset sample, then borrowed phase currents [A] and bus [V] until
 * next call. Optional U measurement and frame count have no control role. */
const CurrentFeedback *CurrentFeedback_Process(const CurrentRaw *raw);

#endif
