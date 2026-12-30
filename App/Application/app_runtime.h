#ifndef APP_RUNTIME_H
#define APP_RUNTIME_H
#include <stdint.h>
#include "board_config.h"
#include "drive_diagnostics.h"
#include "board_io.h"

#if AXIS_COMMAND_BENCH_ENABLE
extern volatile uint32_t app_stack_probe_enabled;
/* Bench Idle hook only, no input or return. Consume at most one queued
 * sample. Count a drop on stale/busy/failure, release the slot after checking
 * for preemption. On success the USART1 IRQ borrows the buffer until ready. */
void AppRuntime_ServiceIdleTelemetry(void);
#endif

#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
/* One frozen real-gap event. All durations are elapsed time including IRQs.
 * The four previous_* fields belong to ONE previous task iteration, not maxima.
 * Until captured=1, UINT32_MAX in these four fields means NOT CAPTURED.
 * Diagnostic only: never use this data for control/output permission. */
typedef struct {
    uint32_t captured;
    uint32_t previous_total_us;
    uint32_t previous_acquisition_us;
    uint32_t previous_telemetry_us; /* reserved, zero since task split */
    uint32_t previous_diagnostics_us; /* reserved, zero since task split */
    uint32_t sample_interval_us;
    uint32_t between_tasks_us;
    uint32_t current_entry_to_sample_us;
    uint32_t misses_since_previous_body;
    uint32_t previous_iteration;
    uint32_t gap_count;
    uint32_t previous_stack_scan_ran;
    uint32_t dwt_ready;
} AppGapTrace;
extern volatile AppGapTrace app_gap_trace;
#define APP_READY_LOSS_POSITION  (1UL << 0)
#define APP_READY_LOSS_SPEED     (1UL << 1)
#define APP_READY_LOSS_DWT_AGE   (1UL << 2)
#define APP_READY_LOSS_HAL_AGE   (1UL << 3)
#define APP_READY_LOSS_CURRENT   (1UL << 4)
#define APP_READY_LOSS_LOCKOUT   (1UL << 5)
#define APP_READY_LOSS_FAULT     (1UL << 6)
/* First active-command NOT_READY revoke, frozen by TIM1 after disarm.
 * Ages refer to the exact feedback copy used for that ready decision.
 * task_phase marks resolver acquisition (1) or other time (0).
 * It does not identify the running task or a physical SAMPLE edge.
 * Counters are observations at capture, not proof of this event's cause.
 * Read only when captured=1; no field is an input to control or recovery. */
typedef struct {
    uint32_t captured;
    uint32_t reason_bits;
    uint32_t age_cycles;
    uint32_t age_ms;
    uint32_t sample_seq;
    uint32_t command_seq;
    uint32_t epoch_before;
    uint32_t epoch_after;
    uint32_t task_phase;
    uint32_t gap_count;
    uint32_t spi_errors;
    uint32_t deadline_misses;
} AppReadyLossTrace;
extern volatile AppReadyLossTrace app_ready_loss_trace;

enum {
    APP_TASK_INTERVAL_WAITING = 0,
    APP_TASK_INTERVAL_COMPLETE,
    APP_TASK_INTERVAL_UNAVAILABLE
};
/* One appTask-owned partition of the edge interval in ad2s_age_trace.
 * State COMPLETE publishes all three durations. UINT32_MAX means unavailable.
 * Between-step elapsed time includes scheduling, loop overhead and preemption. */
typedef struct {
    uint32_t state;
    uint32_t old_edge_to_end_cycles;
    uint32_t between_steps_cycles;
    uint32_t entry_to_edge_cycles;
    /* Subsets of old_edge_to_end_cycles in the same source step. Both stay
     * UINT32_MAX if inconsistent. Queue time stays zero since the task split. */
    uint32_t old_edge_to_acquisition_end_cycles;
    uint32_t old_telemetry_queue_cycles;
} AppTaskIntervalTrace;
extern volatile AppTaskIntervalTrace app_task_interval_trace;
#endif

/* Startup identity: immutable after the single pre-scheduler attempt.
 * Diagnostic mirrors are NOT authority; changing Watch values cannot create
 * a valid identity. The getter returns the private state and four words, or
 * four zeros when invalid. No RNG access, allocation, IRQ masking or retries. */
