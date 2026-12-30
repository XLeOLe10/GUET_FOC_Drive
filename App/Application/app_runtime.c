#include "main.h"
#include "app_runtime.h"
#include "board_io.h"
#include "app_policy.h"
#include "axis_status.h"
#include "axis_state_machine.h"
#include "axis_command.h"
#include "board_config.h"
#if AXIS_COMMAND_BENCH_ENABLE
#include "can_link.h"
#include "can_link_protocol.h"
#endif
#include "board_safety.h"
#include "current_sense.h"
#include "current_feedback.h"
#include "foc_config.h"
#include "ad2s1210.h"
#include "open_foc.h"
#include "board_pwm.h"
#include "FreeRTOS.h"
#include "task.h"
#include "cmsis_os.h"
#include "telemetry_format.h"

#define RESOLVER_DYNAMIC_TEST_LOCKOUT 0U

/* Electrical calibration additionally rejects resolver fault bits. Other
 * operations retain transport/age checks and diagnostic-only device bits.
 * No automatic fault clear or automatic restart in this initial integration. */
volatile uint8_t resolver_dynamic_test_lockout_active = RESOLVER_DYNAMIC_TEST_LOCKOUT;
volatile uint32_t foc_isr_last_cycles = 0U;
volatile uint32_t foc_isr_max_cycles = 0U;
volatile uint32_t foc_isr_budget_cycles = 0U;
volatile uint32_t foc_isr_overrun_count = 0U;
volatile uint32_t current_telemetry_tx_count = 0U;
volatile uint32_t current_telemetry_drop_count = 0U;
volatile uint32_t app_task_iterations = 0U;
volatile uint32_t app_task_deadline_misses = 0U;
volatile uint32_t app_task_last_cycles = 0U;
volatile uint32_t app_task_max_cycles = 0U;
#if AXIS_COMMAND_BENCH_ENABLE
/* Bench-only diagnostic switch: 1 enables the low-priority idle scan.
 * Never changes output permission, feedback validity or kernel protection. */
volatile uint32_t app_stack_probe_enabled = 1U;
#endif
/* Written only by the idle hook; UINT32_MAX means NOT MEASURED.
 * Count/time are diagnostic freshness, not a coherent control snapshot. */
volatile uint32_t app_stack_min_free_bytes = UINT32_MAX;
volatile uint32_t app_stack_probe_count = 0U;
volatile uint32_t app_stack_probe_last_tick_ms = 0U;
volatile uint32_t app_heap_free_bytes = 0U;
volatile uint32_t app_heap_min_free_bytes = 0U;
volatile uint32_t app_feedback_invalid_count = 0U;
volatile uint32_t app_adc_missed_count = 0U;
volatile uint32_t app_start_rejected_count = 0U;
volatile uint32_t app_critical_max_cycles = 0U;

/* BOOT IDENTITY BEGIN: tested from this production block on the host. */
static uint32_t boot_identity_attempted;
static uint32_t boot_identity_state = APP_BOOT_STATE_NOT_READY;
static uint32_t boot_identity_words[4];
volatile uint32_t app_boot_identity_state = APP_BOOT_STATE_NOT_READY;
volatile uint32_t app_boot_error_flags;

/* InitBootIdentity only, pre-scheduler. Read one candidate through Board
 * into a private word. On 0, discard it and retain diagnostic errors. */
static uint32_t ReadBootWord(uint32_t *word)
{
    uint32_t errors = BoardIO_RngReadWord(word);
    /* RM0433 34.3.5 recommends rejecting zero after DR reads as well,
     * covering a seed/DRDY race even when status sampling missed it. */
    if ((errors == 0U) && (*word == 0U)) errors |= APP_BOOT_ERROR_ZERO;
    app_boot_error_flags |= errors;
    return (errors == 0U) ? 1U : 0U;
}

/* AppRuntime_Init only, once before scheduling, no arguments or return.
 * Board owns RNG reads. Publish all four validated words together or latch
 * FAILED with no partial identity. No control permission or output writes. */
static void InitBootIdentity(void)
{
    uint32_t candidate[4];
    uint32_t previous;
    unsigned int i;
    if (boot_identity_attempted != 0U) return;
    boot_identity_attempted = 1U;
    /* Failure is sticky for this boot. Private words remain zero until the
     * whole candidate is validated. No control permission is touched. */
    if (BoardIO_RngReady() == 0U)
    {
        app_boot_error_flags |= APP_BOOT_ERROR_CONFIG;
        goto failed;
    }
    /* First word is the continuous-comparison reference, not identity data.
     * Every subsequent word must differ from its immediate predecessor.
     * This conservative check is NOT a statistical randomness certification. */
    if (ReadBootWord(&previous) == 0U) goto failed;
    for (i = 0U; i < 4U; ++i)
    {
        if (ReadBootWord(&candidate[i]) == 0U) goto failed;
        if (candidate[i] == previous)
        {
            app_boot_error_flags |= APP_BOOT_ERROR_REPEAT;
            goto failed;
        }
        previous = candidate[i];
    }
    for (i = 0U; i < 4U; ++i) boot_identity_words[i] = candidate[i];
    /* No task/TIM1 consumer exists yet. Publication is complete before the
     * scheduler starts; state/words are never rewritten until MCU reset. */
    boot_identity_state = APP_BOOT_STATE_VALID;
    app_boot_identity_state = boot_identity_state;
    return;
failed:
    boot_identity_state = APP_BOOT_STATE_FAILED;
    app_boot_identity_state = boot_identity_state;
}

