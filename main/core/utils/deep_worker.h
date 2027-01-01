#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 深调用回调：在 deep_worker 大栈任务上下文中执行 */
typedef void (*deep_worker_fn_t)(void *arg);

/** 初始化深路径执行器（常驻大栈任务，固定 Core0） */
void deep_worker_init(void);

/** 投递一个深调用并等待其完成（同步） */
bool deep_worker_call(deep_worker_fn_t fn, void *arg);

#ifdef __cplusplus
}
#endif
