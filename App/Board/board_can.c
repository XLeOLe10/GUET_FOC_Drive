#include "board_config.h"
#include "board_can.h"

#if AXIS_COMMAND_BENCH_ENABLE
#include "fdcan.h"

#define LINK_ERROR_IR (FDCAN_IR_RF0L | FDCAN_IR_MRAF | FDCAN_IR_WDI | \
                       FDCAN_IR_PEA | FDCAN_IR_PED | FDCAN_IR_BO | \
                       FDCAN_IR_EW | FDCAN_IR_EP | FDCAN_IR_ELO)
#define LINK_POLLED_IR (LINK_ERROR_IR | FDCAN_IR_RF0N | FDCAN_IR_RF0F | \
                        FDCAN_IR_RF0W | FDCAN_IR_TC | FDCAN_IR_TCF | FDCAN_IR_TFE)

/* Private predicates for the time checks below. No arguments, writes or
 * retained data. Return zero for invalid RCC, debug or FDCAN settings.
 * Only the task-side full check uses the HAL clock-frequency helper. */
/* Fixed clock/timing fields have initialization-only writers in this image:
 * MX_FDCAN1_Init and the single BoardCAN_Init. No legal runtime reconfiguration
 * may overlap a lease check; fatal/NMI paths disable outputs and do not return.
 * Audit these fields once PER CALL, never cache them across calls or IRQs. */
static uint32_t TimeFixedConfigurationValid(void)
{
    const uint32_t nbtp_mask = FDCAN_NBTP_NSJW | FDCAN_NBTP_NBRP |
                               FDCAN_NBTP_NTSEG1 | FDCAN_NBTP_NTSEG2;
    return (hfdcan1.Instance == FDCAN1) &&
        ((hfdcan1.Instance->NBTP & nbtp_mask) == 0x00040601UL) &&
        ((hfdcan1.Instance->TSCC & (FDCAN_TSCC_TCP | FDCAN_TSCC_TSS)) ==
            (FDCAN_TIMESTAMP_PRESC_16 | FDCAN_TIMESTAMP_INTERNAL)) &&
        ((hfdcan1.Instance->TOCC & (FDCAN_TOCC_TOP | FDCAN_TOCC_TOS |
                                   FDCAN_TOCC_ETOC)) ==
            ((BOARD_CAN_SERVICE_TICKS << FDCAN_TOCC_TOP_Pos) |
             FDCAN_TIMEOUT_CONTINUOUS | FDCAN_TOCC_ETOC)) &&
        (hfdcan1.Instance->IE == 0U) && (hfdcan1.Instance->ILE == 0U) &&
        ((DBGMCU->APB1HFZ1 & DBGMCU_APB1HFZ1_DBG_FDCAN) == 0U) &&
        /* HAL's CCU bypass uses BCC=1 and CDIV=0 for kernel-clock DIV1. */
        ((FDCAN_CCU->CCFG & (FDCANCCU_CCFG_BCC | FDCANCCU_CCFG_CDIV |
                             FDCANCCU_CCFG_SWR)) == FDCANCCU_CCFG_BCC) &&
        (__HAL_RCC_GET_FDCAN_SOURCE() == RCC_FDCANCLKSOURCE_HSE) &&
        (HSE_VALUE == 25000000U);
}

/* Hardware can change mode/readiness while software configuration is fixed. */
static uint32_t TimeModeClockValid(void)
{
    const uint32_t forbidden_mode = FDCAN_CCCR_INIT | FDCAN_CCCR_CSR |
        FDCAN_CCCR_CSA | FDCAN_CCCR_MON | FDCAN_CCCR_TEST | FDCAN_CCCR_ASM |
        FDCAN_CCCR_FDOE | FDCAN_CCCR_BRSE;
    return (hfdcan1.Instance == FDCAN1) &&
        ((hfdcan1.Instance->CCCR & forbidden_mode) == 0U) &&
        ((RCC->CR & RCC_CR_HSERDY) != 0U);
}

static uint32_t TimeConfigurationValid(void)
{
    return TimeFixedConfigurationValid() && TimeModeClockValid() &&
        (HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_FDCAN) == 25000000U);
}