uint32_t AppRuntime_GetBootIdentity(uint32_t words[4])
{
    unsigned int i;
    if (words != NULL)
    {
        for (i = 0U; i < 4U; ++i)
            words[i] = (boot_identity_state == APP_BOOT_STATE_VALID) ?
                       boot_identity_words[i] : 0U;
    }
    return boot_identity_state;
}
/* BOOT IDENTITY END */

static volatile uint8_t runtime_initialized;
static volatile uint8_t runtime_started;
static volatile uint8_t power_pwm_prepared;
static uint8_t speed_loop_divider;
#if AXIS_COMMAND_BENCH_ENABLE
static volatile uint32_t command_bench_ready; /* atomic scalar TIM1 -> canTask */
#endif

#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
volatile AppGapTrace app_gap_trace = {
    0U, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
    0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
};
static uint32_t previous_body_end_cycles;
static uint32_t previous_body_misses;
static uint32_t previous_work_ready;

/* TASK INTERVAL TRACE BEGIN */
typedef struct {
    uint32_t acquisition_cycles;
    uint32_t acquisition_end_cycles;
    uint32_t telemetry_cycles;
    uint32_t diagnostic_cycles;
} AppWorkTiming;
static AppWorkTiming previous_work_timing;

volatile AppTaskIntervalTrace app_task_interval_trace = {
    APP_TASK_INTERVAL_WAITING, UINT32_MAX, UINT32_MAX, UINT32_MAX,
    UINT32_MAX, UINT32_MAX
};

static void CaptureTaskInterval(uint32_t previous_ready, uint32_t previous_end,
                                uint32_t entry)
{
    AD2S1210_FeedbackSnapshot next;
    uint32_t state = APP_TASK_INTERVAL_UNAVAILABLE;
    uint32_t span = ad2s_age_trace.edge_interval_cycles;
    uint32_t source_edge;
    uint32_t end_offset;
    uint32_t entry_offset;
    uint32_t acquisition_offset;

    /* The single scheduled publisher has just returned. A calibrated previous
     * step supplies its end marker, including a legitimate timer value of 0. */
    if ((previous_ready == 0U) ||
        ((ad2s_age_trace.state != AD2S_AGE_EDGE_BY_CHECK) &&
         (ad2s_age_trace.state != AD2S_AGE_EDGE_AFTER_CHECK)) ||
        (span == 0U) || (span >= 0x80000000UL))
        goto publish;

    AD2S1210_GetSnapshot(&next);
    if ((next.valid == 0U) || (next.sequence != ad2s_age_trace.next_sequence) ||
        (next.sequence != (uint32_t)(ad2s_age_trace.source_sequence + 1U)))
        goto publish;

    source_edge = (uint32_t)(next.sample_cycles - span);
    end_offset = (uint32_t)(previous_end - source_edge);
    entry_offset = (uint32_t)(entry - source_edge);
    if ((end_offset > entry_offset) || (entry_offset > span))
        goto publish;

    app_task_interval_trace.old_edge_to_end_cycles = end_offset;
    app_task_interval_trace.between_steps_cycles = entry_offset - end_offset;
    app_task_interval_trace.entry_to_edge_cycles = span - entry_offset;

    /* The driver marker follows publication. The legacy queue field stays
     * zero because axisTask now handles telemetry independently. */
    acquisition_offset = (uint32_t)(previous_work_timing.acquisition_end_cycles - source_edge);
    if ((acquisition_offset <= end_offset) &&
        (previous_work_timing.telemetry_cycles <= end_offset - acquisition_offset))
    {
        app_task_interval_trace.old_edge_to_acquisition_end_cycles = acquisition_offset;
        app_task_interval_trace.old_telemetry_queue_cycles = previous_work_timing.telemetry_cycles;
    }
    state = APP_TASK_INTERVAL_COMPLETE;
publish:
    __DMB();
    app_task_interval_trace.state = state;
}
/* TASK INTERVAL TRACE END */

static void CaptureSampleGap(uint32_t entry_cycles, uint32_t gap_before)
{
    AD2S1210_FeedbackSnapshot feedback;
    uint32_t cycles_per_us = SystemCoreClock / 1000000U;
    if ((app_gap_trace.captured != 0U) || (previous_work_ready == 0U) ||
        (ad2s_sample_gap_count == gap_before) || (cycles_per_us == 0U)) return;
    /* The task is the sole acquisition writer. This snapshot is the just-read
     * sample; TIM1 only consumes it. Capture AFTER a real driver gap, once. */
    AD2S1210_GetSnapshot(&feedback);
    app_gap_trace.previous_total_us = app_task_last_cycles / cycles_per_us;
    app_gap_trace.previous_acquisition_us =
        previous_work_timing.acquisition_cycles / cycles_per_us;
    app_gap_trace.previous_telemetry_us =
        previous_work_timing.telemetry_cycles / cycles_per_us;
    app_gap_trace.previous_diagnostics_us =
        previous_work_timing.diagnostic_cycles / cycles_per_us;
    app_gap_trace.sample_interval_us = ad2s_sample_interval_cycles / cycles_per_us;
    app_gap_trace.between_tasks_us =
        (uint32_t)(entry_cycles - previous_body_end_cycles) / cycles_per_us;
    app_gap_trace.current_entry_to_sample_us =
        (uint32_t)(feedback.sample_cycles - entry_cycles) / cycles_per_us;
    app_gap_trace.misses_since_previous_body =
        (uint32_t)(app_task_deadline_misses - previous_body_misses);
    app_gap_trace.previous_iteration = app_task_iterations;
    app_gap_trace.gap_count = ad2s_sample_gap_count;
    /* Compatibility field: stack scanning no longer runs in appTask. */
    app_gap_trace.previous_stack_scan_ran = 0U;
    app_gap_trace.dwt_ready = ad2s_dwt_ready;
    /* Debugger observes the completed record; do not rewrite after publication.
     * No ISR consumes this record, so no additional IRQ masking is needed. */
    __DMB();
    app_gap_trace.captured = 1U;
}
#endif
static uint32_t feedback_age_limit_cycles;
static uint32_t last_telemetry_tick;
static uint32_t last_diagnostic_tick;
static uint8_t telemetry_buffer[96];
static volatile float telemetry_ref_rpm;
static volatile float telemetry_feedback_rpm;

