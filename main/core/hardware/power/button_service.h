#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 按键服务（S31 双键：上=PMU 电源键，下=GPIO61） */

/* 按键事件类型（上键=PMU 电源键，下键=GPIO61） */
typedef enum {
    BUTTON_EVENT_UP_SHORT,     /* 上键短按 */
    BUTTON_EVENT_UP_LONG,      /* 上键长按（亮屏 600ms，息屏 450ms） */
    BUTTON_EVENT_DOWN_SHORT,   /* 下键短按（抬起时上报） */
    BUTTON_EVENT_DOWN_LONG,    /* 下键长按（600ms，不需抬起） */
    BUTTON_EVENT_BOTH,         /* 双键同时按下（第二个键去抖确认时上报一次） */
} button_event_t;

/* 按键事件回调（在按键任务上下文中调用，勿做耗时操作） */
typedef void (*button_event_cb_t)(button_event_t event, void *ctx);

/* 上键长按阈值动态提供者：每次按下时调用一次，返回本次阈值（ms）；返回 0 表示沿用默认值 */
typedef uint32_t (*button_long_press_provider_t)(void);

/** 初始化按键服务：配置 GPIO61、启动 5ms 轮询任务 */
void button_service_init(void);

/** 注册按键事件回调（仅支持一个回调，重复注册会覆盖） */
void button_service_register_cb(button_event_cb_t cb, void *ctx);

/** 设置上键长按阈值的动态提供者（可选） */
void button_service_set_up_long_press_provider(button_long_press_provider_t fn);

#ifdef __cplusplus
}
#endif
