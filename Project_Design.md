# EnvDesk — 多功能桌面环境监测仪 · 项目设计文档

> **文档版本**：v2.0（2026-12-13，按实际代码对齐）
> **硬件平台**：ESP32-S3-WROOM-1 **N16R8**（16MB Flash / 8MB 八线 PSRAM）
> **软件平台**：ESP-IDF v5.4 · LVGL 8.3 · FreeRTOS
>
> 本文档描述**已经实现**的系统：架构、引脚、任务与 IPC、UI 布局、关键模块。
> 踩坑记录与实测数据在 `HANDOFF.md`，视觉规格在 `ui/ui.md`。
> 与代码冲突时以代码为准，并请顺手改这一份。

---

## 目录

1. [项目概述](#1-项目概述)
2. [系统架构](#2-系统架构)
3. [硬件设计](#3-硬件设计)
4. [FreeRTOS 任务划分与通信机制](#4-freertos-任务划分与通信机制)
5. [UI 布局（240×320 竖屏）](#5-ui-布局240320-竖屏)
6. [关键模块设计](#6-关键模块设计)
7. [可靠性与降级策略](#7-可靠性与降级策略)
8. [开发路线图](#8-开发路线图)
9. [附录：参考资料](#9-附录参考资料)

---

## 1. 项目概述

### 1.1 项目目标

EnvDesk 是一台桌面级 **多功能环境监测仪小摆件**：集时钟、温湿度、空气质量（TVOC / 甲醛 / eCO2）、天气预报与闹钟于一体，放在书桌或床头。

### 1.2 核心能力

| 能力 | 实现方式 | 代码位置 |
|---|---|---|
| 时间/日期显示 | SNTP 对时（CST-8），`ntp.aliyun.com` + `pool.ntp.org` | `BSP/WIFI/sntp_time.c` |
| 温湿度监测 | DHT11 单总线，2s 采集一次，10s 无有效值则显示 `--` | `BSP/DHT11/` |
| 空气质量监测 | TVOC-301 UART2 主动上报，逐字节状态机 + 校验和 | `BSP/App_sensors/` |
| 天气预报 | 和风天气新版 API（`/weather/v1`），gzip 响应，30min 轮询 | `BSP/WIFI/weather.c` |
| 闹钟 | **单组**闹钟，4 个按键设置，NVS 掉电保存，无源蜂鸣器渐强响铃 | `BSP/ALARM/` + `BSP/KEY/` |
| 联网 | STA 直连 + 指数退避无限重连；无凭证/长按 BOOT 3s 进网页配网 | `BSP/WIFI/` |
| 人机交互 | 4 个专用按键（时/分/开关/设置）+ 板载 BOOT（配网/停铃） | `main/main.c` |

> 与 v1.0 设计稿的差异：**3 组闹钟 → 1 组**；**LVGL 9 → 8.3**；
> **心知天气 → 和风天气**；**`env_data_queue` → 影子变量快照**；
> **DHT11 RMT → esp-idf-lib 位操作驱动**。原因都写在各模块小节里。

### 1.3 系统总览

```mermaid
flowchart LR
    subgraph Sensors [感知层]
        DHT["DHT11<br/>GPIO4 单总线"]
        TVOC["TVOC-301<br/>UART2 9600 · GPIO16/17"]
    end

    subgraph MCU [ESP32-S3 N16R8 · ESP-IDF 5.4 + FreeRTOS]
        DRV["驱动层<br/>SPI+DMA / UART / LEDC / GPIO / NVS"]
        SVC["服务层<br/>传感器快照 · SNTP · 天气客户端 · 闹钟 · 配网"]
        UI["UI 层<br/>LVGL 8.3 + 16px 中文字库"]
    end

    subgraph IO [呈现层]
        LCD["240×320 SPI LCD<br/>ST7789"]
        KEY["按键 ×5<br/>4 专用 + BOOT"]
        BUZZ["无源蜂鸣器<br/>GPIO18 LEDC"]
        LED["状态 LED<br/>GPIO1"]
    end

    NET[("WiFi / 互联网<br/>NTP · 和风天气")]

    DHT --> DRV
    TVOC --> DRV
    KEY --> DRV
    DRV --> SVC --> UI
    UI --> LCD
    SVC --> BUZZ
    SVC --> LED
    NET <--> SVC
```

---

## 2. 系统架构

### 2.1 代码组织

工程只有一个自定义组件 `components/BSP`，按外设分子目录。**新增子目录必须同时加进
`components/BSP/CMakeLists.txt` 的 `src_dirs` 和 `include_dirs`**，否则源文件不参与编译。

```
components/BSP/
├── LCD/                 显示 + LVGL 移植层 + 仪表盘
│   ├── lcd_ui.c/.h      SPI/ST7789/LVGL 移植层 + 渲染任务（别轻易动）
│   ├── ui_theme.c/.h    主题：背景渐变/柔光、glass_card()、自绘图标
│   ├── screen_home.c/.h 主屏布局 + ui_dashboard_data_t
│   ├── ui_font_cn_common_16.c  完整中文字库（ASCII + Latin-1 + 3161 汉字）
│   ├── ui_font_cn_12.c  旧子集，只有 83 字，**只用于 ASCII 小字**
│   └── lv_mem_psram.h   LVGL 内存池走 PSRAM（CONFIG_LV_MEM_CUSTOM_INCLUDE）
├── ALARM/
│   ├── alarm.c/.h       闹钟调度：1s 比对、到点起铃、60s 自动静音、NVS 保存
│   └── buzzer.c/.h      无源蜂鸣器 LEDC PWM + 渐强任务
├── KEY/
│   └── key.c/.h         通用按键扫描：短按 / 长按 / 长按连发
├── App_sensors/
│   └── tvoc301.c/.h     TVOC-301 UART2 帧解析 + mailbox
├── DHT11/
│   └── DHT11.c/.h       温湿度采样任务 + mailbox
├── WIFI/
│   ├── wifi.c/.h        STA 连接 + 指数退避无限重连
│   ├── wifi_provision.c/.h  SoftAP + DNS 劫持 + 网页配网
│   ├── portal.html      配网页（CMake EMBED_TXTFILES 内嵌）
│   ├── weather.c/.h     和风天气客户端（含 gzip 解压）
│   └── sntp_time.c/.h   SNTP 对时
└── LED_Driver/
    └── LED.c/.h         GPIO1 状态灯

main/main.c              app_main：外设初始化 + 任务创建 + 按键业务语义
ui/                      视觉规格（ui.md）、预览图、layout_check.py 几何校验器
```

分层约定：

- **业务语义在 `main.c`**：`BSP` 里的模块只暴露"数据 + 动作"，不判断"按这个键该干什么"。
  例如 `KEY/key.c` 只报"key[0] 短按了"，把它解释成"小时 +1"是 `main.c` 的事。
- **跨任务数据一律走"快照 + 影子变量"**：没有共享队列传结构体，也没有 LVGL 互斥锁。
  写方拷一份数据、置脏标志；读方（`lcd_ui` 任务）在自己的 `lv_timer` 里取用。
  LVGL 的非线程安全问题由此绕开，代价是界面最多滞后 500ms。
- **每个外设只有一个任务碰它**：UART2 只有 `tvoc_uart`，LEDC 只有 `buzzer` 相关调用，
  LVGL 只有 `lcd_ui`（唯一例外是 `screen_home_set_clock()`，只被 `clock_tick()` 调）。

### 2.2 数据流总览

```mermaid
flowchart LR
    T301["TVOC-301"] -- "UART2 9600-8N1<br/>9 字节帧 / 1s" --> UEVT["tvoc_uart<br/>逐字节状态机"]
    UEVT -- "s_frame_q<br/>深度1 mailbox" --> FEED["ui_feed<br/>1s 汇总"]
    DHT["DHT11 GPIO4"] --> DT["dht11<br/>2s 采样"]
    DT -- "s_data_q<br/>深度1 mailbox" --> FEED
    WX["weather<br/>30min"] -- "s_data 快照" --> FEED
    WIFI["wifi_init_sta"] -- "WIFI_CONNECTED_BIT" --> FEED
    ALM["alarm<br/>1s"] -- "alarm_get()" --> FEED
    KEY["key<br/>20ms"] -- "回调" --> MAIN["main.c<br/>业务语义"]
    MAIN --> ALM
    FEED -- "screen_home_update()<br/>memcpy + 置脏" --> SH["screen_home<br/>影子数据"]
    SH -- "lv_timer 500ms" --> LV["lcd_ui<br/>lv_timer_handler"]
```

---

## 3. 硬件设计

### 3.1 硬件清单

| 子系统 | 器件 | 接口 |
|---|---|---|
| 主控 | **ESP32-S3-WROOM-1-N16R8**（16MB Flash / 8MB 八线 PSRAM） | — |
| 显示 | 240×320 SPI TFT（ST7789） | SPI2 @40MHz + 5 根控制线 |
| 温湿度 | DHT11（模块版，自带 4.7k~10kΩ 上拉） | 单总线 GPIO4 |
| 空气质量 | TVOC-301（广州传苣，UART 输出） | UART2 9600-8-N-1 |
| 交互 | 轻触按键 ×4 + 板载 BOOT 键 | GPIO 轮询（无中断） |
| 提示 | 无源蜂鸣器 + 8050/S8050 三极管驱动 | LEDC PWM |
| 状态灯 | 板载/外接 LED | GPIO1 |

### 3.2 引脚分配表

> 本表以 **ESP32-S3-WROOM-1-N16R8** 为准。
> **GPIO26~37 绝对禁用**：26~32 接 Flash、33~37 接八线 PSRAM，切成普通 GPIO 后
> 代码取指立刻失败 → TG1WDT 无限复位（见 `HANDOFF.md` D8）。

| 模块 | 信号方向 | GPIO | 外设/说明 |
|---|:---:|:---:|---|
| **LCD（SPI2）** | OUT | 9 | SCLK |
| | OUT | 10 | MOSI/SDA |
| | OUT | 11 | RST 复位 |
| | OUT | 12 | DC 数据/命令 |
| | OUT | 13 | CS 片选 |
| | OUT | 14 | BLK 背光（普通 GPIO 拉高，未做 PWM 调光） |
| **TVOC-301** | IN | 16 | UART2_RX ← 模组 TXD（B 脚），5V 电平需分压 |
| | OUT | 17 | UART2_TX → 模组 RXD（A 脚，模组主动上报，实际用不到） |
| **DHT11** | IN/OUT | 4 | DATA，单总线 |
| **蜂鸣器** | OUT | 18 | LEDC 低俗模式 / TIMER0 / CHANNEL0，10bit，2.7kHz |
| **状态 LED** | OUT | 1 | 配网时由 `wifi_provision` 快闪 |
| **BOOT 键** | IN | 0 | 长按 3s 进配网；短按 <800ms 停铃/开关闹钟 |
| **按键 · 时** | IN | 5 | KEY_HOUR，按下拉低 |
| **按键 · 分** | IN | 6 | KEY_MIN，按下拉低 |
| **按键 · 开关** | IN | 7 | KEY_TOGGLE，按下拉低 |
| **按键 · 设置** | IN | 8 | KEY_SET，按下拉低 |
| **空闲可用** | — | 3 · 15 · 21 · 22 · 38~40 · 47 · 48 | 加外设从这里挑 |
| **绝对禁用** | — | **26~37** | Flash / 八线 PSRAM 总线 |
| **另需避开** | — | 19/20（USB）· 43/44（UART0 控制台）· 45/46（strapping） | |

按键接法：一端接 GPIO、一端接 GND，用**内部上拉**，按下为低。
`KEY/key.c` 的 `active_low` 字段就是给这种接法用的（改成按下拉高也支持）。

### 3.3 供电与电平注意事项（重要）

1. **TVOC-301 必须供 5.0V**（手册要求 VCC 5V、纹波 <50mV），**不得接 3.3V**；
2. **UART 电平务必实测**：手册未标注模组 IO 电平。上电后用万用表测模组 TXD 空闲电平：
   - 若为 **3.3V** → 可直连 GPIO16；
   - 若为 **5V** → 必须串联分压（如 `TXD → 10kΩ → GPIO16 → 15kΩ → GND`）再接入；
3. 模组与主板**必须共地**；
4. DHT11 若为裸传感器（非模块板），务必外加 4.7k~10kΩ 上拉电阻。

### 3.4 TVOC-301 端口定义（对照手册）

模组 4P 插座（左侧插座、从下往上）：

| 引脚 | 丝印 | 功能 | 接 ESP32 |
|:---:|:---:|---|---|
| 1 | B | UART-TXD（模组发送端） | → GPIO16（RX2，注意分压） |
| 2 | A | UART-RXD（模组接收端） | ← GPIO17（TX2，预留） |
| 3 | — | VCC 5.0V | → 5V 排针 |
| 4 | — | GND | → GND |

---

## 4. FreeRTOS 任务划分与通信机制

### 4.1 任务清单

| 任务名 | 优先级 | 栈 | 运行方式 | 职责 |
|---|:---:|:---:|---|---|
| `lcd_ui` | 8 | 8 KB | `lv_timer_handler` 后睡 5~30ms | 泵 LVGL：渲染、flush、影子变量上屏、状态栏时钟 |
| `tvoc_uart` | 6 | 3 KB | 阻塞在 UART 事件队列 | 读字节 → 帧状态机 → 校验通过则覆盖 mailbox |
| `dht11` | 5 | 3 KB | 周期 2s | 读一次 DHT11，成功则覆盖 mailbox；失败保留旧值 |
| `wifi_init_sta` | 5 | 6 KB | 事件 + 1s 轮询 | NVS/netif/WiFi 初始化；配网 / 直连 / 保活三态循环 |
| `prov_dns` | 5 | 4 KB | 阻塞在 `recvfrom` | 配网期间劫持 UDP:53，把所有域名解析到本机 |
| `alarm` | 4 | 4 KB | 周期 1s | 比对时分、起铃/自动静音、延迟落盘 NVS |
| `key` | 4 | 3 KB | 周期 20ms | 4 个闹钟按键的去抖与短按/长按/连发判定 |
| `boot_key` | 4 | 3 KB | 周期 20ms | BOOT 键：长按 3s 配网、短按停铃/开关 |
| `ui_feed` | 4 | 3 KB | 周期 1s | 汇总各模块快照 → `screen_home_update()` |
| `wifi_status` | 4 | 3 KB | 500ms × 最多 120 次 | 等首个 IP，切屏幕状态并启动 SNTP，然后自删 |
| `weather` | 3 | 12 KB | 30min / 退避 | 两个 HTTPS 请求 + gzip 解压 + cJSON 解析 |
| `httpd` | 5 | 8 KB | 事件驱动 | 配网页 `/` `/scan` `/save` `/status`（IDF 内部创建） |
| `lv_tick` | — | — | `esp_timer` 周期 1ms | `lv_tick_inc(1)` |

栈大小的依据：`weather` 12KB 是因为 TLS 握手（含 crt bundle 解析）+ 解压；
`lcd_ui` 8KB 是因为 LVGL 渲染与字体；`httpd` 8KB 是因为 `/scan` 走阻塞扫描 + JSON 组包。
其它任务都在 3~6KB。**改栈之后看日志里的 `uxTaskGetStackHighWaterMark`**。

### 4.2 IPC 对象一览

| 对象 | 类型 | 容量 | 生产者 → 消费者 | 用途 |
|---|---|:---:|---|---|
| `s_uart_evt_q` | Queue（`uart_event_t`） | 20 | UART ISR → `tvoc_uart` | 驱动事件队列 |
| `s_frame_q` | Queue（`tvoc301_data_t`） | **1** | `tvoc_uart` → `ui_feed` | mailbox：`xQueueOverwrite` 只留最新帧，`xQueuePeek` 读不消费 |
| `s_data_q` | Queue（`dht11_data_t`） | **1** | `dht11` → `ui_feed` | 同上 |
| `wifi_event_group` | EventGroup | — | `wifi_init_sta` ↔ 全体 | 只有 `WIFI_CONNECTED_BIT` 一位 |
| `s_done_sem` | 二值信号量 | — | `portal_stop` → `wifi_provision_run` | 配网门户收尾 |
| `s_data` + `s_dirty` | 静态结构体 + 脏标志 | — | `ui_feed` → `screen_home` 的 `lv_timer` | UI 快照（见 4.4） |
| `s_status_req` + `s_dirty` | 静态枚举 + 脏标志 | — | 任意任务 → `lcd_ui` 任务 | 链路状态影子变量 |
| `s_retry_timer` | `esp_timer` 一次性 | — | WiFi 事件回调 | 指数退避重连 |
| `s_close_timer` / `s_led_timer` | `esp_timer` 一次性 / 周期 | — | 配网流程 | 联网后延时关门户；配网中 LED 快闪 |
| `lv_tick` | `esp_timer` 周期 1ms | — | → LVGL | LVGL 时基 |

> **为什么不用 `env_data_queue`**：UI 只关心"最新一屏"，中间帧全部可丢。
> 深度 1 的 mailbox 天然做到了"永远拿到最新值 + 不产生背压"，
> 而队列深度 4 只会在 UI 卡顿时攒下三帧过期数据，还要消费者自己丢。

### 4.3 任务与通信总图

```mermaid
flowchart TB
    subgraph Producers [生产者]
        UEVT["tvoc_uart<br/>P6"]
        DT["dht11<br/>P5 · 2s"]
        WX["weather<br/>P3 · 30min"]
        WIFI["wifi_init_sta<br/>P5"]
        ALM["alarm<br/>P4 · 1s"]
        KEY["key<br/>P4 · 20ms"]
    end

    subgraph IPC [IPC]
        TQ[/"s_frame_q (1)"/]
        DQ[/"s_data_q (1)"/]
        EG{{"wifi_event_group<br/>WIFI_CONNECTED_BIT"}}
        SM(["s_done_sem"])
    end

    FEED["ui_feed P4 · 1s"]
    SH["screen_home<br/>s_data + s_dirty"]
    UI["lcd_ui P8<br/>lv_timer_handler"]

    UEVT --> TQ --> FEED
    DT --> DQ --> FEED
    WX --> FEED
    ALM --> FEED
    WIFI --> EG --> FEED
    KEY -->|"回调"| MAIN["main.c 业务语义"]
    MAIN --> ALM
    MAIN -->|"wifi_provision_request()"| WIFI
    FEED --> SH --> UI
```

### 4.4 核心数据结构

真实定义分散在各模块头文件里，**没有一个统一的 `env_data.h`**：

```c
/* BSP/App_sensors/tvoc301.h —— 一帧有效数据 */
typedef struct {
    uint16_t tvoc_ugm3;   /* 0~5000 ug/m3 */
    uint16_t hcho_ugm3;   /* 0~2000 ug/m3 */
    uint16_t eco2_ppm;    /* 0~5000 ppm   */
} tvoc301_data_t;

/* BSP/DHT11/DHT11.h —— 一次成功读数（DHT11 分辨率 1℃ / 1%RH） */
typedef struct {
    float temp_c;
    float humi_rh;
} dht11_data_t;

/* BSP/WIFI/weather.h —— 最后一次成功获取的天气，失败不清空 */
typedef struct {
    char cond_text[16];   /* "多云"，已规范化到 ≤2 个汉字 */
    int  temp_now;
    int  temp_min;
    int  temp_max;
    bool valid;
} weather_data_t;

/* BSP/LCD/screen_home.h —— 推给 UI 的一屏快照 */
typedef struct {
    int8_t   temp_c;      uint8_t humi_rh;   bool dht_valid;
    uint16_t tvoc_ugm3;   uint16_t hcho_ugm3; uint16_t eco2_ppm;
    bool     air_valid;
    char     cond_text[16];
    int      temp_now, temp_min, temp_max;
    bool     weather_valid;
    uint8_t  alarm_hour, alarm_min;
    bool     alarm_on;
    bool     alarm_setting;   /* 设置模式：底栏时间闪烁 */
    bool     wifi_ok;
    bool     sntp_ok;
} ui_dashboard_data_t;

/* BSP/LCD/screen_home.h —— 空气质量等级 */
typedef enum {
    UI_AIR_EXCELLENT = 0,   /* TVOC < 200   优 */
    UI_AIR_GOOD,            /* 200 ~ 500    良 */
    UI_AIR_LIGHT,           /* 500 ~ 1000   轻度污染 */
    UI_AIR_HEAVY,           /* >= 1000      重度污染 */
} ui_air_level_t;
```

**快照的线程模型**（`screen_home.c`）：

```c
static ui_dashboard_data_t s_data;      /* 影子数据：业务任务写，lv_timer 读 */
static volatile bool       s_dirty;

void screen_home_update(const ui_dashboard_data_t *d)   /* 任意任务可调，不阻塞 */
{
    if (d == NULL) return;
    memcpy(&s_data, d, sizeof(s_data));   /* 先拷数据 */
    s_dirty = true;                       /* 再置脏，顺序反了会丢这一帧 */
}
```

结构体拷贝不是原子操作，理论上可能读到"半新半旧"的一帧 ——
下一帧（≤500ms）就自愈，仪表盘场景可以接受。这个取舍换来了
**任何任务都能安全更新界面、且完全不需要 LVGL 互斥锁**。

---

## 5. UI 布局（240×320 竖屏）

### 5.1 主屏（单页，不滚动不翻页）

深色海雾渐变背景 + 假玻璃卡片（半透明白底 + 1px 亮边 + 浅阴影），
卡片统一 `x=12 / 宽 216 / 圆角 14`。坐标真值以 `screen_home.c` 为准，
`ui/layout_check.py` 负责几何校验（改坐标必跑）。

```
┌──────────── 240px ─────────────┐
│ y0~20    状态栏：WiFi · 铃铛(橙点=闹钟开) · 电池 │
├───────────────────────────────┤
│ y16~68   时钟  Montserrat48 "12:34"            │
│ y68~99   日期  16px "2026-12-13 星期六"         │
├───────────────────────────────┤
│ y103~145 温湿度卡（单行）                       │
│   🌡 25 °C 温度 │ 💧 45% 湿度                  │
├───────────────────────────────┤
│ y149~235 空气卡                                 │
│  TVOC     HCHO     eCO2                        │
│  ug/m3    ug/m3    ppm        ← 单位独占一行    │
│  533      83       933                         │
│  ▓▓▓▓▓▓▓░░░  轻度污染                          │
├───────────────────────────────┤
│ y239~282 天气卡（单行）                         │
│   ☁ 多云 25°C              18~27°C            │
├───────────────────────────────┤
│ y286~320 底栏：⏰ 07:00 ON │ ✓ SNTP 已同步     │
└───────────────────────────────┘
```

要点：

- **时钟区是视觉中心**，48px 等宽数字，避免每分钟跳字时左右抖；
- **空气卡的单位独占一行**：并排时「HCHO ug/m3」要 69px，三列加起来超过 216 的卡宽，
  最后一列的 ppm 会被挤出卡片（上板实测过）；
- 空气质量分档：`eCO2≥1500 或 TVOC≥1000 → 重度；≥500 轻度；≥200 良；否则优`，
  色条 10 格，按等级点亮 2 / 4 / 7 / 10 格；
- **天气卡没有城市**：240 宽单行里，右侧「18~27°C」和城市名放不下，会压到左侧温度上；
- 数据无效时对应区域显示 `--` 并灰显，**不挂旧值**（DHT11 超过 10s、TVOC 超过 5s 即判无效）。

### 5.2 交互模型

没有页面栈。所有操作都在这一屏上完成：

| 操作 | 效果 |
|---|---|
| SET 键短按 | 进入/退出闹钟设置模式，**底栏时间以 1Hz 闪烁** |
| 设置模式下 HOUR 键 | 小时 +1（23→0 回绕）；长按 800ms 后每 200ms 连发 |
| 设置模式下 MIN 键 | 分钟 +1（59→0 回绕）；同上 |
| ON/OFF 键短按 | 开关闹钟；**响铃中短按 = 停铃** |
| BOOT 键短按 | 同 ON/OFF（板载键更好按，留着应对"早上被吵醒"） |
| BOOT 键长按 3s | 重新进入网页配网 |
| 不按 SET 时碰 HOUR/MIN | 无反应（防误碰） |

闹钟响铃时没有弹窗，只有蜂鸣器渐强 + 状态栏橙点，60s 无人处理自动静音。

### 5.3 LVGL 集成要点

| 事项 | 实际做法 |
|---|---|
| 版本 | **LVGL 8.3**（`main/idf_component.yml` 依赖 `lvgl/lvgl ~8.3.0`） |
| 颜色深度 | 16bit RGB565 |
| 显示缓冲 | **单缓冲** 240×12×2B = 5.7KB，`MALLOC_CAP_DMA \| MALLOC_CAP_INTERNAL`；拿不到就减半重试到 3 行 |
| Tick 源 | `esp_timer` 1ms 周期回调 `lv_tick_inc(1)` |
| 刷新周期 | `LV_DISP_DEF_REFR_PERIOD = 30ms`；`lcd_ui_task` 把 `lv_timer_handler()` 的返回值夹在 5~30ms |
| 内存池 | `CONFIG_LV_MEM_CUSTOM=y` + `CONFIG_LV_MEM_CUSTOM_INCLUDE="lv_mem_psram.h"`，优先 PSRAM、失败退回内部 RAM |
| 中文字库 | `ui_font_cn_common_16`（ASCII + Latin-1 + 3161 汉字，**不加压缩**）；`ui_font_cn_12` 只有 83 字，仅用于纯 ASCII 小字 |
| 数字字体 | Montserrat 14 / 20 / 24 / 48（sdkconfig 里只开这四个） |
| 图标 | 全部自绘几何块 + `LV_SYMBOL`，没有位图；天气图标按文案关键字选型 |
| 线程安全 | 不做锁。所有 `lv_*` 调用都在 `lcd_ui` 任务的 `lv_timer_handler` 上下文里 |
| flush | `esp_lcd_panel_draw_bitmap` 异步下发后立刻返回，**不在 `flush_cb` 里等 DMA**；`wait_cb` 里让出 CPU 并带 200ms 看门狗 |

**字体是硬约束**：`ui_font_cn_12` 是"小阁"语音助手时期的子集，不含
「温」「湿」「度」「云」「污」「染」，拿它显示中文会变空白。
所以界面里所有中文统一走 16px，代价是 12px 小标签、20px 大字都做不出来。

---

## 6. 关键模块设计

### 6.1 TVOC-301 串口解析

#### 6.1.1 协议规格（摘自官方说明书 V00.001）

- **接口**：UART 9600-8-N-1，模组周期性主动上报（实测约 1s 一帧）；
- **帧长**：9 字节定长，MSB 在前（高字节在前）。

| 字节 | 含义 | 说明 |
|:---:|---|---|
| Byte0 | 帧头 | 固定 `0x2C` |
| Byte1 | 保留 | 固定 `0xE4` |
| Byte2 | TVOC 高 8 位 | `TVOC(ug/m³) = B2×256 + B3`，量程 0~5000 |
| Byte3 | TVOC 低 8 位 | |
| Byte4 | HCHO 高 8 位 | `甲醛(ug/m³) = B4×256 + B5`，量程 0~2000 |
| Byte5 | HCHO 低 8 位 | |
| Byte6 | eCO2 高 8 位 | `eCO2(ppm) = B6×256 + B7`，量程 0~5000 |
| Byte7 | eCO2 低 8 位 | |
| Byte8 | 校验和 | **Byte0~Byte7 累加和的低 8 位** |

**验证示例**（手册原例）：`2C E4 02 15 00 53 03 A5 22`
- 校验：`0x2C+0xE4+0x02+0x15+0x00+0x53+0x03+0xA5 = 0x222`，低 8 位 `0x22` ✔
- TVOC = `2×256+0x15` = **533 ug/m³**；HCHO = **83 ug/m³**；eCO2 = `3×256+0xA5` = **933 ppm**

#### 6.1.2 解析状态机（抗粘包 / 抗断帧 / 伪帧头重对齐）

UART 是**字节流**，一个事件里可能是 1.5 帧、也可能只有半帧。因此逐字节喂入有限状态机，
处理两个经典边界：

- **数据里出现 `0x2C`**：在 `P_WAIT_E4` 阶段收到 `0x2C`，视为新帧头起点
  （帧错位后快速重新对齐，避免白等一整个上报周期）；
- **校验失败**：丢弃当前帧回到找头状态，不回溯重放（1s 一帧，丢一帧无感知）。

```mermaid
stateDiagram-v2
    [*] --> P_WAIT_HEAD
    P_WAIT_HEAD --> P_WAIT_E4 : 收到 0x2C（sum = b）
    P_WAIT_HEAD --> P_WAIT_HEAD : 其他字节丢弃
    P_WAIT_E4 --> P_WAIT_PAYLOAD : 收到 0xE4（sum += b, idx = 0）
    P_WAIT_E4 --> P_WAIT_E4 : 收到 0x2C → 视为新帧头，sum 重置
    P_WAIT_E4 --> P_WAIT_HEAD : 其他 → 失步丢弃
    P_WAIT_PAYLOAD --> P_WAIT_SUM : 收满 6 字节
    P_WAIT_SUM --> P_WAIT_HEAD : 校验通过 → 输出三通道
    P_WAIT_SUM --> P_WAIT_HEAD : 校验失败 → 丢帧
```

#### 6.1.3 实现（`BSP/App_sensors/tvoc301.c`）

```c
#define TVOC301_HEAD1        0x2C
#define TVOC301_HEAD2        0xE4
#define TVOC301_PAYLOAD_LEN  6          /* B2~B7 */

typedef enum { P_WAIT_HEAD = 0, P_WAIT_E4, P_WAIT_PAYLOAD, P_WAIT_SUM } tvoc_parse_state_t;

typedef struct {
    tvoc_parse_state_t state;
    uint8_t payload[TVOC301_PAYLOAD_LEN];
    uint8_t idx;
    uint8_t sum;                        /* uint8_t 自然回绕 = 取低 8 位 */
} tvoc_parser_t;

static bool tvoc301_feed(tvoc_parser_t *p, uint8_t b, tvoc301_data_t *out)
{
    switch (p->state) {
    case P_WAIT_HEAD:
        if (b == TVOC301_HEAD1) { p->sum = b; p->state = P_WAIT_E4; }
        break;
    case P_WAIT_E4:
        if (b == TVOC301_HEAD2) {
            p->sum += b; p->idx = 0; p->state = P_WAIT_PAYLOAD;
        } else if (b == TVOC301_HEAD1) {
            p->sum = b;                 /* 伪帧头：当前字节即新帧起点 */
        } else {
            p->state = P_WAIT_HEAD;
        }
        break;
    case P_WAIT_PAYLOAD:
        p->payload[p->idx++] = b;
        p->sum += b;
        if (p->idx >= TVOC301_PAYLOAD_LEN) p->state = P_WAIT_SUM;
        break;
    case P_WAIT_SUM:
        p->state = P_WAIT_HEAD;
        if (p->sum == b) {
            out->tvoc_ugm3 = (uint16_t)((p->payload[0] << 8) | p->payload[1]);
            out->hcho_ugm3 = (uint16_t)((p->payload[2] << 8) | p->payload[3]);
            out->eco2_ppm  = (uint16_t)((p->payload[4] << 8) | p->payload[5]);
            return true;
        }
        break;
    }
    return false;
}
```

#### 6.1.4 UART 事件任务与 mailbox

```c
#define TVOC301_RX_BUF       256        /* 必须大于硬件 FIFO(128B) */
#define TVOC301_EVT_QUEUE    20

uart_driver_install(TVOC301_UART_NUM, TVOC301_RX_BUF, 0, TVOC301_EVT_QUEUE, &s_uart_evt_q, 0);
s_frame_q = xQueueCreate(1, sizeof(tvoc301_data_t));   /* 深度 1：mailbox */

static void tvoc301_event_task(void *arg)
{
    uart_event_t evt;
    uint8_t buf[TVOC301_RX_BUF];        /* 必须和驱动 RX 环形缓冲一样大：
                                         * evt.size 上限是 256，不是硬件 FIFO 的 128，
                                         * 写 128 会栈越界 */
    tvoc301_data_t frame;

    for (;;) {
        if (xQueueReceive(s_uart_evt_q, &evt, portMAX_DELAY) != pdTRUE) continue;

        switch (evt.type) {
        case UART_DATA: {
            int n = uart_read_bytes(TVOC301_UART_NUM, buf, evt.size, 0);
            for (int i = 0; i < n; i++) {
                if (tvoc301_feed(&s_parser, buf[i], &frame)) {
                    xQueueOverwrite(s_frame_q, &frame);       /* 只留最新帧 */
                    s_last_frame_ms = (uint32_t)(esp_timer_get_time() / 1000);
                }
            }
            break;
        }
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            uart_flush_input(TVOC301_UART_NUM);
            xQueueReset(s_uart_evt_q);
            s_parser.state = P_WAIT_HEAD;                     /* 必须复位，否则残帧卡死 */
            break;
        default:
            break;
        }
    }
}
```

> **为什么用 mailbox（深度 1 + Overwrite + Peek）**：传感器 1s 一帧、UI 1s 才消费一次，
> 中间值无意义；mailbox 保证任意时刻 `xQueuePeek` 都能拿到最新快照，
> 且天然丢弃过期数据，不需要消费者清队。
> **注意溢出分支必须复位解析器**，否则残帧会永远卡在 `P_WAIT_PAYLOAD`。

### 6.2 DHT11 驱动

**实际用的是 `esp-idf-lib/dht`（位操作 + 关中断计时），不是 RMT。**
理由：DHT11 一次读取约 25ms（18ms 起始低脉冲 + 40bit 时序），
位操作方案已经在 managed component 里验证过，没必要自己写 RMT 通道；
任务优先级压到 5（低于 `lcd_ui` 的 8），保证读取期间不抢渲染。

```c
#define DHT11_TASK_STACK    3072
#define DHT11_TASK_PRIO     5       /* 低于 lcd_ui(8)，读取要忙等 ~25ms */
#define DHT11_PERIOD_MS     2000    /* 手册要求 ≥1s，取 2s 留余量 */

for (;;) {
    esp_err_t ret = dht_read_float_data(DHT_TYPE_DHT11, DHT11_DATA_GPIO,
                                        &d.humi_rh, &d.temp_c);
    if (ret == ESP_OK) {
        xQueueOverwrite(s_data_q, &d);          /* mailbox：只留最近一次成功读数 */
        s_last_ok_ms = now_ms();
        fail = 0;
    } else if (++fail == 3) {
        ESP_LOGW(TAG, "连续 3 次读取失败(%s)，沿用上次有效值", esp_err_to_name(ret));
    }
    vTaskDelay(pdMS_TO_TICKS(DHT11_PERIOD_MS));
}
```

上层用 `dht11_age_ms()` 判断新鲜度，**超过 `DHT11_STALE_MS`(10s) 就按无数据处理**，
界面显示 `--` 并灰显，而不是把旧值一直挂着当当前值。

### 6.3 WiFi + 网页配网 + SNTP

#### 6.3.1 WiFi 状态循环

`wifi_init_sta` 是一个三态循环（不是一次性连接）：

```
① 无凭证 / 长按 BOOT 请求配网 → wifi_provision_run() 阻塞跑门户，联网成功后返回
② 有凭证且未连接            → wifi_sta_apply_credentials() 发起连接
③ 等待联网 / 配网请求        → 1s 轮询（重连由事件回调的退避定时器驱动）
④ 已连接                    → 1s 保活轮询，长按 BOOT 随时打断回到 ①
```

关键顺序：**事件回调必须在 `esp_wifi_start()` 之前注册**（否则漏掉 `STA_START`）；
**必须显式 `esp_wifi_set_mode(WIFI_MODE_STA)`**（默认 NULL 模式下 `esp_wifi_start`
不拉起接口，`esp_wifi_connect` 会静默失败）。

重连策略：`WIFI_EVENT_STA_DISCONNECTED` → 清 CONNECTED 位 → `esp_timer` 一次性定时器
按 `1s → 2s → 4s → 8s → 16s → 30s` 封顶、**无限重试**（旧版"重试 100 次后永久放弃"
在离线设备上不可接受）。拿到 IP 后退避计数清零。

#### 6.3.2 网页配网（Captive Portal）

```
1. 切 APSTA，开热点 "ESP配网服务"（开放无密码，channel 1，最多 4 个客户端）
2. 起 UDP:53 DNS 劫持（任何 A 查询都答本机 IP）+ httpd
3. 手机连热点 → 系统探测 captive.apple.com 等被引到配网页（404 统一 302 回首页）
4. GET /scan 返回周边 AP 列表；POST /save 写 NVS 并触发 STA 试连
5. GET /status 返回 connecting/ok/err，页面 1s 轮询一次
6. 拿到 IP 后延时 3s 关门户/热点，LED 转常亮
```

NVS 命名空间 `wifi_prov`，键 `ssid` / `pass`（UTF-8 按字节，上限 32 / 64）。

#### 6.3.3 SNTP

```c
setenv("TZ", "CST-8", 1);   /* 必须设：localtime() 靠 TZ，不设显示的是 UTC */
tzset();
esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
esp_sntp_setservername(0, "ntp.aliyun.com");
esp_sntp_setservername(1, "pool.ntp.org");
esp_sntp_set_time_sync_notification_cb(on_time_synced);   /* 只置标志 */
esp_sntp_init();
```

**校时判据统一为 `time(NULL) > 1704067200`（2024-01-01 UTC）**，
`alarm.c` / `lcd_ui.c` / `sntp_time.c` 三处一致。未校时的时候：
屏幕时钟显示 `--:--`，**闹钟不参与比对**（否则 1970 年会乱响）。

### 6.4 天气 API 客户端（和风天气 · 新版 v1）

```
GET https://{host}/weather/v1/current/{lat}/{lon}?lang=zh
GET https://{host}/weather/v1/daily/{lat}/{lon}?days=1&lang=zh
Header: X-QW-Api-Key: {key}
```

两个请求都成功才整体提交，避免"有当前温度、没有最高最低"的半截数据：

```c
weather_data_t tmp = s_data;
bool ok = fetch_current(&tmp) && fetch_daily(&tmp);
if (ok) { tmp.valid = true; s_data = tmp; fail = 0; }
```

#### 6.4.1 必须自己解 gzip

和风**无视** `Accept-Encoding: identity`，一律返回 gzip（实测请求头写了 identity，
响应仍是 `1F 8B` 开头），而 `esp_http_client` 只在"下载到文件"时才处理 Content-Encoding。

手上的工具是 ROM 里的 miniz，但 `tinfl` 只认 raw deflate / zlib，不认 gzip 的
10 字节头和 8 字节尾，所以 `gunzip()` 先手工跳过头（含 FEXTRA/FNAME/FCOMMENT/FHCRC
变长字段）和尾部 CRC32+ISIZE，再把中间纯 deflate 交给 `tinfl_decompress()`。

> **绝对不要用 `tinfl_decompress_mem_to_mem()`**：它把 `tinfl_decompressor decomp;`
> 放在**调用者栈上**，而这个结构体 sizeof ≈ **11,000 字节**（3 张 1024 项哈夫曼表）。
> 任务栈只有 8KB 时一次解压就踩穿 3KB 堆块，相邻的 `esp_tls_t` 当场损坏，
> 几秒后才在别处炸开。正确做法是用底层 coroutine `tinfl_decompress()`，
> 把 11KB 放 PSRAM。

#### 6.4.2 天气文案的两道约束

`normalize_cond()` 用一张 14 项的映射表把长词换成两字同义词：

| 原因 | 例子 |
|---|---|
| **卡宽**：cond 从 x=42 起、温度从 x=76 起，中间只有 32px = 正好两个 16px 汉字 | `晴间多云 → 多云`、`雷阵雨 → 雷雨`、`大暴雨 → 暴雨` |
| **字库**：`ui_font_cn_common_16` 里没有「霾」「飓」 | `霾 → 雾`、`飓风 → 大风` |

表里没有的词兜底截前两个字，截断时不会停在 UTF-8 字符中间。

#### 6.4.3 轮询与容错

| 场景 | 行为 |
|---|---|
| 未联网 | 5s 看一次事件组，不发请求（白烧流量） |
| 成功 | 30min 后再来（`WEATHER_PERIOD_MS`） |
| 失败 | 1min → 5min → 15min 退避，三次之后一直 15min |
| 失败时数据 | **不清空**，保留上一次的值，比突然变回 `--` 好得多 |
| 响应超长 | `BODY_CAP = 4096`，填满即报"响应体超过上限，已截断"并放弃本次（不再伪装成 JSON 解析失败） |
| 未配 Key | `weather_init()` 检测到占位符就直接不起任务，界面保持 `--` |

凭据和观测点坐标是**编译期宏**，放在 `components/BSP/WIFI/privacy.h`（不进版本库，
模板 `privacy.h.example`）；`weather.h` 用 `__has_include` 包含它，没有该文件时
回落到占位符，`weather_init()` 识别到占位符就不启动天气任务。
和 v1.0 设计稿里"存 NVS、界面里配"不一样，目前没有这个页面。

### 6.5 闹钟与按键

#### 6.5.1 单组闹钟（不是 3 组）

只有一组时分，没有星期掩码。理由：这台设备是"起床闹钟"，不是日历应用；
多组闹钟需要的编辑界面（列表 + 选中 + 掩码）在一块 240×320 的单屏上放不下，
而 4 个按键做多组闹钟的编辑体验会很差。

```c
/* BSP/ALARM/alarm.c —— 影子状态，8 位/布尔量单次读写天然原子 */
static volatile uint8_t s_hour    = ALARM_DEFAULT_HOUR;   /* 首次上电默认 07:00 */
static volatile uint8_t s_min     = ALARM_DEFAULT_MIN;
static volatile bool    s_enabled = true;
static volatile bool    s_ringing = false;

for (;;) {                                  /* 1s 一轮 */
    time_t now = time(NULL);
    if (now > TIME_VALID_BASELINE) {         /* 没校时就不参与比对 */
        struct tm tmv;
        if (localtime_r(&now, &tmv) != NULL) {
            bool hit = s_enabled && tmv.tm_hour == s_hour && tmv.tm_min == s_min;
            int64_t key = minute_key(&tmv);  /* 年/月/日/时/分压成全局唯一序号 */
            if (hit && key != s_last_fire_key) {     /* 同一分钟只触发一次 */
                s_last_fire_key    = key;
                s_ring_deadline_us = esp_timer_get_time() + ALARM_RING_MAX_MS * 1000;
                s_ringing = true;
                buzzer_alarm_start();
            }
        }
    }
    if (s_ringing && esp_timer_get_time() > s_ring_deadline_us) {
        alarm_dismiss();                     /* 60s 无人处理自动静音 */
    }
    /* 设置改动延迟 2s 落盘，连按不会每格写一次 flash */
    if (s_dirty && now_ms - s_last_change_ms >= 2000) { s_dirty = false; alarm_save(); }
    vTaskDelay(pdMS_TO_TICKS(1000));
}
```

**去重靠 `minute_key()`**：1s 周期任务在 07:00 这一分钟里会比对 60 次，
不加去重会反复重启铃声，用户按停后下一拍又响。`minute_key` 的进位基数是
13（月）/ 32（日）/ 1440（分），全部大于字段最大值，跨天跨月都不碰撞。

**NVS 持久化**：命名空间 `alarm`，键 `hour` / `min` / `en`。
`alarm_init()` 里先 `nvs_flash_init()`（它是全工程最早用 NVS 的模块，
早于 WiFi），再 `alarm_load()`；`wifi_init_sta()` 里那次调用是幂等的。

#### 6.5.2 蜂鸣器渐强

无源蜂鸣器必须 LEDC 输出方波，占空比即音量。渐强任务从 20% 起步，
每 500ms 加 20%：`204 → 409 → 614 → 819 → 1023`，**2s 到满音量**。

```c
uint32_t duty = ALARM_DUTY_START;   /* 204 = 20% of 1023 */
for (;;) {
    if (duty <= BUZZER_DUTY_MAX) {
        ledc_set_duty(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL, duty);
        ledc_update_duty(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL);
        /* ⚠ 必须 clamp：204 + 205*4 = 1024 > 1023，不 clamp 的话第 5 档被
         * if 挡在外面，音量永远停在 819/1023 = 80% */
        duty = (duty + ALARM_DUTY_STEP > BUZZER_DUTY_MAX)
                   ? (uint32_t)BUZZER_DUTY_MAX + 1
                   : duty + ALARM_DUTY_STEP;
    }
    vTaskDelay(pdMS_TO_TICKS(ALARM_FADE_STEP_MS));
}
```

渐强任务**永不主动退出**（跑满后空转），这样句柄始终有效，
`buzzer_alarm_stop()` 里 `vTaskDelete` 不会删到已退出的任务。

#### 6.5.3 通用按键扫描（`BSP/KEY`）

4 个闹钟按键共用一套扫描逻辑：20ms 轮询、3 拍（60ms）去抖、
800ms 判长按、之后每 200ms 连发。

```c
typedef enum {
    KEY_EV_SHORT = 0,   /* 松开时判定：按住 < KEY_LONG_MS */
    KEY_EV_LONG,        /* 按住刚满 800ms，只发一次 */
    KEY_EV_REPEAT,      /* 长按成立后每 200ms 发一次，松开停止 */
} key_event_t;

typedef struct { gpio_num_t gpio; bool active_low; } key_cfg_t;
typedef void (*key_cb_t)(int id, key_event_t ev);
esp_err_t key_task_start(const key_cfg_t *cfg, int n, key_cb_t cb);
```

每个按键独立跑一个 6 状态的小状态机：

```
raw/stable   —— 去抖：电平跳变就把 stable 清零，连续 3 拍一致才算稳定
pressed      —— 稳定后由"抬起"变"按下"的沿，记下 down_us
long_sent    —— 本次按下已发过 LONG，用来拦住松开时补发的 SHORT
next_repeat  —— 长按成立后才有意义，每拍检查是否该连发
```

两个容易踩的点：

- **长按后松手不能再补 SHORT**，否则"按住加 5 格再松开"会多跳一格；
- **连发时间戳用 `now + REPEAT` 而不是 `+= REPEAT`**，任务被抢占落后时
  不会攒出一串补发事件（快速连跳好几格）。

`key.c` 只管"哪个键发生了什么"，业务语义全在 `main.c` 的 `on_alarm_key()`：

```c
case KEY_ID_HOUR:
    if (!s_alarm_setting) return;                  /* 不在设置模式就忽略 */
    alarm_set((uint8_t)((hour + 1) % 24), min);
    break;
case KEY_ID_TOGGLE:
    if (ev != KEY_EV_SHORT) return;                /* 长按不重复触发开关 */
    if (alarm_is_ringing()) alarm_dismiss();
    else                    alarm_set_enabled(!on);
    break;
```

> **BOOT 键为什么单独一套**：它的手势是"长按 3s 配网"，且 800ms~3s 是**故意留的死区**
> （防止瞄准 3s 时误触短按动作）。`key.c` 的长按阈值统一 800ms，塞不进这个死区，
> 所以 `main.c` 的 `boot_key_task` 保留独立实现。两个任务各扫各的 GPIO，互不干扰。

---

## 7. 可靠性与降级策略

| 故障 | 检测 | 降级行为 |
|---|---|---|
| WiFi 连不上 | `WIFI_EVENT_STA_DISCONNECTED` | 指数退避 1s→30s 无限重试；状态栏 WiFi 图标灰显；时钟继续走 |
| SNTP 未同步 | `time(NULL) <= 1704067200` | 时钟显示 `--:--`；**闹钟不参与比对**（防 1970 年乱响） |
| 天气 API 失败 | HTTP 非 200 / JSON 解析失败 / 解压失败 | 1min→5min→15min 退避；**保留上一次数据**，不清空 |
| 天气响应超长 | 响应体填满 4096B 缓冲 | 明确报"已截断"并放弃本次，不喂半截 JSON 给 cJSON |
| TVOC 校验失败 | 累加和不等 | 丢帧回找头状态；1s 一帧，丢一帧无感知 |
| TVOC 拔掉/断电 | `tvoc301_age_ms() > 5000` | 空气卡显示 `--` 并灰显 |
| DHT11 无响应/校验错 | 驱动返回非 ESP_OK | 保留上次有效值；连续 3 次失败告警；`>10s` 无新值则显示 `--` |
| UART FIFO 溢出 | `UART_FIFO_OVF` / `UART_BUFFER_FULL` | 清输入缓冲 + 复位帧状态机，1s 内自愈 |
| 配网 DNS 套接字出错 | `recvfrom` 返回 <0 | 退让 20ms 再试（**不能直接 continue**，否则无延时忙等吃满一个核） |
| SPI DMA 完成回调丢失 | `wait_cb` 等超过 200ms | 强制 `lv_disp_flush_ready`，宁可撕裂一帧也不让整屏卡死 |
| NVS 分区损坏 | `nvs_flash_init` 返回 `NO_FREE_PAGES` / `NEW_VERSION_FOUND` | 擦除重建，闹钟设置回落默认值（WiFi 凭证会一起丢，需重新配网） |
| 看门狗 | 任务饿死 | `lcd_ui` 每轮把 `lv_timer_handler` 返回值夹在 5~30ms 后 `vTaskDelay`，保证 IDLE 能跑 |

---

## 8. 开发路线图

| 阶段 | 内容 | 状态 |
|:---:|---|:---:|
| M0 | 工程骨架、ST7789 驱动、LVGL 点亮、仪表盘静态布局 | ✅ |
| M1 | TVOC-301 解析 ✅ / DHT11 ✅ / `ui_feed` 数据泵 ✅ | ✅ |
| M2 | WiFi STA + 网页配网 + SNTP 对时 | ✅ |
| M3 | 和风天气客户端 + 天气卡（含 gzip 解压） | ✅ |
| M4 | 蜂鸣器 + 闹钟调度 + **4 键设置 + NVS 持久化** | ✅ |
| M5 | 主题打磨、位图图标、背光 PWM 调光、城市/Key 改 NVS | ❌ 未开始 |

当前固件：`build/Smart-Env-Monitor.bin` ≈ 2.01 MB，4MB factory 分区剩 52%。

---

## 9. 附录：参考资料

1. **TVOC-301 使用说明书（UART）V00.001**，广州传苣电子 · 2024-11
2. ESP-IDF Programming Guide（v5.4）— UART Driver / SPI Master / LEDC / SNTP /
   Event Groups / NVS / esp_http_client / esp_lcd
3. LVGL 8.3 Documentation — Porting guide、Fonts（`lv_font_conv` 生成中文字库）
4. 和风天气开发服务（qweather.com）· 新版 `/weather/v1` API 文档
5. miniz / tinfl（ROM 内置）— gzip 解压的底层 coroutine 接口
6. 项目内其它文档：
   - `HANDOFF.md` — 踩过的坑与实测数据（**排障先看这个**）
   - `README.md` — 快速上手与 BOM
   - `ui/ui.md` — 仪表盘视觉规格

---

*本设计文档随项目演进持续更新。改动涉及架构、引脚、任务或数据结构时，
请同步更新对应小节 —— 文档和代码对不上比没有文档更糟。*
