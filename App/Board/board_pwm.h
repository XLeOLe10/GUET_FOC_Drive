#ifndef BOARD_PWM_H
#define BOARD_PWM_H

/* Logical U/V/W duty ratios before phase mapping and clamping. Synchronous
 * write from startup or TIM1 only. Does not start PWM or change EN/MOE. */
void BoardPWM_WriteDuty(float du, float dv, float dw);

#endif