static void RecordCriticalCycles(uint32_t started)
{
    uint32_t elapsed = (uint32_t)(DWT->CYCCNT - started);
    if (elapsed > app_critical_max_cycles)
    {
        app_critical_max_cycles = elapsed;
    }
}

#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
volatile AppReadyLossTrace app_ready_loss_trace;
static volatile uint32_t app_task_phase;
/* FastISR body-start history, not hardware IRQ-entry or total IRQ duration. */
static uint32_t previous_fast_body_entry;
static uint32_t previous_fast_body_valid;

/* READY LOSS TRACE BEGIN: tested from this production block on the host. */
static void CaptureReadyLoss(uint32_t previous_permit, uint32_t epoch_before,
                             uint32_t ready, uint32_t now_cycles, uint32_t now_ms,
                             const AD2S1210_FeedbackSnapshot *snapshot,
                             uint32_t current_ready, uint32_t lockout, uint32_t fault)
{
    uint32_t reasons = 0U;
    uint32_t age_cycles;
    uint32_t age_ms;
    if ((app_ready_loss_trace.captured != 0U) || (previous_permit == 0U) ||
        (ready != 0U) || (axis_command_result != AXIS_CMD_NOT_READY) ||
        (axis_command_epoch == epoch_before)) return;
    age_cycles = (uint32_t)(now_cycles - snapshot->sample_cycles);
    age_ms = (uint32_t)(now_ms - snapshot->sample_tick_ms);
    if (snapshot->valid == 0U) reasons |= APP_READY_LOSS_POSITION;
    if (snapshot->speed_valid == 0U) reasons |= APP_READY_LOSS_SPEED;
    if (age_cycles > feedback_age_limit_cycles) reasons |= APP_READY_LOSS_DWT_AGE;
    if (age_ms > APP_FEEDBACK_MAX_AGE_MS) reasons |= APP_READY_LOSS_HAL_AGE;
    if (current_ready == 0U) reasons |= APP_READY_LOSS_CURRENT;
    if (lockout != 0U) reasons |= APP_READY_LOSS_LOCKOUT;
    if (fault != 0U) reasons |= APP_READY_LOSS_FAULT;
    app_ready_loss_trace.reason_bits = reasons;
    app_ready_loss_trace.age_cycles = age_cycles;
    app_ready_loss_trace.age_ms = age_ms;
    app_ready_loss_trace.sample_seq = snapshot->sequence;
    app_ready_loss_trace.command_seq = axis_command_result_seq;
    app_ready_loss_trace.epoch_before = epoch_before;
    app_ready_loss_trace.epoch_after = axis_command_epoch;
    app_ready_loss_trace.task_phase = app_task_phase;
    app_ready_loss_trace.gap_count = ad2s_sample_gap_count;
    app_ready_loss_trace.spi_errors = ad2s_spi_error_count;
    app_ready_loss_trace.deadline_misses = app_task_deadline_misses;
    /* Pair the next resolver publication with the snapshot and clock value
     * used by this TIM1 check. appTask can resume after this IRQ returns. */
    if ((reasons & APP_READY_LOSS_DWT_AGE) != 0U)
        AD2S1210_ArmAgeTrace(snapshot, now_cycles);
    __DMB();
    app_ready_loss_trace.captured = 1U;
}
/* READY LOSS TRACE END */
#endif

#if AXIS_COMMAND_BENCH_ENABLE
/* canTask reads diagnostic mirrors on STATUS/FAULT and STOP result rereads.
 * PRIMASK excludes TIM1 IRQ0 while copying. Mirrors can reflect different
 * publication times (e.g. fault before next permit update); never authorize
 * control from this snapshot. Fatal/NMI paths disable outputs and do not return. */
static void ReadCanStatus(CanLinkReadStatus *snapshot)
{
    uint32_t saved = __get_PRIMASK();
    uint32_t started;
    __disable_irq();
    started = DWT->CYCCNT;
    snapshot->status_word = axis_status_word;
    snapshot->fault_mask = board_fault_mask;
    snapshot->configured = axis_command_configured;
    snapshot->permit = axis_command_permit;
    snapshot->output_enabled = board_output_enabled;
    /* PublishDiagnostics writes this only after the core consumes STOP and
     * BeginCycle has disabled outputs; a stale read delays, never fakes, ACK. */
    snapshot->stop_applied_ticket = axis_command_stop_applied;
    snapshot->run_epoch = axis_command_epoch;
    __DMB();
    RecordCriticalCycles(started);
    __set_PRIMASK(saved);
}

