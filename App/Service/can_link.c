#include "board_config.h"
#include "can_link.h"

#if AXIS_COMMAND_BENCH_ENABLE
#include "board_can.h"
#include "can_link_protocol.h"
#include <string.h>

/* Age proof: blocking FIFO0 has exactly 8 slots and every nonempty Poll removes
 * one frame or loses trust. Nine service intervals plus 16 ticks (512 us) for
 * a successful 8-byte Classic frame must fit one 16-bit timestamp revolution.
 * FIFO geometry, progress policy, nominal bit timing and this bound are coupled. */
typedef char CanTime_age_bound[(CAN_TIME_TICK_US == 32U &&
    CAN_TIME_SERVICE_TICKS != 0U && CAN_TIME_SERVICE_TICKS < 65536U &&
    (9U * CAN_TIME_SERVICE_TICKS + 16U) < 65536U) ? 1 : -1];

/* Wire diagnostics and the board's clock observations share these values.
 * Neither side may silently change the conversion or loss-bit contract. */
typedef char CanTime_board_contract[(
    CAN_TIME_TICK_US == BOARD_CAN_TICK_US &&
    CAN_TIME_SERVICE_TICKS == BOARD_CAN_SERVICE_TICKS &&
    CAN_TIME_LOSS_TIMEOUT == BOARD_CAN_TIME_TIMEOUT &&
    CAN_TIME_LOSS_CONFIG == BOARD_CAN_TIME_CONFIG &&
    CAN_TIME_LOSS_RX_LOST == BOARD_CAN_TIME_RX_LOST &&
    CAN_TIME_LOSS_HAL == BOARD_CAN_TIME_HAL &&
    CAN_TIME_LOSS_LINK == BOARD_CAN_TIME_LINK) ? 1 : -1];

volatile uint32_t can_link_rx_count;
volatile uint32_t can_query_rx_count;
volatile uint32_t can_link_error_count;
volatile CanLinkDiagnostics can_link_diag;
volatile CanLinkTimeDiagnostics can_link_time_diag = {
    CAN_TIME_NOT_READY, 0U, UINT32_MAX
};
/* Authoritative canTask-only state. Debugger mirrors are never inputs. */
static volatile uint32_t time_state = CAN_TIME_NOT_READY;
static uint32_t time_reason_flags;
static uint32_t last_rx_age_us = UINT32_MAX;
static uint8_t init_attempted;
static CanLinkProviders callbacks;

typedef struct {
    uint32_t words[8];
    uint32_t begin_timestamp;
    uint32_t lifetime_ticks;
    uint32_t epoch_at_begin;
    uint32_t internal_seq;
    uint32_t crc;
    uint32_t control_seq;
    uint8_t token;
    uint8_t next_page;
    uint8_t phase;
    uint8_t detail;
    uint8_t commit_seen;
} CanTransactionSlot;
/* canTask alone owns one unfinished request and one immutable latest result.
 * No next ordinary Submit occurs until the previous core receipt is cached. */
static CanTransactionSlot transaction;
static CanTransactionSlot completed_transaction;
static uint32_t transaction_highwater;
/* canTask-owned single retained result, no ISR access and no dynamic memory.
 * Sole producer + nonzero increasing IDs bounds Stop calls to UINT32_MAX,
 * preventing reuse of a saturated core ticket. Revisit if adding producers. */
static uint32_t last_stop_request_id;
static uint32_t last_stop_ticket;

static void PublishTimeDiagnostics(void)
{
    can_link_time_diag.state = time_state;
    can_link_time_diag.reason_flags = time_reason_flags;
    can_link_time_diag.last_rx_age_us = last_rx_age_us;
}

static void TimeLost(uint32_t reason)
{
    time_state = CAN_TIME_LOST;
    time_reason_flags |= reason;
    last_rx_age_us = UINT32_MAX;
    PublishTimeDiagnostics();
}

/* TIM1 and canTask. No arguments, writes or clock reloads. Require both
 * private software trust and fresh read-only board status before and after
 * taking the timestamp. Only canTask can invalidate trust after startup. */
static uint32_t LeaseHardwareValid(void)
{
    return (time_state == CAN_TIME_TRACKING) && BoardCAN_ClockHealthy();
}

