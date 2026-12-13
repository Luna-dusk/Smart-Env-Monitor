#ifndef __DHT11_H
#define __DHT11_H

/**
 * @file  DHT11.h
 * @brief 温湿度传感器 DHT11（单总线）—— 采样任务 + 最新值快照
 *
 * 分层位置与 App_sensors/tvoc301 一致：
 *   驱动    esp-idf-lib/dht（managed_components，dht_read_float_data）
 *   本模块  2s 采样一次，缓存"最近一次成功读数"，对外只暴露快照
 *   业务层  main.c 的 ui_feed_task 读快照 → 填 ui_dashboard_data_t
 *   UI 层   screen_home.c 的 refresh_cb 上屏
 *
 * 硬件：DATA → GPIO4，模块板自带 4.7k~10kΩ 上拉；裸传感器需外接上拉。
 *       GPIO4 在 ESP32-S3 上不参与 strapping，也不与 Flash/PSRAM 冲突。
 */

#include <stdint.h>
#include <stdbool.h>
#include "driver/gpio.h"

/** DATA 线（单总线，开漏 + 上拉） */
#define DHT11_DATA_GPIO     GPIO_NUM_4

/** 采样周期：手册要求两次读取间隔 ≥1s，取 2s 留余量 */
#define DHT11_PERIOD_MS     2000

/** 超过这个时长没有新的有效读数 → 上层按无数据处理（显示 "--"） */
#define DHT11_STALE_MS      10000

/** 一次成功读数（DHT11 分辨率：温度 1°C，湿度 1%RH） */
typedef struct {
    float temp_c;       /* 摄氏度 */
    float humi_rh;      /* 相对湿度 % */
} dht11_data_t;

/**
 * @brief  初始化并启动采样任务
 * @note   只调一次。DHT11 上电后 1s 内读数不可信，任务内部会先等 2s。
 *         任务优先级 5（低于 lcd_ui 的 8 和 WiFi 任务）—— 驱动读取期间
 *         会关中断约 25ms（20ms 起始低脉冲 + 40bit 时序），别让它抢高优先级。
 */
void dht11_init(void);

/**
 * @brief  取最近一次成功读数（非阻塞，读取不消费）
 * @param  out 输出缓冲，不可为 NULL
 * @return true=拿到过快照；false=未初始化或上电至今一次都没读成功
 * @note   任意任务可调。拿到 true 不代表数据新鲜，配合 dht11_age_ms() 判断。
 *         读取失败时这里仍然是上一次的有效值（单总线偶发校验错是常态）。
 */
bool dht11_latest(dht11_data_t *out);

/**
 * @brief  距最近一次成功读数的毫秒数
 * @return 毫秒数；从未读成功时返回 UINT32_MAX
 * @note   UI 侧建议 > DHT11_STALE_MS（10s）就显示 "--" 并灰显。
 */
uint32_t dht11_age_ms(void);

#endif /* __DHT11_H */
