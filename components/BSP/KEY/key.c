#include "key.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "KEY";

/* 每个按键的扫描状态机。
 * raw/stable 是去抖用的一次采样与计数；pressed/long_sent/down_us 是"这次按下"
 * 的会话状态，松开即清。next_repeat_us 只在长按成立后才有效。 */
typedef struct {
    bool    raw;             /* 上一次原始采样 */
    uint8_t stable;          /* 连续与 raw 相同的采样次数 */
    bool    pressed;         /* 去抖后的稳定状态：正在按住 */
    bool    long_sent;       /* 本次按下已经发过 KEY_EV_LONG */
    int64_t down_us;         /* 按下时刻（esp_timer 微秒） */
    int64_t next_repeat_us;  /* 下一次连发的时刻 */
} key_state_t;

static const key_cfg_t *s_cfg;
static int              s_num;
static key_cb_t         s_cb;
static bool             s_started;
static key_state_t      s_st[KEY_MAX_NUM];

/**
 * @brief 扫描任务：20ms 一拍，逐键跑去抖 + 短按/长按/连发判定
 * @param arg 未使用
 *
 * 判定顺序（每个按键独立）：
 *   ① 原始电平与上一拍不同 → 重新计稳定拍
 *   ② 连续 KEY_DEBOUNCE_TICKS 拍一致 → 认为电平稳定
 *   ③ 稳定后由"抬起"变"按下" → 记下按下时刻，清长按标志
 *   ④ 按住期间：满 KEY_LONG_MS 发一次 LONG，之后每 KEY_REPEAT_MS 发 REPEAT
 *   ⑤ 稳定后由"按下"变"抬起" → 没发过 LONG 才补一个 SHORT
 *
 * @note 长按后再松手**不会**再补 SHORT（靠 long_sent 拦住），
 *       否则"按住加 5 格再松开"会多跳一格。
 */
static void key_task(void *arg)
{
    (void)arg;

    for (;;) {
        int64_t now = esp_timer_get_time();

        for (int i = 0; i < s_num; i++) {
            key_state_t *st = &s_st[i];
            bool level = gpio_get_level(s_cfg[i].gpio) != 0;
            bool raw   = s_cfg[i].active_low ? !level : level;

            /* ① 跳变：本次采样不算数，重新累计稳定拍 */
            if (raw != st->raw) {
                st->raw    = raw;
                st->stable = 0;
            } else if (st->stable < KEY_DEBOUNCE_TICKS) {
                st->stable++;
            }

            bool stable = (st->stable >= KEY_DEBOUNCE_TICKS);

            /* ③ 按下沿 */
            if (stable && raw && !st->pressed) {
                st->pressed        = true;
                st->long_sent      = false;
                st->down_us        = now;
                st->next_repeat_us = 0;
            }

            if (!st->pressed) {
                continue;
            }

            /* ④ 长按与连发 */
            int64_t held = now - st->down_us;
            if (!st->long_sent) {
                if (held >= (int64_t)KEY_LONG_MS * 1000) {
                    st->long_sent      = true;
                    st->next_repeat_us = now + (int64_t)KEY_REPEAT_MS * 1000;
                    s_cb(i, KEY_EV_LONG);
                }
            } else if (now >= st->next_repeat_us) {
                /* 用 now + REPEAT 而不是 += REPEAT：任务被抢占导致落后时
                 * 不会攒出一串补发事件（快速连跳好几格） */
                st->next_repeat_us = now + (int64_t)KEY_REPEAT_MS * 1000;
                s_cb(i, KEY_EV_REPEAT);
            }

            /* ⑤ 松开沿 */
            if (stable && !raw) {
                st->pressed = false;
                if (!st->long_sent) {
                    s_cb(i, KEY_EV_SHORT);
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(KEY_SCAN_MS));
    }
}

esp_err_t key_task_start(const key_cfg_t *cfg, int n, key_cb_t cb)
{
    if (cfg == NULL || cb == NULL || n <= 0 || n > KEY_MAX_NUM) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    for (int i = 0; i < n; i++) {
        gpio_config_t c = {
            .pin_bit_mask = 1ULL << cfg[i].gpio,
            .mode         = GPIO_MODE_INPUT,
            .pull_up_en   = cfg[i].active_low ? GPIO_PULLUP_ENABLE : GPIO_PULLDOWN_ENABLE,
            .pull_down_en = cfg[i].active_low ? GPIO_PULLDOWN_DISABLE : GPIO_PULLUP_DISABLE,
            .intr_type    = GPIO_INTR_DISABLE,
        };
        esp_err_t err = gpio_config(&c);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GPIO%d 配置失败: %s", (int)cfg[i].gpio, esp_err_to_name(err));
            return err;
        }
    }

    s_cfg = cfg;
    s_num = n;
    s_cb  = cb;
    memset(s_st, 0, sizeof(s_st));

    if (xTaskCreate(key_task, "key", 3072, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "create key task failed");
        return ESP_ERR_NO_MEM;
    }
    s_started = true;

    for (int i = 0; i < n; i++) {
        ESP_LOGI(TAG, "key[%d] -> GPIO%d (%s)", i, (int)cfg[i].gpio,
                 cfg[i].active_low ? "按下拉低" : "按下拉高");
    }
    ESP_LOGI(TAG, "扫描 %dms / 去抖 %d 拍 / 长按 %dms / 连发 %dms",
             KEY_SCAN_MS, KEY_DEBOUNCE_TICKS, KEY_LONG_MS, KEY_REPEAT_MS);
    return ESP_OK;
}
