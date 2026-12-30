#ifndef BOARD_SAFETY_H
#define BOARD_SAFETY_H
#include <stdint.h>
#include "board_config.h"

enum {
    BOARD_FAULT_HAL          = 1UL << 0,
    BOARD_FAULT_KERNEL      = 1UL << 1,
    BOARD_FAULT_TASK_CREATE = 1UL << 2,
    BOARD_FAULT_MALLOC      = 1UL << 3,
    BOARD_FAULT_STACK       = 1UL << 4,
    BOARD_FAULT_ASSERT      = 1UL << 5,
    BOARD_FAULT_CPU         = 1UL << 6,
    BOARD_FAULT_SENSOR_INIT = 1UL << 7,
    BOARD_FAULT_FEEDBACK    = 1UL << 8,
    BOARD_FAULT_ADC_FRAME   = 1UL << 9,
    BOARD_FAULT_SCHEDULER   = 1UL << 10,
    BOARD_FAULT_OUTPUT_GUARD = 1UL << 11
};
extern volatile uint32_t board_fault_mask;
extern volatile uint32_t board_first_fault;
extern volatile uint32_t board_fault_ipsr;
extern volatile uint8_t board_output_enabled;

void BoardSafety_InitSafe(void);
void BoardSafety_DisableOutputs(void);
/* Only TIM1 may request enable; caller holds a short PRIMASK section.
 * Startup/task code may only disable. No HAL/RTOS calls inside this function. */
void BoardSafety_SetOutputsEnabled(uint8_t enable);
/* Any fault path, including early startup, tasks and exceptions. Input is
 * a nonzero BOARD_FAULT_* bit mask. No return value. Under PRIMASK disable
 * EN/MOE and CH1-3, preserve CH4, record first cause and accumulate faults
 * until reset. Notify the RAM observer only after shutdown and recording. */
void BoardSafety_LatchFault(uint32_t reason);
/* Fixed link-time observer. Called only by LatchFault with IRQs masked,
 * after hardware shutdown and fault recording, even before main or during
 * fatal exceptions. No arguments or result. Only latch a RAM diagnostic.
 * No peripheral access, allocation, RTOS, blocking or call back into Board. */
void BoardSafety_OnFaultLatched(void);
#if defined(__CC_ARM)
__declspec(noreturn) void BoardSafety_Fatal(uint32_t reason);
#elif defined(__GNUC__)
__attribute__((noreturn)) void BoardSafety_Fatal(uint32_t reason);
#else
void BoardSafety_Fatal(uint32_t reason);
#endif
/* Runtime, at TIM1 entry before any routine disable. pwm_prepared is the
 * current 0/1 task publication. Check the previous output state against
 * EN mode/ODR and, once prepared, MOE. Disabled builds always require full
 * shutdown. Register consistency does not measure the physical output.
 * Return 1 for consistent registers, 0 to request an OUTPUT_GUARD fault.
 * Read-only GPIO/TIM1 and Board state. No writes, waits or permission. */
uint32_t BoardSafety_OutputGuardOK(uint8_t pwm_prepared);
#endif