uint32_t CanLink_LeaseValid(uint32_t origin_tick, uint32_t lifetime_ticks)
{
    if ((origin_tick > 0xFFFFU) || (lifetime_ticks == 0U) ||
        (lifetime_ticks > CAN_TXN_MAX_TICKS) || !LeaseHardwareValid()) return 0U;
    return BoardCAN_WithinTicks(origin_tick, lifetime_ticks) && LeaseHardwareValid();
}

/* Init or canTask, no arguments. Read board clock status without clearing
 * events. Publish sticky loss when observed and return 1 only if tracking. */
static uint32_t CheckTime(void)
{
    uint32_t reasons;
    if (time_state != CAN_TIME_TRACKING) return 0U;
    reasons = BoardCAN_TimeFaults();
    if (reasons != 0U) TimeLost(reasons);
    return (uint32_t)(time_state == CAN_TIME_TRACKING);
}

/* canTask, no return value. Reload resets only the progress timeout.
 * Observe takes a successfully dequeued SOF in raw ticks and reads age
 * between clock checks. Both update task-owned state and diagnostics,
 * marking age unknown on loss. No command deadline is extended. */
static void ReloadServiceTimer(void)
{
    if (CheckTime() != 0U)
    {
        if (BoardCAN_ReloadTimeout() == 0U)
            TimeLost(CAN_TIME_LOSS_HAL);
        else
            (void)CheckTime(); /* Reloading TOCV cannot erase a sticky TOO. */
    }
    PublishTimeDiagnostics();
}

static void ObserveRxAge(uint32_t rx_timestamp)
{
    uint32_t age;
    last_rx_age_us = UINT32_MAX;
    if (CheckTime() != 0U)
    {
        age = BoardCAN_AgeTicks(rx_timestamp) * CAN_TIME_TICK_US;
        if (CheckTime() != 0U) last_rx_age_us = age;
    }
    PublishTimeDiagnostics();
}

static void LinkError(uint32_t flags)
{
    can_link_error_count++;
    can_link_diag.error_flags |= flags;
}

void CanLink_Init(const CanLinkProviders *providers)
{
    BoardCAN_Result result;
    uint32_t time_faults;
    if (init_attempted != 0U) return;
    init_attempted = 1U;
    PublishTimeDiagnostics();
    if ((providers == 0) || (providers->read_status == 0) ||
        (providers->request_stop == 0) || (providers->check_targets == 0) ||
        (providers->read_boot_identity == 0) || (providers->submit_command == 0) ||
        (providers->read_receipt == 0))
    {
        LinkError(CAN_LINK_ERROR_CONFIG);
        can_link_diag.state = 2U;
        TimeLost(CAN_TIME_LOSS_CONFIG);
        return;
    }
    callbacks = *providers;
    result = BoardCAN_Init(CAN_LINK_REQUEST_ID, &time_faults);
    if (time_faults != 0U) TimeLost(time_faults);
    if (result != BOARD_CAN_OK)
    {
        LinkError(result == BOARD_CAN_CONFIG_ERROR ? CAN_LINK_ERROR_CONFIG : CAN_LINK_ERROR_INIT);
        can_link_diag.state = 2U;
        TimeLost(result == BOARD_CAN_CONFIG_ERROR ? CAN_TIME_LOSS_CONFIG : CAN_TIME_LOSS_LINK);
        return;
    }
    can_link_diag.state = 1U;
    if (time_state != CAN_TIME_LOST)
    {
        time_state = CAN_TIME_TRACKING;
        (void)CheckTime();
    }
    PublishTimeDiagnostics();
}

/* canTask only, no parameters or return value. Owns error counters and
 * sticky link state. Read once through Board, publish loss before ack,
 * then collect error counts. No hardware restart on failure. */
