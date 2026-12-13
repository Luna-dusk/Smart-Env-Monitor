#ifndef __KEY_H
#define __KEY_H

/**
 * @file  key.h
 * @brief 通用按键扫描：N 个按键 → 短按 / 长按 / 长按连发 三种事件
 *
 * 设计取舍：
 *   - 轮询而不是 GPIO 中断。按键是机械触点，中断会被抖动打出一串边沿，
 *     反而要在 ISR 里做去抖；20ms 轮询一个任务就全解决了，CPU 占用可忽略。
 *   - 模块只管"什么时候发生了什么"，不知道按键是干什么用的 ——
 *     业务语义（时+/分+/开关/进设置）全在回调里，换板子只改 main.c 的 cfg。
 *   - 回调在 key 任务上下文里跑，**里面不要阻塞**（不能 vTaskDelay、
 *     不能做 NVS 写入这类慢操作），否则会拖慢其它按键的响应。
 *
 * ⚠ 与 main.c 的 boot_key_task 的分工：
 *   BOOT 键（GPIO0）单独用一套 20ms 轮询，因为它的手势是"长按 3s 配网"
 *   外加 800ms~3s 的死区（防止瞄准 3s 时误触短按动作）。本模块的长按阈值
 *   是统一的 800ms，塞不进那个死区，所以两者各管各的。
 */

#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_err.h"

/** 扫描周期（ms） */
#define KEY_SCAN_MS         20
/** 连续多少拍电平一致才算稳定（3 拍 = 60ms 去抖） */
#define KEY_DEBOUNCE_TICKS  3
/** 按住超过这个时长判长按（ms） */
#define KEY_LONG_MS         800
/** 长按成立后的连发周期（ms） */
#define KEY_REPEAT_MS       200
/** 一次最多支持几个按键（静态数组上限） */
#define KEY_MAX_NUM         8

/** 按键事件 */
typedef enum {
    KEY_EV_SHORT = 0,   /**< 松开时判定：按住时长 < KEY_LONG_MS */
    KEY_EV_LONG,        /**< 按住刚满 KEY_LONG_MS，只发一次 */
    KEY_EV_REPEAT,      /**< 长按成立后每 KEY_REPEAT_MS 发一次，松开停止 */
} key_event_t;

/** 单个按键的硬件描述 */
typedef struct {
    gpio_num_t gpio;
    bool       active_low;   /**< true = 按下为低（按键对 GND + 内部上拉），常规接法 */
} key_cfg_t;

/**
 * @brief 按键事件回调
 * @param id 按键下标（即 key_task_start 里 cfg 数组的下标）
 * @param ev 事件类型
 */
typedef void (*key_cb_t)(int id, key_event_t ev);

/**
 * @brief 初始化按键 GPIO 并启动扫描任务（只调用一次）
 * @param cfg 按键配置数组。**必须是静态生命周期**——任务内部只保存指针，不拷贝
 * @param n   按键数量，1 ~ KEY_MAX_NUM
 * @param cb  事件回调
 * @return ESP_OK / ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_STATE（重复调用）/ ESP_ERR_NO_MEM
 */
esp_err_t key_task_start(const key_cfg_t *cfg, int n, key_cb_t cb);

#endif /* __KEY_H */
