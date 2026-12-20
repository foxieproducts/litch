#pragma once
#include <stdint.h>
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef void* TaskHandle_t;
typedef void* QueueHandle_t;
typedef void* SemaphoreHandle_t;
#define configSUPPORT_STATIC_ALLOCATION 0
#define configUSE_MUTEXES 1
#define configTICK_RATE_HZ 1000
#define pdMS_TO_TICKS(x) (x)
#define pdTICKS_TO_MS(x) (x)
#define portMAX_DELAY UINT32_MAX
#define pdFALSE 0
#define pdTRUE 1
#define portYIELD_FROM_ISR(...) ((void)0)
#ifdef __cplusplus
extern "C" {
#endif
void litch_fixture_task_enter_critical(void);
void litch_fixture_task_exit_critical(void);
#ifdef __cplusplus
}
#endif
#define taskENTER_CRITICAL(...) litch_fixture_task_enter_critical()
#define taskEXIT_CRITICAL(...) litch_fixture_task_exit_critical()
#define taskENTER_CRITICAL_FROM_ISR() (litch_fixture_task_enter_critical(), 0)
#define taskEXIT_CRITICAL_FROM_ISR(state) ((void)(state), litch_fixture_task_exit_critical())
