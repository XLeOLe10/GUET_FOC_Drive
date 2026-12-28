#ifndef BOARD_PWM_H
#define BOARD_PWM_H

#include <stdint.h>
#include "board_config.h"

/* Runtime init, main only, after MX_TIM1_Init. No arguments or writes.
 * Return CPU cycles per full center-aligned period, using this board's
 * equal TIM1 and core clocks. Requires the fixed valid CubeMX settings. */
uint32_t BoardPWM_PeriodCycles(void);

/* Runtime startup, appTask only, once after ADC arming. No arguments/results.
 * StartTrigger arms CH4, keeps EN low and leaves MOE clear. Ordinary HAL
 * startup transiently sets MOE and starts the timer. Bench only sets CC4E.
 * StartUpdateIRQ enables update IRQ and counting AFTER Runtime publishes
 * readiness. Both own TIM1 startup state. HAL errors shut down via Fatal. */
void BoardPWM_StartTrigger(void);
void BoardPWM_StartUpdateIRQ(void);

#if (BOARD_POWER_STAGE_MODE != BOARD_POWER_STAGE_DISABLED)
/* axisTask only, once after calibration with EN inactive, before publishing
 * readiness. No arguments/results. Starts CH1-3 and complements, clears MOE
 * before switching pins to AF1. HAL errors shut down via Fatal. Caller must
 * recheck faults under PRIMASK after this interruptible hardware sequence. */
void BoardPWM_PreparePower(void);
#endif

/* Main initialization or TIM1 only. Finite U/V/W ratios for this update,
 * clamped to 5-95% after phase mapping. Writes CCR1-3, no return value,
 * no CH4, EN or MOE changes. Reject invalid inputs before calling. */
void BoardPWM_WriteDuty(float du, float dv, float dw);

#endif