uint32_t BoardCAN_ClockHealthy(void)
{
    return TimeModeClockValid() &&
        ((hfdcan1.Instance->IR & (FDCAN_IR_TOO | FDCAN_IR_RF0L | FDCAN_IR_MRAF |
                                  FDCAN_IR_WDI | FDCAN_IR_BO)) == 0U) &&
        ((hfdcan1.Instance->TOCV & FDCAN_TOCV_TOC) != 0U);
}

uint32_t BoardCAN_AgeTicks(uint32_t timestamp)
{
    return (uint32_t)(uint16_t)(hfdcan1.Instance->TSCV - timestamp);
}

uint32_t BoardCAN_WithinTicks(uint32_t origin, uint32_t lifetime)
{
    return TimeFixedConfigurationValid() && (BoardCAN_AgeTicks(origin) < lifetime);
}

uint32_t BoardCAN_TimeFaults(void)
{
    uint32_t reasons = 0U;
    uint32_t ir;
    if (TimeConfigurationValid() == 0U) reasons |= BOARD_CAN_TIME_CONFIG;
    /* Also catch loss/fatal events arising after the event scan. Only that owner
     * clears/counts old link events; observing them here changes time only. */
    ir = hfdcan1.Instance->IR;
    if ((ir & FDCAN_IR_RF0L) != 0U) reasons |= BOARD_CAN_TIME_RX_LOST;
    if ((ir & (FDCAN_IR_MRAF | FDCAN_IR_WDI | FDCAN_IR_BO)) != 0U)
        reasons |= BOARD_CAN_TIME_LINK;
    /* TOO is sticky and is NEVER cleared by this service, even at Init.
     * Reading zero TOCV is also conservative failure, including boundary races. */
    if (((ir & FDCAN_IR_TOO) != 0U) ||
        ((hfdcan1.Instance->TOCV & FDCAN_TOCV_TOC) == 0U))
        reasons |= BOARD_CAN_TIME_TIMEOUT;
    return reasons;
}

uint32_t BoardCAN_ReloadTimeout(void)
{
    return (uint32_t)(HAL_FDCAN_ResetTimeoutCounter(&hfdcan1) == HAL_OK);
}

