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
    AxisCommandFrame f = {1U, 1U, AXIS_CMD_START, AXIS_CMD_SPEED_MODE,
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

/* Deliberately separate TIM1 and task calls, including missed task wakes. */
static void task_handoff(void)
{
    unsigned n;
    AxisCommandFrame f = frame(10.0f, 1.0f);
    CommitDuty(AxisMachine_Init());
    feedback();
    for (n = 0U; n < 40U; n++) {
        CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
        if ((n % 20U) == 0U) AxisMachine_RunSlow();
        CommitDuty(AxisMachine_RunFast());
        CommitDuty(AxisMachine_EndCycle(1U, 1U, 0U));
        CHECK(AxisMachine_IsActive() == 0U && foc.debug.speed_target_rpm == 0.0f);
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
    f.opcode = AXIS_CMD_UPDATE;
    f.speed_target_rpm = 15.0f;
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_ALIGNING && foc.debug.run_request == 0U);
    CommitDuty(AxisMachine_BeginCycle(&f, 1U, 0U));
    CHECK(AxisMachine_IsAligning() && foc.debug.speed_target_rpm == 15.0f);
    for (n = 0U; n < 1199U; n++) AxisMachine_RunSlow();
    CHECK(AxisMachine_IsAligning());
    AxisMachine_RunSlow();
    CHECK(!AxisMachine_IsAligning() && AxisMachine_IsActive());
    CHECK(AxisMachine_State() == AXIS_STATE_ALIGNING);
    AxisMachine_TaskStep();
    CHECK(AxisMachine_State() == AXIS_STATE_RUNNING);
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
    CHECK(AxisMachine_IsAligning());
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
        begin_with_task(&f, 1U, 0U);
    }
    htim1.arr = 2499U;
    CommitDuty(AxisMachine_Disarm(1U, 0U));
    neutral();
}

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
        CHECK(foc.debug.speed_step == 0);
        begin_with_task(NULL, 1U, 0U);
        CHECK(foc.debug.run_request == 0U);
        CHECK(foc.debug.speed_target_rpm == 0.0f);
        CHECK(foc.debug.iq_limit_a == 0.0f);
    }
}

static void legacy_writes_do_not_override_active(void)
{
    unsigned int n;
    AxisCommandFrame f = frame(10.0f, 0.25f);
    CommitDuty(AxisMachine_Init());
    begin_with_task(&f, 1U, 0U);
    feedback();
    for (n = 0U; n < 1200U; n++) AxisMachine_RunSlow();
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

static void stop_start_without_slow_tick(void)
{
    unsigned int n;
    AxisCommandFrame a = frame(10.0f, 0.5f);
    AxisCommandFrame b = frame(-20.0f, 0.25f);
    CommitDuty(AxisMachine_Init());
    feedback();
    begin_with_task(&a, 1U, 0U);
    for (n = 0U; n < 1201U; n++) AxisMachine_RunSlow();
    CHECK(foc.debug.aligning == 0U);
    foc.control.speed.integral = 0.4f;
    foc.control.speed.output = 0.4f;
    foc.control.d.integral = 0.4f;
    foc.control.q.integral = 0.4f;
    begin_with_task(NULL, 1U, 0U); /* STOP at a non-slow cycle. */
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.control.speed.output == 0.0f);
    CHECK(foc.control.d.integral == 0.0f);
    CHECK(foc.control.q.integral == 0.0f);
    CHECK(foc.debug.run_request == 0U);
    neutral();
    /* New START at the next fast cycle: no Ramp_1ms call between. */
    begin_with_task(&b, 1U, 0U);
    CHECK(foc.debug.aligning == 1U);
    CHECK(foc.debug.run_request == 1U);
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.reference.speed_rpm == 0.0f);
    CommitDuty(AxisMachine_RunFast());
    CHECK(htim1.ccr[0] != htim1.ccr[1]); /* Alignment computation restarted. */
    CHECK(foc.reference.iq_a == 0.0f);
    CHECK(foc.debug.speed_target_rpm == -20.0f);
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
    CommitDuty(AxisMachine_Init());
    CommitDuty(AxisMachine_BeginCycle(&request, 1U, 0U));
    CHECK(foc.command.speed_rpm == 0.0f && foc.command.iq_limit_a == 0.0f);
    AxisMachine_TaskStep();
    request.opcode = AXIS_CMD_UPDATE;
    request.command_seq++;
    request.speed_target_rpm = -25.0f;
    request.iq_limit_a = 0.25f;
    CommitDuty(AxisMachine_BeginCycle(&request, 1U, 0U));
    CHECK(AxisMachine_IsAligning());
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
    CommitDuty(AxisMachine_Init());
    begin_with_task(&a, 1U, 0U);
    foc.reference.iq_a = 1.5f;
    foc.control.speed.output = -1.5f;
    foc.control.speed.integral = 1.5f;
    begin_with_task(&b, 1U, 0U);
    CommitDuty(AxisMachine_RunFast()); /* No slow PI update has occurred. */
    CHECK(foc.reference.iq_a == 0.25f);
    CHECK(foc.control.speed.output == -0.25f);
    CHECK(foc.control.speed.integral == 0.25f);
    CHECK(foc.debug.speed_target_rpm == 20.0f);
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
    CHECK(foc.debug.aligning == (phase == AXIS_STATE_ALIGNING ? 1U : 0U));
}