static void PollErrors(void)
{
    BoardCAN_Events events;
    uint32_t flags = 0U;
    BoardCAN_ReadEvents(&events);
    if (events.rx_lost != 0U)
    {
        can_link_diag.rx_lost_events++;
        flags |= CAN_LINK_ERROR_RX_LOST;
        TimeLost(CAN_TIME_LOSS_RX_LOST);
    }
    if (events.protocol != 0U)
    {
        can_link_diag.protocol_error_events++;
        flags |= CAN_LINK_ERROR_PROTOCOL;
    }
    if (events.ram != 0U)
    {
        flags |= CAN_LINK_ERROR_RAM;
        TimeLost(CAN_TIME_LOSS_LINK);
        can_link_diag.state = 2U;
    }
    if (events.bus_off != 0U)
    {
        flags |= CAN_LINK_ERROR_BUS_OFF;
        TimeLost(CAN_TIME_LOSS_LINK);
        can_link_diag.state = 3U; /* no automatic recovery or motor command */
    }
    /* Publish private loss BEFORE clearing hardware evidence: TIM1 may
     * preempt here and must never see TRACKING with its fault flags erased. */
    BoardCAN_AckEvents(&events);
    if (flags != 0U)
    {
        uint32_t tx, rx;
        BoardCAN_ErrorCounts(&tx, &rx);
        can_link_diag.last_ir = events.pending;
        can_link_diag.last_lec = events.lec;
        can_link_diag.tx_error_count = tx;
        can_link_diag.rx_error_count = rx;
        LinkError(flags);
    }
}

static uint32_t QueryValue(uint8_t opcode)
{
    CanLinkReadStatus snapshot;
    uint32_t flags;
    if (opcode == CAN_QUERY_INFO) return CAN_QUERY_INFO_VALUE;
    if (opcode == CAN_QUERY_BUILD) return CAN_QUERY_BUILD_REVISION;
    if (opcode == CAN_QUERY_TIME_STATE) return time_state;
    if (opcode == CAN_QUERY_RX_AGE_US) return last_rx_age_us;
    if ((opcode >= CAN_QUERY_BOOT_STATE) && (opcode <= CAN_QUERY_BOOT_WORD3))
    {
        uint32_t words[4] = {0U, 0U, 0U, 0U};
        uint32_t state = callbacks.read_boot_identity(words);
        if (state > CAN_BOOT_STATE_FAILED)
        {
            state = CAN_BOOT_STATE_FAILED;
            LinkError(CAN_LINK_ERROR_CONFIG);
        }
        if (opcode == CAN_QUERY_BOOT_STATE) return state;
        /* Never expose partial/failed identity, even if the provider filled it.
         * Four paged replies are observations, not a validated control session. */
        return state == CAN_BOOT_STATE_VALID ? words[opcode - CAN_QUERY_BOOT_WORD0] : 0U;
    }
    callbacks.read_status(&snapshot);
    if (opcode == CAN_QUERY_FAULT) return snapshot.fault_mask;
    if (opcode == CAN_QUERY_EPOCH) return snapshot.run_epoch;
    flags = (snapshot.configured != 0U ? 1U : 0U) |
            (snapshot.permit != 0U ? 2U : 0U) |
            (snapshot.output_enabled != 0U ? 4U : 0U) |
            (AXIS_COMMAND_BENCH_ENABLE != 0 ? 8U : 0U) |
            (BOARD_POWER_STAGE_MODE == BOARD_POWER_STAGE_DISABLED ? 16U : 0U);
    /* axis_status's low byte is state; upper bits are inhibit observations.
     * A fault can precede the next permit mirror update. No control authority. */
    return (snapshot.status_word & 0xFFU) | (flags << 8U) |
           (((snapshot.status_word >> 8U) & 0xFFFFU) << 16U);
}

static void FinishTransaction(uint8_t phase, uint8_t detail)
{
    completed_transaction = transaction;
    completed_transaction.phase = phase;
    completed_transaction.detail = detail;
    transaction.phase = 0U;
}

static uint32_t ReplyTransaction(const CanTransactionSlot *slot, CanLinkFrame *reply)
{
    return (uint32_t)CanLinkProtocol_MakeTransactionReply(slot->words[0], slot->phase,
        slot->phase == CAN_TXN_STAGING ? slot->next_page : slot->detail, reply);
}

static void TransactionInternalError(void)
{
    LinkError(CAN_LINK_ERROR_CONFIG);
    TimeLost(CAN_TIME_LOSS_CONFIG); /* Fence any uncertain pending authority. */
    FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_INTERNAL);
}

