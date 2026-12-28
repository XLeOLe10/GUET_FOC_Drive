#ifndef HOST_STUB_TIM_H
#define HOST_STUB_TIM_H
#include "main.h"
#include "../host_safety/main.h"
/* CPU register model only: no physical PWM/EN or timer preload timing. */
typedef struct {
    uint32_t arr, ccr[3];
    struct { uint32_t Period, Prescaler; } Init;
} TIM_HandleTypeDef;
extern TIM_HandleTypeDef htim1;
#define TIM_CHANNEL_1 0U
#define TIM_CHANNEL_2 1U
#define TIM_CHANNEL_3 2U
#define TIM_CHANNEL_4 3U
#define GPIO_AF1_TIM1 1U
typedef enum { HAL_OK, HAL_ERROR } HAL_StatusTypeDef;
HAL_StatusTypeDef HAL_TIM_PWM_Start(TIM_HandleTypeDef *timer, uint32_t channel);
HAL_StatusTypeDef HAL_TIMEx_PWMN_Start(TIM_HandleTypeDef *timer, uint32_t channel);
HAL_StatusTypeDef HAL_TIM_Base_Start_IT(TIM_HandleTypeDef *timer);
#define __HAL_TIM_GET_AUTORELOAD(timer) ((timer)->arr)
#define __HAL_TIM_SET_COMPARE(timer, channel, value) ((timer)->ccr[(channel)] = (value))
#endif
