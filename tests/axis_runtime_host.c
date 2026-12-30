/* Normal-profile TIM1 integration. Include the real command port solely to
 * inject synthetic limits and validated frames AFTER the publisher. Never
 * link this test into firmware or infer hardware timing from the CPU clock. */
#include "axis_command.c"
#include "app_runtime.h"
#include "app_policy.h"
#include "axis_state_machine.h"
#include "open_foc.h"
#include "foc_config.h"
#include "board_pwm.h"
#include "current_sense.h"
#include "current_feedback.h"
#include "ad2s1210.h"
#include <stdio.h>
#include <stdlib.h>

typedef enum {
    SUCCESS, LATE_FEEDBACK, EXPIRED, ADC_MISS, RESOLVER_FAULT, STOP, LOST_ENABLE, BOARD_FAULT
} FinalTick;

static FinalTick scenario;
static unsigned assertions, ticks, adc_checks, adc_reads, snapshots;
#define CHECK(condition) do { ++assertions; if (!(condition)) { \
    fprintf(stderr, "FAIL line %d scenario %u tick %u: %s\n", \
            __LINE__, (unsigned)scenario, ticks, #condition); exit(1); } } while (0)

/* Runtime variables normally provided by app_runtime.c. */
static volatile uint8_t runtime_started, power_pwm_prepared, resolver_dynamic_test_lockout_active;
static uint8_t speed_loop_divider;
static uint32_t feedback_age_limit_cycles = 2000U;
static volatile float telemetry_ref_rpm, telemetry_feedback_rpm;
volatile uint32_t app_feedback_invalid_count, app_adc_missed_count;
volatile uint32_t foc_isr_last_cycles, foc_isr_max_cycles, foc_isr_overrun_count;
volatile uint32_t foc_isr_budget_cycles = 200U;

/* Test-only CPU and board replacements, called synchronously by the real
 * port and interrupt body. Values are ms, simulated cycles, radians, rpm,
 * ADC codes and duty ratios. No peripheral, RTOS thread or concurrent writer.
 * A fault disables the simulated output before notifying the real observer. */
HostDwt host_dwt;
volatile uint32_t board_fault_mask;
volatile uint8_t board_output_enabled;
static uint32_t now_ms, mask, resolver_fault;
static uint8_t final_tick, expire_at_adc;
static FOC_PhaseDuty duty;
static unsigned writes, neutral_writes, enables;
uint32_t BoardIO_GetTickMs(void) { return now_ms; }
uint32_t __get_PRIMASK(void) { return mask; }
void __disable_irq(void) { mask = 1U; }
void __set_PRIMASK(uint32_t saved) { mask = saved; }
void __DMB(void) {}
uint32_t __get_IPSR(void) { return 25U; }
osKernelState_t osKernelGetState(void) { return osKernelInactive; }
osThreadId_t osThreadGetId(void) { return NULL; }
void BoardSafety_DisableOutputs(void) { board_output_enabled = 0U; }
void BoardSafety_SetOutputsEnabled(uint8_t enable)
{
    CHECK(mask && !(enable && board_fault_mask));
    if (enable) enables++;
    board_output_enabled = enable;
}
void BoardSafety_LatchFault(uint32_t reason)
{
    BoardSafety_DisableOutputs();
    board_fault_mask |= reason;
    BoardSafety_OnFaultLatched();
}
void BoardPWM_WriteDuty(float u, float v, float w)
{
    writes++;
    if (u == 0.5f && v == 0.5f && w == 0.5f) neutral_writes++;
    duty.u = u;
    duty.v = v;
    duty.w = w;
}
void AD2S1210_GetSnapshot(AD2S1210_FeedbackSnapshot *s)
{
    s->sequence = ++snapshots;
    s->sample_cycles = DWT->CYCCNT;
    s->sample_tick_ms = now_ms;
    s->position_rad = 0.75f;
    s->speed_rpm = 0.0f;
    s->valid = s->speed_valid = 1U;
    s->fault = resolver_fault;
}
/* Host ISR only. Inject time changes and count simulated ADC attempts.
 * Fill this tick's non-null local raw codes on success, leave them alone
 * on a simulated miss. Single-threaded, no hardware. */
uint8_t CurrentSense_TryReadRaw(CurrentRaw *raw)
{
    adc_checks++;
    /* Change time after the initial guards, before the final permit. */
    if (final_tick && scenario == LATE_FEEDBACK) DWT->CYCCNT += feedback_age_limit_cycles + 1U;
    if (expire_at_adc) now_ms = command_core.active.expires_tick_ms;
    if (final_tick && scenario == ADC_MISS) return 0U;
    adc_reads++;
    raw->u = raw->v = raw->w = 2048U;
    raw->bus = 100U;
    return 1U;
}

#include "commit_duty_under_test.h"
#include "fast_isr_under_test.h"

/* Host scenario driver only. Submit opens a 2 s software lease for the given
 * opcode. Tick executes one real ISR body, then advances simulated ms. Each
 * scenario owns its fixtures until reset. Failed checks stop the process. */
static void Submit(uint32_t opcode)
{
    AxisCommandFrame f = { .command_seq = 0U };
    uint32_t seq;
    f.run_epoch = command_core.run_epoch;
    f.opcode = opcode;
    f.received_tick_ms = now_ms;
    f.expires_tick_ms = now_ms + 2000U;
    if (opcode == AXIS_CMD_CALIBRATE_ELECTRICAL) f.control_mode = AXIS_CMD_CALIBRATION_MODE;
    else {
        f.control_mode = AXIS_CMD_SPEED_MODE;
        f.speed_target_rpm = 5.0f;
        f.iq_limit_a = 1.0f;
    }
    CHECK(AxisCommand_Validate(&command_core.limits, &f, now_ms) == AXIS_CMD_OK);
    CHECK(AxisCommand_PublishValidated(&command_core, &f, now_ms, 0U, &seq) == AXIS_CMD_OK);
}

static void Tick(void)
{
    writes = neutral_writes = enables = 0U;
    AppRuntime_FastISR();
    if (++ticks % FOC_SPEED_DIVIDER == 0U) now_ms++;
}

static void PrepareCalibration(void)
{
    const AxisCommandLimits fixture = {1U, 1000.0f, 4.0f, 4000U};
    ticks = adc_checks = adc_reads = snapshots = 0U;
    board_fault_mask = board_output_enabled = resolver_fault = final_tick = expire_at_adc = 0U;
    axis_status_word = AXIS_STATUS_PACK(AXIS_OBS_BOOT, 0U);
    now_ms = DWT->CYCCNT = speed_loop_divider = 0U;
    runtime_started = power_pwm_prepared = 0U;
    AxisCommandPort_Init();
    CHECK(!axis_command_configured);
    AxisCommand_Init(&command_core, &fixture);
    CurrentFeedback_Init();
    CommitDuty(AxisMachine_Init());
    AppRuntime_FastISR();
    CHECK(!adc_checks && !snapshots && !board_output_enabled);
    runtime_started = 1U;
    while (ticks < 6095U) Tick();
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_CALIBRATING && !CurrentFeedback_IsReady());
    Tick(); /* 2000 settling frames and 4096 offset frames. */
    CHECK(CurrentFeedback_IsReady() && !board_output_enabled);
    while (ticks % FOC_SPEED_DIVIDER) Tick();
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE && !AxisMachine_ElectricalReady());
    power_pwm_prepared = 1U;
    Submit(AXIS_CMD_START);
    Tick();
    CHECK(command_core.receipt.result == AXIS_CMD_NOT_READY && !command_core.active_valid);
    resolver_fault = 64U;
    Submit(AXIS_CMD_CALIBRATE_ELECTRICAL);
    Tick();
    CHECK(command_core.receipt.result == AXIS_CMD_NOT_READY && !command_core.active_valid);
    resolver_fault = 0U;
    Submit(AXIS_CMD_CALIBRATE_ELECTRICAL);
    Tick();
    CHECK(!board_output_enabled && command_core.receipt.result == AXIS_CMD_APPLIED);
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_ELECTRICAL_CALIBRATION);
}