static void RefreshTransaction(void)
{
    CanLinkCommandReceipt receipt;
    CanLinkReadStatus status;
    if (transaction.phase == CAN_TXN_ACCEPTED)
    {
        if (callbacks.read_receipt(&receipt) != 1U)
        {
            TransactionInternalError();
            return;
        }
        if (receipt.command_seq == transaction.internal_seq)
        {
            if ((receipt.result == 0U) || (receipt.result > CAN_TXN_CORE_RESULT_MAX))
                TransactionInternalError();
            else
            {
                transaction.control_seq = receipt.control_seq;
                FinishTransaction(CAN_TXN_CORE_RESULT, (uint8_t)receipt.result);
            }
        }
        else if (receipt.command_seq > transaction.internal_seq)
            TransactionInternalError(); /* Sole-producer/result-retention broken. */
        return;
    }
    if (transaction.phase != CAN_TXN_STAGING) return;
    if (CheckTime() == 0U)
    {
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_TIME);
        return;
    }
    if (!CanLink_LeaseValid(transaction.begin_timestamp, transaction.lifetime_ticks))
    {
        FinishTransaction(CAN_TXN_REJECTED,
            CheckTime() != 0U ? CAN_TXN_ERR_TTL : CAN_TXN_ERR_TIME);
        return;
    }
    callbacks.read_status(&status);
    if (status.fault_mask != 0U)
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_FAULT);
    else if ((last_stop_ticket != 0U) && (status.stop_applied_ticket != last_stop_ticket))
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_STOP);
    else if (status.run_epoch != transaction.epoch_at_begin)
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_EPOCH);
}

/* A repeated data page is compared exactly; CRC alone is not equality proof.
 * Retired fragment tokens are ambiguous once reused: use explicit RESULT IDs. */
static uint32_t TransactionPageMatches(const CanTransactionSlot *slot,
                                       const CanLinkTransactionFrame *frame)
{
    if (frame->token != slot->token) return 0U;
    if (frame->page == CAN_TXN_PAGE_COMMIT)
    {
        if (slot->commit_seen) return (uint32_t)(frame->value == slot->crc);
        /* A full group can expire/be cancelled just before its first COMMIT.
         * Matching its retained payload only rereads that failure; never retry. */
        return (uint32_t)((slot->next_page == CAN_TXN_PAGE_COMMIT) &&
            (frame->value == CanLinkProtocol_TransactionCrc32(slot->words)));
    }
    if ((frame->page >= CAN_TXN_PAGE_BEGIN) && (frame->page < slot->next_page))
        return (uint32_t)(frame->value == slot->words[frame->page - CAN_TXN_PAGE_BEGIN]);
    return 0U;
}

static uint32_t ReplayTransaction(const CanTransactionSlot *slot,
                                  const CanLinkTransactionFrame *frame,
                                  CanLinkFrame *reply)
{
    if (TransactionPageMatches(slot, frame)) return ReplyTransaction(slot, reply);
    return (uint32_t)CanLinkProtocol_MakeTransactionReply(slot->words[0],
        CAN_TXN_REJECTED, CAN_TXN_ERR_CONFLICT, reply);
}

