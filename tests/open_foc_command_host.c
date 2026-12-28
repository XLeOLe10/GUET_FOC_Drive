#include <stdio.h>
#include <stdlib.h>
#include "tim.h"
/* Inspect private PI and Watch state without exporting a writable handle. */
#include "open_foc.c"
#include "Xmath.h"
#include "axis_state_machine.h"
#include "board_pwm.h"

#include "commit_duty_under_test.h"
TIM_HandleTypeDef htim1 = { .arr = 2499U };
static unsigned int checks;
#define CHECK(x) do { checks++; if (!(x)) { \
    fprintf(stderr, "FAIL line %u: %s\n", (unsigned int)__LINE__, #x); \
    exit(1); } } while (0)

/* Synthetic software fixture, never motor commissioning parameters.
 * Actual production open_foc.c, Xmath.c and axis_command_core.c are linked.
 * These tests bypass the gateway deliberately to exercise only its validated
 * FOC adapter; they do not grant target output permission. */
static AxisCommandFrame frame(float rpm, float iq)
{
    AxisCommandFrame f = {1U, 2U, AXIS_CMD_START, AXIS_CMD_SPEED_MODE,
                          0.0f, 0.0f, 1U, 101U};
    f.speed_target_rpm = rpm;
    f.iq_limit_a = iq;
    return f;
}

/* Controller-only fixtures bypass the forward transform. The ADC suite
 * exercises real phase reconstruction and both transforms separately. */
static void inject_dq(float id, float iq, uint8_t valid)
{
    foc.feedback.id_a = id;
    foc.feedback.iq_a = iq;
    foc.feedback.current_valid = valid;
    foc.feedback.sample_angle = foc.runtime.theta_e;
    fast_sin_cos(foc.feedback.sample_angle, &foc.feedback.sine, &foc.feedback.cosine);
}

static void feedback(void)
{
    OpenFOC_SetRotorFeedback(0.0f, 0.0f, 1U);
    inject_dq(0.0f, 0.0f, 1U);
}

static void neutral(void)
{
    CHECK(htim1.ccr[0] == 1250U);
    CHECK(htim1.ccr[1] == 1250U);
    CHECK(htim1.ccr[2] == 1250U);
}

/* Existing controller tests begin at the first authorized control tick. */
static void begin_with_task(const AxisCommandFrame *f, uint8_t ready, uint32_t faults)
{
    CommitDuty(AxisMachine_BeginCycle(f, ready, faults));
    AxisMachine_TaskStep();
    if ((f != NULL) && (AxisMachine_IsActive() == 0U))
        CommitDuty(AxisMachine_BeginCycle(f, ready, faults));
}

/* Single-threaded CPU fixtures used by the tests below. Epoch 1 is the
 * offset request, a normal frame defaults to the next epoch. No external
 * inputs, clocks, locks or hardware. Setup leaves the real Axis idle and
 * fails the test if the requested readiness is not observed. */
static AxisCommandFrame calibration_frame(uint32_t epoch)
{
    AxisCommandFrame f = frame(0.0f, 0.0f);
    f.run_epoch = epoch;
    f.opcode = AXIS_CMD_CALIBRATE_ELECTRICAL;
    f.control_mode = AXIS_CMD_CALIBRATION_MODE;
    f.expires_tick_ms = f.received_tick_ms + 2000U;
    return f;
}

static void idle_after_offsets(void)
{
    CommitDuty(AxisMachine_Init());
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U));
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE);
    CHECK(!AxisMachine_ElectricalReady());
    feedback();
}

static void calibrated_idle(void)
{
    AxisCommandFrame c = calibration_frame(1U);
    unsigned n;
    idle_after_offsets();
    begin_with_task(&c, 1U, 0U);
    for (n = 0U; n < 1200U; n++) AxisMachine_RunSlow();
    CHECK(AxisMachine_OutputDecision().finish && !AxisMachine_IsActive());
    CommitDuty(AxisMachine_RunFast());
    CHECK(AxisMachine_CompleteOperation(1U, 1U, 0U) == AXIS_CMD_CALIBRATED);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U));
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE && AxisMachine_ElectricalReady());
}

/* Deliberately separate TIM1 and task calls, including missed task wakes. */
static void task_handoff(void)
{
    unsigned n;
    AxisCommandFrame f = frame(10.0f, 1.0f);
    calibrated_idle();
    for (n = 0U; n < 40U; n++) {
        CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
        if ((n % 20U) == 0U) AxisMachine_RunSlow();
        CommitDuty(AxisMachine_RunFast());
        CommitDuty(AxisMachine_EndCycle(1U, 1U, 0U));
        CHECK(AxisMachine_IsActive() == 0U && foc.command.speed_rpm == 0.0f);
        neutral();
    }
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U)); /* expired before task wake */
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE);
    f.run_epoch++;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    AxisMachine_TaskStep();
    CHECK(AxisMachine_IsActive() == 0U);
    CommitDuty(AxisMachine_BeginCycle(NULL, 1U, 0U)); /* STOP before execution */
    f.run_epoch++;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    CHECK(AxisMachine_IsActive() == 0U); /* stale approval */
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE);
    f.run_epoch++;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    f.opcode = AXIS_CMD_UPDATE;
    f.speed_target_rpm = 15.0f;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_RUNNING && !AxisMachine_IsActive());
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    CHECK(AxisMachine_IsActive() && !AxisMachine_IsAligning());
    CHECK(foc.command.speed_rpm == 15.0f);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U));
    CHECK(!AxisMachine_IsActive() && AxisMachine_State() == AXIS_STATE_RUNNING);
    neutral();
    f.run_epoch++;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U)); /* UPDATE alone */
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE);
    f.opcode = AXIS_CMD_START;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    AxisMachine_TaskStep();
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    CHECK(AxisMachine_IsActive() && !AxisMachine_IsAligning());
    CommitDuty(AxisMachine_Disarm(1U, 1U));
    CHECK(!AxisMachine_IsActive());
    neutral();
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    CHECK(!AxisMachine_IsActive());
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_FAULT);
}