#define APP_BOOT_STATE_NOT_READY 0U
#define APP_BOOT_STATE_VALID     1U
#define APP_BOOT_STATE_FAILED    2U
#define APP_BOOT_ERROR_CONFIG    BOARD_RNG_ERROR_CONFIG
#define APP_BOOT_ERROR_CLOCK     BOARD_RNG_ERROR_CLOCK
#define APP_BOOT_ERROR_SEED      BOARD_RNG_ERROR_SEED
#define APP_BOOT_ERROR_TIMEOUT   BOARD_RNG_ERROR_TIMEOUT
#define APP_BOOT_ERROR_HAL       BOARD_RNG_ERROR_HAL
#define APP_BOOT_ERROR_REPEAT    (1UL << 5)
#define APP_BOOT_ERROR_ZERO      (1UL << 6)
extern volatile uint32_t app_boot_identity_state;
extern volatile uint32_t app_boot_error_flags;
uint32_t AppRuntime_GetBootIdentity(uint32_t words[4]);

/* Core entry points below have no arguments or return values. Peripheral
 * effects go through Board. Only FastISR may request normal enable.
 * Init once after MX init: hold gates off, attempt boot identity, configure
 * ADC and resolver, initialize Axis and commit neutral. Failed identity is
 * diagnostic. Failed sensor initialization is fatal.
 * TaskStart once after scheduler start: validate kernel state, initialize
 * Bench CAN, arm ADC/CH4, publish readiness before TIM1 IRQ. Invalid kernel
 * or failed sampling startup is fatal. No power permission is issued.
 * ResolverStep publishes SPI feedback. AxisStep updates approval with IRQs
 * masked, prepares PWM after calibration, submits or queues telemetry and
 * counts drops. CanStep polls one Bench transaction step, never drives PWM.
 * FastISR (TIM1 update only, no arguments or return) owns live control and
 * CCR submission. Check Board output readback before routine disable.
 * Latch mismatches, immediately trip on lost rotor feedback while driving
 * and check the current sample before Clarke/Park. Read ADC before resolver copy
 * in Bench, after the slow-loop slot otherwise. Only use successful 12-bit
 * codes in this tick. Pass U/V [A] to FOC only for the duration of the
 * call. A miss skips calibration. Misses, offset samples and latched
 * faults pass NULL. The stack-local tick expires when the ISR returns.
 * Keep the active-command/output fault path and recheck permission under
 * PRIMASK. Veto removes enable.
 * Pass device health to Axis for admission. If Axis requests completion,
 * recheck feedback age, turn outputs off, then retire the operation with
 * the result supplied by Axis. No automatic restart. */
void AppRuntime_Init(void);           /* main, before scheduler */
void AppRuntime_TaskStart(void);      /* appTask, once */
void AppRuntime_ResolverStep(void);   /* appTask, scheduled acquisition */
void AppRuntime_AxisStep(void);       /* axisTask */
#if AXIS_COMMAND_BENCH_ENABLE
void AppRuntime_CanStep(void);        /* canTask */
#endif
void AppRuntime_FastISR(void);        /* TIM1 IRQ0, no RTOS API */

extern volatile uint32_t app_task_iterations;
extern volatile uint32_t app_task_deadline_misses;
extern volatile uint32_t app_task_last_cycles;
extern volatile uint32_t app_task_max_cycles;
/* Idle-owned, best-effort diagnostics; no control decisions use these.
 * UINT32_MAX/count=0 means unmeasured; a stale timestamp means no recent scan. */
extern volatile uint32_t app_stack_min_free_bytes;
extern volatile uint32_t app_stack_probe_count;
extern volatile uint32_t app_stack_probe_last_tick_ms;
extern volatile uint32_t app_heap_free_bytes;
extern volatile uint32_t app_heap_min_free_bytes;
extern volatile uint32_t app_feedback_invalid_count;
extern volatile uint32_t app_adc_missed_count;
extern volatile uint32_t app_start_rejected_count;
extern volatile uint32_t app_critical_max_cycles;
extern volatile uint32_t foc_isr_last_cycles;
extern volatile uint32_t foc_isr_max_cycles;
extern volatile uint32_t foc_isr_budget_cycles;
extern volatile uint32_t foc_isr_overrun_count;
extern volatile uint32_t current_telemetry_tx_count;
extern volatile uint32_t current_telemetry_drop_count;
#endif