BoardCAN_Result BoardCAN_Init(uint32_t id, uint32_t *time_faults)
{
    FDCAN_FilterTypeDef filter = {0};
    *time_faults = 0U;
    /* Check generated geometry before directly peeking the FIFO header below.
     * This service assumes sole FDCAN1 use and an 8-byte blocking FIFO. */
    if ((hfdcan1.Instance != FDCAN1) ||
        (hfdcan1.State != HAL_FDCAN_STATE_READY) ||
        (hfdcan1.Init.FrameFormat != FDCAN_FRAME_CLASSIC) ||
        (hfdcan1.Init.Mode != FDCAN_MODE_NORMAL) ||
        (hfdcan1.Init.AutoRetransmission != DISABLE) ||
        (hfdcan1.Init.MessageRAMOffset != 0U) ||
        (hfdcan1.Init.StdFiltersNbr != 1U) ||
        (hfdcan1.Init.ExtFiltersNbr != 0U) ||
        (hfdcan1.Init.RxFifo0ElmtsNbr != 8U) ||
        (hfdcan1.Init.RxFifo0ElmtSize != FDCAN_DATA_BYTES_8) ||
        (hfdcan1.Init.RxFifo1ElmtsNbr != 0U) ||
        (hfdcan1.Init.RxBuffersNbr != 0U) ||
        (hfdcan1.Init.TxEventsNbr != 0U) ||
        (hfdcan1.Init.TxBuffersNbr != 0U) ||
        (hfdcan1.Init.TxFifoQueueElmtsNbr != 32U) ||
        (hfdcan1.Init.TxElmtSize != FDCAN_DATA_BYTES_8) ||
        (hfdcan1.msgRam.RxFIFO0SA != (SRAMCAN_BASE + 4U)) ||
        (hfdcan1.msgRam.EndAddress != (SRAMCAN_BASE + 644U)) ||
        (hfdcan1.Instance->IE != 0U) || (hfdcan1.Instance->ILE != 0U))
    {
        return BOARD_CAN_CONFIG_ERROR;
    }
    filter.IdType = FDCAN_STANDARD_ID;
    filter.FilterIndex = 0U;
    filter.FilterType = FDCAN_FILTER_MASK;
    filter.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
    filter.FilterID1 = id;
    filter.FilterID2 = 0x7FFU;
    if ((HAL_FDCAN_ConfigFilter(&hfdcan1, &filter) != HAL_OK) ||
        (HAL_FDCAN_ConfigGlobalFilter(&hfdcan1, FDCAN_REJECT, FDCAN_REJECT,
             FDCAN_REJECT_REMOTE, FDCAN_REJECT_REMOTE) != HAL_OK) ||
        (HAL_FDCAN_ConfigRxFifoOverwrite(&hfdcan1, FDCAN_RX_FIFO0,
             FDCAN_RX_FIFO_BLOCKING) != HAL_OK))
    {
        return BOARD_CAN_HAL_ERROR;
    }
    /* READY alone does not prove that reinitializing hardware had no old RX.
     * Resetting TSCV is safe as an age origin only with an empty receive FIFO. */
    if ((hfdcan1.Instance->RXF0S & FDCAN_RXF0S_F0FL) != 0U)
        *time_faults |= BOARD_CAN_TIME_CONFIG;
    __HAL_DBGMCU_UnFreeze_FDCAN();
    if ((HAL_FDCAN_ConfigTimestampCounter(&hfdcan1, FDCAN_TIMESTAMP_PRESC_16) != HAL_OK) ||
        (HAL_FDCAN_EnableTimestampCounter(&hfdcan1, FDCAN_TIMESTAMP_INTERNAL) != HAL_OK) ||
        (HAL_FDCAN_ConfigTimeoutCounter(&hfdcan1, FDCAN_TIMEOUT_CONTINUOUS,
                                       BOARD_CAN_SERVICE_TICKS) != HAL_OK) ||
        (HAL_FDCAN_EnableTimeoutCounter(&hfdcan1) != HAL_OK) ||
        (HAL_FDCAN_ResetTimestampCounter(&hfdcan1) != HAL_OK) ||
        (HAL_FDCAN_ResetTimeoutCounter(&hfdcan1) != HAL_OK))
        *time_faults |= BOARD_CAN_TIME_HAL;
    /* Time setup failure must not prevent diagnostic communication. */
    if (HAL_FDCAN_Start(&hfdcan1) != HAL_OK)
    {
        return BOARD_CAN_HAL_ERROR;
    }
    return BOARD_CAN_OK;
}

void BoardCAN_ReadEvents(BoardCAN_Events *events)
{
    uint32_t ir = hfdcan1.Instance->IR & LINK_POLLED_IR;
    uint32_t psr = hfdcan1.Instance->PSR;
    events->pending = ir;
    events->lec = psr & FDCAN_PSR_LEC;
    events->rx_lost = (uint8_t)((ir & FDCAN_IR_RF0L) != 0U);
    events->protocol = (uint8_t)((ir & (FDCAN_IR_PEA | FDCAN_IR_PED |
        FDCAN_IR_EW | FDCAN_IR_EP | FDCAN_IR_ELO)) != 0U);
    events->ram = (uint8_t)((ir & (FDCAN_IR_MRAF | FDCAN_IR_WDI)) != 0U);
    events->bus_off = (uint8_t)(((psr & FDCAN_PSR_BO) != 0U) || ((ir & FDCAN_IR_BO) != 0U));
}

void BoardCAN_AckEvents(const BoardCAN_Events *events)
{
    uint32_t pending = events->pending & LINK_POLLED_IR;
    if (pending != 0U) __HAL_FDCAN_CLEAR_FLAG(&hfdcan1, pending);
}

void BoardCAN_ErrorCounts(uint32_t *tx, uint32_t *rx)
{
    uint32_t ecr = hfdcan1.Instance->ECR;
    *tx = (ecr & FDCAN_ECR_TEC) >> FDCAN_ECR_TEC_Pos;
    *rx = (ecr & FDCAN_ECR_REC) >> FDCAN_ECR_REC_Pos;
}