/* CAN is the sole Bench command source. The port owns the IRQ-safe STOP
 * handoff; TIM1 owns disarm/consumption. No output or fault writes here. */
static uint32_t RequestCanStop(uint32_t *ticket)
{
    return (AxisCommandPort_Stop(ticket) == AXIS_CMD_OK) ? 1U : 0U;
}

/* Integer wire units -> common command limits, with no runtime publication.
 * Passing this precheck does not establish readiness, freshness or permission. */
static uint8_t CheckCanTargets(int32_t speed_rpm, uint32_t iq_limit_ma)
{
    uint32_t result = AxisCommandPort_CheckTargets((float)speed_rpm,
                                                  (float)iq_limit_ma / 1000.0f);
    if (result == AXIS_CMD_OK) return CAN_TARGET_CHECK_OK;
    if (result == AXIS_CMD_INVALID) return CAN_TARGET_CHECK_RANGE;
    if (result == AXIS_CMD_CONFIG_UNSET) return CAN_TARGET_CHECK_CONFIG;
    return CAN_TARGET_CHECK_REJECTED;
}

/* CAN owns the immutable complete request; the port binds original SOF time
 * and core sequence atomically. Bench commands never reach the FOC controller. */
static uint32_t SubmitCanCommand(const CanLinkCommandRequest *request, uint32_t *seq)
{
    AxisCommandFrame frame = {0};
    if (seq != NULL) *seq = 0U;
    if ((request == NULL) || (seq == NULL) || (request->ttl_ms == 0U) ||
        (request->ttl_ms > 1000U))
        return AXIS_CMD_INVALID;
    frame.run_epoch = request->run_epoch;
    frame.opcode = request->opcode;
    frame.control_mode = AXIS_CMD_SPEED_MODE;
    frame.speed_target_rpm = (float)request->speed_rpm;
    frame.iq_limit_a = (float)request->iq_limit_ma / 1000.0f;
    return AxisCommandPort_SubmitTimed(&frame, request->begin_timestamp,
                                      request->ttl_ms * 1000U / CAN_TIME_TICK_US, seq);
}

static uint32_t ReadCanReceipt(CanLinkCommandReceipt *receipt)
{
    AxisCommandReceipt local;
    if ((receipt == NULL) || (AxisCommandPort_GetReceipt(&local) != AXIS_CMD_OK))
        return 0U;
    receipt->command_seq = local.command_seq;
    receipt->result = local.result;
    receipt->control_seq = local.control_seq;
    return 1U;
}

static const CanLinkProviders can_providers = {
    ReadCanStatus, RequestCanStop, CheckCanTargets, AppRuntime_GetBootIdentity,
    SubmitCanCommand, ReadCanReceipt
};
#endif

#if (BOARD_POWER_STAGE_MODE != BOARD_POWER_STAGE_DISABLED)
/* axisTask only after calibration, no arguments or return. Board prepares
 * PWM/AF with EN inactive outside the mask. Publish readiness to TIM1 only
 * after checking faults under PRIMASK. Reassert shutdown if interrupted. */
static void PreparePowerPWM(void)
{
    uint32_t saved;
    uint32_t started;
    BoardPWM_PreparePower();

    saved = __get_PRIMASK();
    __disable_irq();
    started = DWT->CYCCNT;
    if (board_fault_mask == 0U)
    {
        power_pwm_prepared = 1U;
    }
    else
    {
        /* Reassert all fault outputs after any interrupted HAL preparation. */
        BoardSafety_LatchFault(board_fault_mask);
    }
    __DMB();
    RecordCriticalCycles(started);
    __set_PRIMASK(saved);
}
#endif

#if AXIS_COMMAND_BENCH_ENABLE
/* BENCH TELEMETRY BEGIN */
/* Single Cortex-M core: axisTask is the sole producer and runs above Idle.
 * Keep the slot occupied even while Idle is preempted in the formatter/HAL. */
enum { TELEMETRY_SLOT_FREE, TELEMETRY_SLOT_QUEUED, TELEMETRY_SLOT_EXPIRED };
static volatile uint32_t telemetry_pending;
static volatile uint32_t telemetry_pending_tick;
static volatile float telemetry_pending_reference;
static volatile float telemetry_pending_feedback;

/* Bench axisTask, once per due tick. Input is the current uint32_t ms tick.
 * No return. Snapshot RPM under PRIMASK or count a drop. Board readiness
 * is read only. A queued slot remains reserved until Idle releases it. */
static void QueueTelemetry(uint32_t now)
{
    uint32_t saved;
    uint32_t started;
    if (telemetry_pending != TELEMETRY_SLOT_FREE)
    {
        /* The next due tick ends the old slot's usefulness. Remember this
         * even if Idle starvation spans a complete HAL tick wrap. */
        telemetry_pending = TELEMETRY_SLOT_EXPIRED;
        current_telemetry_drop_count++;
        return;
    }
    if (BoardIO_UartReady() == 0U)
    {
        current_telemetry_drop_count++;
        return;
    }
    saved = __get_PRIMASK();
    __disable_irq();
    started = DWT->CYCCNT;
    telemetry_pending_reference = telemetry_ref_rpm;
    telemetry_pending_feedback = telemetry_feedback_rpm;
    telemetry_pending_tick = now;
    __DMB();
    telemetry_pending = TELEMETRY_SLOT_QUEUED;
    RecordCriticalCycles(started);
    __set_PRIMASK(saved);
}