static void axis_lifecycle(void)
{
    AxisCommandFrame f = frame(10.0f, 0.5f);
    CommitDuty(AxisMachine_Init());
    feedback();
    expect_phase(AXIS_STATE_BOOT);
    CHECK(AxisMachine_IsActive() == 0U);
    begin_with_task(&f, 0U, 0U);
    expect_phase(AXIS_STATE_CALIBRATING);
    AxisMachine_RunSlow();
    CommitDuty(AxisMachine_RunFast());
    neutral();
    CHECK(foc.debug.run_request == 0U);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U)); /* final offset sample */
    expect_phase(AXIS_STATE_IDLE);
    f.opcode = AXIS_CMD_UPDATE;
    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_IDLE);
    CHECK(foc.debug.speed_target_rpm == 0.0f);
    f.opcode = AXIS_CMD_START;
    begin_with_task(&f, 1U, 0U);
    CHECK(AxisMachine_IsActive() == 1U);
    CommitDuty(AxisMachine_RunFast());
    CHECK(htim1.ccr[0] != htim1.ccr[1]);
    /* Observer reports actual enable, even with an active control phase. */
    AxisStatus_Publish(0U, 1U, AXIS_INHIBIT_POWER_DISABLED);
    CHECK(AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_IDLE);
    expect_phase(AXIS_STATE_ALIGNING);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 0U)); /* expiry at final check */
    expect_phase(AXIS_STATE_IDLE);
    neutral();
    CHECK(foc.debug.run_request == 0U && AxisMachine_IsActive() == 0U);
    begin_with_task(&f, 1U, 0U);
    AxisMachine_RunSlow();
    CommitDuty(AxisMachine_EndCycle(1U, 1U, 0U));
    expect_phase(AXIS_STATE_ALIGNING);
    AxisStatus_Publish(1U, 1U, 0U);
    CHECK(AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_ALIGNING);
    CommitDuty(AxisMachine_EndCycle(0U, 1U, 1U));
    expect_phase(AXIS_STATE_FAULT);
    neutral();
    begin_with_task(&f, 1U, 0U);
    expect_phase(AXIS_STATE_FAULT);
    CHECK(AxisMachine_IsActive() == 0U && foc.debug.run_request == 0U);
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
    foc.debug.aligning = 1U;
    foc.debug.run_request = 1U;
    foc.debug.mode_request = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    foc.runtime.mode = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    /* Getter is read-only and must ignore spoofed public diagnostic mirrors. */
    CHECK(AxisMachine_State() == AXIS_STATE_IDLE);
    CHECK(foc.debug.aligning == 1U);
    begin_with_task(NULL, 1U, 0U); /* Refresh even though private command was idle. */
    expect_phase(AXIS_STATE_IDLE);
    feedback();
    CommitDuty(AxisMachine_RunFast());
    neutral();
}

