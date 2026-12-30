/* CPU-only trace of the real board_pwm.c. The ordinary FOC suite also links
 * these adapters with the trace disarmed: any startup call there must fail. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include "tim.h"
#include "board_pwm.h"
#include "board_safety.h"

GPIO_TypeDef host_gpio_a, host_gpio_b, host_gpio_e;
TIM_TypeDef host_tim1;
static const char *expected;
static unsigned checks, starts, fail_at;
#ifdef BOARD_PWM_RUNTIME_TEST
RCC_TypeDef host_rcc;
uint32_t host_primask, host_dsb_count, host_dmb_count, host_gpio_clocks;
static unsigned interrupt_at, latched, measured;
static volatile uint8_t power_pwm_prepared;
#else
static jmp_buf fatal;
#endif
#define CHECK(x) do { checks++; if (!(x)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static void Event(char step)
{
    CHECK(expected && *expected == step);
    ++expected;
}

/* Model the CCER and MOE side effects, not timer or interrupt timing. */
static HAL_StatusTypeDef Start(TIM_HandleTypeDef *timer, char step, uint32_t bit)
{
    CHECK(timer == &htim1);
    Event(step);
    if (++starts == fail_at) return HAL_ERROR;
    if (bit != 0U) {
        TIM1->CCER |= bit;
        TIM1->BDTR |= TIM_BDTR_MOE;
#ifdef BOARD_PWM_RUNTIME_TEST
        CHECK(BoardSafety_OutputGuardOK(power_pwm_prepared)); /* HAL may set MOE first. */
        /* Model an IRQ just after the selected HAL channel write. Later
         * HAL calls can set output bits again before control returns. */
        CHECK(!host_primask && !power_pwm_prepared);
        if (starts == interrupt_at) BoardSafety_LatchFault(BOARD_FAULT_ADC_FRAME);
#endif
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_TIM_PWM_Start(TIM_HandleTypeDef *timer, uint32_t channel)
{
    CHECK(channel <= TIM_CHANNEL_4);
    return Start(timer, "1234"[channel], TIM_CCER_CC1E << (4U * channel));
}

HAL_StatusTypeDef HAL_TIMEx_PWMN_Start(TIM_HandleTypeDef *timer, uint32_t channel)
{
    CHECK(channel <= TIM_CHANNEL_3);
    return Start(timer, "abc"[channel], TIM_CCER_CC1NE << (4U * channel));
}

HAL_StatusTypeDef HAL_TIM_Base_Start_IT(TIM_HandleTypeDef *timer)
{
    CHECK(TIM1->CCER == TIM_CCER_CC4E && TIM1->BDTR == 0U);
    return Start(timer, 'U', 0U);
}

#ifndef BOARD_PWM_RUNTIME_TEST
void BoardSafety_DisableOutputs(void)
{
    Event('D');
#if AXIS_COMMAND_BENCH_ENABLE
    CHECK(TIM1->CCER == ((*expected == 'D') ? 0U : TIM_CCER_CC4E));
    CHECK(TIM1->BDTR == 0U);
#else
    CHECK(TIM1->BDTR == TIM_BDTR_MOE);
#endif
    TIM1->BDTR &= ~TIM_BDTR_MOE;
}

void BoardSafety_Fatal(uint32_t reason)
{
    CHECK(expected && fail_at != 0U && starts == fail_at && reason == BOARD_FAULT_HAL);
    longjmp(fatal, 1);
}
#endif

void HAL_GPIO_Init(GPIO_TypeDef *gpio, const GPIO_InitTypeDef *pin)
{
#ifdef BOARD_PWM_RUNTIME_TEST
    CHECK(!host_primask && !power_pwm_prepared);
    CHECK(!TIM1->BDTR && (TIM1->CCER & TIM_CCER_CC4E));
#else
    CHECK(TIM1->BDTR == 0U && TIM1->CCER == (0x555U | TIM_CCER_CC4E));
#endif
    CHECK(pin->Alternate == GPIO_AF1_TIM1 && pin->Mode == GPIO_MODE_AF_PP);
    CHECK(pin->Pull == GPIO_NOPULL && pin->Speed == GPIO_SPEED_FREQ_LOW);
    if (gpio == GPIOA) {
        Event('A');
        CHECK(pin->Pin == (GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10));
    } else if (gpio == GPIOB) {
        Event('B');
        CHECK(pin->Pin == GPIO_PIN_1);
    } else {
        Event('E');
        CHECK(gpio == GPIOE && pin->Pin == (GPIO_PIN_8 | GPIO_PIN_10));
    }
}

#ifdef BOARD_PWM_RUNTIME_TEST
/* Link the actual board_safety.c and the runtime's unmodified preparation
 * function. Only the hardware and cycle instrumentation are modeled. */
TIM_HandleTypeDef htim1;
static struct { uint32_t CYCCNT; } mocked_dwt;
#define DWT (&mocked_dwt)
void BoardSafety_OnFaultLatched(void)
{
    CHECK(host_primask && !power_pwm_prepared);
    CHECK(board_fault_mask == BOARD_FAULT_ADC_FRAME && !board_output_enabled);
    CHECK(GPIOB->BSRR == (GPIO_PIN_10 << 16U));
    CHECK(!TIM1->BDTR && TIM1->CCER == TIM_CCER_CC4E);
    if (++latched == 2U) CHECK(!*expected && starts == 6U);
}
static void RecordCriticalCycles(uint32_t started)
{
    CHECK(host_primask && started == DWT->CYCCNT && host_dmb_count > 0U);
    ++measured;
}
#include "prepare_power_under_test.h"

int main(void)
{
    RCC->APB2ENR = RCC_APB2ENR_TIM1EN;
    BoardSafety_DisableOutputs();
    for (interrupt_at = 0U; interrupt_at <= 6U; ++interrupt_at) {
        expected = "1a2b3cABE";
        starts = measured = latched = host_dmb_count = 0U;
        power_pwm_prepared = 0U;
        board_fault_mask = board_first_fault = 0U;
        TIM1->CCER = TIM_CCER_CC4E;
        PreparePowerPWM();
        CHECK(!*expected && starts == 6U && measured == 1U);
        CHECK(!host_primask && !board_output_enabled && !TIM1->BDTR);
        CHECK(GPIOB->BSRR == (GPIO_PIN_10 << 16U));
        if (interrupt_at == 0U) {
            CHECK(power_pwm_prepared && !latched && board_fault_mask == 0U);
            CHECK(TIM1->CCER == (0x555U | TIM_CCER_CC4E));
            CHECK(BoardSafety_OutputGuardOK(1U)); /* Prepared idle may keep CCER. */
            /* BSRR writes do not update the mock ODR. Drive readback independently. */
            GPIOB->ODR = GPIO_PIN_10;
            CHECK(!BoardSafety_OutputGuardOK(0U) && !BoardSafety_OutputGuardOK(1U));
            CHECK(GPIOB->ODR == GPIO_PIN_10);
            GPIOB->ODR = 0U;
            TIM1->BDTR = TIM_BDTR_MOE;
            CHECK(BoardSafety_OutputGuardOK(0U) && !BoardSafety_OutputGuardOK(1U));
            CHECK(TIM1->BDTR == TIM_BDTR_MOE);
            TIM1->BDTR = 0U;
            GPIOB->MODER = 0U;
            CHECK(!BoardSafety_OutputGuardOK(1U));
            BoardSafety_DisableOutputs();
            host_primask = 1U;
            BoardSafety_SetOutputsEnabled(1U);
            CHECK(!BoardSafety_OutputGuardOK(1U)); /* Missing EN. */
            GPIOB->ODR = GPIO_PIN_10;
            CHECK(BoardSafety_OutputGuardOK(1U) && !BoardSafety_OutputGuardOK(0U));
            TIM1->BDTR = 0U;
            CHECK(!BoardSafety_OutputGuardOK(1U)); /* Lost MOE. */
            BoardSafety_DisableOutputs();
            GPIOB->ODR = 0U;
            host_primask = 0U;
        } else {
            CHECK(!power_pwm_prepared && latched == 2U);
            CHECK(board_first_fault == BOARD_FAULT_ADC_FRAME);
            CHECK(TIM1->CCER == TIM_CCER_CC4E);
        }
    }
    printf("PASS: %u PWM runtime checks, 6 interrupted HAL writes and clean startup\n", checks);
    return 0;
}
#elif defined(BOARD_PWM_HOST_MAIN)
TIM_HandleTypeDef htim1;

static void Run(unsigned failure)
{
    starts = 0U;
    fail_at = failure;
    TIM1->CCER = TIM1->BDTR = 0U;
    /* 1/2/3/4 main channels, a/b/c complementary, D disable, U update,
     * A/B/E alternate functions. Bench CC4E is checked at the second D. */
#if AXIS_COMMAND_BENCH_ENABLE
    expected = "DDU";
#elif (BOARD_POWER_STAGE_MODE == BOARD_POWER_STAGE_DISABLED)
    expected = "4DU";
#else
    expected = "4DU1a2b3cDABE";
#endif
    if (setjmp(fatal) != 0) return;
    BoardPWM_StartTrigger();
    BoardPWM_StartUpdateIRQ();
#if (BOARD_POWER_STAGE_MODE != BOARD_POWER_STAGE_DISABLED)
    BoardPWM_PreparePower();
#endif
    CHECK(!*expected && failure == 0U);
    BoardPWM_WriteDuty(0.25f, 0.5f, 0.75f);
    CHECK(htim1.ccr[0] == 625U && htim1.ccr[1] == 1250U && htim1.ccr[2] == 1875U);
    CHECK(TIM1->BDTR == 0U && (TIM1->CCER & TIM_CCER_CC4E) != 0U);
}

int main(void)
{
    unsigned i, count;
    htim1.arr = htim1.Init.Period = 2499U;
    htim1.Init.Prescaler = 1U;
    CHECK(BoardPWM_PeriodCycles() == 9996U);
    Run(0U);
    count = starts;
    for (i = 1U; i <= count; ++i) Run(i);
    printf("PASS: %u Board PWM checks, %u HAL failure sites (Bench=%u, power=%u)\n",
           checks, count, AXIS_COMMAND_BENCH_ENABLE, BOARD_POWER_STAGE_MODE);
    return 0;
}
#endif