static uint32_t BeginTransaction(const CanLinkTransactionFrame *frame,
                                 uint32_t timestamp, CanLinkFrame *reply)
{
    CanLinkReadStatus status;
    uint32_t boot[4];
    uint8_t rejected = 0U;
    if ((transaction.phase != 0U) && (frame->value == transaction.words[0]))
        return ReplayTransaction(&transaction, frame, reply);
    if ((completed_transaction.phase != 0U) && (frame->value == completed_transaction.words[0]))
        return ReplayTransaction(&completed_transaction, frame, reply);
    if (frame->value <= transaction_highwater)
        return (uint32_t)CanLinkProtocol_MakeTransactionReply(frame->value, CAN_TXN_STALE, 0U, reply);
    if (transaction.phase != 0U)
        return (uint32_t)CanLinkProtocol_MakeTransactionReply(frame->value, CAN_TXN_BUSY, 0U, reply);
    if ((CheckTime() == 0U) || !CanLink_LeaseValid(timestamp, CAN_TXN_MAX_TICKS))
        rejected = CAN_TXN_ERR_TIME;
    else if (callbacks.read_boot_identity(boot) != CAN_BOOT_STATE_VALID)
        rejected = CAN_TXN_ERR_BOOT;
    else
    {
        callbacks.read_status(&status);
        if (status.fault_mask != 0U) rejected = CAN_TXN_ERR_FAULT;
        else if ((last_stop_ticket != 0U) && (status.stop_applied_ticket != last_stop_ticket))
            rejected = CAN_TXN_ERR_STOP;
        else if (status.run_epoch == 0U) rejected = CAN_TXN_ERR_EPOCH;
    }
    if (rejected != 0U)
        return (uint32_t)CanLinkProtocol_MakeTransactionReply(frame->value, CAN_TXN_REJECTED, rejected, reply);
    memset(&transaction, 0, sizeof(transaction));
    transaction.words[0] = frame->value;
    transaction.begin_timestamp = timestamp;
    transaction.lifetime_ticks = CAN_TXN_MAX_TICKS;
    transaction.epoch_at_begin = status.run_epoch;
    transaction.token = frame->token;
    transaction.next_page = CAN_TXN_PAGE_BOOT0;
    transaction.phase = CAN_TXN_STAGING;
    transaction_highwater = frame->value;
    return ReplyTransaction(&transaction, reply);
}

static uint32_t CommitTransaction(CanLinkFrame *reply)
{
    CanLinkCommandRequest command;
    CanLinkReadStatus status;
    uint32_t boot[4], i, speed, result, seq = 0U;
    uint8_t rejected = 0U;
    if (CanLinkProtocol_TransactionCrc32(transaction.words) != transaction.crc)
        rejected = CAN_TXN_ERR_CRC;
    else if (callbacks.read_boot_identity(boot) != CAN_BOOT_STATE_VALID)
        rejected = CAN_TXN_ERR_BOOT;
    else
    {
        for (i = 0U; i < 4U; i++)
            if (boot[i] != transaction.words[i + 1U]) rejected = CAN_TXN_ERR_BOOT;
    }
    if (rejected != 0U)
    {
        FinishTransaction(CAN_TXN_REJECTED, rejected);
        return ReplyTransaction(&completed_transaction, reply);
    }
    callbacks.read_status(&status);
    if (status.fault_mask != 0U) rejected = CAN_TXN_ERR_FAULT;
    else if (status.run_epoch != transaction.words[5]) rejected = CAN_TXN_ERR_EPOCH;
    else if (CheckTime() == 0U) rejected = CAN_TXN_ERR_TIME;
    else if (!CanLink_LeaseValid(transaction.begin_timestamp, transaction.lifetime_ticks))
        rejected = CAN_TXN_ERR_TTL;
    if (rejected != 0U)
    {
        FinishTransaction(CAN_TXN_REJECTED, rejected);
        return ReplyTransaction(&completed_transaction, reply);
    }
    speed = transaction.words[6] & 0xFFFFU;
    command.run_epoch = transaction.words[5];
    command.opcode = transaction.words[7] & 0xFFU;
    command.speed_rpm = speed >= 0x8000U ? (int32_t)speed - 65536 : (int32_t)speed;
    command.iq_limit_ma = transaction.words[6] >> 16U;
    command.ttl_ms = transaction.words[7] >> 16U;
    command.begin_timestamp = transaction.begin_timestamp;
    result = callbacks.submit_command(&command, &seq);
    if ((result == 0U) && (seq != 0U))
    {
        transaction.internal_seq = seq;
        transaction.phase = CAN_TXN_ACCEPTED;
        transaction.detail = 0U;
        return ReplyTransaction(&transaction, reply); /* First ACK is acceptance only. */
    }
    if ((result == 0U) || (result > CAN_TXN_CORE_RESULT_MAX) || (seq != 0U))
        TransactionInternalError();
    else FinishTransaction(CAN_TXN_CORE_RESULT, (uint8_t)result);
    return ReplyTransaction(&completed_transaction, reply);
}