/* A synthetic timer with a different period makes hard-coded counts visible. */
static void pwm_output_boundary(void)
{
    htim1.arr = 1023U;
    BoardPWM_WriteDuty(-0.25f, 0.375f, 1.25f);
    CHECK(htim1.ccr[0] == 51U);
    CHECK(htim1.ccr[1] == 384U);
    CHECK(htim1.ccr[2] == 972U);
    BoardPWM_WriteDuty(0.75f, 0.0f, 0.25f);
    CHECK(htim1.ccr[0] == 768U);
    CHECK(htim1.ccr[1] == 51U);
    CHECK(htim1.ccr[2] == 256U);
    {
        const FOC_PhaseDuty *neutral_duty = AxisMachine_Init();
        /* The algorithm can prepare a result but cannot touch the timer. */
        CHECK(neutral_duty && neutral_duty->u == 0.5f && neutral_duty->v == 0.5f && neutral_duty->w == 0.5f);
        CHECK(htim1.ccr[0] == 768U && htim1.ccr[1] == 51U && htim1.ccr[2] == 256U);
        CommitDuty(NULL);
        CHECK(htim1.ccr[0] == 768U && htim1.ccr[1] == 51U && htim1.ccr[2] == 256U);
        CommitDuty(neutral_duty);
        CHECK(AxisMachine_Disarm(1U, 0U) == NULL);
    }
    CHECK(htim1.ccr[0] == 512U && htim1.ccr[1] == 512U && htim1.ccr[2] == 512U);
    {
        AxisCommandFrame f = frame(10.0f, 0.5f);
        calibrated_idle();
        begin_with_task(&f, 1U, 0U);
        CHECK(AxisMachine_IsActive());
    }
    htim1.arr = 2499U;
    CommitDuty(AxisMachine_Disarm(1U, 0U));
    neutral();
}

#if DRIVE_DIAGNOSTICS_ENABLE
static void legacy_writes_without_command(void)
{
    unsigned int mode;
    CommitDuty(AxisMachine_Init());
    begin_with_task(NULL, 1U, 0U);
    feedback();
    for (mode = 0U; mode < 3U; mode++) {
        foc.debug.run_request = 1U;
        foc.debug.speed_step = 1;
        foc.debug.speed_target_rpm = 900.0f;
        foc.debug.iq_limit_a = 9.0f;
        foc.debug.mode_request = (FOC_ControlState)mode;
        foc.runtime.mode = (FOC_ControlState)mode;
        AxisMachine_RunSlow();
        CommitDuty(AxisMachine_RunFast());
        neutral();
        CHECK(foc.reference.iq_a == 0.0f);
        begin_with_task(NULL, 1U, 0U);
        CHECK(foc.debug.speed_step == 0);
        CHECK(foc.debug.run_request == 0U);
        CHECK(foc.debug.speed_target_rpm == 0.0f);
        CHECK(foc.debug.iq_limit_a == 0.0f);
    }
}

static void legacy_writes_do_not_override_active(void)
{
    AxisCommandFrame f = frame(10.0f, 0.25f);
    calibrated_idle();
    begin_with_task(&f, 1U, 0U);
    feedback();
    CHECK(foc.debug.aligning == 0U);
    foc.debug.run_request = 0U;
    foc.debug.speed_step = -1;
    foc.debug.speed_target_rpm = -900.0f;
    foc.debug.iq_limit_a = 9.0f;
    foc.debug.mode_request = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    foc.runtime.mode = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    /* Real runtime reapplies the same complete active frame before slow/fast. */
    begin_with_task(&f, 1U, 0U);
    AxisMachine_RunSlow();
    OpenFOC_EnforceCommandLimit();
    CHECK(foc.debug.run_request == 1U);
    CHECK(foc.debug.speed_target_rpm == 10.0f);
    CHECK(foc.reference.speed_rpm > 0.0f);
    CHECK(foc.debug.iq_limit_a == 0.25f);
    CHECK(foc.runtime.mode == FOC_CONTROL_SPEED_CURRENT_LOOP);
    CHECK(foc.debug.speed_step == 0);
    CHECK(foc.reference.iq_a <= 0.25f && foc.reference.iq_a >= -0.25f);
}

#endif

static void stop_start_without_slow_tick(void)
{
    AxisCommandFrame a = frame(10.0f, 0.5f);
    AxisCommandFrame b = frame(-20.0f, 0.25f);
    b.run_epoch++;
    calibrated_idle();
    begin_with_task(&a, 1U, 0U);
    AxisMachine_RunSlow();
    CHECK(AxisMachine_IsActive() && !AxisMachine_IsAligning());
    foc.control.speed.integral = 0.4f;
    foc.control.speed.output = 0.4f;
    foc.control.d.integral = 0.4f;
    foc.control.q.integral = 0.4f;
    begin_with_task(NULL, 1U, 0U); /* STOP at a non-slow cycle. */
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.control.speed.output == 0.0f);
    CHECK(foc.control.d.integral == 0.0f);
    CHECK(foc.control.q.integral == 0.0f);
    CHECK(!AxisMachine_IsActive() && AxisMachine_ElectricalReady());
    neutral();
    /* New START at the next fast cycle: no Ramp_1ms call between. */
    begin_with_task(&b, 1U, 0U);
    CHECK(AxisMachine_IsActive() && !AxisMachine_IsAligning());
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.reference.speed_rpm == 0.0f);
    CommitDuty(AxisMachine_RunFast());
    neutral(); /* Zero current error, no repeat of fixed alignment voltage. */
    CHECK(foc.reference.iq_a == 0.0f);
    CHECK(foc.command.speed_rpm == -20.0f);
}

/* Exercise the actual private controller through its public data boundary.
 * Bad values below are injected only to test the last-resort limiter. */
