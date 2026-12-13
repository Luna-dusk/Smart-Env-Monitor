# HANDOFF — EnvDesk 多功能桌面环境监测仪

> 最后更新：2026-11-20
> 固件：`Smart-Env-Monitor.bin` = 0x1ef780（约 2.03MB），4MB factory 分区剩 52%（2026-11-20 15:33，已上板验证）
> 平台：ESP32-S3-WROOM-1-N16R8（16MB Flash / 8MB PSRAM）· ESP-IDF v5.4 · LVGL 8.3

本文档只记录**踩过的坑**和**当前进度**，设计意图见 `Project_Design.md`，视觉规格见 `ui/ui.md`。

---

## 0. 现状速览

| 阶段 | 内容 | 状态 |
|:--:|---|:--:|
| M0 | 工程骨架、ST7789 驱动、LVGL 点亮、**仪表盘界面** | ✅ 完成 |
| M1 | 传感器：TVOC-301 ✅ / DHT11 ❌ / `sensor_task` ❌ | 🟡 一半 |
| M2 | WiFi STA + 配网 ✅ / SNTP 对时 ✅（`WIFI/sntp_time.c`） | ✅ 完成 |
| M3 | 天气 API + 天气卡数据（`WIFI/weather.c`） | ✅ 完成（2026-11-20 上板：`WEATHER: 晴 18°C (7~18°C)`，栈余量 8888/12288 B） |
| M4 | 蜂鸣器驱动 ✅ / 闹钟调度 ✅ / **4 键设置 + NVS 持久化 ✅** / BOOT 短按开关 ✅ | ✅ 完成 |
| M5 | 主题打磨、图标位图、文档 | ❌ 未开始 |

**当前可编译、可烧录**，屏幕上会显示完整的仪表盘（数据区全是 `--`，因为还没有数据源）。

---

## 1. 文件地图

```
components/BSP/                    单一组件、多子目录；新目录必须同时加进
│                                  BSP/CMakeLists.txt 的 src_dirs 和 include_dirs
├── LCD/
│   ├── lcd_ui.c/.h                SPI + ST7789 + LVGL 移植层 + 渲染引擎（别轻易动）
│   ├── ui_theme.c/.h              ★ 主题层：背景渐变/柔光、glass_card()、占位图标
│   ├── screen_home.c/.h           ★ 仪表盘主屏（六分区）+ ui_dashboard_data_t
│   ├── ui_font_cn_common_16.c     完整中文字库（ASCII + Latin-1 + 3161 汉字）
│   ├── ui_font_cn_12.c            ⚠ 旧子集，只有 83 字，只用于 ASCII 小字（_20.c 已删）
│   └── lv_mem_psram.h             LVGL 内存池走 PSRAM 的分配器
├── ALARM/
│   ├── buzzer.c/.h                ★ 无源蜂鸣器（LEDC PWM）+ 闹钟渐强
│   └── alarm.c/.h                 ★ 闹钟调度：1s 比对时间、到点起铃、60s 自动静音、NVS 保存
├── KEY/key.c/.h                   ★ 通用按键扫描：短按 / 长按 800ms / 连发 200ms（2026-12-13 新增）
├── App_sensors/tvoc301.c/.h       ★ TVOC-301 空气质量（UART2 帧解析）
├── DHT11/DHT11.c/.h               ★ 温湿度采样任务（esp-idf-lib/dht，2s 一次）
├── WIFI/                           STA 连接 + 指数退避重连 + 网页配网
│   ├── weather.c/.h                ★ 和风天气客户端（新版 /weather/v1，30min 轮询）
└── LED_Driver/

main/main.c                        app_main：外设初始化 + 任务创建 + 4 个闹钟按键的业务语义
main/CMakeLists.txt                ⚠ 依赖必须写 REQUIRES，见坑 A1
ui/ui.md + ui/预览图片/            仪表盘的视觉规格来源（复刻依据）
ui/layout_check.py                ★ 几何校验器（改坐标必跑）
ui/dashboard_preview.html         网页版预览（坐标必须与 C 一致）
ui/icon_sheet.py + weather_icons.png  ★ 天气图标预览：**从 ui_theme.c 解析坐标**渲染，不手抄数字
```

★ = 2026-11-18 本轮新增/重写。

---

## 2. 引脚分配

| 模块 | 引脚 | 说明 |
|---|---|---|
| LCD SPI | SCLK=9, MOSI=10, RST=11, DC=12, CS=13, BLK=14 | 40MHz，RGB 序，反色开启 |
| TVOC-301 | RX=16（←模组TXD）, TX=17（预留）@9600 | **UART2**；**模组必须供 5V** |
| 蜂鸣器 | **GPIO18** | LEDC 10bit / TIMER0 / CHANNEL0 / 2.7kHz |
| LED | GPIO1 | 配网状态指示 |
| BOOT 键 | GPIO0 | 长按 3s 进配网；**短按 <800ms 开关闹钟 / 停铃**（main.c 自己实现，不走 KEY 模块） |
| 按键 · 时 | GPIO5 | 设置模式下小时 +1，长按连发 |
| 按键 · 分 | GPIO6 | 设置模式下分钟 +1，长按连发 |
| 按键 · 开关 | GPIO7 | 短按开关闹钟 / 响铃中停铃 |
| 按键 · 设置 | GPIO8 | 短按进入/退出闹钟设置模式（时间闪烁） |
| 空闲可用 | 15 · 21 · 22 · 38~40 · 47 · 48 | 加外设从这里挑（41/42 原被 UART1 占，2026-11-20 已释放；3 是 strapping，慎用） |
| **绝对禁用** | **26~37** | S3 的 Flash + 八线 PSRAM 总线，切走就死机（见 D8） |

> ⚠ **本表是本板（ESP32-S3-N16R8）的唯一真值来源。**
> `Project_Design.md` v1.0 的引脚表是按 **ESP32-WROOM-32** 画的，其中「蜂鸣器 GPIO32」
> 「光敏 GPIO34」「PIR GPIO35」「LCD GPIO18/23/5/2/4/15」在本板上全部不可用 ——
> 26~37 是 Flash/PSRAM 总线，且 5~8 已分给闹钟按键。**已于 2026-12-13 按本表重写**，
> 两份文档现在一致。
> `components/BSP/KEY/` 在 2026-11-20 曾作为「小阁」语音助手的残留被整体删除；
> **2026-12-13 重新引入，但是另一套东西**：新的 `key.c` 是通用扫描器（短按/长按/连发），
> 只服务闹钟的 4 个按键（GPIO5/6/7/8），已注册进 CMake。
> BOOT 键仍由 main.c 的 `boot_key_task()` 单独处理（3s 配网 + 800ms~3s 死区），不走本模块。