static void run_phase_alignment_boundaries(void)
{
    unsigned int n;
    AxisCommandFrame a = frame(10.0f, 0.5f);
    AxisCommandFrame b = frame(20.0f, 0.25f);
    b.opcode = AXIS_CMD_UPDATE;
    CommitDuty(AxisMachine_Init());
    feedback();
    begin_with_task(&a, 1U, 0U);
    expect_phase(AXIS_STATE_ALIGNING); /* Before any slow call. */
    foc.debug.aligning = 0U;
    foc.debug.run_request = 0U;
    CHECK(AxisMachine_State() == AXIS_STATE_ALIGNING);
    begin_with_task(&a, 1U, 0U);
    expect_phase(AXIS_STATE_ALIGNING);
    for (n = 0U; n < 600U; n++) AxisMachine_RunSlow();
    begin_with_task(&b, 1U, 0U);
    expect_phase(AXIS_STATE_ALIGNING);
    CHECK(foc.debug.speed_target_rpm == 20.0f);
    /* Reprojection and UPDATE may change inputs but must not reset the timer. */
    for (n = 0U; n < 50U; n++) begin_with_task(&b, 1U, 0U);
    for (n = 0U; n < 599U; n++) AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_ALIGNING); /* 1199 slow calls in total. */
    AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_RUNNING); /* Exact existing 1200-call boundary. */
    foc.debug.aligning = 1U;
    foc.runtime.mode = FOC_CONTROL_RESOLVER_OPEN_LOOP_TEST;
    CHECK(AxisMachine_State() == AXIS_STATE_RUNNING);
    b.speed_target_rpm = -20.0f;
    begin_with_task(&b, 1U, 0U);
    expect_phase(AXIS_STATE_RUNNING);
    CHECK(foc.debug.speed_target_rpm == -20.0f);
    CommitDuty(AxisMachine_Disarm(1U, 0U));
    expect_phase(AXIS_STATE_IDLE);
    neutral();
    begin_with_task(&a, 1U, 0U); /* No slow call between STOP and fresh command. */
    expect_phase(AXIS_STATE_ALIGNING);
    begin_with_task(NULL, 1U, 0U);
    expect_phase(AXIS_STATE_IDLE);
    for (n = 0U; n < 1201U; n++) AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_IDLE);
    neutral();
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
    CHECK(foc.debug.run_request == 0U);
    CHECK(foc.reference.speed_rpm == 0.0f);
    CHECK(foc.reference.iq_a == 0.0f);
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.control.speed.output == 0.0f);
    CHECK(foc.control.d.integral == 0.0f);
    CHECK(foc.control.q.integral == 0.0f);
    neutral();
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
            CommitDuty(AxisMachine_Init());
            feedback();
            f = core_frame(&core, 0U);
            publish_core(&core, &f, 0U);
            AxisCommand_Tick(&core, 0U, 0U, 1U);
            project_core(&core);
            expect_phase(AXIS_STATE_ALIGNING);
            if (closed != 0U) {
                for (n = 1U; n <= 1200U; n++) {
                    AxisCommand_Tick(&core, n, 0U, 1U);
                    project_core(&core);
                    AxisMachine_RunSlow();
                }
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
                      (closed != 0U ? AXIS_STATE_RUNNING : AXIS_STATE_ALIGNING));
            } else if (action == 1U) {
                now = f.expires_tick_ms;
            }
            fault = action == 3U ? 1U : 0U;
            ready = action == 2U ? 0U : 1U;
            AxisCommand_Tick(&core, now, fault, ready);
            project_core(&core);
            CHECK(core.result == reasons[action]);
            CHECK(core.active_valid == 0U);
            CHECK(core.run_epoch == 2U);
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
                publish_core(&core, &f, now + 2U);
                AxisCommand_Tick(&core, now + 2U, 0U, 1U);
                project_core(&core);
                expect_phase(AXIS_STATE_ALIGNING); /* A fresh legal START. */
            }
        }
    }
}

/* Real FOC entry points, synthetic feedback. At the alignment boundary
 * the current loop is already active but speed PI waits for its next tick. */