/* The USART1 IRQ borrows telemetry_buffer until the board reports ready. */
void AppRuntime_ServiceIdleTelemetry(void)
{
    size_t length = 0U;
    if (telemetry_pending == TELEMETRY_SLOT_FREE) return;
    __DMB();
    if ((telemetry_pending == TELEMETRY_SLOT_QUEUED) &&
        (BoardIO_UartReady() != 0U))
    {
        length = TelemetryFormat_SpeedCsv((char *)telemetry_buffer,
                     sizeof(telemetry_buffer), telemetry_pending_reference,
                     telemetry_pending_feedback);
    }
    /* Recheck after formatting: Idle can be preempted for arbitrary time.
     * This is a submission-time check; the UART start remains preemptible. */
    if ((length != 0U) &&
        ((uint32_t)(BoardIO_GetTickMs() - telemetry_pending_tick) < APP_TELEMETRY_PERIOD_MS) &&
        (telemetry_pending == TELEMETRY_SLOT_QUEUED) &&
        (BoardIO_UartTransmitIT(telemetry_buffer, (uint16_t)length) != 0U))
    {
        current_telemetry_tx_count++;
    }
    else
    {
        /* axisTask can increment this same counter for a later due sample. */
        uint32_t saved = __get_PRIMASK();
        __disable_irq();
        current_telemetry_drop_count++;
        __set_PRIMASK(saved);
    }
    __DMB();
    telemetry_pending = TELEMETRY_SLOT_FREE;
}
/* BENCH TELEMETRY END */
#else
/* Normal axisTask at each due tick, no inputs/return. Copy the speed pair
 * under PRIMASK. Own the transmit buffer until a successful board submission,
 * then leave it to the IRQ. Count accepted frames and drops, never wait. */
static void SendTelemetry(void)
{
    size_t length;
    float reference;
    float feedback;
    uint32_t saved;
    uint32_t started;
    if (BoardIO_UartReady() == 0U)
    {
        current_telemetry_drop_count++;
        return; /* The IRQ still owns the previous transmission buffer. */
    }
    saved = __get_PRIMASK();
    __disable_irq();
    started = DWT->CYCCNT;
    reference = telemetry_ref_rpm;
    feedback = telemetry_feedback_rpm;
    __DMB();
    RecordCriticalCycles(started);
    __set_PRIMASK(saved);

    /* Fixed-format integer conversion keeps this sampling task bounded.
     * Invalid/out-of-encoding-range data drops the whole telemetry frame;
     * it never alters the controller values or relaxes their validation. */
    length = TelemetryFormat_SpeedCsv((char *)telemetry_buffer,
                                     sizeof(telemetry_buffer), reference, feedback);
    if (length == 0U)
    {
        current_telemetry_drop_count++;
        return;
    }
    if (BoardIO_UartTransmitIT(telemetry_buffer, (uint16_t)length) != 0U)
    {
        current_telemetry_tx_count++;
    }
    else
    {
        current_telemetry_drop_count++;
    }
}

#endif

/* Runtime only, before scheduling or in TIM1. Consume the borrowed U/V/W
 * ratios immediately. NULL means no new duty. No retained state or return.
 * Board writes CCR1-3 synchronously. This never grants output permission. */
static void CommitDuty(const FOC_PhaseDuty *duty)
{
    if (duty != NULL) BoardPWM_WriteDuty(duty->u, duty->v, duty->w);
}

void AppRuntime_Init(void)
{
    /* MX_TIM1_Init configured AF pins; restore GPIO-low until calibration. */
    BoardSafety_InitSafe();
    InitBootIdentity(); /* MX_RNG_Init has completed; TIM7 tick is live. */
    CurrentSense_Init();
    CurrentFeedback_Init();
    AD2S1210_Init(APP_FEEDBACK_MAX_AGE_MS);
    if ((AD2S1210_IsInitialized() == 0U) || (ad2s_dwt_ready == 0U))
    {
        BoardSafety_Fatal(BOARD_FAULT_SENSOR_INIT);
    }
    CommitDuty(AxisMachine_Init());
    AxisCommandPort_Init();
    /* Actual center-aligned period = 2*ARR*(PSC+1) CPU clocks (both 200 MHz). */
    foc_isr_budget_cycles = BoardPWM_PeriodCycles();
    feedback_age_limit_cycles = (SystemCoreClock / 1000U) * APP_FEEDBACK_MAX_AGE_MS;
    runtime_initialized = 1U;
}

void AppRuntime_TaskStart(void)
{
    if ((runtime_initialized == 0U) || (osKernelGetState() != osKernelRunning) ||
        (osKernelGetTickFreq() != 1000U) || (board_fault_mask != 0U))
    {
        BoardSafety_Fatal(BOARD_FAULT_KERNEL);
    }
    last_telemetry_tick = BoardIO_GetTickMs();
    last_diagnostic_tick = last_telemetry_tick;
    app_heap_free_bytes = (uint32_t)xPortGetFreeHeapSize();
    app_heap_min_free_bytes = (uint32_t)xPortGetMinimumEverFreeHeapSize();
#if AXIS_COMMAND_BENCH_ENABLE
    CanLink_Init(&can_providers);
    /* CAN alone submits Bench commands; precheck/identity never publish. */
#endif
    CurrentSense_Start();
    BoardPWM_StartTrigger();
    runtime_started = 1U;
    __DMB();
    BoardPWM_StartUpdateIRQ();
}