---

## 3. 坑清单

按主题分组。编号格式 `A1` / `B2`，代码里残留的旧编号（坑 22 / 2.10 / 坑 31 / 坑 33）见文末对照表。

### A. 构建与配置

**A1 · `INTERFACE` 传组件名 = 链接失败**
```cmake
# ✗ 错：裸库名直接进链接器，变成 -lnvs_flash / -lesp_wifi
target_link_libraries(${COMPONENT_LIB} INTERFACE nvs_flash esp_wifi ...)
# ✓ 对
idf_component_register(SRCS "main.c" INCLUDE_DIRS "." REQUIRES BSP nvs_flash esp_wifi ...)
```
症状：`ld: cannot find -lnvs_flash: No such file or directory`。
`INTERFACE` 只该用来传编译选项/头文件路径，传组件名必须走 `REQUIRES` / `PRIV_REQUIRES`。

**A2 · 改 `sdkconfig` 会触发 LVGL 整组件重编**
开三个 Montserrat 字号就能让全量构建跑到 15 分钟以上（1400+ 目标）。改完务必**同步写入 `sdkconfig.defaults`**，否则下次 `fullclean` 后配置全丢。

**A3 · 重配置后 build 目录可能半残**
症状：`fatal error: opening dependency file ...obj.d: No such file or directory`
（报错的是 `protocomm`、`esp_lcd` 这类 IDF 自带组件，跟你的代码无关）。
**直接重跑一次 `idf.py build` 即可自愈**，不需要 fullclean。先查 `df -h` 排除磁盘满。

**A4 · `-Werror=all`：注释写 `*.png` 就是编译错误**
`ui/预览图片/*.png` 里的 `/*` 会被当作嵌套注释开始，报
`error: "/*" within comment [-Werror=comment]`。
注释里描述后缀要写「png 文件」而不是 `*.png`。

**A5 · 定位编译错误不要动不动全量**
```bash
ninja esp-idf/BSP/CMakeFiles/__idf_BSP.dir/LCD/screen_home.c.obj
```
单文件秒级出结果，比 `idf.py build` 快两个数量级。

### B. 字库与中文显示

**B1 · 只有 `ui_font_cn_common_16` 能用**
`ui_font_cn_12` 是「小阁」语音助手时期生成的子集（`ui_font_cn_20` 同源，2026-11-20 已删），非 ASCII 字符**只有 83 个**：
`中事人件你信充分取可号听呼和唤回在复好守家对小已应待急息我护按接救新方无时未机条正消用电监知确秒答紧网置聆联良认讲设话说请读连通醒量鑫钟长随静默`
里面**没有**「温」「湿」「度」「云」「州」「污」「染」——拿来显示仪表盘文案会变空白。
所以界面里所有中文统一走 `ui_font_cn_common_16`，代价是 12px 小标签、20px 大字都做不出来。

**B2 · `℃` 不存在，写 `°C`**
`℃` 是 U+2103，不在任何字库的码点区间内，直接用会显示空白。
`°`(U+00B0) 在 Latin-1 区间，安全。
`µ`(U+00B5)、`³`(U+00B3) 同样在 Latin-1 区间，所以 `µg/m³` 可用。
若哪天真的显示方框，把 `screen_home.c` 顶部的 `AIR_UNIT_UGM3` 改成 `"ug/m3"`（纯 ASCII，绝对安全）。

**B3 · `common_16` 的字符覆盖范围**（换文案前先对照）
| 区间 | 内容 |
|---|---|
| 32~126 | ASCII 全含（数字、字母、`%`、`~`） |
| 160~255 | Latin-1 全含（`°` `µ` `³`） |
| 12288~12351 | CJK 标点（`、`「」等） |
| 12539 起 3161 个 | 常用汉字 |

**B4 · `font_selfcheck()` 需要三个符号可见**
`lcd_ui.c` 里遍历 `ui_font_cn_12` / `ui_font_cn_16` 做压缩位图体检（`ui_font_cn_20` 已于 2026-11-20 删除）。
其中 `ui_font_cn_16` 是 `ui_font_cn_common_16` 的**别名**，必须在 `ui_theme.h` 里 `#define`。

**B5 · 压缩位图 + 没开 `LV_USE_FONT_COMPRESSED` = 文字全部消失**
而且**没有任何日志**。本项目生成字库时加了 `--no-compress`，别改回去。

**B6 · 中文行高是 31px，不是 16px**（★ 2026-11-18 上板所有版面问题的根因）
实测（`grep -m1 '\.line_height'` 每个字体文件）：

| 字体 | 字号 | **line_height** |
|---|:--:|:--:|
| `ui_font_cn_common_16` | 16 | **31** |
| `ui_font_cn_12` | 12 | 14 |
| `lv_font_montserrat_48` | 48 | 52 |
| `lv_font_montserrat_28` | 28 | 30 |
| `lv_font_montserrat_24` | 24 | 27 |
| `lv_font_montserrat_14` | 14 | 16 |

按"字号≈行高"估算，`48px 卡里放 28px 数值 + 16px 标签` 算出来是 44px 刚好，
实际要 `30+31=61px` —— 标签的下半截就被卡片边界裁掉了（上板现象："
温度""湿度"腰斩、"步"字缺一半）。**排任何纵向布局前先查这张表。**

**B7 · `cn_12` 只能显示纯拉丁，不能显示中文**
它行高 14、ASCII 完整，适合 `TVOC` / `HCHO` / `eCO2` / `ug/m3` / `ppm` / `SNTP` 这些英文。
但中文只有那 83 个字，**写中文会变空白**。
"µg/m³" 的 `µ`(U+00B5) `³`(U+00B3) 也不在 cn_12 里（只有 16px 字库认）——
所以空气卡的单位实际显示为 `ug/m3`，这是空间与字形的折中，不是笔误。

**B8 · `°C` 怎么摆：`°` 用字体字形，只把 `C` 放大**
想要 `°C` 比 16px 大一点，但没有现成字体可用：

| 候选 | 情况 |
|---|---|
| Montserrat 20/24/28 | cmap 只有 **32~126**（纯 ASCII），**没有 `°`**(U+00B0) |
| `ui_font_cn_common_16` | 有 `°`，但只有 16px 一档 |
| `ui_font_cn_12` / `cn_20` | cmap 从 **183** 起，`°`(176) 在区间外，且只有 83 个旧字 |

**最终方案：`°C` 整体用 16px，和范围串 `18~27°C` 完全同一套排版。**

```c
mk_left(c, "°C", UI_FONT_CN, UI_COL_TEXT, 51);   /* 一条 label，不要拆 */
```

