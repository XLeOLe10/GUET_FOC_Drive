/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * File Name          : freertos.c
  * Description        : Code for freertos applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "FreeRTOS.h"
#include "task.h"
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "app_runtime.h"
#include "app_policy.h"
#include "board_safety.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN Variables */
#define WORKER_READY 1U
osThreadId_t axisTaskHandle;
volatile uint32_t axis_stack_min_free_bytes = UINT32_MAX;
static const osThreadAttr_t axisTask_attributes = {
  .name = "axisTask", .stack_size = 3072U, .priority = osPriorityNormal
};
#if AXIS_COMMAND_BENCH_ENABLE
osThreadId_t canTaskHandle;
volatile uint32_t can_stack_min_free_bytes = UINT32_MAX;
static const osThreadAttr_t canTask_attributes = {
  .name = "canTask", .stack_size = 4096U, .priority = osPriorityBelowNormal
};
#endif

/* USER CODE END Variables */
/* Definitions for appTask */
osThreadId_t appTaskHandle;
const osThreadAttr_t appTask_attributes = {
  .name = "appTask",
  .stack_size = 1024 * 4,
  .priority = (osPriority_t) osPriorityAboveNormal,
};

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN FunctionPrototypes */
static void StartAxisTask(void *argument);
static void ReleaseWorkers(void);
#if AXIS_COMMAND_BENCH_ENABLE
static void StartCanTask(void *argument);
#endif
#if AXIS_COMMAND_BENCH_ENABLE
static void AppTaskWaitNext(uint32_t *deadline, uint32_t *catchup_used);
#endif
/* USER CODE END FunctionPrototypes */

void StartAppTask(void *argument);

void MX_FREERTOS_Init(void); /* (MISRA C 2004 rule 8.1) */

/* Hook prototypes */
void vApplicationIdleHook(void);
void vApplicationStackOverflowHook(xTaskHandle xTask, signed char *pcTaskName);
void vApplicationMallocFailedHook(void);

/* USER CODE BEGIN 2 */
void vApplicationIdleHook(void)
{
  static uint32_t last_probe_tick;
  uint32_t now;
  uint32_t free_bytes;

  /* appTask is created before scheduler start and is never deleted/replaced.
   * NULL would measure the idle task itself, so never pass it to this API. */
  if (appTaskHandle == NULL)
  {
    return;
  }
#if AXIS_COMMAND_BENCH_ENABLE
  AppRuntime_ServiceIdleTelemetry();
  if (app_stack_probe_enabled == 0U)
  {
    return;
  }
#endif
  now = HAL_GetTick();
  if ((uint32_t)(now - last_probe_tick) < APP_DIAGNOSTIC_PERIOD_MS)
  {
    return;
  }

  /* Kernel V10.3.1 scans the task's stack fill without suspending scheduling
   * or masking interrupts. appTask and TIM1 can preempt this idle-priority
   * work. No wait, allocation, output, or blocking API is allowed here.
   * Stack use may change while preempted: this is delayed diagnostic evidence,
   * not overflow protection or proof of worst-case stack safety. */
  free_bytes = (uint32_t)uxTaskGetStackHighWaterMark((TaskHandle_t)appTaskHandle)
             * (uint32_t)sizeof(StackType_t);
  if (free_bytes < app_stack_min_free_bytes)
  {
    app_stack_min_free_bytes = free_bytes;
  }
  if (axisTaskHandle != NULL)
  {
    free_bytes = (uint32_t)uxTaskGetStackHighWaterMark((TaskHandle_t)axisTaskHandle)
               * (uint32_t)sizeof(StackType_t);
    if (free_bytes < axis_stack_min_free_bytes) axis_stack_min_free_bytes = free_bytes;
  }
#if AXIS_COMMAND_BENCH_ENABLE
  if (canTaskHandle != NULL)
  {
    free_bytes = (uint32_t)uxTaskGetStackHighWaterMark((TaskHandle_t)canTaskHandle)
               * (uint32_t)sizeof(StackType_t);
    if (free_bytes < can_stack_min_free_bytes) can_stack_min_free_bytes = free_bytes;
  }
#endif
  /* Rate-limit from completion: never catch up with back-to-back scans if
   * higher-priority work starved idle. A stale timestamp remains observable. */
  last_probe_tick = HAL_GetTick();
  app_stack_probe_last_tick_ms = last_probe_tick;
  app_stack_probe_count++;
}
/* USER CODE END 2 */

/* USER CODE BEGIN 4 */
void vApplicationStackOverflowHook(xTaskHandle xTask, signed char *pcTaskName)
{
  (void)xTask;
  (void)pcTaskName;
  BoardSafety_Fatal(BOARD_FAULT_STACK);
}
/* USER CODE END 4 */

/* USER CODE BEGIN 5 */
void vApplicationMallocFailedHook(void)
{
  BoardSafety_Fatal(BOARD_FAULT_MALLOC);
}
/* USER CODE END 5 */

/**
  * @brief  FreeRTOS initialization
  * @param  None
  * @retval None
  */
void MX_FREERTOS_Init(void) {
  /* USER CODE BEGIN Init */
  /* Also catches a failed osKernelInitialize without modifying Cube's call. */
  if (osKernelGetState() != osKernelReady)
  {
    BoardSafety_Fatal(BOARD_FAULT_KERNEL);
  }
  /* USER CODE END Init */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of appTask */
  appTaskHandle = osThreadNew(StartAppTask, NULL, &appTask_attributes);

  /* USER CODE BEGIN RTOS_THREADS */
  if (appTaskHandle == NULL)
  {
    BoardSafety_Fatal(BOARD_FAULT_TASK_CREATE);
  }
  axisTaskHandle = osThreadNew(StartAxisTask, NULL, &axisTask_attributes);
  if (axisTaskHandle == NULL) BoardSafety_Fatal(BOARD_FAULT_TASK_CREATE);
#if AXIS_COMMAND_BENCH_ENABLE
  canTaskHandle = osThreadNew(StartCanTask, NULL, &canTask_attributes);
  if (canTaskHandle == NULL) BoardSafety_Fatal(BOARD_FAULT_TASK_CREATE);
#endif
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */

}