static void control_inputs_and_limits(void)
{
    static const uint32_t invalid[] = {0x7f800000UL, 0xff800000UL, 0x7fc00000UL};
    union { uint32_t bits; float value; } bad;
    unsigned i;
    FOC_Command cmd = { -17.0f, 0.125f };
    AxisCommandFrame request = frame(-12.5f, 0.5f);
    calibrated_idle();
    CommitDuty(AxisMachine_BeginCycle(&request, 1U, 0U));
    CHECK(foc.command.speed_rpm == 0.0f && foc.command.iq_limit_a == 0.0f);
    AxisMachine_TaskStep();
    request.opcode = AXIS_CMD_UPDATE;
    request.command_seq++;
    request.speed_target_rpm = -25.0f;
    request.iq_limit_a = 0.25f;
    CommitDuty(AxisMachine_BeginCycle(&request, 1U, 0U));
    CHECK(!AxisMachine_IsAligning() && AxisMachine_IsActive());
    CHECK(foc.command.speed_rpm == -25.0f && foc.command.iq_limit_a == 0.25f);
    CommitDuty(AxisMachine_Disarm(1U, 0U));
    CHECK(foc.command.speed_rpm == 0.0f && foc.command.iq_limit_a == 0.0f);

    OpenFOC_ApplyCommand(&cmd);
    cmd.speed_rpm = 0.0f;
    cmd.iq_limit_a = 0.0f;
    CHECK(foc.command.speed_rpm == -17.0f && foc.command.iq_limit_a == 0.125f);
    foc.reference.iq_a = 2.0f;
    foc.control.speed.output = -1.5f;
    foc.control.speed.integral = 1.25f;
    OpenFOC_EnforceCommandLimit();
    CHECK(foc.reference.iq_a == 0.125f && foc.control.speed.output == -0.125f);
    CHECK(foc.control.speed.integral == 0.125f);
    for (i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++) {
        bad.bits = invalid[i];
        foc.command.iq_limit_a = 1.0f;
        foc.reference.iq_a = bad.value;
        foc.control.speed.output = bad.value;
        foc.control.speed.integral = bad.value;
        OpenFOC_EnforceCommandLimit();
        CHECK(foc.reference.iq_a == 0.0f && foc.control.speed.output == 0.0f);
        CHECK(foc.control.speed.integral == 0.0f);
        foc.command.iq_limit_a = bad.value;
        foc.reference.iq_a = 1.0f;
        foc.control.speed.output = -1.0f;
        foc.control.speed.integral = 0.125f;
        OpenFOC_EnforceCommandLimit();
        CHECK(foc.reference.iq_a == 0.0f && foc.control.speed.output == 0.0f);
        CHECK(foc.control.speed.integral == 0.0f);
    }
    foc.command.iq_limit_a = -1.0f;
    foc.reference.iq_a = 0.1f;
    OpenFOC_EnforceCommandLimit();
    CHECK(foc.reference.iq_a == 0.0f);
    OpenFOC_ApplyCommand(NULL);
    foc.reference.iq_a = 2.0f;
    OpenFOC_EnforceCommandLimit();
    CHECK(foc.reference.iq_a == 0.0f);
}

static void limit_drop_without_slow_tick(void)
{
    AxisCommandFrame a = frame(10.0f, 2.0f);
    AxisCommandFrame b = frame(20.0f, 0.25f);
    calibrated_idle();
    b.opcode = AXIS_CMD_UPDATE;
    begin_with_task(&a, 1U, 0U);
    foc.reference.iq_a = 1.5f;
    foc.control.speed.output = -1.5f;
    foc.control.speed.integral = 1.5f;
    begin_with_task(&b, 1U, 0U);
    CommitDuty(AxisMachine_RunFast()); /* No slow PI update has occurred. */
    CHECK(foc.reference.iq_a == 0.25f);
    CHECK(foc.control.speed.output == -0.25f);
    CHECK(foc.control.speed.integral == 0.25f);
    CHECK(foc.command.speed_rpm == 20.0f);
    b.iq_limit_a = 0.0f;
    begin_with_task(&b, 1U, 0U);
    CommitDuty(AxisMachine_RunFast());
    CHECK(foc.reference.iq_a == 0.0f);
    CHECK(foc.control.speed.output == 0.0f);
    CHECK(foc.control.speed.integral == 0.0f);
}


/* 006 phase contract. These checks inspect the actual Axis controller,
 * never a replacement state model. 1200 below is a slow-call count, not a
 * simulated wall-clock or physical-alignment guarantee. */
static void expect_phase(AxisState phase)
{
    if (phase != AXIS_STATE_BOOT) AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == phase);
    CHECK(AxisMachine_IsAligning() == (phase == AXIS_STATE_ELECTRICAL_CALIBRATION));
#if DRIVE_DIAGNOSTICS_ENABLE
    CHECK(foc.debug.aligning == AxisMachine_IsAligning());
#endif
}