前后试错了两轮，都失败，记下来免得再走：

| 尝试 | 结果 |
|---|---|
| 自绘 6px 空心圆当 `°` + 20px 的 C | 笔画比字体粗，跟右侧的 `°` 不是一套（上板后一眼看出来） |
| 字体 `°`(16px) + `C`(20px) 拆成两个 label | 字形统一了，但**两字的比例和间距**跟右侧对不上，放大看依然不像 |

根因是：`°C` 在字体里是**一体排版**的（`°` 的 side bearing + C 的字距是配好的），
拆开单摆无论怎么调都复现不了。所以老老实实用整串 `°C`，16px。

单位比数值（24px）小一号本来就是正确的层级关系，不必强求等大。

### C. LVGL 渲染与布局

**C1 · 没有径向渐变，柔光用「圆 + 大阴影」模拟**
三团光晕：`(x=-30,y=-50,d=130,#3a7ca5,OPA_30)`、`(160,-30,110,#2e8b9a,OPA_30)`、`(140,200,120,#274b73,OPA_40)`，
圆 `shadow_width=40`、`shadow_color` 同圆色、`shadow_opa=OPA_50`。
三团都故意一半探出屏外，**不要「修正」回屏内**。

**C2 · 屏幕像素序是 RGB，不是 BGR**（旧编号 2.10）
排障判据：**红卡变蓝 = 通道反**，改 `LCD_RGB_ORDER`；**颜色像负片 = 改 `LCD_INVERT_COLOR`**。

**C3 · 创建顺序 = 绘制顺序**
背景渐变 → 3 团柔光 → 卡片 → 文字。顺序反了，玻璃卡下面没有颜色可透，看起来是死灰色。
背景**禁止做动画**：一动就要逐帧全屏重绘，S3 扛不住。

**C4 · draw buffer 必须在内部 RAM**（旧坑 31）
`heap_caps_malloc(..., MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)`。
SPI DMA 不认 PSRAM。块大小几乎不影响帧速（整屏字节数不变，只是多切几刀），内部 RAM 紧张时优先取小（当前 240×12 行）。

**C5 · `lv_timer_handler()` 可能返回 `0xFFFFFFFF`**（旧坑 33）
即 `LV_NO_TIMER_READY`。直接喂给 `vTaskDelay` 会睡 71 分钟，屏幕永远停在第一帧。
必须 clamp：`[5ms, 30ms]`（30ms = `LV_DISP_DEF_REFR_PERIOD`）。

**C6 · `LV_MEM_CUSTOM` 之后 `lv_mem_monitor()` 是空函数**
本项目 LVGL 内存池走 PSRAM（`lv_mem_psram.h`），所以内存余量要看
`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`，别信 LVGL 自己的统计。

**C7 · 布局必须按真实行高排，单行卡用 `LV_ALIGN_*_MID` 别手写 y**
踩过的具体症状与修法（2026-11-18 上板后重排）：

| 症状 | 原因 | 修法 |
|---|---|---|
| "温度""湿度"下半截被裁 | 卡高 48，内容区 44，实测需要 61 | 温湿度卡改**单行横排**，卡高 39，行高取 max(27,31)=31 |
| 单位"跑到右下角"并压住色条 | 单位 y=26 与数值(16~43) 重叠，又撞上色条 y=42 | 单位改 cn_12（行高 14）放在 y=31，色条行下移到 y=55 |
| "无数据"压在卡边界上 | 等级文字 y=38 + 行高 31 = 69 > 内容高 58 | 色条行统一放 y=55，行高 31，卡高给到 90 |
| 卡片底部与下一卡重叠 | 空气卡加高后 156+62=218 正好贴住天气卡，间隙 0 | 每次留 **4px** 间隙，并把阴影从 10/4 收到 6/2 |
| "SNTP 已同步"的"步"被圆角裁掉 | 整串 88px，从 x=120 起算到 208 正好卡在圆角上 | 拆成两个 label：`SNTP`(cn_12) + `已同步`(cn_16)，末端落在 204 |
| 日期压在温湿度卡上 | 时间 52 + 日期 31 = 83，但时钟区只给了 74 | 时钟区按 83 给（22~105），温湿度卡下移到 109 |

**原则**：单行卡里的元素一律 `lv_obj_align(lbl, LV_ALIGN_LEFT_MID, x, 0)`，
垂直居中交给 LVGL 算，不要自己估 y；只有多行（空气卡三行）才写显式 y，且按 B6 的表累加。

**C8 · 假玻璃禁止真模糊**
只靠四件套：半透明白底 `bg_opa=66` + 竖向渐变到 `#dfe9f2` 当高光 + 1px 白边 `border_opa=72` + 浅阴影 10/4/`OPA_20`。
真模糊要多备 2 帧缓冲 ≈300KB 并逐帧计算，S3 上得不偿失。禁止 `lv_snapshot`、禁止 PNG 解码。

**C9 · LVGL 非线程安全**
`lv_*` 只能在 `lcd_ui` 任务里调用。跨任务传数据一律：**影子变量 + 脏标志**，
由模块自己注册的 `lv_timer` 在 `lv_timer_handler()` 里消费（`screen_home` 用的就是这套，500ms 一轮）。

**C10 · `LV_ALIGN_*_MID` 的 MID 是"父对象"的中心，不是卡片的中心**
状态栏的 parent 是整块屏幕，在那里用 `LV_ALIGN_LEFT_MID` 会把图标放到
**屏幕正中间（y≈160）**，看起来像"WiFi 和电池跑到空气卡那一行去了"。

| 场景 | 该用什么 |
|---|---|
| 子元素在**卡片内部**垂直居中 | `LV_ALIGN_LEFT_MID` / `RIGHT_MID`（parent 高度 = 卡高） |
| 元素在**屏幕**上定位（状态栏图标） | `LV_ALIGN_TOP_LEFT` / `TOP_MID` / `TOP_RIGHT` + 明确 y |

判据：问自己"这个 parent 的高度是不是我希望居中的那个高度"。不是就用 TOP_*。

**C12 · 随数据变化的图形：比“类型”而不是比“文字”，且只在变时重建**
天气卡的图标要跟着「晴/多云/雨/雪…」变。两个坑：

1. **不能每帧重建**：本屏 lv_timer 500ms 一轮，无脑 `lv_obj_clean()` + 重画
   会每半秒 malloc/free 一堆对象（LVGL 内存池在 PSRAM，不是无限）。
   所以 `screen_home.c` 把文案先映射成 `ui_wx_kind_t`，
   **只在 kind 变化时**才清空重画（一天也就几次）。
