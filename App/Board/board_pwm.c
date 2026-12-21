#include "board_pwm.h"
#include "motor_config.h"
#include "tim.h"
#include "Xmath.h"

#define PWM_DUTY_MIN 0.05f
#define PWM_DUTY_MAX 0.95f

void BoardPWM_WriteDuty(float du, float dv, float dw)
{
    uint32_t arr = __HAL_TIM_GET_AUTORELOAD(&htim1);
    uint32_t ccr1;
    uint32_t ccr2;
    uint32_t ccr3;

#if MOTOR_SWAP_VW
    float temp = dv;
    dv = dw;
    dw = temp;
#endif

    du = Value_Limit(du, PWM_DUTY_MAX, PWM_DUTY_MIN);
    dv = Value_Limit(dv, PWM_DUTY_MAX, PWM_DUTY_MIN);
    dw = Value_Limit(dw, PWM_DUTY_MAX, PWM_DUTY_MIN);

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
