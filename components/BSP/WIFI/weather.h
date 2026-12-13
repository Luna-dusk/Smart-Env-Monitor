#ifndef __WEATHER_H
#define __WEATHER_H

/**
 * @file  weather.h
 * @brief 天气预报客户端（和风天气 QWeather · 新版 API）
 *
 * 两个请求拼出一张天气卡：
 *   GET /weather/v1/current/{lat}/{lon}          → 实况：天气现象 + 当前温度
 *   GET /weather/v1/daily/{lat}/{lon}?days=1     → 今日：最高温 / 最低温
 */

#include <stdint.h>
#include <stdbool.h>

/* ══════════════════════════════════════════════════════════════════
 * 凭据与地点
 *
 * 真实值放在同目录的 **privacy.h**，那个文件不进版本库（.gitignore 已排除），
 * 模板是 privacy.h.example。换 Key / 换城市只改 privacy.h，不要改本文件。
 *
 * 没有 privacy.h 也能编译：下面的 #ifndef 默认值是占位符，
 * weather_init() 会据此判断"还没配置"并直接不启动任务，
 * 界面天气卡保持 "--"，不会每 30 分钟发一次注定 401 的请求。
 * ══════════════════════════════════════════════════════════════════ */
#if __has_include("privacy.h")
#include "privacy.h"
#endif

#ifndef WEATHER_API_HOST
#define WEATHER_API_HOST    "xxxxxxxxxx.re.qweatherapi.com"
#endif
#ifndef WEATHER_API_KEY
#define WEATHER_API_KEY     "your-api-key"
#endif

/* 观测点经纬度（新版 API 只认经纬度，最多两位小数，不返回城市名）
 * 没填时是 0.00（几内亚湾）—— 配了 Key 却忘了配坐标的话，API 会返回空数据，
 * 日志里看得到，不会静默显示别人家的天气。 */
#ifndef WEATHER_LAT
#define WEATHER_LAT         "0.00"
#endif
#ifndef WEATHER_LON
#define WEATHER_LON         "0.00"
#endif

/* 轮询节奏：成功 30min 一次；失败按 1min → 5min → 15min 退避 */
#define WEATHER_PERIOD_MS   (30 * 60 * 1000)

/** 天气快照：全部字段都是"最后一次成功获取"的值，失败不会清空 */
typedef struct {
    char     cond_text[16];   /* "多云"，已按字库和卡宽规范化到 ≤2 个汉字 */
    int      temp_now;
    int      temp_min;
    int      temp_max;
    bool     valid;
} weather_data_t;

/**
 * @brief  启动天气任务（只调用一次，位置在 WiFi 初始化之后即可）
 * @note   任务自己等 WiFi 连上，不需要外部触发；未填凭据时直接返回。
 */
void weather_init(void);

/**
 * @brief  取一份快照（任意任务可调，非阻塞）
 * @param  out 输出结构体，内部整体拷贝
 * @return true = 有可用数据（至少成功拉取过一次）
 * @note   结构体拷贝不是原子操作，可能读到半新半旧的一帧；
 *         UI 500ms 刷一次，下一帧就自愈，仪表盘场景可以接受。
 */
bool weather_get(weather_data_t *out);

#endif /* __WEATHER_H */