2. **图标必须画在容器里**：早先 `ui_icon_cloud(c, 8, 8)` 直接把色块画进卡片，
   想换就无从下手。现在卡内 (8,7) 有个 32×24 透明容器，
   `lv_obj_clean(容器)` 就能整体回收。

文案→类型的判断顺序不能改：**雷 → 雪 → 雹 → 雨 → 晴 → 云 → 阴 → 雾/沙/风**。
「雨雪」含“雨”、“雷雨”含“雨”，雷和雪必须排在雨前面。

坐标三处必须一致（C11 的延伸）：
`ui_theme.c:ui_icon_weather()` ↔ `ui/layout_check.py` ↔ `ui/dashboard_preview.html`。
`ui/icon_sheet.py` 是**直接解析 ui_theme.c** 生成九宫格预览的，
不手抄数字，所以它永远跟固件一致：
```bash
python3 ui/icon_sheet.py    # → ui/weather_icons.png
```

**切换路径怎么验（2026-11-20 已验）**：`screen_home.c` 顶部有一个
`#define WX_ICON_TEST 0`，改成 1 重编，图标就会每 3s 轮换一种，
日志打 `WX_ICON_TEST kind=N child=M psram=... int=...`。实测 60s / 20 轮：

| kind | 1 晴 | 2 多云 | 3 阴 | 4 雨 | 5 雷 | 6 雪 | 7 雹 | 8 雾 | 0 默认 |
|---|---|---|---|---|---|---|---|---|---|
| 子对象数 | 9 | 5 | 8 | 8 | 7 | 7 | 7 | 4 | 4 |

子对象数每轮完全复现（不增不减）、PSRAM 空闲值在两轮之间回到同一字节（±632B，就是那几个色块）、
internal 稳定在 196,855 B、`flushes` 持续增长 —— **无泄漏、无卡死**。
验完把开关改回 0。

**C11 · 布局改完必须跑几何校验，不要靠肉眼估宽度**
`ui/layout_check.py` 会按真实字体行高渲染整屏并检查越界/重叠：
```bash
python3 ui/layout_check.py      # 输出 ui/preview_check.png + 几何报告
```
第一版就是靠"估"把 `ug/m3` 和数值并排放，结果三列加起来超过 216，
`ppm` 直接跑到卡片外。跑一次校验器立刻报出来（当时一次抓了 6 个问题）。

改布局的正确流程：
1. 先改 `ui/layout_check.py` 里的坐标，跑到"✓ 几何校验通过"
2. 把同一套数字抄进 `ui/dashboard_preview.html` 和 `screen_home.c`
3. 三处数字必须一致，否则 HTML 预览会骗你

**坐标怎么给**：
- **单行卡**（温湿度/天气/底栏）用 `mk_left()` = `LV_ALIGN_LEFT_MID`，
  垂直方向由 LVGL 自动居中，**只需要给 x**。想上下挪就用 `mk_left` 改成
  `lv_obj_align(lbl, LV_ALIGN_LEFT_MID, x, 偏移y)`。
- **多行卡**（空气卡四行）用 `lv_obj_set_pos()` = 相对卡顶的绝对 y。
- 卡内坐标一律**相对卡片左上角**（`glass_card` 的 pad 已归零，不用再减 8）。

**★ 数值 label 的 x 必须按"最宽实际数据"算，不能按占位符 `--`。**
`lv_label_set_text()` 只换文字，label 的左边界是锚定的，文本变宽会往右伸：

| 文本 | 24px 下的宽度 |
|---|---|
| `--`（占位） | 17.3px |
| `25` / `50` | 30.5px |
| `--%`（占位） | 40.1px |
| `45%` / `99%` | **53.3px** |
| `100%` | 68.6px |

实测踩坑：湿度值 x 放在 126，占位状态 `126+40=166 < 176` 看着没问题，
真实数据 `126+53=179` 直接压到"湿度"标签上。正确值 120（`120+53=173 < 176`）。

`ui/layout_check.py` 的 `add(..., w_text="99%")` 参数就是干这个的 ——
渲染仍显示占位符，但**校验宽度用最宽实际值**。新增数值 label 时记得传。

### D. 外设驱动

**D1 · 无源蜂鸣器必须 PWM**
直流驱动不响。LEDC 输出方波，占空比即音量（50% 最响），频率要贴谐振点（本项目 2.7kHz，按实物微调）。

**D2 · 渐强任务不能自己退出**
`buzzer_alarm_start()` 起的任务如果跑满 100% 就 `vTaskDelete(NULL)`，句柄会失效，
之后 `buzzer_alarm_stop()` 再删就是「删已退出任务」→ 崩。
正确做法：跑满后空转等删，句柄始终有效。

**D3 · 停铃必须连带停掉渐强任务**
否则渐强任务下一拍又把占空比写回去，蜂鸣器「复活」。这个现象很像软件 bug，实际是任务没停。
现在由 `buzzer_alarm_stop()` 内部的 `alarm_task_kill()` 负责；
通用接口 `buzzer_tone()/buzzer_stop()/buzzer_beep()/buzzer_alarm_is_ringing()`
于 2026-12-13 作为死代码删除（全工程无调用方）。

**D3b · 渐强递增后必须 clamp**
`ALARM_DUTY_START=204`、`ALARM_DUTY_STEP=205`、满量程 1023：第 4 次递增得到 1024，
被 `if (duty <= BUZZER_DUTY_MAX)` 挡在外面，音量**永远停在 819/1023 = 80%**，
到不了满音量（2026-12-13 修）。改成递增后 clamp 到 MAX，写完最大档再把 duty 抬到
MAX+1 让 if 自然失效，不再反复写 LEDC 寄存器。

**D4 · TVOC-301 供电与电平**
模组**必须 5V 供电**（3.3V 不工作）。UART 电平手册没写，上电先用万用表测模组 TXD 空闲电平：
3.3V 可直连；5V 必须分压（`TXD → 10kΩ → GPIO16 → 15kΩ → GND`）再进芯片。

**D5 · UART1 / GPIO41、42 已释放（2026-11-20）**
原来 `BSP/UART` 占着 UART1（GPIO41/42 @9600），那是「小阁」语音助手时期的残留：
`uart_receive_task()` 读字节进 `data[index]`，判帧头却用从未赋值的 `uart_data.byte`，
凑够 9 字节也只是 `index = 0` 扔掉——**收下来就丢，没人消费**。
传感器早就由 `App_sensors/tvoc301.c`（UART2 GPIO16/17，自带逐字节状态机 + 校验和）接管。
已删：目录、`main.c` 里的 `uart_init()` 与任务、`BSP/CMakeLists.txt` 两处目录项。
现在 **UART1 / GPIO41 / GPIO42 都空出来了**（`esp_driver_uart` 依赖仍在，给 TVOC 用）。

