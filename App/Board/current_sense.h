#ifndef __CURRENT_SENSE_H
#define __CURRENT_SENSE_H

#include <stdint.h>
#include "board_config.h"
#include "current_raw.h"
#include "drive_diagnostics.h"

#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
/* First active-command ADC miss, frozen only after the caller disarms.
 * first_missing_adc=1/2/3 is the first absent JEOS in the real short-circuit
 * check; later ADCs were NOT checked. missing_isr is that exact register read.
 * Intervals use check-start DWT samples, not conversion/IRQ-entry timestamps.
 * UINT32_MAX means the required earlier check/body has not been observed.
 * tim_phase is a later, non-atomic CR1/CNT/CR1 observation: CNT in bits0..15,
 * final DIR in bit16, bit31 set if DIR changed around the CNT read.
 * The trace is diagnostic only; read fields only after captured=1. */
typedef struct {
    uint32_t captured;
    uint32_t first_missing_adc;
    uint32_t missing_isr;
    uint32_t check_interval_cycles;
    uint32_t since_success_cycles;
    uint32_t body_entry_interval_cycles;
    uint32_t entry_to_check_cycles;
    uint32_t previous_body_cycles;
    uint32_t tim_phase;
    uint32_t tim_sr;
    uint32_t command_seq;
} CurrentSenseFaultTrace;
extern volatile CurrentSenseFaultTrace current_sense_fault_trace;
void CurrentSense_CaptureFault(uint32_t body_entry_cycles,
                              uint32_t previous_body_entry_cycles,
                              uint32_t previous_body_cycles,
                              uint32_t previous_body_valid,
                              uint32_t command_seq);
#endif

/*
 * STM32H750VBT6 current-sense mapping:
 *   U phase: PA0 / ADC1_INP16, injected rank 1
 *   V phase: PA5 / ADC2_INP19, injected rank 1
 *   W phase: PC0 / ADC3_INP10, injected rank 1
 *   DC bus:  PC3_C / ADC3_INP1, injected rank 2
 *
 * ADC1, ADC2 and ADC3 are armed once and triggered every PWM period from
 * TIM1_TRGO2 (the internal channel-4 OC4REF rising edge). U, V and W occupy
 * rank 1 of the three ADCs; VBUS follows W in ADC3 rank 2. No DMA is used,
 * so Cortex-M7 data-cache coherency does not enter the 20 kHz current path.
 */

/* Runtime, once at startup. Init in main calibrates ADC1-3 and clears flags.
 * Start in appTask arms all three injected groups before TRGO2. No arguments
 * or results. No shared software state. A HAL error stops startup and
 * disables outputs synchronously through BoardSafety_Fatal. */
void CurrentSense_Init(void);
void CurrentSense_Start(void);

/* Runtime only, once per TIM1 tick at the target's ADC read point.
 * raw must point to writable, ISR-local storage. No pointer is retained.
 * Check ADC1/2/3 JEOS in order. On a miss return 0, leaving flags and raw
 * untouched. Do not retry or use old data. On success clear JEOS/JEOC,
 * read JDRs in U/W/V/bus order and return 1. Codes are 0..4095, valid
 * only this tick. This does not establish simultaneous sampling.
 * No lock or wait. Bench diagnostics may read DWT/TIM1 and update the
 * ISR-owned check history. No calibration, output or fault decisions. */
uint8_t CurrentSense_TryReadRaw(CurrentRaw *raw);

#endif /* __CURRENT_SENSE_H */