static void axis_lifecycle(void)
{
    AxisCommandFrame f = frame(10.0f, 0.5f);
    AxisCommandFrame c = calibration_frame(3U);
    CommitDuty(AxisMachine_Init());
    feedback();
    expect_phase(AXIS_STATE_BOOT);
    CHECK(AxisMachine_IsActive() == 0U);
    begin_with_task(&f, 0U, 0U);
    expect_phase(AXIS_STATE_CALIBRATING);
    CHECK(!AxisMachine_CanRequest(c.opcode));
    AxisMachine_RunSlow();
    CommitDuty(AxisMachine_RunFast());
    neutral();
    CHECK(!AxisMachine_IsActive());
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U)); /* final offset sample */
    expect_phase(AXIS_STATE_IDLE);
    CHECK(AxisMachine_CanRequest(c.opcode) && !AxisMachine_CanRequest(f.opcode));
    begin_with_task(&f, 1U, 0U); /* START without electrical calibration */
    expect_phase(AXIS_STATE_IDLE);
    f.opcode = AXIS_CMD_UPDATE;
    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_IDLE);
    CHECK(!AxisMachine_IsActive() && foc.command.speed_rpm == 0.0f);
    CommitDuty(AxisMachine_BeginCycle(&c, 1U, 0U));
    CHECK(!AxisMachine_CanRequest(c.opcode)); /* Pending approval. */
    CHECK(!AxisMachine_IsActive());
    AxisMachine_TaskStep();
    CHECK(!AxisMachine_IsActive());
    CommitDuty(AxisMachine_BeginCycle(&c, 1U, 0U));
    CHECK(AxisMachine_IsActive() && AxisMachine_IsAligning());
    CHECK(!AxisMachine_CanRequest(AXIS_CMD_START) && !AxisMachine_CanRequest(c.opcode));
    CommitDuty(AxisMachine_RunFast());
    CHECK(htim1.ccr[0] != htim1.ccr[1]);
    /* Observer reports actual enable, even with an active control phase. */
    AxisStatus_Publish(0U, 1U, AXIS_INHIBIT_POWER_DISABLED);
    CHECK(AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_IDLE);
    expect_phase(AXIS_STATE_ELECTRICAL_CALIBRATION);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U)); /* expiry at final check */
    expect_phase(AXIS_STATE_IDLE);
    neutral();
    CHECK(!AxisMachine_IsActive() && !AxisMachine_ElectricalReady());
    c.run_epoch++;
    begin_with_task(&c, 1U, 0U);
    AxisMachine_RunSlow();
    CommitDuty(AxisMachine_EndCycle(1U, 1U, 0U));
    expect_phase(AXIS_STATE_ELECTRICAL_CALIBRATION);
    AxisStatus_Publish(1U, 1U, 0U);
    CHECK(AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_ALIGNING);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 1U));
    expect_phase(AXIS_STATE_FAULT);
    neutral();
    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_FAULT);
    CHECK(!AxisMachine_IsActive() && !AxisMachine_ElectricalReady());
    CommitDuty(AxisMachine_Init());
    begin_with_task(NULL, 0U, 1U);
    expect_phase(AXIS_STATE_FAULT);
}

static void run_phase_idle_and_mirror(void)
{
    unsigned int n;
    CommitDuty(AxisMachine_Init());
    expect_phase(AXIS_STATE_BOOT);
    begin_with_task(NULL, 1U, 0U);
    expect_phase(AXIS_STATE_IDLE);
    neutral();
    for (n = 0U; n < 1201U; n++) {
        begin_with_task(NULL, 1U, 0U);
        AxisMachine_RunSlow();
    }
    expect_phase(AXIS_STATE_IDLE);
    CHECK(!AxisMachine_ElectricalReady());
#if DRIVE_DIAGNOSTICS_ENABLE
    foc.debug.aligning = 1U;
    foc.debug.run_request = 1U;
    foc.debug.mode_request = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    foc.runtime.mode = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    /* Getter is read-only and must ignore spoofed public diagnostic mirrors. */
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE);
    CHECK(foc.debug.aligning == 1U);
#endif
    begin_with_task(NULL, 1U, 0U); /* Refresh even though private command was idle. */
    expect_phase(AXIS_STATE_IDLE);
    feedback();
    CommitDuty(AxisMachine_RunFast());
    neutral();
}

/* Host-only terminal-cycle vetoes. Each case starts with a valid offset,
 * requests a replacement, then injects one failure before commitment.
 * The fixture owns all state synchronously and only uses timer stubs. */
static void calibration_vetoes(void)
{
    enum { STOP_EARLY, EXPIRED, REVOKED, BAD_ROTOR, BAD_ANGLE, LOST_CURRENT, DISABLED, FAULT };
    unsigned n, reason;
    AxisCommandFrame c = calibration_frame(2U);
    AxisCommandFrame f = frame(10.0f, 0.5f);
    f.run_epoch = 3U;
    for (reason = STOP_EARLY; reason <= FAULT; reason++) {
        calibrated_idle();
        begin_with_task(&c, 1U, 0U);
        CHECK(!AxisMachine_ElectricalReady());
        OpenFOC_SetRotorFeedback(0.5f, 0.0f, 1U);
        for (n = 0U; n < 1199U; n++) AxisMachine_RunSlow();
        CHECK(!AxisMachine_OutputDecision().finish);
        if (reason == STOP_EARLY) {
            CommitDuty(AxisMachine_BeginCycle(NULL, 1U, 0U));
        } else {
            if (reason == BAD_ROTOR) OpenFOC_SetRotorFeedback(0.5f, 0.0f, 0U);
            if (reason == BAD_ANGLE) OpenFOC_SetRotorFeedback(7.0f, 0.0f, 1U);
            if (reason == DISABLED) foc.config.auto_calibrate_offset = 0U;
            AxisMachine_RunSlow();
            if (reason == LOST_CURRENT) OpenFOC_SetPhaseCurrent(NULL);
            CommitDuty(AxisMachine_RunFast());
            neutral();
            CHECK(AxisMachine_OutputDecision().finish && !AxisMachine_ElectricalReady());
            if (reason != EXPIRED && reason != FAULT)
                CHECK(AxisMachine_CompleteOperation(reason != REVOKED, 1U, 0U) == AXIS_CMD_NOT_READY);
            CommitDuty(AxisMachine_EndCycle(0U, 1U, reason == FAULT));
            foc.config.auto_calibrate_offset = 1U;
        }
        expect_phase(reason == FAULT ? AXIS_STATE_FAULT : AXIS_STATE_IDLE);
        CHECK(!AxisMachine_ElectricalReady() && !AxisMachine_OutputDecision().finish);
        CHECK(foc.config.theta_offset_rad == 0.0f);
        feedback();
        begin_with_task(&f, 1U, 0U);
        CHECK(!AxisMachine_IsActive());
        neutral();
    }
}

/* Pure CPU adapter of the EXISTING runtime contract: after actual core Tick,
 * project active or NULL. No port, IRQ, physical gate or scheduler is simulated. */
static void project_core(AxisCommandCore *core)
{
    begin_with_task(core->active_valid != 0U ? &core->active : NULL,
                           1U, core->fault_latched);
}

static AxisCommandFrame core_frame(const AxisCommandCore *core, uint32_t now)
{
    AxisCommandFrame f = frame(10.0f, 0.5f);
    f.command_seq = 0U;
    f.run_epoch = core->run_epoch;
    f.received_tick_ms = now;
    f.expires_tick_ms = now + 2000U;
    return f;
}