static uint32_t HandleTransaction(const CanLinkTransactionFrame *frame,
                                  uint32_t timestamp, CanLinkFrame *reply)
{
    uint32_t ttl, opcode;
    if (frame->page == CAN_TXN_PAGE_RESULT)
    {
        if ((transaction.phase != 0U) && (frame->value == transaction.words[0]))
            return ReplyTransaction(&transaction, reply);
        if ((completed_transaction.phase != 0U) && (frame->value == completed_transaction.words[0]))
            return ReplyTransaction(&completed_transaction, reply);
        return (uint32_t)CanLinkProtocol_MakeTransactionReply(frame->value,
            (frame->value != 0U && frame->value <= transaction_highwater) ? CAN_TXN_STALE : CAN_TXN_UNKNOWN,
            0U, reply);
    }
    if (frame->page == CAN_TXN_PAGE_BEGIN) return BeginTransaction(frame, timestamp, reply);
    if (transaction.phase == 0U)
    {
        if (completed_transaction.phase != 0U)
            return ReplayTransaction(&completed_transaction, frame, reply);
        return 0U; /* A fragment alone has no full request ID to acknowledge. */
    }
    if (frame->token != transaction.token)
        return (uint32_t)CanLinkProtocol_MakeTransactionReply(transaction.words[0],
            CAN_TXN_REJECTED, CAN_TXN_ERR_CONFLICT, reply);
    if (transaction.phase == CAN_TXN_ACCEPTED)
        return ReplayTransaction(&transaction, frame, reply);
    if (frame->page < transaction.next_page)
    {
        if (TransactionPageMatches(&transaction, frame)) return ReplyTransaction(&transaction, reply);
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_CONFLICT);
        return ReplyTransaction(&completed_transaction, reply);
    }
    if (frame->page == CAN_TXN_PAGE_COMMIT)
    {
        transaction.crc = frame->value;
        transaction.commit_seen = 1U;
    }
    if (frame->page != transaction.next_page)
    {
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_ORDER);
        return ReplyTransaction(&completed_transaction, reply);
    }
    if (frame->page == CAN_TXN_PAGE_COMMIT) return CommitTransaction(reply);
    transaction.words[frame->page - CAN_TXN_PAGE_BEGIN] = frame->value;
    transaction.next_page++;
    if ((frame->page == CAN_TXN_PAGE_EPOCH) && (frame->value != transaction.epoch_at_begin))
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_EPOCH);
    else if (frame->page == CAN_TXN_PAGE_META)
    {
        opcode = frame->value & 0xFFU;
        ttl = frame->value >> 16U;
        if (((frame->value & 0xFF00U) != 0U) || ((opcode != 1U) && (opcode != 2U)))
            FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_OPCODE);
        else if ((ttl == 0U) || (ttl > CAN_TXN_MAX_TTL_MS))
            FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_TTL);
        else
        {
            /* Round down: never grant more than the requested nominal time. */
            transaction.lifetime_ticks = (ttl * 1000U) / CAN_TIME_TICK_US;
            RefreshTransaction();
        }
    }
    return ReplyTransaction(transaction.phase != 0U ? &transaction : &completed_transaction, reply);
}

/* Returns a historical result for duplicate IDs. A new stop intent must have
 * a larger ID. PROCESSED is software disarm completion, not measured standstill.
 * Call BEFORE checking TX space: a lost reply must never prevent a stop. */
static uint8_t HandleStop(uint32_t request_id)
{
    CanLinkReadStatus snapshot;
    uint32_t ticket = 0U;
    if (last_stop_request_id != 0U)
    {
        if (request_id < last_stop_request_id) return CAN_STOP_STALE;
        callbacks.read_status(&snapshot);
        if (request_id == last_stop_request_id)
            return (snapshot.stop_applied_ticket == last_stop_ticket) ?
                CAN_STOP_PROCESSED : CAN_STOP_ACCEPTED;
        if (snapshot.stop_applied_ticket != last_stop_ticket) return CAN_STOP_BUSY;
    }
    if ((callbacks.request_stop(&ticket) == 0U) || (ticket == 0U))
        return CAN_STOP_REJECTED;
    last_stop_request_id = request_id;
    last_stop_ticket = ticket;
    if (transaction.phase == CAN_TXN_STAGING)
        FinishTransaction(CAN_TXN_REJECTED, CAN_TXN_ERR_STOP);
    return CAN_STOP_ACCEPTED;
}