void AppRuntime_ResolverStep(void)
{
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
    uint32_t entry_cycles = DWT->CYCCNT;
    uint32_t gap_before = ad2s_sample_gap_count;
    AppWorkTiming work_timing;
    work_timing.telemetry_cycles = 0U;
    work_timing.diagnostic_cycles = 0U;
    app_task_phase = 1U;
#endif
    AD2S1210_Run_1kHz();
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
    work_timing.acquisition_end_cycles = DWT->CYCCNT;
    work_timing.acquisition_cycles = (uint32_t)(work_timing.acquisition_end_cycles - entry_cycles);
    /* TASK INTERVAL CHECK BEGIN */
    if ((ad2s_age_trace.state >= AD2S_AGE_EDGE_BY_CHECK) &&
        (app_task_interval_trace.state == APP_TASK_INTERVAL_WAITING))
        CaptureTaskInterval(previous_work_ready, previous_body_end_cycles, entry_cycles);
    /* TASK INTERVAL CHECK END */
    CaptureSampleGap(entry_cycles, gap_before);
    app_task_phase = 0U;
#endif
    app_task_iterations++;
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
    previous_work_timing = work_timing;
    previous_body_misses = app_task_deadline_misses;
    previous_work_ready = (uint32_t)(CurrentFeedback_IsReady() != 0U);
    previous_body_end_cycles = DWT->CYCCNT;
#endif
}

#if AXIS_COMMAND_BENCH_ENABLE
void AppRuntime_CanStep(void)
{
    /* Sticky expiry observation and publication have a single owner. */
    AxisCommandPort_ObserveTime();
    CanLink_Poll();
}
#endif

void AppRuntime_AxisStep(void)
{
    uint32_t now;
    uint32_t started;
    uint32_t saved = __get_PRIMASK();
    /* TIM1 has priority zero: a FreeRTOS task critical section alone would
     * not exclude it. Only fixed-size lifecycle decisions run masked. */
    __disable_irq();
    started = DWT->CYCCNT;
    AxisMachine_TaskStep();
    __DMB();
    RecordCriticalCycles(started);
    __set_PRIMASK(saved);

#if (BOARD_POWER_STAGE_MODE != BOARD_POWER_STAGE_DISABLED)
    if ((power_pwm_prepared == 0U) && (CurrentFeedback_IsReady() != 0U) &&
        (board_fault_mask == 0U))
    {
        PreparePowerPWM();
    }
#endif
    now = BoardIO_GetTickMs();
    /* Automatic Bench sequencer is intentionally not scheduled alongside CAN.
     * Its source remains available to the independent HOST regression suite. */
    if ((uint32_t)(now - last_telemetry_tick) >= APP_TELEMETRY_PERIOD_MS)
    {
        last_telemetry_tick = now;
#if AXIS_COMMAND_BENCH_ENABLE
        QueueTelemetry(now);
#else
        SendTelemetry();
#endif
    }
    if ((uint32_t)(now - last_diagnostic_tick) >= APP_DIAGNOSTIC_PERIOD_MS)
    {
        last_diagnostic_tick = now;
        /* Full stack scanning belongs to the preemptible idle hook. */
        app_heap_free_bytes = (uint32_t)xPortGetFreeHeapSize();
        app_heap_min_free_bytes = (uint32_t)xPortGetMinimumEverFreeHeapSize();
    }
}

/* FAST TICK BEGIN */
/* One TIM1 invocation owns this stack object. Each stage sets its fields
 * before use. No pointer or command escapes, and no RTOS calls are allowed.
 * Flags are 0/1. Only the selected ADC slot may write raw and sample_ok. */
typedef struct {
    AD2S1210_FeedbackSnapshot rotor;
    CurrentRaw raw;
    uint32_t started, now_ms, now_cycles;
    uint8_t feedback_fresh, feedback_ok;
    uint8_t sample_ok, command_permit;
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
    uint32_t previous_permit, epoch_before;
    uint32_t ready_current, ready_lockout, ready_fault;
#endif
} FastTick;

/* FastISR at entry, non-null tick. Check Board before any routine disable.
 * Fill rotor (rad, rpm), age flags and time (ms, CPU cycles). Bench also
 * takes the only ADC snapshot here. No return. Count bad feedback and
 * latch an immediate shutdown on guard failure or lost feedback in drive. */
static void ReadFastFeedback(FastTick *tick)
{
    if (!BoardSafety_OutputGuardOK(power_pwm_prepared))
        BoardSafety_LatchFault(BOARD_FAULT_OUTPUT_GUARD);
    if (board_fault_mask != 0U)
        BoardSafety_DisableOutputs();

#if AXIS_COMMAND_BENCH_ENABLE
    /* ADC EARLY READ BEGIN: tested from this production block on the host. */
    tick->sample_ok = CurrentSense_TryReadRaw(&tick->raw);
    /* ADC EARLY READ END */
#endif
    AD2S1210_GetSnapshot(&tick->rotor);
    tick->now_ms = BoardIO_GetTickMs();
    tick->now_cycles = DWT->CYCCNT;
    tick->feedback_fresh = (uint8_t)APP_FEEDBACK_FRESH(
        tick->now_ms, tick->rotor.sample_tick_ms, tick->now_cycles,
        tick->rotor.sample_cycles, feedback_age_limit_cycles);
    tick->feedback_ok = (uint8_t)(tick->rotor.valid && tick->rotor.speed_valid &&
                                  tick->feedback_fresh);
    if (!tick->feedback_ok)
    {
        app_feedback_invalid_count++;
        if (board_output_enabled)
            BoardSafety_LatchFault(BOARD_FAULT_FEEDBACK);
    }
}