**D6 · UART 是字节流，必须逐字节状态机**
不能假设一次 `uart_read_bytes` 就拿到完整 9 字节帧（可能是 1.5 帧、也可能是半帧）。
两个边界：帧错位后又冒出 `0x2C` → 立即当新帧头重新对齐；校验失败 → 丢帧回找头，不回溯。
`UART_FIFO_OVF` / `BUFFER_FULL` 时**必须复位解析器**，否则残帧会永久卡在 `WAIT_PAYLOAD`。

**D7 · 传感器数据用深度 1 的 mailbox**
`xQueueOverwrite` 写 + `xQueuePeek` 读：只保留最新值，消费端不用清队，也不会有背压。
TVOC 约 1s 一帧、UI 500ms 消费一次，中间值本来就无意义。

**D8 · ESP32-S3 的 GPIO26~37 是 Flash/PSRAM 总线，碰了就无限复位**（★ 最致命的一个）
| 引脚 | 用途 |
|---|---|
| 26 | SPICS1 |
| 27 / 28 | SPIHD / SPIWP |
| 29 / 30 / 31 / 32 | SPICS0 / SPICLK / SPIQ / **SPID** |
| 33~37 | 八线 PSRAM（N16R8 的 8MB） |

把其中任何一个配成普通 GPIO 输出（`gpio_config` / `ledc_channel_config` / `uart_set_pin`），
会立刻切断 Flash 数据线。**代码是 XIP 在 Flash 里执行的**，下一条取指就失败 →
芯片死机 → `rst:0x8 (TG1WDT_SYS_RST)` 无限重启。

识别特征：
- 串口日志停在最后一次外设初始化之后，**再也没有任何输出**
- 复位原因 `TG1WDT_SYS_RST`，且 `Saved PC` 指向 `_xt_context_save`
- 不是 `abort()`、没有 panic backtrace、没有 `Backtrace:` 堆栈 —— 因为根本来不及打印

本项目实际踩到：`buzzer_init()` 用了 GPIO32（从 `Project_Design.md` 的老引脚表抄来的），
烧录后表现为"上电日志走到 `gpio: GPIO[1]`（LED）就无限复位"。
改成 GPIO18 后正常。

**加任何新外设前，先确认引脚不在 26~37。**

### E. 网络

**E1 · WiFi 必须显式设 STA 模式**（旧坑 22）
默认 `NULL` 模式下 `esp_wifi_start()` 不拉起任何接口，
有凭证直连时 `esp_wifi_connect()` 会失败且**没有 STA_START / 重试事件**，设备永远静默离线。

**E2 · 事件处理器要在 `esp_wifi_start()` 之前注册**
否则可能错过 `WIFI_EVENT_STA_START`，后续状态机永远不启动。

**E3 · HTTPS 用 `esp_crt_bundle_attach`**
IDF 内置根证书包，一行搞定，不用手动塞 CA。
依赖 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`（默认开，裁剪过配置会 `undefined reference`）。

**E4 · 天气 API 免费额度很小**
心知/和风免费版每小时几百次、每天约 1000 次。`loop()` 里别裸轮询，
用 `vTaskDelay` 做 30min 周期，调试期也别刷太勤。

**E5 · WiFi 连上 ≠ 时间对，SNTP 必须自己起**
ESP32 上电时 `time()` 是 1970，**联网不会自动校时**。
没有 SNTP，界面就一直显示 `--:--` / `----年--月--日`，闹钟也不可能工作。
上板后"连了 WiFi 但时间还是横杠"就是这个原因，不是显示 bug。
本项目在 `wifi_status_task` 等到 `WIFI_CONNECTED_BIT` 之后调 `sntp_time_start()`。

**E6 · 时区必须显式设 `CST-8`**
`setenv("TZ", "CST-8", 1); tzset();` —— 不设的话 `localtime()` 返回 UTC，
钟点会差 8 小时。`sntp_time_start()` 内部已经做掉了。

**E7 · 判断"时间有效"要用同一个下限**
`time(NULL) > 1704067200`（2024-01-01）。`clock_tick()`、`refresh_date()`、
`sntp_time_is_synced()` 三处用同一口径，改的时候一起改，否则会出现
"状态栏显示 --:-- 但日期已经出来了"这种不一致。

**E8 · 和风的公共域名 2026 年起停服，必须用账号专属 Host**（★ 差点写错的一个）
`devapi.qweather.com` / `api.qweather.com` 正在被「每个账号独立的 API Host」取代
（形如 `abc123.qweatherapi.com`，在控制台「设置」里看）。
请求格式也换成了新版：

| 用途 | 路径 |
|---|---|
| 实况 | `GET /weather/v1/current/{lat}/{lon}` |
| 日预报 | `GET /weather/v1/daily/{lat}/{lon}?days=1` |

鉴权用请求头 `X-QW-Api-Key: <KEY>`，**不用**在设备上做 JWT 签名
（JWT 是 Ed25519，ESP32 上要么吃算力要么加组件，完全没必要）。

判据：`401` = Key 不对；`403 Error Host` = Key 与 Host 不匹配
（免费订阅 Key 配了商业 Host，反之亦然）。

**E9 · 和风响应默认 gzip，`identity` 不管用，只能自己解**（★ 实测踩到）
`esp_http_client` 不会自动解压（内容解码只在「下载到文件」时生效），
而和风**无视** `Accept-Encoding: identity` —— 请求头写了照样返回 `1F 8B`。

| 尝试 | 结果 |
|---|---|
| 请求头 `Accept-Encoding: identity` | ❌ 仍返回 gzip（串口报"响应是 gzip 且未解压"） |
| 关掉 header（默认不发送） | ❌ 同样 gzip |

正确做法：读原始字节 → 手工跳过 gzip 头尾 → ROM 里的 miniz 解 raw deflate。

```c
size_t out = tinfl_decompress_mem_to_mem(dst, cap, src + off, len - off - 8, 0);
```

要点：
- `#include "miniz.h"`（在 `esp_rom/include` 下，不需要额外组件，链接进固件只多 288 字节）
- gzip 头**不是固定 10 字节**：FLG 的 FEXTRA/FNAME/FCOMMENT/FHCRC 会带来变长字段，必须逐位处理
- 尾部 8 字节（CRC32 + ISIZE）要丢掉，否则 tinfl 会多读到垃圾
- flags 传 0 = raw deflate；传 `TINFL_FLAG_PARSE_ZLIB_HEADER` 是给 zlib 用的，gzip 不适用
- 解压输出缓冲要留够：`days=1` 的日预报约 1.5KB，`days=7` 会到 10KB+

