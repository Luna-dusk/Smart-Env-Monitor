#include "DHT11.h"

#include "dht.h"                 /* esp-idf-lib/dht */
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "DHT11";

#define DHT11_TASK_STACK    3072
#define DHT11_TASK_PRIO     5       /* 低于 lcd_ui(8)，读取要忙等 ~25ms */

/* 深度 1 的 mailbox：只保留最近一次成功读数，消费者 Peek 不取走 */
static QueueHandle_t     s_data_q;
static volatile uint32_t s_last_ok_ms;   /* 0 = 上电至今没读成功过 */

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * @brief  采样任务：2s 读一次，成功就覆盖 mailbox
 *
 * 失败不丢数据：单总线偶发校验错/超时是常态，保留上一次有效值，
 * 由上层用 dht11_age_ms() 判断是不是已经太久没更新。
 */
static void dht11_task(void *arg)
{
    (void)arg;

    dht11_data_t d;
    uint32_t ok_cnt = 0;
    uint32_t fail   = 0;

    /* 上电后 1s 内读数不可信（手册），首读失败率也高，统一先等 2s */
    vTaskDelay(pdMS_TO_TICKS(2000));

    ESP_LOGI(TAG, "start sampling GPIO%d period=%dms", DHT11_DATA_GPIO, DHT11_PERIOD_MS);

    for (;;) {
        esp_err_t ret = dht_read_float_data(DHT_TYPE_DHT11, DHT11_DATA_GPIO,
                                            &d.humi_rh, &d.temp_c);
        if (ret == ESP_OK) {
            xQueueOverwrite(s_data_q, &d);
            s_last_ok_ms = now_ms();
            fail = 0;
            /* 2s 一次全打会刷屏：约 30s 报一次 */
            if (++ok_cnt % 15 == 1) {
                ESP_LOGI(TAG, "温度=%.0f°C 湿度=%.0f%%", d.temp_c, d.humi_rh);
            }
        } else if (++fail == 3) {
            /* 连续失败才告警：偶发一两次 CRC/超时属于正常 */
            ESP_LOGW(TAG, "连续 3 次读取失败(%s)，沿用上次有效值",
                     esp_err_to_name(ret));
        }
        vTaskDelay(pdMS_TO_TICKS(DHT11_PERIOD_MS));
    }
}

void dht11_init(void)
{
    s_data_q = xQueueCreate(1, sizeof(dht11_data_t));
    if (s_data_q == NULL) {
        ESP_LOGE(TAG, "create queue failed, 温湿度不可用");
        return;
    }
    if (xTaskCreate(dht11_task, "dht11", DHT11_TASK_STACK, NULL,
                    DHT11_TASK_PRIO, NULL) != pdPASS) {
        ESP_LOGE(TAG, "create task failed, 温湿度不可用");
        return;
    }
    ESP_LOGI(TAG, "init done");
}

bool dht11_latest(dht11_data_t *out)
{
    if (s_data_q == NULL || out == NULL) return false;
    return xQueuePeek(s_data_q, out, 0) == pdTRUE;
}

uint32_t dht11_age_ms(void)
{
    if (s_last_ok_ms == 0) return UINT32_MAX;
    return now_ms() - s_last_ok_ms;
}