/* FastISR after feedback, non-null tick. Consume the current command at
 * now_ms with pre-ADC readiness. Write this tick's provisional permit,
 * Axis/FOC state and slow divider. The port may disable power. Submit
 * any exit duty immediately. No return, enable or delayed start. */
static void BeginControlCycle(FastTick *tick)
{
    const uint8_t offsets_ready = CurrentFeedback_IsReady();
#if AXIS_COMMAND_BENCH_ENABLE
    const uint32_t lockout = resolver_dynamic_test_lockout_active;
    const uint32_t fault = board_fault_mask;
#if DRIVE_DIAGNOSTICS_ENABLE
    tick->previous_permit = axis_command_permit;
    tick->epoch_before = axis_command_epoch;
    tick->ready_current = offsets_ready;
    tick->ready_lockout = lockout;
    tick->ready_fault = fault;
#endif
    /* A protocol permit never installs a Bench command in the controller. */
    command_bench_ready = (uint32_t)APP_CAN_ENABLE(1U, 1U, offsets_ready,
        tick->feedback_ok, fault, lockout);
    tick->command_permit = AxisCommandPort_BeginBenchCycle(tick->now_ms, (uint8_t)command_bench_ready);
    CommitDuty(AxisMachine_BeginCycle(NULL, offsets_ready, board_fault_mask));
#else
    const uint8_t ready = (uint8_t)APP_CAN_ENABLE(1U, power_pwm_prepared,
        offsets_ready, tick->feedback_ok, board_fault_mask, resolver_dynamic_test_lockout_active);
    const AxisCommandFrame *frame = AxisCommandPort_BeginCycle(tick->now_ms,
        AxisMachine_Readiness(ready, (uint8_t)(tick->rotor.fault == 0U)));
    tick->command_permit = (uint8_t)(frame != NULL);
    CommitDuty(AxisMachine_BeginCycle(frame, offsets_ready, board_fault_mask));
#endif
    if (board_fault_mask != 0U) return;
    OpenFOC_SetRotorFeedback(tick->rotor.position_rad, tick->rotor.speed_rpm, tick->feedback_ok);
    if (++speed_loop_divider >= FOC_SPEED_DIVIDER)
    {
        speed_loop_divider = 0U;
        AxisMachine_RunSlow();
    }
}

/* UpdatePhaseCurrent only, while driving or holding a command. sample_ok
 * means this tick has a raw frame. Borrow current [A, V] for this call
 * only. NULL also covers valid offset frames. Return BOARD_FAULT_* bits
 * or zero. No state, hardware, command or output access. */
static uint32_t CheckRunProtection(uint8_t sample_ok, const CurrentFeedback *current)
{
    if (!sample_ok) return BOARD_FAULT_ADC_FRAME;

    /* Add confirmed voltage/current limits here for non-NULL current. */
    (void)current;
    return 0U;
}

/* FastISR after the slow slot, non-null tick. Use Bench's saved codes or
 * read Board once here (12-bit U/V/W/bus). Only fresh frames advance the
 * offset calibration. Trip before Clarke/Park, retire the command after
 * shutdown and submit any neutral duty. Invalidate FOC current on a miss,
 * fault or offset frame. No return, retry, enable or retained sample. */
static void UpdatePhaseCurrent(FastTick *tick)
{
    /* ADC RAW PROCESS BEGIN: tested from this production block on the host. */
#if !AXIS_COMMAND_BENCH_ENABLE
    tick->sample_ok = CurrentSense_TryReadRaw(&tick->raw);
#endif
    const CurrentFeedback *feedback = tick->sample_ok ? CurrentFeedback_Process(&tick->raw) : NULL;
    /* ADC RAW PROCESS END */
    if (!tick->sample_ok) app_adc_missed_count++;

    if (board_output_enabled || tick->command_permit)
    {
        const uint32_t reason = CheckRunProtection(tick->sample_ok, feedback);
        if (reason != 0U)
        {
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
            const uint32_t capture_adc_fault = (uint32_t)((board_fault_mask == 0U) &&
                tick->command_permit && !tick->sample_ok);
#endif
            BoardSafety_LatchFault(reason);
            AxisCommandPort_CloseActive(AXIS_CMD_FAULT);
            tick->command_permit = 0U;
            CommitDuty(AxisMachine_Disarm(CurrentFeedback_IsReady(), board_fault_mask));
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
            if (capture_adc_fault)
                CurrentSense_CaptureFault(tick->started, previous_fast_body_entry,
                    foc_isr_last_cycles, previous_fast_body_valid, axis_command_applied_seq);
#endif
        }
    }

    if ((board_fault_mask == 0U) && (feedback != NULL))
    {
        const FOC_PhaseCurrent phase_current = { .ia = feedback->ia, .ib = feedback->ib };
        OpenFOC_SetPhaseCurrent(&phase_current);
    }
    else
    {
        OpenFOC_SetPhaseCurrent(NULL);
    }
}

/* FinishControlCycle only, before masking IRQs. The completed tick must
 * be non-null. Read readiness and feedback flags, return diagnostic
 * AXIS_INHIBIT_* bits (zero if clear). No writes, hardware or permission. */