static void publish_core(AxisCommandCore *core, AxisCommandFrame *f, uint32_t now)
{
    uint32_t seq = 0U;
    CHECK(AxisCommand_Validate(&core->limits, f, now) == AXIS_CMD_OK);
    CHECK(AxisCommand_PublishValidated(core, f, now, 0U, &seq) == AXIS_CMD_OK);
    CHECK(seq != 0U);
}

static void cancelled_phase_and_integrators(AxisState state)
{
    expect_phase(state);
    CHECK(!AxisMachine_IsActive());
    CHECK(foc.reference.speed_rpm == 0.0f);
    CHECK(foc.reference.iq_a == 0.0f);
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.control.speed.output == 0.0f);
    CHECK(foc.control.d.integral == 0.0f);
    CHECK(foc.control.q.integral == 0.0f);
    neutral();
}

/* Main calls this isolated command-core test with no inputs. CPU-only,
 * no shared writers or hardware. Require rejection of nonzero targets,
 * wrong modes and attempts to replace an ongoing calibration. */
static void calibration_command_isolation(void)
{
    const AxisCommandLimits limits = {1U, 1000.0f, 4.0f, 5000U};
    AxisCommandCore core;
    AxisCommandFrame c = calibration_frame(1U);
    AxisCommandFrame f;
    AxisCommand_Init(&core, &limits);
    c.command_seq = 0U;
    c.control_mode = AXIS_CMD_SPEED_MODE;
    CHECK(AxisCommand_Validate(&limits, &c, 1U) == AXIS_CMD_UNSUPPORTED_MODE);
    c.control_mode = AXIS_CMD_CALIBRATION_MODE;
    c.speed_target_rpm = 1.0f;
    CHECK(AxisCommand_Validate(&limits, &c, 1U) == AXIS_CMD_INVALID);
    c.speed_target_rpm = 0.0f;
    c.iq_limit_a = 0.1f;
    CHECK(AxisCommand_Validate(&limits, &c, 1U) == AXIS_CMD_INVALID);
    c.iq_limit_a = 0.0f;
    publish_core(&core, &c, 1U);
    AxisCommand_Tick(&core, 1U, 0U, 0U);
    CHECK(core.result == AXIS_CMD_NOT_READY && !core.active_valid);
    publish_core(&core, &c, 2U);
    AxisCommand_Tick(&core, 2U, 0U, 1U);
    CHECK(core.result == AXIS_CMD_APPLIED && core.active_valid);
    f = core_frame(&core, 3U);
    publish_core(&core, &f, 3U);
    AxisCommand_Tick(&core, 3U, 0U, 1U);
    CHECK(core.result == AXIS_CMD_ALREADY_RUNNING);
    f.opcode = AXIS_CMD_UPDATE;
    publish_core(&core, &f, 4U);
    AxisCommand_Tick(&core, 4U, 0U, 1U);
    CHECK(core.result == AXIS_CMD_BUSY);
    publish_core(&core, &c, 5U);
    AxisCommand_Tick(&core, 5U, 0U, 1U);
    CHECK(core.result == AXIS_CMD_BUSY);
    CHECK(core.active.opcode == c.opcode && core.active.command_seq == 2U);
    CHECK(core.active.expires_tick_ms == c.expires_tick_ms);
}

static void core_cancellation_projects_idle(void)
{
    static const uint32_t reasons[] = {
        AXIS_CMD_STOPPED, AXIS_CMD_EXPIRED, AXIS_CMD_NOT_READY, AXIS_CMD_FAULT
    };
    /* Synthetic limits only; enough lease to cover the host slow-call loop.
     * No production commissioning values or output permissions are supplied. */
    const AxisCommandLimits limits = {1U, 1000.0f, 4.0f, 5000U};
    unsigned int closed;
    unsigned int action;
    for (closed = 0U; closed < 2U; closed++) {
        for (action = 0U; action < sizeof(reasons) / sizeof(reasons[0]); action++) {
            AxisCommandCore core;
            AxisCommandFrame f;
            uint32_t n;
            uint32_t now;
            uint32_t ticket = 0U;
            uint32_t seq = 0U;
            uint32_t fault;
            uint32_t ready;
            AxisCommand_Init(&core, &limits);
            idle_after_offsets();
            f = calibration_frame(core.run_epoch);
            f.command_seq = 0U;
            f.received_tick_ms = 0U;
            f.expires_tick_ms = 2000U;
            publish_core(&core, &f, 0U);
            AxisCommand_Tick(&core, 0U, 0U, 1U);
            project_core(&core);
            expect_phase(AXIS_STATE_ELECTRICAL_CALIBRATION);
            if (closed != 0U) {
                for (n = 1U; n <= 1200U; n++) {
                    AxisCommand_Tick(&core, n, 0U, 1U);
                    project_core(&core);
                    AxisMachine_RunSlow();
                }
                CHECK(AxisMachine_OutputDecision().finish && !AxisMachine_IsActive());
                AxisCommand_Revoke(&core, AxisMachine_CompleteOperation(1U, 1U, 0U));
                CHECK(core.result == AXIS_CMD_CALIBRATED);
                CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U));
                CHECK(core.run_epoch == 2U && !core.active_valid);
                CHECK(AxisCommand_PublishValidated(&core, &f, 1200U, 0U, &seq)
                      == AXIS_CMD_STALE_EPOCH);
                expect_phase(AXIS_STATE_IDLE);
                f = core_frame(&core, 1200U);
                publish_core(&core, &f, 1200U);
                AxisCommand_Tick(&core, 1200U, 0U, 1U);
                project_core(&core);
                expect_phase(AXIS_STATE_RUNNING);
            }
            foc.reference.speed_rpm = 3.0f;
            foc.reference.iq_a = 0.4f;
            foc.control.speed.integral = 0.4f;
            foc.control.speed.output = 0.4f;
            foc.control.d.integral = 0.4f;
            foc.control.q.integral = 0.4f;
            now = closed != 0U ? 1201U : 1U;
            if (action == 0U) {
                CHECK(AxisCommand_RequestStop(&core, &ticket) == AXIS_CMD_OK);
                CHECK(ticket != 0U);
                /* Task-side request alone does not write FOC private state. */
                CHECK(AxisMachine_State() ==
                      (closed != 0U ? AXIS_STATE_RUNNING : AXIS_STATE_ELECTRICAL_CALIBRATION));
            } else if (action == 1U) {
                now = f.expires_tick_ms;
            }
            fault = action == 3U ? 1U : 0U;
            ready = action == 2U ? 0U : 1U;
            AxisCommand_Tick(&core, now, fault, ready);
            project_core(&core);
            CHECK(core.result == reasons[action]);
            CHECK(core.active_valid == 0U);
            CHECK(core.run_epoch == (closed ? 3U : 2U));
            cancelled_phase_and_integrators(fault ? AXIS_STATE_FAULT : AXIS_STATE_IDLE);
            /* Restoring external conditions never resurrects the old command. */
            AxisCommand_Tick(&core, now + 1U, 0U, 1U);
            project_core(&core);
            AxisMachine_RunSlow();
            cancelled_phase_and_integrators(fault ? AXIS_STATE_FAULT : AXIS_STATE_IDLE);
            f = core_frame(&core, now + 2U);
            if (action == 3U) {
                CHECK(AxisCommand_Validate(&core.limits, &f, now + 2U) == AXIS_CMD_OK);
                CHECK(AxisCommand_PublishValidated(&core, &f, now + 2U, 0U, &seq)
                      == AXIS_CMD_FAULT);
                AxisCommand_Tick(&core, now + 2U, 0U, 1U);
                project_core(&core);
                expect_phase(AXIS_STATE_FAULT); /* Latched fault has no clear API. */
            } else {
                if (!closed) { /* Interrupted electrical calibration needs a new request. */
                    f.opcode = AXIS_CMD_CALIBRATE_ELECTRICAL;
                    f.control_mode = AXIS_CMD_CALIBRATION_MODE;
                    f.speed_target_rpm = 0.0f;
                    f.iq_limit_a = 0.0f;
                }
                publish_core(&core, &f, now + 2U);
                AxisCommand_Tick(&core, now + 2U, 0U, 1U);
                project_core(&core);
                expect_phase(closed ? AXIS_STATE_RUNNING : AXIS_STATE_ELECTRICAL_CALIBRATION);
            }
        }
    }
}

