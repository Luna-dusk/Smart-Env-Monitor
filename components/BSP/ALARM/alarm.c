#include "alarm.h"
#include "buzzer.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <time.h>

static const char *TAG = "ALARM";

/* 2024-01-01 00:00:00 UTC —— 早于这个时间说明还没校时，
 * 与 sntp_time.c / lcd_ui.c 的判据保持一致（HANDOFF E7） */
#define TIME_VALID_BASELINE     1704067200

/* 闹钟设置落盘：改完 2s 内没有新动作才写 NVS。
 * 连按时每次 +1 都写一次 flash 是没必要的磨损（按键连发 200ms 一格）。 */
#define ALARM_NVS_NS            "alarm"
#define ALARM_SAVE_DELAY_US     (2 * 1000 * 1000)

/* 影子状态：alarm 任务写，其它任务读。都是 8 位/布尔量，单次读写天然原子，
 * 不需要临界区（多字节结构体才需要）。 */
static volatile uint8_t s_hour    = ALARM_DEFAULT_HOUR;
static volatile uint8_t s_min     = ALARM_DEFAULT_MIN;
static volatile bool    s_enabled = true;
static volatile bool    s_ringing = false;

/* 本次响铃的截止时刻（esp_timer 微秒），0 表示没在响 */
static int64_t s_ring_deadline_us = 0;

/* 上次触发对应"哪一天的哪一分钟"。用它去重：
 * 一个 1s 周期任务在 07:00 这一分钟里会比对 60 次，不加去重会反复重启铃声，
 * 用户按停后下一拍又响。 */
static int64_t s_last_fire_key = -1;

/* 有待落盘的修改。alarm_set / alarm_set_enabled 置位，
 * alarm_task 发现 2s 内没新动作就写一次 NVS 然后清掉。
 * 时间戳用 uint32 毫秒而不是 int64 微秒：32 位单次读写原子，
 * 跨任务不会读到"半新半旧"的高低位；无符号减法自然处理 49 天回绕。 */
static volatile bool     s_dirty;
static volatile uint32_t s_last_change_ms;

/**
 * @brief  从 NVS 读回上次保存的闹钟设置
 * @note   第一次上电时命名空间不存在，保持 alarm.h 里的默认值
 */
static void alarm_load(void)
{
    nvs_handle_t h;
    if (nvs_open(ALARM_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "NVS 里没有历史设置，用默认值 %02u:%02u",
                 (unsigned)s_hour, (unsigned)s_min);
        return;
    }

    uint8_t v;
    if (nvs_get_u8(h, "hour", &v) == ESP_OK && v < 24) s_hour = v;
    if (nvs_get_u8(h, "min",  &v) == ESP_OK && v < 60) s_min  = v;
    if (nvs_get_u8(h, "en",   &v) == ESP_OK)           s_enabled = (v != 0);
    nvs_close(h);

    ESP_LOGI(TAG, "从 NVS 恢复 %02u:%02u (%s)",
             (unsigned)s_hour, (unsigned)s_min, s_enabled ? "开启" : "关闭");
}