void CanLink_Poll(void)
{
    BoardCAN_RxHeader rx;
    BoardCAN_Result result;
    CanLinkFrame request;
    CanLinkFrame reply;
    CanLinkTargetPair pair;
    CanLinkTransactionFrame fragment;
    uint32_t stop_id;
    uint8_t opcode;
    uint8_t check_result;
    PublishTimeDiagnostics();
    if (can_link_diag.state == 1U)
    {
        PollErrors();
        if (can_link_diag.state == 1U) ReloadServiceTimer();
    }
    RefreshTransaction();
    if (can_link_diag.state != 1U) return;
    result = BoardCAN_Receive(&rx, request.data);
    if (result == BOARD_CAN_EMPTY)
    {
        (void)CheckTime();
        return;
    }
    if (result == BOARD_CAN_CONFIG_ERROR)
    {
        LinkError(CAN_LINK_ERROR_CONFIG);
        can_link_diag.state = 2U;
        TimeLost(CAN_TIME_LOSS_CONFIG);
        return;
    }
    if (result == BOARD_CAN_DISCARDED)
    {
        last_rx_age_us = UINT32_MAX;
        (void)CheckTime();
        PublishTimeDiagnostics();
        can_link_diag.rejected_count++;
        return;
    }
    if (result != BOARD_CAN_OK)
    {
        LinkError(CAN_LINK_ERROR_HAL);
        TimeLost(CAN_TIME_LOSS_HAL); /* No FIFO progress can be assumed. */
        return;
    }
    ObserveRxAge(rx.timestamp);
    RefreshTransaction();
    request.id = rx.id;
    request.extended = rx.extended;
    request.remote = rx.remote;
    request.fd = rx.fd;
    request.brs = rx.brs;
    request.length = rx.length;
    if (CanLinkProtocol_ReadTransaction(&request, &fragment) != 0)
    {
        if (HandleTransaction(&fragment, rx.timestamp, &reply) == 0U)
        {
            can_link_diag.rejected_count++;
            return;
        }
    }
    else if (CanLinkProtocol_MakeReply(&request, &reply) != 0)
    {
        can_link_rx_count++;
    }
    else
    {
        opcode = CanLinkProtocol_QueryOpcode(&request);
        if (opcode != 0U)
        {
            /* Queries never submit/renew motor commands or clear faults.
             * The healthy service itself reloads its progress timer above. */
            (void)CanLinkProtocol_MakeQueryReply(&request, QueryValue(opcode), &reply);
            can_query_rx_count++;
        }
        else
        {
            stop_id = CanLinkProtocol_StopRequestId(&request);
            if (stop_id != 0U)
            {
                (void)CanLinkProtocol_MakeStopReply(&request, HandleStop(stop_id), &reply);
            }
            else if (CanLinkProtocol_ReadTargetCheck(&request, &pair) != 0)
            {
                /* Same complete private pair; never submit or stamp a lease.
                 * Old/repeated frames only repeat this read-only precheck. */
                check_result = callbacks.check_targets(pair.speed_rpm, pair.iq_limit_ma);
                if ((check_result < CAN_TARGET_CHECK_OK) ||
                    (check_result > CAN_TARGET_CHECK_REJECTED))
                {
                    check_result = CAN_TARGET_CHECK_REJECTED;
                    LinkError(CAN_LINK_ERROR_CONFIG);
                }
                (void)CanLinkProtocol_MakeTargetCheckReply(&request, check_result, &reply);
            }
            else
            {
                can_link_diag.rejected_count++;
                return;
            }
        }
    }
    result = BoardCAN_Send(reply.id, reply.data);
    if (result == BOARD_CAN_BUSY)
    {
        can_link_diag.tx_busy_count++;
        LinkError(CAN_LINK_ERROR_TX_BUSY);
        return; /* drop reply; no wait, retry or software backlog */
    }
    if (result != BOARD_CAN_OK)
    {
        LinkError(CAN_LINK_ERROR_HAL);
        return;
    }
    can_link_diag.tx_enqueued_count++;
}
#endif /* AXIS_COMMAND_BENCH_ENABLE */
