#ifndef BOARD_CAN_H
#define BOARD_CAN_H

#include <stdint.h>

/* Bench FDCAN1, Classic CAN at 500 kbit/s. One timestamp tick is 16 bits
 * on the wire. The service must drain the 8-slot FIFO within one wrap. */
#define BOARD_CAN_TICK_US        32U
#define BOARD_CAN_SERVICE_TICKS  6250U

enum {
    BOARD_CAN_TIME_TIMEOUT = 1U,
    BOARD_CAN_TIME_CONFIG  = 2U,
    BOARD_CAN_TIME_RX_LOST = 4U,
    BOARD_CAN_TIME_HAL     = 8U,
    BOARD_CAN_TIME_LINK    = 16U
};

typedef enum {
    BOARD_CAN_OK, BOARD_CAN_CONFIG_ERROR, BOARD_CAN_HAL_ERROR,
    BOARD_CAN_EMPTY, BOARD_CAN_DISCARDED, BOARD_CAN_BUSY
} BoardCAN_Result;

typedef struct {
    uint32_t id, timestamp;
    uint8_t extended, remote, fd, brs, length;
} BoardCAN_RxHeader;

typedef struct {
    uint32_t pending, lec;
    uint8_t rx_lost, protocol, ram, bus_off;
} BoardCAN_Events;

/* CanLink_Init, appTask once before CAN polling or TIM1. Configure FIFO0 for
 * one 11-bit id, timestamp/timeout counters and start FDCAN1. Returns OK,
 * CONFIG_ERROR or HAL_ERROR. Nonzero time faults forbid trusting timestamps
 * even if diagnostic traffic can start. Output pointers below are required,
 * caller-owned and never retained. Board owns registers, not service state. */
BoardCAN_Result BoardCAN_Init(uint32_t id, uint32_t *time_faults);

/* Lease checks from TIM1 or canTask. Read-only, no HAL calls or locks.
 * Dynamic checks surround the fixed-configuration check and timestamp read.
 * Origin is a 16-bit SOF tick, lifetime 1..31250 ticks (checked by caller).
 * Zero on failed checks or expiry. No counter reset or permission change. */
uint32_t BoardCAN_ClockHealthy(void);
uint32_t BoardCAN_WithinTicks(uint32_t origin, uint32_t lifetime);

/* Service clock checks from appTask during init, then only canTask.
 * TimeFaults reads configuration and status, returning a BOARD_CAN_TIME_*
 * mask (zero if valid). AgeTicks returns unsigned modulo-16-bit age after
 * a dequeue. Only ReloadTimeout writes TOCV, returning zero on failure. */
uint32_t BoardCAN_TimeFaults(void);
uint32_t BoardCAN_AgeTicks(uint32_t timestamp);
uint32_t BoardCAN_ReloadTimeout(void);

/* canTask only. Read IR/PSR once. Ack that same snapshot only after recording
 * loss of trust. W1C excludes timeout. ErrorCounts reads ECR once into two
 * caller-owned raw counts. No waits, software state or command effects. */
void BoardCAN_ReadEvents(BoardCAN_Events *events);
void BoardCAN_AckEvents(const BoardCAN_Events *events);
void BoardCAN_ErrorCounts(uint32_t *tx, uint32_t *rx);

/* canTask only, one nonblocking FIFO attempt per call. Receive fills header
 * (raw SOF ticks) and 8 bytes only on OK. EMPTY leaves FIFO untouched,
 * DISCARDED acknowledges a bad DLC, CONFIG_ERROR/HAL_ERROR cannot promise
 * progress. Send enqueues a standard 11-bit data frame from 8 valid bytes
 * or reports BUSY/HAL_ERROR. No retry, buffer retention or shared queue. */
BoardCAN_Result BoardCAN_Receive(BoardCAN_RxHeader *header, uint8_t data[8]);
BoardCAN_Result BoardCAN_Send(uint32_t id, const uint8_t data[8]);

#endif