BoardCAN_Result BoardCAN_Receive(BoardCAN_RxHeader *header, uint8_t data[8])
{
    FDCAN_RxHeaderTypeDef rx;
    uint32_t index;
    volatile const uint32_t *element;
    uint32_t fill = HAL_FDCAN_GetRxFifoFillLevel(&hfdcan1, FDCAN_RX_FIFO0);
    if (fill == 0U) return BOARD_CAN_EMPTY;

    /* HAL 1.12.1 GetRxMessage copies DLCtoBytes[DLC] without clamping to
     * configured element size. Classic frames may carry DLC 9..15. Reject
     * non-8 DLC BEFORE HAL copies, avoiding both buffer and slot over-read.
     * Blocking FIFO + sole consumer keeps this element stable until ack. */
    index = (hfdcan1.Instance->RXF0S & FDCAN_RXF0S_F0GI) >> FDCAN_RXF0S_F0GI_Pos;
    if ((fill > 8U) || (index >= 8U) ||
        ((hfdcan1.Instance->RXF0C & (FDCAN_RXF0C_F0OM | FDCAN_RXF0C_F0S |
                                    FDCAN_RXF0C_F0SA)) !=
            ((8U << FDCAN_RXF0C_F0S_Pos) | (1U << FDCAN_RXF0C_F0SA_Pos))) ||
        ((hfdcan1.Instance->RXESC & FDCAN_RXESC_F0DS) != 0U) ||
        (hfdcan1.Init.RxFifo0ElmtsNbr != 8U) ||
        (hfdcan1.Init.RxFifo0ElmtSize != FDCAN_DATA_BYTES_8) ||
        (hfdcan1.msgRam.RxFIFO0SA != (SRAMCAN_BASE + 4U)))
    {
        return BOARD_CAN_CONFIG_ERROR;
    }
    element = (volatile const uint32_t *)(uintptr_t)
        (hfdcan1.msgRam.RxFIFO0SA + index * 16U);
    if (((element[1] >> 16U) & 0xFU) != 8U)
    {
        hfdcan1.Instance->RXF0A = index;
        return BOARD_CAN_DISCARDED;
    }
    if (HAL_FDCAN_GetRxMessage(&hfdcan1, FDCAN_RX_FIFO0, &rx, data) != HAL_OK)
        return BOARD_CAN_HAL_ERROR;
    header->timestamp = rx.RxTimestamp;
    header->id = rx.Identifier;
    header->extended = (uint8_t)(rx.IdType != FDCAN_STANDARD_ID);
    header->remote = (uint8_t)(rx.RxFrameType != FDCAN_DATA_FRAME);
    header->fd = (uint8_t)(rx.FDFormat != FDCAN_CLASSIC_CAN);
    header->brs = (uint8_t)(rx.BitRateSwitch != FDCAN_BRS_OFF);
    header->length = (uint8_t)((rx.DataLength == FDCAN_DLC_BYTES_8) ? 8U : 0U);
    return BOARD_CAN_OK;
}

BoardCAN_Result BoardCAN_Send(uint32_t id, const uint8_t data[8])
{
    FDCAN_TxHeaderTypeDef tx = {0};
    if (HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan1) == 0U) return BOARD_CAN_BUSY;
    tx.Identifier = id;
    tx.IdType = FDCAN_STANDARD_ID;
    tx.TxFrameType = FDCAN_DATA_FRAME;
    tx.DataLength = FDCAN_DLC_BYTES_8;
    tx.ErrorStateIndicator = FDCAN_ESI_ACTIVE;
    tx.BitRateSwitch = FDCAN_BRS_OFF;
    tx.FDFormat = FDCAN_CLASSIC_CAN;
    tx.TxEventFifoControl = FDCAN_NO_TX_EVENTS;
    if (HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &tx, data) != HAL_OK)
    {
        return BOARD_CAN_HAL_ERROR;
    }
    return BOARD_CAN_OK;
}
#endif
