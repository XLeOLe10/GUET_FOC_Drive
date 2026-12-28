#include "board_io.h"
#include "rng.h"
#include "usart.h"
#include <stddef.h>

/* BOARD TICK AND UART BEGIN */
uint32_t BoardIO_GetTickMs(void)
{
    return HAL_GetTick();
}

uint32_t BoardIO_UartReady(void)
{
    return (uint32_t)(huart1.gState == HAL_UART_STATE_READY);
}

uint32_t BoardIO_UartTransmitIT(uint8_t *data, uint16_t length)
{
    if ((data == NULL) || (length == 0U)) return 0U;
    return (uint32_t)(HAL_UART_Transmit_IT(&huart1, data, length) == HAL_OK);
}
/* BOARD TICK AND UART END */

/* BOARD RNG BEGIN */
uint32_t BoardIO_RngReady(void)
{
    if ((hrng.Instance != RNG) || (hrng.State != HAL_RNG_STATE_READY) ||
        (hrng.ErrorCode != HAL_RNG_ERROR_NONE) ||
        (hrng.Init.ClockErrorDetection != RNG_CED_ENABLE) ||
        (__get_PRIMASK() != 0U) || (__get_IPSR() != 0U)) return 0U;
    if (((hrng.Instance->CR & RNG_CR_RNGEN) == 0U) ||
        ((hrng.Instance->CR & (RNG_CR_CED | RNG_CR_IE)) != 0U)) return 0U;
    return 1U;
}

/* ReadWord only, startup with exclusive RNG access. No input or writes.
 * Read SR once and return current and sticky error bits, zero if clear. */
static uint32_t RngStatusErrors(void)
{
    uint32_t sr = hrng.Instance->SR;
    uint32_t errors = 0U;
    if ((sr & (RNG_SR_CECS | RNG_SR_CEIS)) != 0U)
        errors |= BOARD_RNG_ERROR_CLOCK;
    if ((sr & (RNG_SR_SECS | RNG_SR_SEIS)) != 0U)
        errors |= BOARD_RNG_ERROR_SEED;
    return errors;
}

uint32_t BoardIO_RngReadWord(uint32_t *word)
{
    uint32_t errors;
    HAL_StatusTypeDef result;
    if (word == NULL) return BOARD_RNG_ERROR_CONFIG;
    errors = RngStatusErrors();
    if (errors != 0U) return errors;
    /* HAL timeout uses the live TIM7 tick, not an independent watchdog. */
    result = HAL_RNG_GenerateRandomNumber(&hrng, word);
    errors = RngStatusErrors();
    if ((hrng.ErrorCode & HAL_RNG_ERROR_TIMEOUT) != 0U)
        errors |= BOARD_RNG_ERROR_TIMEOUT;
    if ((result != HAL_OK) || (hrng.State != HAL_RNG_STATE_READY) ||
        (hrng.ErrorCode != HAL_RNG_ERROR_NONE))
        errors |= BOARD_RNG_ERROR_HAL;
    return errors;
}
/* BOARD RNG END */