/* The first approved START runs current PI without waiting for speed PI. */
static void closed_loop_pi_wiring(void)
{
    AxisCommandFrame f = frame(10.0f, 1.0f);
    float d_integral, q_integral;
    calibrated_idle();
    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_RUNNING);
    inject_dq(-0.5f, 0.25f, 1U);
    CommitDuty(AxisMachine_RunFast());
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.control.d.integral > 2.49e-7f && foc.control.d.integral < 2.51e-7f);
    CHECK(foc.control.q.integral < -9.99e-7f && foc.control.q.integral > -1.01e-6f);
    CHECK(foc.control.d.output > 0.15000f && foc.control.d.output < 0.15001f);
    CHECK(foc.control.q.output < -0.08750f && foc.control.q.output > -0.08751f);
    d_integral = foc.control.d.integral;
    q_integral = foc.control.q.integral;
    AxisMachine_RunSlow(); /* Initializing the ramp must preserve fast PI state. */
    CHECK(foc.control.d.integral == d_integral);
    CHECK(foc.control.q.integral == q_integral);
    OpenFOC_EnforceCommandLimit();
    CHECK(foc.control.speed.integral > 1.59e-5f && foc.control.speed.integral < 1.61e-5f);
    CHECK(foc.reference.iq_a == foc.control.speed.output);
    CHECK(foc.reference.iq_a > 0.030015f && foc.reference.iq_a < 0.030017f);
    begin_with_task(NULL, 1U, 0U);
    CHECK(foc.control.speed.output == 0.0f);
    CHECK(foc.control.d.output == 0.0f && foc.control.q.output == 0.0f);
    neutral();
}

/* Exercise the handoff in TIM1 order with nonzero angle and speed. The
 * synthetic input uses the current board's negative angle/speed directions. */
