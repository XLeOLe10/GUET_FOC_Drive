#include "board_pwm.h"
#include "board_safety.h"
#include "motor_config.h"
#include "tim.h"
#include "Xmath.h"

#define PWM_DUTY_MIN 0.05f
#define PWM_DUTY_MAX 0.95f

uint32_t BoardPWM_PeriodCycles(void)
{
    return 2U * htim1.Init.Period * (htim1.Init.Prescaler + 1U);
}

void BoardPWM_StartTrigger(void)
{
#if AXIS_COMMAND_BENCH_ENABLE
    /* HAL_TIM_PWM_Start would transiently set MOE even for internal CH4. */
    BoardSafety_DisableOutputs();
    SET_BIT(TIM1->CCER, TIM_CCER_CC4E);
#else
    if (HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_4) != HAL_OK)
    {
        BoardSafety_Fatal(BOARD_FAULT_HAL);
    }
#endif
    /* OC4REF/TRGO2 is upstream of MOE. Do not stop the CH4 trigger. */
    BoardSafety_DisableOutputs();
}

void BoardPWM_StartUpdateIRQ(void)
{
    if (HAL_TIM_Base_Start_IT(&htim1) != HAL_OK)
    {
        BoardSafety_Fatal(BOARD_FAULT_HAL);
    }
}

#if (BOARD_POWER_STAGE_MODE != BOARD_POWER_STAGE_DISABLED)
void BoardPWM_PreparePower(void)
{
    GPIO_InitTypeDef pin = { .Pin = 0U };
    if ((HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_1) != HAL_OK) ||
        (HAL_TIMEx_PWMN_Start(&htim1, TIM_CHANNEL_1) != HAL_OK) ||
        (HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_2) != HAL_OK) ||
        (HAL_TIMEx_PWMN_Start(&htim1, TIM_CHANNEL_2) != HAL_OK) ||
        (HAL_TIM_PWM_Start(&htim1, TIM_CHANNEL_3) != HAL_OK) ||
        (HAL_TIMEx_PWMN_Start(&htim1, TIM_CHANNEL_3) != HAL_OK))
    {
        BoardSafety_Fatal(BOARD_FAULT_HAL);
    }
    BoardSafety_DisableOutputs();
    pin.Mode = GPIO_MODE_AF_PP;
    pin.Pull = GPIO_NOPULL;
    pin.Speed = GPIO_SPEED_FREQ_LOW;
    pin.Alternate = GPIO_AF1_TIM1;
    pin.Pin = GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10;
    HAL_GPIO_Init(GPIOA, &pin);
    pin.Pin = GPIO_PIN_1;
    HAL_GPIO_Init(GPIOB, &pin);
    pin.Pin = GPIO_PIN_8 | GPIO_PIN_10;
    HAL_GPIO_Init(GPIOE, &pin);
}
#endif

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
