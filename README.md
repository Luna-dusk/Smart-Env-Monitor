# EnvDesk 🌡️ — ESP32-S3 多功能桌面环境监测仪

![Framework](https://img.shields.io/badge/Framework-ESP--IDF%20v5.4-orange.svg)
![RTOS](https://img.shields.io/badge/FreeRTOS-SMP-blue.svg)
![UI](https://img.shields.io/badge/UI-LVGL%208.3-purple.svg)
![Target](https://img.shields.io/badge/Target-ESP32--S3-red.svg)
![Language](https://img.shields.io/badge/Language-C-yellow.svg)

> 一台放在桌上的**环境监测小摆件**：时间日期、温湿度、空气质量（TVOC / 甲醛 / eCO2）、天气预报、闹钟，一块 2.4" 彩色 LCD 全部搞定。
> 基于 **ESP32-S3 + ESP-IDF v5.4 + FreeRTOS + LVGL 8.3**，代码结构清晰、按外设分模块，
> 适合学习 ESP-IDF 多任务开发，也适合直接做成自己的桌面玩具。

---

## ✨ 功能特性

- 🕐 **网络对时时钟**：SNTP 自动对时（`ntp.aliyun.com` + `pool.ntp.org`，CST-8）；未校时前显示 `--:--`，不显示假时间
- 🌡 **温湿度监测**：DHT11 单总线，2s 采样；超过 10s 没有有效读数就显示 `--` 并灰显，不挂旧值
- 🌫 **空气质量监测**：TVOC-301 UART 主动上报，逐字节状态机 + 累加校验和，三通道浓度 + 四级污染色条
  - TVOC 0~5000 ug/m³ ｜ HCHO 0~2000 ug/m³ ｜ eCO2 0~5000 ppm
- ☁️ **天气**：和风天气新版 `/weather/v1`，自带 gzip 解压（和风无视 `Accept-Encoding: identity`），30 分钟刷新，失败保留最近数据并按 1min→5min→15min 退避
- ⏰ **闹钟**：单组闹钟，4 个按键设置（时 / 分 / 开关 / 设置模式），**NVS 掉电保存**，无源蜂鸣器 20%→100% 渐强，60s 无人处理自动静音
- 🖥 **UI**：LVGL 8.3 深色仪表盘，假玻璃卡片，16px 完整中文字库（3161 汉字），单页不翻页
- 🔘 **实体按键**：4 个专用键 + 板载 BOOT（配网 / 停铃），内部上拉，20ms 轮询去抖，长按连发
- 🔌 **WiFi 断线自愈**：指数退避 `1s→30s` 封顶**无限重连**；无凭证或长按 BOOT 3s 进**网页配网**（SoftAP + DNS 劫持 + Captive Portal）
- 🧩 **模块化架构**：单一 `components/BSP` 组件按外设分子目录，新传感器只加一个目录

## 📦 硬件清单（BOM）

| # | 器件 | 规格 | 数量 | 备注 |
|:---:|---|---|:---:|---|
| 1 | **ESP32-S3-WROOM-1-N16R8** | 16MB Flash / 8MB 八线 PSRAM | 1 | 主控 |
| 2 | TFT LCD | 2.4" 240×320 SPI（ST7789） | 1 | 非触摸，40MHz |
| 3 | TVOC-301 气体传感器模块 | UART 输出（广州传苣） | 1 | **必须 5V 供电** |
| 4 | DHT11 温湿度模块 | 单总线，模块版自带 4.7k~10kΩ 上拉 | 1 | — |
| 5 | 无源蜂鸣器 | 无源（需方波驱动） | 1 | 2.7kHz 谐振 |
| 6 | NPN 三极管 | S8050 / 8050 | 1 | 驱动蜂鸣器 |
| 7 | 轻触按键 | 6×6mm | 4 | 时 / 分 / 开关 / 设置 |
| 8 | 电阻 | 10kΩ ×2（TVOC 分压用，视电平而定） | 若干 | 见下方电平说明 |

> ⚠️ **电平提醒**：TVOC-301 必须 5V 供电；接入前先实测其 TXD 空闲电平，
> 若为 5V 需经 `10kΩ/15kΩ` 分压后再接 GPIO16。模组与主板必须共地。
> 完整引脚表见 [设计文档 §3.2](Project_Design.md#32-引脚分配表)。

**引脚速查**（以 ESP32-S3-N16R8 为准，详见 [设计文档 §3.2](Project_Design.md#32-引脚分配表)）：

| 功能 | GPIO | 功能 | GPIO |
|---|---|---|---|
| LCD SCLK / MOSI / RST / DC / CS / BLK | 9 / 10 / 11 / 12 / 13 / 14 | TVOC-301 RX / TX | 16 / 17 |
| DHT11 DATA | 4 | 蜂鸣器 | 18 |
| 状态 LED | 1 | BOOT 键 | 0 |
| 按键 时 / 分 / 开关 / 设置 | 5 / 6 / 7 / 8 | **绝对禁用** | **26~37**（Flash + PSRAM） |

## 🏗 软件架构（简述）

```mermaid
flowchart LR
    T301["TVOC-301"] -- "UART2 9600" --> UEVT["tvoc_uart<br/>帧状态机"]
    UEVT -- "mailbox 深度1" --> FEED["ui_feed<br/>1s 汇总"]
    DHT["DHT11 GPIO4"] --> DT["dht11<br/>2s"]
    DT -- "mailbox 深度1" --> FEED
    WX["weather<br/>30min"] --> FEED
    ALM["alarm<br/>1s"] --> FEED
    KEY["key<br/>20ms"] -- "回调" --> MAIN["main.c<br/>业务语义"]
    MAIN --> ALM
    FEED -- "快照 + 置脏" --> SH["screen_home"]
    SH -- "lv_timer 500ms" --> UI["lcd_ui (LVGL)"]
    UI --> LCD["240×320 LCD"]
```

12 个任务：解析 6 > 渲染 8 / 采集 5 > 业务 4 > 天气 3。
跨任务数据**不用队列传结构体**，而是"mailbox 快照 + 影子变量 + 脏标志"——
所以整个工程里没有一把 LVGL 互斥锁，界面最多滞后 500ms。
完整的任务表、IPC 表和数据结构见 👉 **[Project_Design.md](Project_Design.md)**

## 🚀 快速开始

### 1. 环境准备

| 依赖 | 版本 |
|---|---|
| ESP-IDF | **v5.4**（v5.3+ 也可） |
| LVGL | **8.3**（由组件管理器按 `main/idf_component.yml` 自动拉取） |
| esp-idf-lib/dht | 同上（`DHT11/` 用的 `dht.h`） |
| Python | 3.9+（IDF 环境自带） |

```bash
# 安装 ESP-IDF（已安装可跳过）
git clone -b v5.4 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh && source export.sh

# 克隆本仓库
git clone https://github.com/Luna-dusk/Smart-Env-Monitor.git
cd Smart-Env-Monitor

idf.py set-target esp32s3          # ⚠ 是 S3，不是 esp32
idf.py build
```

> 本机已装好 IDF 的话，直接 `source esp-idf-env.sh` 再 `idf.py build` 即可。

### 2. 配置 WiFi 与天气

**WiFi 不需要改代码**：首次上电没有凭证时设备自动开热点 **`ESP配网服务`**（开放无密码），
手机连上后会弹出配网页（或手动访问 `http://192.168.4.1`），填 SSID / 密码提交即可，
凭证存进 NVS。之后想换网络：**长按 BOOT 3 秒**重新进配网。

**天气凭据不进版本库**，放在 `components/BSP/WIFI/privacy.h`（已被 `.gitignore` 排除）：

```bash
cp components/BSP/WIFI/privacy.h.example components/BSP/WIFI/privacy.h
```

然后填自己的值：

```c
#define WEATHER_API_HOST    "xxxxxxxxxx.re.qweatherapi.com"   /* 控制台「设置」里复制，不带 https:// */
#define WEATHER_API_KEY     "your-api-key"
#define WEATHER_LAT         "39.90"        /* 观测点纬度，两位小数 */
#define WEATHER_LON         "116.40"       /* 观测点经度（示例用北京） */
```

没填（仍是 `xxxx` / `your-` 占位符）时，`weather_init()` 会直接**不启动天气任务**，
界面天气卡保持 `--`，不会每 30 分钟发一次注定 401 的请求。

### 3. 烧录

```bash
idf.py -p /dev/ttyUSB0 flash monitor    # Windows: -p COM3
```

首次上电预期日志：`ALARM: 从 NVS 恢复 …` → `LCD_UI: ST7789 240x320 up …` →
`wifi: Got IP …` → `SNTP: 已对时 …` → `WEATHER: 多云 25°C (18~27°C)` →
每秒一条 `LCD_UI: alive: panel=OK loop=… flushes=…`。

## 🎮 操作说明

| 操作 | 效果 |
|---|---|
| **SET** 短按（GPIO8） | 进入/退出闹钟设置模式，底栏时间 1Hz 闪烁 |
| **HOUR**（GPIO5） | 设置模式下小时 +1（23→0）；长按 800ms 后每 200ms 连发 |
| **MIN**（GPIO6） | 设置模式下分钟 +1（59→0）；同上 |
| **ON/OFF**（GPIO7） | 短按开关闹钟；**响铃中短按 = 停铃** |
| **BOOT** 短按（GPIO0） | 同 ON/OFF（板载键更好按） |
| **BOOT** 长按 3s | 重新进入网页配网 |

不在设置模式下按 HOUR/MIN 无任何反应（防误碰）。闹钟设置停手 2s 后自动写 NVS。

## 🔧 关键设计速览

- **TVOC-301 串口解析**：9 字节帧（`0x2C 0xE4` + 6 字节浓度 + 累加校验和），逐字节状态机，
  抗粘包 / 断帧 / 伪帧头重对齐；溢出事件必须复位状态机，否则残帧卡死 →
  [设计文档 §6.1](Project_Design.md#61-tvoc-301-串口解析)
- **天气 gzip**：和风一律返回 gzip 且无视 `identity`，而 `tinfl_decompress_mem_to_mem()`
  会在**调用者栈上**放 11KB 解压器状态 → 必定踩穿任务栈。改用底层 `tinfl_decompress()`
  并把状态放 PSRAM → [设计文档 §6.4](Project_Design.md#64-天气-api-客户端和风天气--新版-v1)
- **UI 线程模型**：没有 LVGL 互斥锁。业务任务 `memcpy` 一份快照 + 置脏，
  只有 `lcd_ui` 任务在 `lv_timer_handler` 里碰 `lv_*` → [设计文档 §4.4](Project_Design.md#44-核心数据结构)
- **闹钟按键**：`key.c` 只管"哪个键发生了什么"（短按/长按/连发），
  "按了该干什么"全在 `main.c` 的 `on_alarm_key()` → [设计文档 §6.5](Project_Design.md#65-闹钟与按键)
- **字体是硬约束**：`ui_font_cn_12` 只有 83 个旧字，不含「温湿云污」，
  界面中文一律走 16px 的 `ui_font_cn_common_16`

## 🗺 Roadmap

- [x] M0 工程骨架 + ST7789 驱动 + LVGL 点亮 + 仪表盘静态布局
- [x] M1 TVOC-301 解析 + DHT11 + 数据泵上屏
- [x] M2 WiFi STA + 网页配网 + SNTP 对时
- [x] M3 和风天气客户端 + 天气卡（含 gzip 解压）
- [x] M4 蜂鸣器 + 闹钟调度 + 4 键设置 + NVS 持久化
- [ ] M5 主题打磨、位图图标、背光 PWM 调光、城市/Key 改存 NVS
- [ ] Future：I2C 扩展高精度传感器（BME280/SGP30）、光敏自动调光、OTA、MQTT 上报

## 📚 项目文档

| 文档 | 内容 |
|---|---|
| **[Project_Design.md](Project_Design.md)** | 架构、引脚、任务与 IPC、UI 布局、各模块实现（**先看这个**） |
| **[HANDOFF.md](HANDOFF.md)** | 踩过的坑与实测数据（**排障先看这个**） |
| **[ui/ui.md](ui/ui.md)** | 仪表盘视觉规格 |
| `ui/layout_check.py` | 布局几何校验器（改坐标必跑） |

## 🤝 贡献

欢迎提交 Issue 与 PR！改动涉及架构、引脚、任务或数据结构时，
请同步更新 `Project_Design.md` 对应小节——文档和代码对不上比没有文档更糟。

## 📄 开源协议

代码采用 **MIT License** 开源，可自由用于个人与商业用途，保留版权声明即可。
传感器说明书等第三方文档版权归各自厂商所有。

## 🙏 致谢

- [Espressif](https://www.espressif.com/) — ESP-IDF 框架
- [LVGL](https://lvgl.io/) — 嵌入式图形库
- [esp-idf-lib](https://github.com/UncleRus/esp-idf-lib) — DHT 驱动
- TVOC-301 通信协议整理自官方《使用说明书(UART) V00.001》
- 灵感来源：桌面时钟 & 环境监测类开源项目社区

---

<p align="center">如果这个项目对你有帮助，欢迎点一个 ⭐ Star</p>
