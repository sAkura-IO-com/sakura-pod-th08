#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/** PSRAM 栈任务创建助手（内部 RAM 紧张时的标准做法） */

/** 创建任务，栈优先从 PSRAM 分配（失败自动回退内部 RAM） */
BaseType_t task_create_psram_stack(TaskFunction_t task_func,
                                   const char *name,
                                   uint32_t stack_bytes,
                                   void *arg,
                                   UBaseType_t priority,
                                   TaskHandle_t *out_handle,
                                   BaseType_t core_id);

/** 安全退出由 task_create_psram_stack() 创建的任务（释放 PSRAM 栈与 TCB） */
void task_psram_exit(void);

#ifdef __cplusplus
}
#endif