/* USER CODE BEGIN Header_StartAppTask */
/**
  * @brief  Function implementing the appTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartAppTask */
void StartAppTask(void *argument)
{
  /* USER CODE BEGIN StartAppTask */
  uint32_t deadline;
#if AXIS_COMMAND_BENCH_ENABLE
  uint32_t catchup_used = 0U;
#else
  uint32_t now;
#endif
  uint32_t started;
#if !AXIS_COMMAND_BENCH_ENABLE
  osStatus_t status;
#endif
  (void)argument;
  AppRuntime_TaskStart();
  ReleaseWorkers();
  deadline = osKernelGetTickCount() + APP_PERIOD_TICKS;
  for (;;)
  {
    started = DWT->CYCCNT;
    AppRuntime_ResolverStep();
    app_task_last_cycles = (uint32_t)(DWT->CYCCNT - started);
    if (app_task_last_cycles > app_task_max_cycles)
    {
      app_task_max_cycles = app_task_last_cycles;
    }
#if AXIS_COMMAND_BENCH_ENABLE
    AppTaskWaitNext(&deadline, &catchup_used);
#else
    now = osKernelGetTickCount();
    if (APP_TIME_REACHED(now, deadline))
    {
      app_task_deadline_misses++;
    }
    deadline = APP_NEXT_WAKE(now, deadline);
    status = osDelayUntil(deadline);
    if (status == osErrorParameter)
    {
      /* Tick advanced between the check and delay. Yield one tick, never spin. */
      app_task_deadline_misses++;
      if (osDelay(APP_PERIOD_TICKS) != osOK)
      {
        BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
      }
      deadline = osKernelGetTickCount();
    }
    else if (status != osOK)
    {
      BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
    }
    deadline += APP_PERIOD_TICKS;
#endif
  }
  /* USER CODE END StartAppTask */
}

/* Private application code --------------------------------------------------*/
/* USER CODE BEGIN Application */
/* A worker may already be waiting if startup blocked. Thread flags also
 * retain a signal sent before its first wait. No kernel calls from TIM1. */
static void ReleaseWorkers(void)
{
  if ((osThreadFlagsSet(axisTaskHandle, WORKER_READY) & osFlagsError) != 0U)
    BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
#if AXIS_COMMAND_BENCH_ENABLE
  if ((osThreadFlagsSet(canTaskHandle, WORKER_READY) & osFlagsError) != 0U)
    BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
#endif
}

static void WaitForStartup(void)
{
  if (osThreadFlagsWait(WORKER_READY, osFlagsWaitAny, osWaitForever) != WORKER_READY)
    BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
}

static void StartAxisTask(void *argument)
{
  (void)argument;
  WaitForStartup();
  for (;;)
  {
    AppRuntime_AxisStep();
    if (osDelay(APP_PERIOD_TICKS) != osOK) BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
  }
}

#if AXIS_COMMAND_BENCH_ENABLE
static void StartCanTask(void *argument)
{
  (void)argument;
  WaitForStartup();
  for (;;)
  {
    AppRuntime_CanStep();
    if (osDelay(APP_PERIOD_TICKS) != osOK) BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
  }
}
#endif

#if AXIS_COMMAND_BENCH_ENABLE
/* APP TASK WAIT BEGIN: tested from this production block on the host. */
static void AppTaskWaitNext(uint32_t *deadline, uint32_t *catchup_used)
{
  uint32_t now = osKernelGetTickCount();
  uint32_t late = APP_TIME_REACHED(now, *deadline);
  osStatus_t status;

  if (late != 0U)
  {
    app_task_deadline_misses++;
  }
  if (*catchup_used != 0U)
  {
    /* A positive relative delay enters the kernel's delayed list. CMSIS
     * osDelayUntil can return osOK without blocking after an internal tick
     * race, so it cannot restore the one-shot catch-up allowance here. */
    if (osDelay(APP_PERIOD_TICKS) != osOK)
    {
      BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
      return;
    }
    *deadline = osKernelGetTickCount() + APP_PERIOD_TICKS;
    *catchup_used = 0U;
    return;
  }
  if (late != 0U)
  {
    /* Run one fresh resolver iteration, not a replay of missed samples.
     * The next wait must block even if that iteration finishes early. */
    *deadline = now + APP_PERIOD_TICKS;
    *catchup_used = 1U;
    return;
  }

  status = osDelayUntil(*deadline);
  if (status == osErrorParameter)
  {
    /* The deadline expired after the check: consume the same allowance. */
    app_task_deadline_misses++;
    *deadline = osKernelGetTickCount() + APP_PERIOD_TICKS;
    *catchup_used = 1U;
    return;
  }
  if (status != osOK)
  {
    BoardSafety_Fatal(BOARD_FAULT_SCHEDULER);
    return;
  }
  /* No allowance was consumed on this ordinary path. An osOK result alone
   * does not prove it blocked, so do not use it to restore an allowance. */
  *deadline += APP_PERIOD_TICKS;
}
/* APP TASK WAIT END */
#endif
/* USER CODE END Application */