static void alignment_to_pwm(void)
{
    AxisCommandFrame c = calibration_frame(1U);
    AxisCommandFrame f = frame(-10.0f, 0.5f);
    unsigned int n;
    float d_integral;
    float q_integral;
    idle_after_offsets();
    begin_with_task(&c, 1U, 0U);
    OpenFOC_SetRotorFeedback(0.75f, -2.0f, 1U);
    inject_dq(-0.25f, 0.125f, 1U);
    CommitDuty(AxisMachine_RunFast()); /* Calibration before first slow tick. */
    CHECK(foc.runtime.theta_e == 0.0f);
    CHECK(foc.control.d.integral == 0.0f && foc.control.q.integral == 0.0f);
    CHECK(htim1.ccr[0] == 1343U && htim1.ccr[1] == 1156U && htim1.ccr[2] == 1156U);
    for (n = 0U; n < 1199U; n++) {
        if ((n % 20U) == 0U) begin_with_task(&c, 1U, 0U);
        AxisMachine_RunSlow();
    }
    expect_phase(AXIS_STATE_ELECTRICAL_CALIBRATION);
    CHECK(!AxisMachine_OutputDecision().finish && !AxisMachine_ElectricalReady());
    CHECK(AxisMachine_CompleteOperation(1U, 1U, 0U) == AXIS_CMD_NOT_READY); /* Too early. */

    OpenFOC_SetRotorFeedback(1.25f, -3.0f, 1U);
    AxisMachine_RunSlow();
    CHECK(AxisMachine_OutputDecision().finish && !AxisMachine_IsActive());
    inject_dq(-0.25f, 0.125f, 1U);
    CommitDuty(AxisMachine_RunFast());
    neutral(); /* No current PI or output on the last calibration tick. */
    CHECK(foc.control.d.output == 0.0f && foc.control.q.output == 0.0f);
    CHECK(!AxisMachine_ElectricalReady() && foc.config.theta_offset_rad == 0.0f);
    CHECK(AxisMachine_CompleteOperation(1U, 1U, 0U) == AXIS_CMD_CALIBRATED);
    CHECK(foc.config.theta_offset_rad == 1.25f && foc.runtime.theta_e == 0.0f);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U));
    expect_phase(AXIS_STATE_IDLE);
    CHECK(AxisMachine_ElectricalReady() && !AxisMachine_IsActive());
    CHECK(AxisMachine_CanRequest(f.opcode) && AxisMachine_CanRequest(c.opcode));
    CHECK(!AxisMachine_CanRequest(AXIS_CMD_UPDATE));
    CHECK(foc.reference.speed_rpm == 0.0f && foc.reference.iq_a == 0.0f);
    for (n = 0U; n < 1201U; n++) AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_IDLE);
    neutral();

    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_RUNNING);
    CHECK(AxisMachine_IsActive());
    CHECK(!AxisMachine_CanRequest(c.opcode));
    AxisStatus_Publish(1U, AxisMachine_IsAligning(), 0U);
    CHECK(AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_RUNNING);
    OpenFOC_SetRotorFeedback(1.25f, -3.0f, 1U);
    inject_dq(-0.25f, 0.125f, 1U);
    CommitDuty(AxisMachine_RunFast());
    CHECK(foc.control.d.output > 0.0f && foc.control.q.output < 0.0f);
    CHECK(foc.output.u > foc.output.w && foc.output.w > foc.output.v);
    CHECK(htim1.ccr[0] > htim1.ccr[2] && htim1.ccr[2] > htim1.ccr[1]);

    OpenFOC_SetRotorFeedback(1.0f, -4.0f, 1U); /* New speed at first slow tick. */
    CHECK(foc.runtime.theta_e == 0.25f); /* Already available to Park before fast PI. */
    AxisMachine_RunSlow();
    CHECK(foc.reference.speed_rpm > 3.799f && foc.reference.speed_rpm < 3.801f);
    CHECK(foc.reference.iq_a < 0.0f && foc.reference.iq_a == foc.control.speed.output);
    d_integral = foc.control.d.integral;
    q_integral = foc.control.q.integral;
    inject_dq(1.0f, 1.0f, 0U);
    CommitDuty(AxisMachine_RunFast());
    neutral();
    CHECK(foc.output.u == 0.5f && foc.output.v == 0.5f && foc.output.w == 0.5f);
    CHECK(foc.control.d.integral == d_integral && foc.control.q.integral == q_integral);
    CommitDuty(AxisMachine_Disarm(1U, 0U));

    /* A fresh START reuses the previous offset, even 1200 slow ticks later. */
    expect_phase(AXIS_STATE_IDLE);
    f.run_epoch++;
    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_RUNNING);
    OpenFOC_SetRotorFeedback(0.5f, 0.0f, 1U);
    for (n = 0U; n < 1200U; n++) AxisMachine_RunSlow();
    CHECK(foc.config.theta_offset_rad == 1.25f && foc.runtime.theta_e == 0.75f);
    CommitDuty(AxisMachine_Disarm(1U, 0U));
    CommitDuty(AxisMachine_Init());
    CHECK(!AxisMachine_ElectricalReady());
    foc.config.theta_offset_rad = 0.0f;
}

static void pi_instances_and_limits(void)
{
    FOC_PI first = {1.0f, 2.0f, 0.0f, 0.0f};
    FOC_PI other = {0.5f, 1.0f, 0.0f, 0.0f};
    /* Compare stored floats even on x87 hosts with extended literals. */
    static const volatile float gains[] = {0.30f, 0.01f, 0.35f, 0.08f, 0.15f, 0.08f};
    CHECK(foc.control.d.kp == gains[0] && foc.control.d.ki == gains[1]);
    CHECK(foc.control.q.kp == gains[2] && foc.control.q.ki == gains[3]);
    CHECK(foc.control.speed.kp == gains[4] && foc.control.speed.ki == gains[5]);

    /* Exactly at a rail, freeze integration in the outward direction. */
    FOC_PI_Run(&first, 1.0f, 0.25f, 1.0f, 0.5f);
    CHECK(first.output == 1.0f && first.integral == 0.0f);
    FOC_PI_Run(&first, -2.0f, 0.25f, 1.0f, 0.5f);
    CHECK(first.output == -1.0f && first.integral == 0.0f);
    FOC_PI_Run(&other, 0.5f, 0.25f, 1.0f, 0.5f);
    CHECK(other.output == 0.375f && other.integral == 0.125f);
    FOC_PI_Run(&first, 0.5f, 0.5f, 1.0f, 0.25f);
    CHECK(first.output == 0.75f && first.integral == 0.25f);
    /* Tighten output only. The old integral may still exceed that rail. */
    FOC_PI_Run(&first, -0.125f, 0.25f, 0.125f, 0.25f);
    CHECK(first.integral == 0.1875f && first.output == 0.0625f);
    first.integral = -0.25f;
    FOC_PI_Run(&first, 0.125f, 0.25f, 0.125f, 0.25f);
    CHECK(first.integral == -0.1875f && first.output == -0.0625f);
    FOC_PI_Reset(&first);
    CHECK(first.integral == 0.0f && first.output == 0.0f);
    CHECK(first.kp == 1.0f && first.ki == 2.0f);
    CHECK(other.output == 0.375f && other.integral == 0.125f);
}