static void RunScenario(void)
{
    static const uint32_t expected[] = {
        AXIS_CMD_CALIBRATED, AXIS_CMD_NOT_READY, AXIS_CMD_EXPIRED, AXIS_CMD_FAULT,
        AXIS_CMD_NOT_READY, AXIS_CMD_STOPPED, AXIS_CMD_NOT_READY, AXIS_CMD_FAULT
    };
    uint32_t ticket;
    unsigned i, boundary;
    PrepareCalibration();
    boundary = (ticks / FOC_SPEED_DIVIDER + 1200U) * FOC_SPEED_DIVIDER;
    while (ticks + 1U < boundary) {
        Tick();
        CHECK(writes == 1U && board_output_enabled && duty.u != duty.v &&
              duty.v == duty.w && AxisMachine_IsAligning());
        if (ticks % FOC_SPEED_DIVIDER == 0U) AxisMachine_TaskStep();
    }
    CHECK(!AxisMachine_ElectricalReady() && AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_ALIGNING);
    if (scenario == RESOLVER_FAULT) resolver_fault = 64U;
    if (scenario == STOP) CHECK(AxisCommand_RequestStop(&command_core, &ticket) == AXIS_CMD_OK);
    if (scenario == LOST_ENABLE) board_output_enabled = 0U;
    if (scenario == BOARD_FAULT) BoardSafety_LatchFault(BOARD_FAULT_FEEDBACK);
    final_tick = 1U;
    expire_at_adc = (scenario == EXPIRED);
    Tick();
    final_tick = expire_at_adc = 0U;
    CHECK(writes && neutral_writes == writes && !enables);
    CHECK(!board_output_enabled && !command_core.active_valid && !axis_command_permit);
    CHECK(command_core.run_epoch == 2U && !AxisMachine_IsActive());
    CHECK(AxisMachine_ElectricalReady() == (scenario == SUCCESS));
    CHECK(command_core.result == expected[scenario]);
    CHECK(duty.u == 0.5f && duty.v == 0.5f && duty.w == 0.5f);
    CHECK((board_fault_mask != 0U) == (scenario == ADC_MISS || scenario == BOARD_FAULT));
    if (scenario == LATE_FEEDBACK)
        CHECK(AXIS_STATUS_INHIBITS(axis_status_word) & AXIS_INHIBIT_FEEDBACK_AGE);
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == (board_fault_mask ? AXIS_STATE_FAULT : AXIS_STATE_IDLE));
    CHECK(AXIS_STATUS_STATE(axis_status_word) == (board_fault_mask ? AXIS_OBS_FAULT : AXIS_OBS_IDLE));
    if (scenario == SUCCESS) {
        for (i = 0U; i < 80U; i++) { Tick(); CHECK(!board_output_enabled); }
        Submit(AXIS_CMD_START);
        Tick();
        CHECK(!board_output_enabled);
        AxisMachine_TaskStep();
        Tick();
        CHECK(board_output_enabled && AxisMachine_State() == AXIS_STATE_RUNNING && !AxisMachine_IsAligning());
        for (i = 0U; i < FOC_SPEED_DIVIDER; i++) Tick();
        CHECK(telemetry_ref_rpm > 0.0f && telemetry_feedback_rpm == 0.0f && duty.v != duty.w);
        CHECK(AxisCommand_RequestStop(&command_core, &ticket) == AXIS_CMD_OK);
        Tick();
        AxisMachine_TaskStep();
        CHECK(AxisMachine_State() == AXIS_STATE_IDLE && !board_output_enabled && AxisMachine_ElectricalReady());
        CHECK(writes && neutral_writes == writes && !enables);
        /* Repeat START and let a live speed command expire during the ADC
         * check. The pre-gate duty must be replaced with neutral on veto. */
        Submit(AXIS_CMD_START);
        Tick();
        AxisMachine_TaskStep();
        for (i = 0U; i < FOC_SPEED_DIVIDER; i++) Tick();
        CHECK(board_output_enabled && duty.v != duty.w);
        expire_at_adc = 1U;
        Tick();
        CHECK(command_core.result == AXIS_CMD_EXPIRED && !board_output_enabled && !enables);
        CHECK(writes == 2U && neutral_writes == 1U && duty.u == 0.5f &&
              duty.v == 0.5f && duty.w == 0.5f);
    }
    CHECK(!mask && adc_checks == ticks && snapshots == ticks);
    CHECK(adc_reads == ticks - (scenario == ADC_MISS));
    printf("PASS: final-tick scenario %u, %u FastISR calls\n", (unsigned)scenario, ticks);
}

int main(void)
{
    for (scenario = SUCCESS; scenario <= BOARD_FAULT; scenario++) RunScenario();
    printf("PASS: %u FastISR assertions, synthetic HOST inputs only\n", assertions);
    return 0;
}
