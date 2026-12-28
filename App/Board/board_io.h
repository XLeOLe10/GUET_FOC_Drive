#ifndef BOARD_IO_H
#define BOARD_IO_H

#include <stdint.h>

/* Runtime and the command port, startup/tasks/ISR including masked sections.
 * No arguments. Read the existing HAL millisecond counter once, wrapping at
 * 2^32. No error channel, waiting, RTOS API, peripheral or state writes. */
uint32_t BoardIO_GetTickMs(void);

/* Telemetry only. axisTask may check readiness in both profiles. The sole
 * submitter is axisTask in normal builds and Idle in Bench. Ready takes no
 * input and returns a snapshot of USART1 gState (1 ready, 0 busy/error).
 * TransmitIT takes an immutable non-null buffer of 1..65535 bytes. On 1,
 * USART1 IRQ borrows it until ready again. On 0 (busy/error/invalid), drop
 * the frame. No copy or wait. Only submit changes UART/IRQ state. */
uint32_t BoardIO_UartReady(void);
uint32_t BoardIO_UartTransmitIT(uint8_t *data, uint16_t length);

#define BOARD_RNG_ERROR_CONFIG  (1UL << 0)
#define BOARD_RNG_ERROR_CLOCK   (1UL << 1)
#define BOARD_RNG_ERROR_SEED    (1UL << 2)
#define BOARD_RNG_ERROR_TIMEOUT (1UL << 3)
#define BOARD_RNG_ERROR_HAL     (1UL << 4)

/* Single startup caller after RNG init and before scheduling, IRQs enabled.
 * Ready has no inputs, reads configuration only and returns 1 if usable.
 * After Ready succeeds, ReadWord reads the RNG with the HAL timeout, at
 * most once per call. Supply a private uint32_t slot, valid only on return
 * of 0. Any BOARD_RNG_ERROR_* mask (including CONFIG for null) ends the
 * attempt. HAL owns the handle and consumes DR. No retry or error clearing. */
uint32_t BoardIO_RngReady(void);
uint32_t BoardIO_RngReadWord(uint32_t *word);

#endif