/** @brief 把当前设置写入 NVS（失败只告警，不影响闹钟继续工作） */
static void alarm_save(void)
{
    nvs_handle_t h;
    if (nvs_open(ALARM_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS 打开失败，本次设置不保存");
        return;
    }
    nvs_set_u8(h, "hour", s_hour);
    nvs_set_u8(h, "min",  s_min);
    nvs_set_u8(h, "en",   s_enabled ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

/** @brief 标记"设置已改变"，真正的写盘由 alarm_task 延迟合并 */
static void alarm_mark_dirty(void)
{
    s_last_change_ms = (uint32_t)(esp_timer_get_time() / 1000);
    s_dirty = true;
}

/**
 * @brief  把日历时间压成"全局唯一的一分钟序号"
 * @note   年/月/日/时/分 全部参与，跨天、跨月都不会碰撞
 */
static int64_t minute_key(const struct tm *t)
{
    return (((int64_t)(t->tm_year + 1900) * 13 + (t->tm_mon + 1)) * 32 + t->tm_mday) * 1440
           + (int64_t)t->tm_hour * 60 + t->tm_min;
}

/**
 * @brief  闹钟调度任务：1s 一轮
 *
 * 两件事：
 *   1. 时间有效 + 闹钟开启 + 命中时分 + 本分钟还没触发过 → 起铃
 *   2. 响了超过 ALARM_RING_MAX_MS 还没人按停 → 静音
 */
static void alarm_task(void *arg)
{
    (void)arg;

    for (;;) {
        time_t now = time(NULL);

        if (now > TIME_VALID_BASELINE) {
            struct tm tmv;
            if (localtime_r(&now, &tmv) != NULL) {
                bool hit = s_enabled &&
                           tmv.tm_hour == (int)s_hour &&
                           tmv.tm_min  == (int)s_min;
                int64_t key = minute_key(&tmv);

                if (hit && key != s_last_fire_key) {
                    s_last_fire_key    = key;
                    s_ring_deadline_us = esp_timer_get_time() +
                                         (int64_t)ALARM_RING_MAX_MS * 1000;
                    s_ringing = true;
                    buzzer_alarm_start();
                    ESP_LOGI(TAG, "闹钟触发 %02u:%02u", (unsigned)s_hour, (unsigned)s_min);
                }
            }
        }

        if (s_ringing && esp_timer_get_time() > s_ring_deadline_us) {
            alarm_dismiss();
            ESP_LOGW(TAG, "响铃 %d 秒无人处理，自动静音", ALARM_RING_MAX_MS / 1000);
        }

        /* 延迟落盘：连按 HOUR/MIN 时只在停手 2s 后写一次 flash */
        if (s_dirty) {
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if ((uint32_t)(now_ms - s_last_change_ms) >=
                (uint32_t)(ALARM_SAVE_DELAY_US / 1000)) {
                s_dirty = false;
                alarm_save();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void alarm_init(void)
{
    /* 闹钟是最早用 NVS 的模块（app_main 里排在 WiFi 之前），这里先把 NVS 拉起来。
     * wifi_init_sta() 里还会再调一次 nvs_flash_init()，那是幂等的。 */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 分区需要擦除重建");
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 初始化失败(%s)，闹钟设置不会保存", esp_err_to_name(err));
    } else {
        alarm_load();
    }

    if (xTaskCreate(alarm_task, "alarm", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "create alarm task failed, 闹钟不可用");
        return;
    }
    ESP_LOGI(TAG, "闹钟就绪 %02u:%02u (%s)，响铃上限 %ds",
             (unsigned)s_hour, (unsigned)s_min,
             s_enabled ? "开启" : "关闭", ALARM_RING_MAX_MS / 1000);
}

void alarm_set(uint8_t hour, uint8_t min)
{
    if (hour > 23 || min > 59) {
        ESP_LOGW(TAG, "非法时间 %u:%u，忽略", (unsigned)hour, (unsigned)min);
        return;
    }
    s_hour = hour;
    s_min  = min;
    /* 改完时间允许在同一分钟内重新触发：比如刚设成"当前这一分钟" */
    s_last_fire_key = -1;
    alarm_mark_dirty();
    /* 按键连发时每 200ms 一条会刷屏，改成 DEBUG；退出设置模式时 main.c 再报一次总结 */
    ESP_LOGD(TAG, "闹钟时间改为 %02u:%02u", (unsigned)hour, (unsigned)min);
}

void alarm_set_enabled(bool on)
{
    if (s_enabled == on) return;
    s_enabled = on;
    alarm_mark_dirty();
    /* 关闭时顺手停铃，否则正在响的铃会一直响到 60s 上限 */
    if (!on && s_ringing) alarm_dismiss();
    ESP_LOGI(TAG, "闹钟%s", on ? "开启" : "关闭");
}

bool alarm_is_enabled(void)
{
    return s_enabled;
}

bool alarm_is_ringing(void)
{
    return s_ringing;
}

void alarm_dismiss(void)
{
    s_ringing          = false;
    s_ring_deadline_us = 0;
    buzzer_alarm_stop();
}

void alarm_get(uint8_t *hour, uint8_t *min, bool *on)
{
    if (hour) *hour = s_hour;
    if (min)  *min  = s_min;
    if (on)   *on   = s_enabled;
}