把 gzip 二进制喂给 `cJSON_Parse()` 只会得到一个毫无信息量的解析错误，
排查时很容易误判成"API 改字段了"。

**E10 · 新版 API 只认经纬度，不返回城市名**
`/weather/v1/*` 用 `{lat}/{lon}`（最多两位小数），响应里没有 `location.name`。
城市文案只能自己存（`WEATHER_CITY_NAME`）；目前天气卡也没位置显示它（见 C7）。

**E11 · 天气文案受"卡宽 + 字库"双重限制**
天气卡里 cond 从 x=42 起、温度从 x=76 起，中间**只有 32px = 两个 16px 汉字**。
三字词（雷阵雨 / 晴间多云 / 雨夹雪）会直接压到温度上。
另外 `ui_font_cn_common_16` 的 4199 个码点里**没有「霾」「飓」**（「雹」是有的）。
`weather.c` 的 `k_cond_fix[]` 一次解决这两件事：长词换两字同义词、缺字换近义词，
表里没有的兜底截前两个字。加新词前先对照 B3 的覆盖范围。

### F. 闹钟

**F1 · 1s 轮询必须按"哪一天的哪一分钟"去重**
1s 周期在 07:00 这一分钟里会比对 60 次。只判"时分相等"的话，
用户按停后下一拍又起铃，看起来像按键失灵。
`alarm.c` 用 `minute_key()`（年月日时分压成一个序号）记录上一次触发的分钟，
不等才起铃 —— 按停、跨天、重复上电都自洽。

**F2 · 闹钟强依赖 SNTP，未对时直接不工作**
`time()` 在 1970 时，`localtime()` 出来的时分毫无意义。
`alarm_task` 用 `time() > 1704067200` 把整段跳过（与 E7 同一口径），
所以"WiFi 没连上 → 屏幕时间横杠 → 闹钟不响"是一条因果链，不是三个 bug。

**F3 · 关闭闹钟要顺带停铃**
`alarm_set_enabled(false)` 内部会 `alarm_dismiss()`。
否则正在响的铃会一直响到 60s 上限 —— 用户按了开关却还在吵，很像逻辑错误。

**F4 · 单键三段式：短按 / 留白 / 长按**
BOOT 一个键要承担"开关闹钟"和"进配网"，用按住时长区分：

| 时长 | 动作 |
|---|---|
| 50~800ms | 响铃中 → 停铃；否则 → 开关闹钟 |
| 800ms~3s | **什么都不做**（留白，避免"差一点就到 3s"误触配网） |
| ≥3s | 请求网页配网 |

判定只在**松手那一刻**做，长按过程中不会先触发一次开关。
闹钟时间本身没有运行期修改途径（只有一个键），先定在 `alarm.h` 的
`ALARM_DEFAULT_HOUR/MIN`；要现场可调得接配网页或加按键组合。

**F5 · 底栏别用 `alarm_on` 决定要不要显示时间**
上一版写成"关闭就显示 `--:--`"，结果闹钟明明设了 07:00，屏幕看着却像功能没做完。
现在：开启 = 白色时间 + `ON` 徽标；关闭 = 灰色时间、无徽标；
只有"00:00 且关闭"（从没设过）才退回 `--:--`。

### G. 堆损坏事件（2026-11-19，★ 未结案）

**G1 · ★ 首次 HTTPS 必崩 —— 结案（2026-11-20）：`tinfl_decompress_mem_to_mem()` 的 11KB 栈帧**

真凶在**我们自己的 `weather.c`**，和 esp_wifi / wpa_supplicant / mbedtls / LVGL 全都无关。
换了三种固件配置症状各不相同，只是因为同一次栈溢出每次踩坏的东西不一样。

**机制（四步）**

1. 和风的响应是 gzip（见 E9），`gunzip()` 调 ROM 里的
   `tinfl_decompress_mem_to_mem()`；
2. 该函数内部声明 `tinfl_decompressor decomp;` —— 在**调用者的栈上**。
   实测 `sizeof(tinfl_decompressor) = 11000` 字节
   （`tinfl_huff_table` 3488 × 3 张：`m_code_size[288]` + `m_look_up[1024]` + `m_tree[576]`）；
3. weather 任务栈只有 **8192**，于是解压那一瞬间栈指针一路往下冲 ~3KB，
   把栈底以下的堆块（tlsf 块头 / 空闲链表 / 紧邻的 `esp_tls_t`）当场写花；
4. 解压返回后紧接着 `esp_http_client_close()` → `mbedtls_x509_crt_free()`
   读到被写花的 `crt->pk.pk_info`（实测野指针 `0x0c370afa`）→ LoadProhibited。

**判据：崩溃 backtrace 的形状**（这是唯一可直接辨认的指纹）

```
PC : mbedtls_pk_free (pk.c:69)        EXCVADDR=0x0c370afa  A7=0x0000cdcd
     mbedtls_x509_crt_free (x509_crt.c:3235)
     esp_mbedtls_cleanup (esp_tls_mbedtls.c:366)   ← 释放 crt bundle 链
     esp_tls_conn_destroy → base_close → esp_transport_close
     esp_http_client_close (esp_http_client.c:1690)
     http_get (weather.c:155)          ← 最后一个属于我们代码的帧
```

**修法（已落地）**
- `gunzip()` 改用底层 coroutine `tinfl_decompress()`，把 11KB 的解压器
  `heap_caps_malloc` 到 PSRAM（失败退回内部 RAM），栈上只剩几十字节；
- `WEATHER_TASK_STK` 8192 → **12288**（TLS 握手 + crt bundle 解析要留余量）；
- 每次抓取成功后打一行 `WEATHER: 栈余量 xxx B / 12288 B`，接近 0 就是又要炸。

**换 coroutine 时必须补的 flag（2026-11-20 上板踩到）**
`tinfl_decompress()` 不是 `mem_to_mem` 的简单替身，最后一个参数要带
`TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF`（=4）：

| flag | 后果 |
|---|---|
| `0` | 症状：`gzip 解压失败`，响应 414 字节也解不开。tinfl 会把 4KB 输出缓冲当**环形字典**算回指距离，直接解错 |
| `TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF` | ✅ 正确：输出缓冲容得下整个流（ROM 的 `mem_to_mem` 内部也就是这么补的） |

**上板验证（2026-11-20 15:34）**
```
I (3571) wifi: Got IP: 172.20.10.7
I (11286) LCD_UI: alive: panel=OK ... clock=15:34/15:34
I (15973) WEATHER: 晴 18°C (7~18°C)
I (15974) WEATHER: 栈余量 8888 B / 12288 B     ← 峰值只用了 3400B
```
跑满 45s 无复位、无 panic。**峰值 3400B 这个数字反过来佐证了根因**：
TLS + 证书解析全程才 3.4KB，而旧的 gunzip 一次就要 11KB —— 8KB 栈必爆。

