#include "core/utils/deep_worker.h"

#include <assert.h>
#include <stdio.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "deep_worker";

/* ⚠ 栈 14KB（为深调用留足余量） */
#define DEEP_WORKER_TASK_STACK  (14 * 1024)
#define DEEP_WORKER_TASK_PRIO   6
#define DEEP_WORKER_TASK_CORE   0

/* 单次深调用完成等待超时（ms）：深活最长约 250ms~1s */
#define DEEP_WORKER_TIMEOUT_MS  5000

/* 请求/完成信号量 + 投递互斥锁 */
static SemaphoreHandle_t s_req = NULL;
static SemaphoreHandle_t s_done = NULL;
static SemaphoreHandle_t s_mux = NULL;

static deep_worker_fn_t s_pending_fn = NULL;
static void *s_pending_arg = NULL;
static uint32_t s_pending_gen = 0;
static uint32_t s_done_gen = 0;
static TaskHandle_t s_exec_task = NULL;   /* 执行器任务句柄（诊断用） */
static volatile bool s_exec_busy = false; /* 执行器是否正在跑 fn（诊断用） */

/* 诊断辅助：超时时打印所有任务状态，定位"谁把执行器堵住了" */
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
static const char *dw_task_state_str(eTaskState st)
{
    switch (st) {
    case eRunning:   return "RUN";
    case eReady:     return "READY";
    case eBlocked:   return "BLOCKED";
    case eSuspended: return "SUSP";
    case eDeleted:   return "DEL";
    default:         return "?";
    }
}

/* 打印所有任务的状态与优先级（诊断：谁把执行器堵住了） */
static void dw_dump_tasks(void)
{
    static TaskStatus_t arr[24];
    UBaseType_t n = uxTaskGetSystemState(arr, 24, NULL);
    char buf[384];
    size_t pos = 0;
    for (UBaseType_t i = 0; i < n && pos < sizeof(buf) - 24; i++) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " %s=%s/%u",
                                arr[i].pcTaskName,
                                dw_task_state_str(arr[i].eCurrentState),
                                (unsigned)arr[i].uxCurrentPriority);
    }
    ESP_LOGW(TAG, "tasks:%s", buf);
}
#else
static void dw_dump_tasks(void) { }
#endif

/* 执行器任务：等待请求 → 执行 fn → 通知完成，循环往复 */
static void deep_worker_task(void *arg)
{
    (void)arg;
    while (true) {
        xSemaphoreTake(s_req, portMAX_DELAY);   /* 等待投递 */
        deep_worker_fn_t fn = s_pending_fn;
        void *a = s_pending_arg;
        uint32_t gen = s_pending_gen;
        s_pending_fn = NULL;
        s_pending_arg = NULL;
        if (fn != NULL) {
            /* 诊断日志：证明执行器确实取到并执行了 fn */
            ESP_LOGI(TAG, "exec begin fn=%p", (void *)fn);
            __atomic_store_n(&s_exec_busy, true, __ATOMIC_RELEASE);
            fn(a);   /* 深链在大栈上执行 */
            __atomic_store_n(&s_exec_busy, false, __ATOMIC_RELEASE);
            ESP_LOGI(TAG, "exec end fn=%p", (void *)fn);
        }
        __atomic_store_n(&s_done_gen, gen, __ATOMIC_RELEASE);
        xSemaphoreGive(s_done);                 /* 通知投递者已完成 */
    }
}

void deep_worker_init(void)
{
    s_req = xSemaphoreCreateBinary();
    s_done = xSemaphoreCreateBinary();
    s_mux = xSemaphoreCreateMutex();
    assert(s_req != NULL && s_done != NULL && s_mux != NULL);

    /* ⚠ 必须检查返回值：内部 RAM 碎片化时 8KB 内部栈也可能分配失败，失败后若不报错… */
    BaseType_t ret = xTaskCreatePinnedToCore(deep_worker_task, "deep_worker",
                                             DEEP_WORKER_TASK_STACK, NULL,
                                             DEEP_WORKER_TASK_PRIO,
                                             &s_exec_task,
                                             DEEP_WORKER_TASK_CORE);
    if (ret != pdPASS) {
        s_exec_task = NULL;
        ESP_LOGE(TAG, "create deep worker task FAILED (stack=%d B, internal "
                      "free=%u largest=%u) — deep calls will time out!",
                 DEEP_WORKER_TASK_STACK,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return;
    }
    ESP_LOGI(TAG, "deep worker ready: stack=%d B prio=%d core=%d",
             DEEP_WORKER_TASK_STACK, DEEP_WORKER_TASK_PRIO, DEEP_WORKER_TASK_CORE);
}

bool deep_worker_call(deep_worker_fn_t fn, void *arg)
{
    if (s_req == NULL || s_done == NULL || s_mux == NULL) {
        ESP_LOGE(TAG, "not initialized, call deep_worker_init() first");
        return false;
    }
    if (fn == NULL) {
        return false;
    }
    /* 执行器任务未创建（init 时内部 RAM 不足）：直接返回 false，由调用方就地兜底执行，不要白等 5 秒超时 */
    if (s_exec_task == NULL) {
        ESP_LOGE(TAG, "executor task missing, running inline");
        return false;
    }

    /* 串行化投递：持有 s_mux 直到本次执行完成，后续投递排队等待 */
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (__atomic_load_n(&s_exec_busy, __ATOMIC_ACQUIRE) ||
        s_pending_fn != NULL) {
        xSemaphoreGive(s_mux);
        ESP_LOGW(TAG, "executor busy from previous timed-out call");
        return false;
    }
    uint32_t my_gen = s_done_gen + 1;
    s_pending_fn = fn;
    s_pending_arg = arg;
    s_pending_gen = my_gen;
    xSemaphoreTake(s_done, 0);                  /* 清可能残留的完成信号（防御） */
    xSemaphoreGive(s_req);
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(DEEP_WORKER_TIMEOUT_MS);
    bool ok = false;
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        TickType_t rem = (deadline > now) ? (deadline - now) : 0;
        if (rem == 0) break;
        if (xSemaphoreTake(s_done, rem) == pdTRUE) {
            if (__atomic_load_n(&s_done_gen, __ATOMIC_ACQUIRE) == my_gen) {
                ok = true;
                break;
            }
        }
    }
    xSemaphoreGive(s_mux);
    if (!ok) {
        ESP_LOGE(TAG, "deep call timed out after %d ms (executor stuck? busy=%d)",
                 DEEP_WORKER_TIMEOUT_MS, (int)s_exec_busy);
        dw_dump_tasks();
    }
    return ok;
}