static void closed_loop_pi_wiring(void)
{
    AxisCommandFrame f = frame(10.0f, 1.0f);
    unsigned int n;
    CommitDuty(AxisMachine_Init());
    feedback();
    begin_with_task(&f, 1U, 0U);
    for (n = 0U; n < 1200U; n++) AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_RUNNING);
    inject_dq(-0.5f, 0.25f, 1U);
    CommitDuty(AxisMachine_RunFast());
    CHECK(foc.control.speed.integral == 0.0f);
    CHECK(foc.control.d.integral > 2.49e-7f && foc.control.d.integral < 2.51e-7f);
    CHECK(foc.control.q.integral < -9.99e-7f && foc.control.q.integral > -1.01e-6f);
    CHECK(foc.control.d.output > 0.15000f && foc.control.d.output < 0.15001f);
    CHECK(foc.control.q.output < -0.08750f && foc.control.q.output > -0.08751f);
    AxisMachine_RunSlow();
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
    AxisCommandFrame f = frame(-10.0f, 0.5f);
    unsigned int n;
    float d_integral;
    float q_integral;
    CommitDuty(AxisMachine_Init());
    begin_with_task(&f, 1U, 0U);
    OpenFOC_SetRotorFeedback(0.75f, -2.0f, 1U);
    inject_dq(-0.25f, 0.125f, 1U);
    CommitDuty(AxisMachine_RunFast()); /* START before the first slow tick. */
    CHECK(foc.runtime.theta_e == 0.0f);
    CHECK(foc.control.d.integral == 0.0f && foc.control.q.integral == 0.0f);
    CHECK(htim1.ccr[0] == 1343U && htim1.ccr[1] == 1156U && htim1.ccr[2] == 1156U);
    for (n = 0U; n < 1199U; n++) AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_ALIGNING);

    OpenFOC_SetRotorFeedback(1.25f, -3.0f, 1U);
    AxisMachine_RunSlow();
    expect_phase(AXIS_STATE_RUNNING);
    CHECK(foc.config.theta_offset_rad == 1.25f && foc.runtime.theta_e == 0.0f);
    CHECK(foc.reference.speed_rpm == 0.0f && foc.reference.iq_a == 0.0f);
    CHECK(AxisMachine_IsActive() == 1U);
    AxisStatus_Publish(1U, AxisMachine_State() == AXIS_STATE_ALIGNING, 0U);
    CHECK(AXIS_STATUS_STATE(axis_status_word) == AXIS_OBS_RUNNING);
    CommitDuty(AxisMachine_RunFast());
    CHECK(foc.control.d.output > 0.0f && foc.control.q.output < 0.0f);
    CHECK(foc.output.u > foc.output.w && foc.output.w > foc.output.v);
    CHECK(htim1.ccr[0] > htim1.ccr[2] && htim1.ccr[2] > htim1.ccr[1]);

    OpenFOC_SetRotorFeedback(1.0f, -3.0f, 1U);
    CHECK(foc.runtime.theta_e == 0.25f); /* Already available to Park before fast PI. */
    AxisMachine_RunSlow();
    CHECK(foc.reference.speed_rpm > 2.799f && foc.reference.speed_rpm < 2.801f);
    CHECK(foc.reference.iq_a < 0.0f && foc.reference.iq_a == foc.control.speed.output);
    d_integral = foc.control.d.integral;
    q_integral = foc.control.q.integral;
    inject_dq(1.0f, 1.0f, 0U);
    CommitDuty(AxisMachine_RunFast());
    neutral();
    CHECK(foc.output.u == 0.5f && foc.output.v == 0.5f && foc.output.w == 0.5f);
    CHECK(foc.control.d.integral == d_integral && foc.control.q.integral == q_integral);
    CommitDuty(AxisMachine_Disarm(1U, 0U));

    /* A fixed offset survives a fresh START when calibration is disabled. */
    foc.config.auto_calibrate_offset = 0U;
    begin_with_task(&f, 1U, 0U);
    OpenFOC_SetRotorFeedback(0.5f, 0.0f, 1U);
    for (n = 0U; n < 1200U; n++) AxisMachine_RunSlow();
    CHECK(foc.config.theta_offset_rad == 1.25f && foc.runtime.theta_e == 0.75f);
    CommitDuty(AxisMachine_Disarm(1U, 0U));
    foc.config.auto_calibrate_offset = 1U;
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
    CurrentFeedback phase = {0.25f, -0.125f, -0.125f, 5.0f, 24.0f};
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

int main(void)
{
    commissioning_algorithms();
    modulation_and_feedback();
    task_handoff();
    pwm_output_boundary();
    axis_lifecycle();
    pi_instances_and_limits();
    alignment_to_pwm();
    closed_loop_pi_wiring();
    legacy_writes_without_command();
    legacy_writes_do_not_override_active();
    stop_start_without_slow_tick();
    control_inputs_and_limits();
    limit_drop_without_slow_tick();
    run_phase_idle_and_mirror();
    run_phase_alignment_boundaries();
    core_cancellation_projects_idle();
    printf("PASS: %u FOC command integration assertions; CPU register stubs only\n", checks);
    return 0;
}