static void modulation_and_feedback(void)
{
    float u, v, w;
    CurrentFeedback phase = { .ia = 0.25f, .ib = -0.125f, .ic = -0.125f, .vbus = 24.0f };
    CommitDuty(AxisMachine_Init());
    CHECK(FOC_SPEED_DIVIDER == 20U);
    SVPWM(0.2f, 0.0f, &u, &v, &w);
    CHECK(Value_fabsf(u - 0.65f) < 1e-6f);
    CHECK(Value_fabsf(v - 0.35f) < 1e-6f && w == v);
    SVPWM(0.0f, 0.2f, &u, &v, &w);
    CHECK(u == 0.5f && Value_fabsf(v - 0.67320508f) < 1e-6f);
    CHECK(Value_fabsf(w - 0.32679492f) < 1e-6f);
    SVPWM(0.0f, 0.6f, &u, &v, &w);
    CHECK(v > 1.0f && w < 0.0f); /* Board still owns the final clamp. */
    SVPWM_SectorReference(0.0f, 0.2f, 0.0f, 1.0f, &u, &v, &w);
    CHECK(Value_fabsf(v - 0.60f) < 1e-5f);

    OpenFOC_SetRotorFeedback(-Value_PI / 2.0f, -2.0f, 1U);
    OpenFOC_SetPhaseCurrent(&phase);
    CHECK(foc.feedback.current_valid && foc.feedback.speed_rpm == 2.0f);
    CHECK(Value_fabsf(foc.feedback.id_a) < 1e-5f);
    CHECK(Value_fabsf(foc.feedback.iq_a + 0.25f) < 1e-5f);
    {
        const FOC_PhaseDuty *result = OpenFOC_Run_20kHz(1U);
        CHECK(result == &foc.output && result->u != result->v);
        neutral(); /* still the old CCRs */
        CommitDuty(result);
    }
    CHECK(foc.runtime.theta_e == 0.0f && foc.feedback.sample_angle > 1.5f);
    CHECK(htim1.ccr[0] == 1343U && htim1.ccr[1] == 1156U && htim1.ccr[2] == 1156U);
    OpenFOC_SetPhaseCurrent(NULL);
    CommitDuty(OpenFOC_Run_20kHz(0U));
    CHECK(!foc.feedback.current_valid);
    neutral();
}

/* Retained bench algorithms use an isolated handle, never the run command. */
static void commissioning_algorithms(void)
{
    FOC_Handle test = foc;
    unsigned tick;
    test.feedback.speed_rpm = 50.0f;
    test.feedback.motion_valid = 1U;
    test.runtime.ramped_speed_ref_rpm = 50.0f;
    test.identify.test_speed_rpm = 50.0f;
    test.identify.test_pole_pairs = 4.0f;
    FOC_ResetPolePairEstimator(&test);
    for (tick = 1U; tick < 1000U; ++tick) FOC_RunResolverTest(&test);
    CHECK(!test.identify.valid);
    FOC_RunResolverTest(&test);
    CHECK(test.identify.electrical_rpm == 200.0f);
    CHECK(test.identify.valid && test.identify.estimate == 4.0f);
    test.feedback.motion_valid = 0U;
    FOC_RunResolverTest(&test);
    CHECK(!test.identify.valid && test.identify.stable_ms == 0U);
    test.identify.test_iq_a = -5.0f;
    FOC_SetTestCurrent(&test);
    CHECK(test.reference.iq_a == -test.identify.current_limit_a);
    CHECK(foc.identify.valid == 0U && AxisMachine_IsActive() == 0U);
}

/* TIM1 host fixture, no physical output. Check operation admission before
 * and after approval, including the difference between starting and
 * continuing a live command. All decision values are for the current tick. */
static void operation_decisions(void)
{
    AxisCommandFrame cal = calibration_frame(1U);
    AxisCommandFrame start = frame(10.0f, 0.5f);
    AxisCommandReadiness ready;
    AxisOutputDecision output;
    unsigned n;
    idle_after_offsets();
    ready = AxisMachine_Readiness(1U, 1U);
    CHECK(ready.idle && !ready.speed && ready.calibration);
    ready = AxisMachine_Readiness(1U, 0U);
    CHECK(ready.idle && !ready.speed && !ready.calibration);
    CommitDuty(AxisMachine_BeginCycle(&cal, 1U, 0U));
    output = AxisMachine_OutputDecision();
    CHECK(!output.drive && !output.finish && !output.aligning);
    AxisMachine_TaskStep();
    CommitDuty(AxisMachine_BeginCycle(&cal, 1U, 0U));
    ready = AxisMachine_Readiness(1U, 1U);
    CHECK(!ready.idle && !ready.speed && ready.calibration);
    for (n = 0U; n < 1199U; ++n) AxisMachine_RunSlow();
    output = AxisMachine_OutputDecision();
    CHECK(output.drive && output.aligning && !output.finish);
    AxisMachine_RunSlow();
    output = AxisMachine_OutputDecision();
    CHECK(!output.drive && !output.aligning && output.finish);
    CHECK(AxisMachine_CompleteOperation(1U, 0U, 0U) == AXIS_CMD_NOT_READY);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U));
    CHECK(!AxisMachine_ElectricalReady() && !AxisMachine_OutputDecision().finish);
    calibrated_idle();
    ready = AxisMachine_Readiness(0U, 1U);
    CHECK(ready.idle && !ready.speed && !ready.calibration);
    ready = AxisMachine_Readiness(1U, 0U);
    CHECK(ready.idle && ready.speed && !ready.calibration);
    begin_with_task(&start, 1U, 0U);
    ready = AxisMachine_Readiness(1U, 1U);
    CHECK(!ready.idle && ready.speed);
    output = AxisMachine_OutputDecision();
    CHECK(output.drive && !output.aligning && !output.finish);
    CommitDuty(AxisMachine_Disarm(1U, 1U));
    ready = AxisMachine_Readiness(1U, 1U);
    CHECK(!ready.speed && !ready.calibration);
    output = AxisMachine_OutputDecision();
    CHECK(!output.drive && !output.finish && !output.aligning);
}

int main(void)
{
    operation_decisions();
    commissioning_algorithms();
    modulation_and_feedback();
    task_handoff();
    pwm_output_boundary();
    axis_lifecycle();
    pi_instances_and_limits();
    alignment_to_pwm();
    closed_loop_pi_wiring();
#if DRIVE_DIAGNOSTICS_ENABLE
    legacy_writes_without_command();
    legacy_writes_do_not_override_active();
#endif
    stop_start_without_slow_tick();
    control_inputs_and_limits();
    limit_drop_without_slow_tick();
    run_phase_idle_and_mirror();
    calibration_vetoes();
    calibration_command_isolation();
    core_cancellation_projects_idle();
    printf("PASS: %u FOC command integration assertions; CPU register stubs only\n", checks);
    return 0;
}