**教训**：`sizeof(tinfl_decompressor)` 能直接 `gcc -I esp_rom/include` 量出来：
```bash
printf '#include "miniz.h"\nint main(){printf("%%u\\n",(unsigned)sizeof(tinfl_decompressor));}' > /tmp/s.c
# 需要再加 -I esp_rom/esp32s3 找 esp_rom_caps.h
```
以后任何 ROM/第三方「mem_to_mem」风格的一次性 API，先量它的栈帧再决定放哪。

---

以下是当年的排查记录（**结论已作废，过程留作教训**）：
填入真实天气凭据后上板：开机 ~7s，第一次 HTTPS 请求收尾时崩、无限复位。
换了三种固件配置，症状各不相同，但时间点全部紧跟
`esp-x509-crt-bundle: Certificate validated`（TLS 会话进行中）：

| 固件 | 症状 | 崩溃点（全部无辜，只是"第一发现人"） |
|---|---|---|
| 原版 | `assert failed: block_locate_free (block_size(block) >= *size)` | `esp_event_post → calloc(1,4)`，tlsf 空闲链表已坏 |
| 堆毒化版 | LoadProhibited，野指针 `0x0c680a33` | `mbedtls_entropy_free`；entropy 嵌在 `esp_tls_t`（`esp_tls.c:170` calloc 的 ~3KB 内部堆块）里 |
| 摘屏版 | Interrupt WDT 超时（300ms） | WiFi ppTask 卡死在 `esp_timer` 的 `timer_insert` 死循环 → 链表成环 |

两条硬线索：
- 三次崩溃的寄存器里都出现 `0x0000cdcd` = `spinlock.h` 的 `SPINLOCK_OWNER_ID_0`
  （Xtensa core0 的 CPU-ID）→ 当时判定「写入者活动在自旋锁临界区里」，
  **这个推论是错的**：那只是巧合残留的寄存器值，栈溢出跟自旋锁无关；
- 受害块都在同一片堆区（0x3FCC5xxx~0x3FCC6xxx）—— 那里正是**任务栈**所在的区域，
  当时没注意到「受害块贴着栈」这条最关键的线索；

定位手段与局限（下次别重复踩）：
- `heap_caps_check_integrity_all()` 只查块边界毒化 + 空闲链表，
  **查不到"活块中部被写"**——victim 是 esp_tls_t 中部时它全程报告"干净"；
- `CONFIG_HEAP_POISONING_COMPREHENSIVE` 能把发现点提前、给出坏块地址，
  但对野指针写同样只能事后发现；
- 这类断言的崩溃点调用链**没有排查价值**，损坏几乎总是发生在更早的其他位置；
- **但 backtrace 里「最后一个属于我们自己代码的帧」极其有价值**：
  G1 那次就是 `http_get` —— 顺着它往下一看，唯一的重活就是 gzip 解压。

**G2 · ★ 自定义 LVGL 内存后端：`realloc(p, 0)` 双重释放（已修）**
`heap_caps_realloc(ptr, 0, caps)` 的语义是 **free(ptr) 并返回 NULL**
（`heap_caps_base.c:191`）。`lv_mem_psram_realloc` 的"PSRAM 失败退回内部 RAM"
兜底分支于是对**同一个指针 free 了两次** → tlsf 空闲链表损坏。
触发路径：`lv_obj_remove_style()` 删掉最后一个样式时调
`lv_mem_realloc(obj->styles, 0)`（`lv_obj_style.c:142`）；
basic 主题给每个 `lv_obj_create` 的对象挂 2 个样式（`white` + `scrollbar`），
所以每个 `lv_obj_remove_style_all()`（glow/block/glass_card/色条/徽标……）
都命中一次，建屏那 1 秒内 ~20 次。
修复：`lv_mem_psram.h` 对 `size == 0` 单独 `heap_caps_free + return NULL`。
修掉后崩溃换了症状 → 它是**真 bug 但不是唯一凶手**（G1 仍在）。
自定义 LVGL 内存后端时，realloc 的 size==0 语义必须单独处理。

**G3 · TVOC 事件任务栈越界（已修）**
`uart_read_bytes(UART, buf, evt.size, 0)`：`evt.size` 是"环形缓冲里攒了多少字节"，
上限是 `TVOC301_RX_BUF`(256)，不是硬件 FIFO(128)；原 `uint8_t buf[128]` 会被写越界。
已改成 `uint8_t buf[TVOC301_RX_BUF]`。

**G4 · LCD/LVGL/SPI DMA 链路已排除（隔离实验）**
把 LCD 整条链路从启动里摘掉（其余逻辑一字不动），照崩（上表第 3 行）。
怀疑对象收窄为：esp_wifi / wpa_supplicant / lwIP / esp-tls(mbedtls)。
注意损坏都发生在 WiFi TX 突发 + TLS 会话进行中。

**G5 · 硬件观察点抓现行（原理记录；GDB 脚本 2026-11-20 已随测试代码删除）**

> G1 已结案，这套方案**不必再跑**；留作以后抓「到底是哪行代码写了这个地址」的参考。
S3 内置 USB-Serial-JTAG，**不需要外接 JTAG 探针**。脚本已删，要用就按下面思路现写：
```bash
# 终端 1（ESP-IDF 环境里）
openocd -f board/esp32s3-builtin.cfg
# 终端 2
xtensa-esp32s3-elf-gdb build/Smart-Env-Monitor.elf     # 再手工 source 自己写的脚本
```
原理：断在 `mbedtls_ctr_drbg_seed`（此时 A4 = 第 3 参数 = `&tls->entropy`，
初始化刚完成），对 `accumulator.md_info` 挂硬件观察点放行——
此后**任何**对它的写入都是非法，GDB 当场停下打 backtrace，写入者现行。
两个坑：
- 内置 USB-JTAG 会被挂死的 GDB 会话搞挂（`LIBUSB_ERROR_NO_DEVICE`、
  `ttyACM0` 消失），**拔插 USB 即恢复**；
- WorkBuddy 沙箱的后台任务里 libusb 打不开 USB，要在前台/用户终端跑。

诊断改动（摘屏开关、堆体检日志、poisoning/task-tracking/halt 配置）已全部撤销，
固件已复原；G2/G3 两个真修复保留。**复原 ≠ 修好**：G1 未结案，
复原版烧上去仍会在 ~7s 崩、无限复位。（真凶已于 2026-11-20 查到，见 G1 开头。）