static uint32_t CollectInhibits(const FastTick *tick)
{
    uint32_t inhibits = 0U;
    if (!axis_command_configured) inhibits |= AXIS_INHIBIT_COMMAND_CONFIG;
    if (!tick->command_permit) inhibits |= AXIS_INHIBIT_NO_COMMAND;
    if (!power_pwm_prepared) inhibits |= AXIS_INHIBIT_PWM_NOT_PREPARED;
    if (!CurrentFeedback_IsReady()) inhibits |= AXIS_INHIBIT_CURRENT_OFFSETS;
    if (!tick->rotor.valid) inhibits |= AXIS_INHIBIT_POSITION;
    if (!tick->rotor.speed_valid) inhibits |= AXIS_INHIBIT_SPEED;
    if (!tick->feedback_fresh) inhibits |= AXIS_INHIBIT_FEEDBACK_AGE;
    if (!tick->sample_ok) inhibits |= AXIS_INHIBIT_ADC_FRAME;
    if (resolver_dynamic_test_lockout_active) inhibits |= AXIS_INHIBIT_TEST_LOCKOUT;
#if (BOARD_POWER_STAGE_MODE == BOARD_POWER_STAGE_DISABLED)
    inhibits |= AXIS_INHIBIT_POWER_DISABLED;
#endif
    return inhibits;
}

/* FastISR on every started tick, including faults. Borrow the completed
 * tick, never NULL. Recheck the live lease, Board veto and feedback under
 * PRIMASK. Sole normal enable request. Publish status and rpm together.
 * Restore IRQs before Axis completion and any final neutral overwrite.
 * No return. A veto removes power and cannot report successful alignment. */
static void FinishControlCycle(const FastTick *tick)
{
    const AxisOutputDecision output = AxisMachine_OutputDecision();
    uint32_t inhibits = CollectInhibits(tick);
    const uint32_t saved = __get_PRIMASK();
    __disable_irq();
#if DRIVE_DIAGNOSTICS_ENABLE
    const uint32_t critical_started = DWT->CYCCNT;
#endif
    uint8_t permit = (uint8_t)AxisCommandPort_FinalPermit(BoardIO_GetTickMs());
    if (!permit) inhibits |= AXIS_INHIBIT_NO_COMMAND;
    uint8_t allow = (uint8_t)APP_CAN_ENABLE(permit, power_pwm_prepared,
        CurrentFeedback_IsReady(), (uint8_t)(tick->feedback_ok && tick->sample_ok),
        board_fault_mask, resolver_dynamic_test_lockout_active);
    const uint8_t was_enabled = board_output_enabled;
    if (output.finish)
    {
        const uint32_t end_ms = BoardIO_GetTickMs();
        const uint32_t end_cycles = DWT->CYCCNT;
        if (!APP_FEEDBACK_FRESH(end_ms, tick->rotor.sample_tick_ms,
                    end_cycles, tick->rotor.sample_cycles, feedback_age_limit_cycles))
        {
            allow = 0U;
            inhibits |= AXIS_INHIBIT_FEEDBACK_AGE;
        }
        inhibits |= AXIS_INHIBIT_NO_COMMAND;
    }
    BoardSafety_SetOutputsEnabled((uint8_t)(allow && output.drive));
    if (board_fault_mask != 0U) inhibits |= AXIS_INHIBIT_FAULT;
    AxisStatus_Publish(board_output_enabled, output.aligning, inhibits);
    OpenFOC_GetSpeed(&telemetry_ref_rpm, &telemetry_feedback_rpm);
    __DMB();
#if DRIVE_DIAGNOSTICS_ENABLE
    RecordCriticalCycles(critical_started);
#endif
    __set_PRIMASK(saved);

    if (output.finish && permit)
    {
        const uint32_t result = AxisMachine_CompleteOperation(
            (uint8_t)(allow && !board_output_enabled), was_enabled, board_fault_mask);
        AxisCommandPort_CloseActive(result);
        permit = 0U;
    }
    CommitDuty(AxisMachine_EndCycle(permit, CurrentFeedback_IsReady(), board_fault_mask));
#if AXIS_COMMAND_BENCH_ENABLE && DRIVE_DIAGNOSTICS_ENABLE
    if (tick->previous_permit && !command_bench_ready)
        CaptureReadyLoss(tick->previous_permit, tick->epoch_before, command_bench_ready,
                         tick->now_cycles, tick->now_ms, &tick->rotor,
                         tick->ready_current, tick->ready_lockout, tick->ready_fault);
    previous_fast_body_entry = tick->started;
    previous_fast_body_valid = 1U;
#endif
}

void AppRuntime_FastISR(void)
{
    FastTick tick;
    tick.started = DWT->CYCCNT;
    if (!runtime_started) return;

    ReadFastFeedback(&tick);
    BeginControlCycle(&tick);
    UpdatePhaseCurrent(&tick);
    if (board_fault_mask == 0U)
        CommitDuty(AxisMachine_RunFast());
    FinishControlCycle(&tick);

    const uint32_t elapsed = (uint32_t)(DWT->CYCCNT - tick.started);
    foc_isr_last_cycles = elapsed;
    if (elapsed > foc_isr_max_cycles) foc_isr_max_cycles = elapsed;
    if (elapsed > foc_isr_budget_cycles) foc_isr_overrun_count++;
}
/* FAST TICK END */