**G6 · 烧录中断导致「工厂分区不可启动」（2026-11-19，已遇）**
一次 `idf.py flash` 被 Ctrl-C / 板子被复位 / 终端被抢，App 只写了一部分，
重启后卡在二级 bootloader 死循环，**看起来像代码崩了，实际根本没有 App 在跑**：

```
I (98) esp_image: segment 0: paddr=00010020 vaddr=3c0e0020 size=f2b84h (994180) map
E (253) esp_image: invalid segment length 0xffffffff     ← 分区里是擦除态 0xFF
E (253) boot: Factory app partition is not bootable
E (253) boot: No bootable app partitions in the partition table
```

判据：**没有 panic、没有 backtrace、没有任何 `I (xxx) MAIN:` 日志**，
`rst:0x3 (RTC_SW_SYS_RST)` 循环。跟 G1 那种「能启动、几秒后崩」完全是两回事，
别浪费时间去查堆。
修法：重烧一次，**写的时候别碰板子、别 Ctrl-C**。
用 `idf.py -p /dev/ttyUSB0 flash` 而不是手动只写 App 分区。

---

## 4. 下一步待接

当前 `main.c` 里的 `ui_feed_task()` 就是 `sensor_task` 的雏形，1s 周期组装
`ui_dashboard_data_t` 推给 UI。它已经接了 TVOC-301、DHT11、天气、闹钟和 WiFi/SNTP 状态，
四个数据区全部闭环，暂时没有"待接"的数据源。

1. ~~**DHT11 驱动**（RMT 方案，GPIO13）~~ **已接通（2026-12-13）**：
   实际没用 RMT，走 `esp-idf-lib/dht` 库驱动，**DATA = GPIO4**（`Project_Design.md`
   写的 GPIO13 是旧 ESP32 板方案，别照抄）。实现见 `components/BSP/DHT11/`：
   `dht11_init()` 起一个 2s 周期的采样任务，缓存"最近一次成功读数"，
   对外只暴露 `dht11_latest()` / `dht11_age_ms()`（套路与 `tvoc301` 完全一致）；
   `ui_feed_task()` 里超过 `DHT11_STALE_MS`(10s) 无新读数就判无数据。
   ⚠ 驱动内部读取会关中断约 25ms，所以采样任务优先级只有 5，别调高。

闹钟已闭环（`ALARM/alarm.c` + `KEY/key.c`，2026-12-13）：

| 操作 | 效果 |
|---|---|
| SET（GPIO8）短按 | 进入/退出设置模式，底栏时间 1Hz 闪烁 |
| HOUR（GPIO5）/ MIN（GPIO6） | 设置模式下 +1（回绕），长按 800ms 后每 200ms 连发 |
| ON/OFF（GPIO7）短按 | 开关闹钟；响铃中 = 停铃 |
| BOOT 短按 | 同 ON/OFF（板载键好按，留着应对“早上被吵醒”） |

设置存 NVS 命名空间 `alarm`（`hour`/`min`/`en`），停手 2s 后落盘（连按不磨 flash）；
`alarm_init()` 里先 `nvs_flash_init()`，因为闹钟是全工程最早用 NVS 的模块。
⚠ 旧的“建议在配网门户挂 POST /alarm”方案已废弃 —— 现在用 4 个物理键。

天气已闭环（`WIFI/weather.c`），**上板前必须先填凭据**，否则模块不启动、天气卡恒为 `--`：

```bash
cp components/BSP/WIFI/privacy.h.example components/BSP/WIFI/privacy.h
# 然后填 WEATHER_API_HOST / WEATHER_API_KEY / WEATHER_LAT / WEATHER_LON
```

`privacy.h` 已被 `.gitignore` 排除（2026-12-13 从 `weather.h` 里搬出来的，
因为 key 曾经明文提交过，见下方 F5）。`weather.h` 用 `__has_include` 包含它，
没这个文件也能编译，只是天气功能自动跳过。
串口成功日志形如 `WEATHER: 多云 25°C (18~27°C)`。
⚠ 2026-11-19：凭据已填并上板，结果首次 HTTPS 必崩（堆损坏，症状见 3.G1）；
2026-11-20 定位到真凶是 `gunzip()` 的 11KB 栈帧，已修（见 3.G1 开头），待上板验证。
抓捕方案见 3.G5（已不需要）—— **接手的人先看 G 组再动天气模块**。

**F5 · API Key 曾经明文提交进公开仓库**
2026-12-13 发现 `weather.h` 里的真实 key 已经在公开 commit `24b56ed` 里。
已做的事：搬到 `privacy.h` 并加进 `.gitignore`、提供 `privacy.h.example` 模板。
**还没做的事：去和风控制台重新生成 key** —— 改文件不会让已公开的 key 失效，
历史 commit 里那串仍然可用。新 key 填进本地 `privacy.h` 后不要再提交。

刻度提示：`ui_dashboard_data_t` 里每个数据区都有 `*_valid` 标志，为 false 时界面显示 `--` 并灰显，
所以数据源可以先接一半，不会出现假数据。

---

## 5. 旧编号对照表

本文档重排过编号（原 HANDOFF.md 已清空，1~33 的旧编号找不到原文）。
代码注释里残留的 4 处引用对应关系如下，**不要改代码里的引用**，看这张表即可：

| 代码里的引用 | 位置 | 现在的条目 |
|---|---|---|
| HANDOFF 坑 22 | `WIFI/wifi.c:185` | **E1**（WiFi 必须显式 STA 模式） |
| HANDOFF 2.10 | `LCD/lcd_ui.c:73` | **C2**（RGB/BGR 排障判据） |
| HANDOFF 坑 31 | `LCD/lcd_ui.c:87` | **C4**（draw buffer 内部 RAM） |
| —（同上，内存统计） | `LCD/lcd_ui.c` 注释 | **C6**（LV_MEM_CUSTOM 下 lv_mem_monitor 失效） |
| HANDOFF 坑 33 | `LCD/lcd_ui.c:548` | **C5**（`LV_NO_TIMER_READY` 必须 clamp） |

---

## 6. 验证方式

```bash
# 单文件快速校验（秒级，排错时首选）
ninja esp-idf/BSP/CMakeFiles/__idf_BSP.dir/LCD/screen_home.c.obj

# 全量（改过 sdkconfig 后要 15 分钟+）
idf.py build

# 烧录 + 看日志
idf.py -p /dev/ttyACM0 flash monitor
```

上板后应看到：深蓝海雾背景 + 三团柔光 + 六张假玻璃卡，
时钟显示 `--:--`（未对时），各数据区显示 `--`，
串口每 5s 一行 `LCD_UI: alive: panel=OK loop=… flushes=…`（`flushes` 在涨说明 LVGL 真的在往屏上送像素）。
