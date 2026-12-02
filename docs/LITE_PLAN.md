# WirelessBattery Lite — 轻量版方案

> 基于 whfy2003/Wireless-Device-Battery-Monitor-Multi-language-ver-（GPL-3.0）的精简重做
> 状态：**v0.1 已实现**（2026-12-02）。实施记录见第 7 节。

## 1. 原项目现状

| 项 | 数据 | 对"轻量"的含义 |
|---|---|---|
| 语言/框架 | C++17 + 纯 Win32，零第三方运行时 | 已经很轻，二进制体积不是瓶颈 |
| 体积/内存 | 约 350 KB / 约 2 MB RAM | 再压空间有限 |
| 源码 | `src/` 约 12 个模块 + `src/drivers/` 约 75 个厂商驱动文件 | **主要臃肿点：驱动面太宽** |
| 任务栏显示 | `widget.cpp` 约 700 行：分层子窗口寄生到 `Shell_TrayWnd`，GDI 软件渲染，后台 UIA 线程定位 Win11 天气按钮，副屏镜像 | **最复杂、最易随系统更新坏掉**的部分 |
| 多语言 | 13 种语言 + 用户自定义语言文件 + i18n 框架 | 个人用不需要 |
| 附带 | HeadsetControl(GPL)、Linux/GTK4 后端、Inno Setup 安装包、CLI(`--list/--dump/--report/--demo`) | 可全部砍掉 |

结论：原版二进制已经很小，**"更轻"应该轻在代码量、维护面和脆弱点上**，而不是再抠几十 KB。

## 2. 裁剪清单

| 模块 | 原版 | 轻量版 | 效果 |
|---|---|---|---|
| `drivers/` | 约 75 个文件 | 只保留你自己的设备（首批 3–5 个） | 源码量 -80% 以上 |
| `widget.cpp` 任务栏自绘条 | 700 行 + UIA 线程 + 副屏镜像 | 改为 **系统托盘图标 + 自绘文字**（§3.2） | 删掉最脆弱模块 |
| `i18n` + `lang/` | 13 语言 | 仅简体中文 | 删整个模块 |
| `brands/labels` | 15 品牌色、角标、光晕 | 去掉；用不同图标区分设备类型 | 约 -400 行 |
| `report.cpp` | `--list/--dump/--report/--demo` | 只留 `--list`（调试用） | 大幅精简 |
| Linux 后端 | hidraw + GTK4 | 不做 | 删 `src/linux/` |
| 安装包 | Inno Setup | 单 exe 便携，免安装 | 删 `installer/` |
| HeadsetControl | 捆绑 | 不捆绑；需要的耳机协议直接用 HID 驱动实现 | 删外部依赖 |
| 多显示器 | 每屏自绘镜像 | 托盘天然每屏都有 | 零成本获得 |

## 3. 架构设计

### 3.1 目录结构

```
WirelessBatteryLite/
├─ src/
│  ├─ main.cpp          入口、消息循环、单实例互斥
│  ├─ hid.h/.cpp        HID 枚举与读写（直接复用原版，已验证稳定）
│  ├─ device.h          DeviceStatus 结构 + DeviceKind
│  ├─ drivers/
│  │  ├─ registry.cpp    驱动注册表（一张表：VID → 轮询函数）
│  │  └─ logitech.cpp / razer.cpp / xinput.cpp ...   按需保留
│  ├─ poller.cpp        轮询调度：定时 + 设备插拔事件
│  ├─ tray.cpp          Shell_NotifyIcon + 图标文字绘制 + 右键菜单
│  └─ config.cpp        单文件 ini（便携）
├─ res/app.ico
├─ build.bat            一键 MinGW 编译
└─ README.md
```

目标：源码 1500 行以内（原版万行级），单 exe ≤ 150 KB。

### 3.2 显示方案（核心取舍）

| 方案 | 做法 | 优点 | 缺点 |
|---|---|---|---|
| **A 托盘自绘图标（推荐）** | `Shell_NotifyIcon` + `CreateIconIndirect`，把 "93%" 画进图标 | 原生稳定，不怕 Win11 更新，天然多屏 | 需要把图标从溢出菜单拖出来一次 |
| B 保留任务栏自绘条 | 复用 widget.cpp | 观感与原版一致 | 700 行 + UIA，系统更新易坏，违背"轻" |
| C 独立置顶小窗 | 不挂任务栏 | 实现最简单 | 挡内容，不像系统组件 |

A 的细节：
- 每个设备一个图标（鼠标/耳机/键盘各一），图标 = 设备类型字形 + 百分比；≤15% 变红，充电显示 ⚡
- 悬停 tooltip 列出所有设备详情（名称 / 连接方式 / 电量）
- 低电量用气泡通知（`NIF_INFO`）
- 右键菜单只 3 项：低电量阈值 ▸ / 开机自启 / 退出

### 3.3 轮询策略

- 默认 30 秒轮询一次（原版约每秒）；`RegisterDeviceNotification` 监听 HID 插拔，插上立即读一次
- 每次轮询先 `EnumHid()`，只打开注册表中 VID 匹配的设备，其它一律不碰
- 单设备超时 ≤ 500 ms，轮询线程独立于 UI 线程
- 延用原版规则：只读、精确匹配 VID/PID、必带超时

### 3.4 配置

`WirelessBatteryLite.ini`（exe 同目录，无则用默认值）：

```ini
[poll]
interval_sec=30
[alert]
low_percent=15
[ui]
icons=per_device        ; per_device | lowest_only
```

## 4. 实施步骤

| # | 步骤 | 产出 | 验收 |
|---|---|---|---|
| 1 | 搭骨架：原仓库 clone 到 `upstream/` 作参考，新建 Lite 工程，`build.bat` 跑通空托盘 | 能显示空图标的 exe | 编译零警告，exe < 100 KB |
| 2 | 搬 `hid.h/.cpp` + `DeviceStatus`，实现 `--list` | 命令行能列出本机 HID 设备 | 与原版 `--list` 输出一致 |
| 3 | 移植首批设备驱动 + 驱动注册表 | 你的每个设备都能读出电量 | 读数与厂商软件一致 |
| 4 | tray.cpp：图标绘制、tooltip、气泡、菜单 | 完整托盘显示 | 低电量变红并弹气泡 |
| 5 | poller：定时器 + 插拔通知 + 线程 | 自动刷新 | 拔插后 ≤ 2 s 更新 |
| 6 | config.cpp + ini | 可调阈值 / 间隔 | 改配置重启生效 |
| 7 | 收尾：README、`-Os -s -static`、GitHub Actions 发 release | v0.1.0 | 内存 < 3 MB，源码 ≤ 1500 行 |

每步可独立编译运行，出问题直接回退到上一步。

## 5. 许可证注意

原仓库是 **GPL-3.0**：直接复用其代码（`hid.cpp`、驱动）的项目必须同样以 GPL-3.0 开源。个人使用或公开开源都没问题；如果打算闭源发布，需要只参考协议文档自行重写，不能复制代码。

## 6. 已确认的决定

1. 设备：ATK、迈从、WOB Rainy75、Kizz、RK、罗技、雷蛇 → 驱动按此保留（Kizz 暂无协议资料，走通用兜底）
2. 显示方案 A（托盘图标）
3. 仅简体中文
4. 开机自启做成托盘菜单开关（默认关）

## 7. 实施记录（2026-12-02）

| 项 | 计划 | 实际 |
|---|---|---|
| 编译器 | MinGW（build.bat） | **MSVC**（本机无 MinGW，有 VS 2026）；build.bat 不依赖 vcvars64，纯磁盘推导路径 |
| 新写代码 | ≤ 1500 行 | **1489 行**（main / tray / poller / config / 注册表 / 3 个新驱动）；另 ~2000 行从上游原样搬来的驱动 |
| 体积 | ≤ 150 KB | 465 KB（MSVC 静态 CRT 占大头；上游 MinGW -Os 350 KB 但代码多 3 倍） |
| 内存 | < 3 MB | 私有 ~4 MB（原版同机工作集 125 MB） |
| 驱动 | 3–5 个 | 12 个文件：ATK 鼠标 ×2、Evision 键盘、AULA/迈从键盘、Kysona、迈从 ×3、RK、罗技、雷蛇 + 通用兜底 |

**Rainy75 支持过程**（原版不显示的根因与解法）：

- 根因：Rainy75 和 ATK V75X 共用 Evision 协议（VID 320F，接收器 PID 5088 / 有线 5055，集合 FF1C:0092，report 04，命令 1A）。上游 `atk_keyboard.cpp` 要求产品名精确等于 "ATK V75X 2.4G Dongle"，而 Rainy75 接收器自称 "Wireless Gaming Keyboard"，被跳过。
- 解法：新驱动 `evision_keyboard.cpp`，按集合签名匹配，按名字区分 ATK / Rainy 两种请求帧变体。Rainy 请求 `04 20 00 1A 06 00 00 00`（来自官方 Rainy75 RGB 驱动静态分析），回包 `[8]` = 电量、`[9]` = 充电。
- 实测时序：2.4G 下第一帧请求通常无回包，后续重发在 4–7 秒后应答；用 15 秒窗口 + 1.5 秒重发，首个有效帧即返回。
- 防干扰：发送前等 300 ms 无键鼠输入（避开正在打字），但最多等 3 秒就照常发，否则用户活跃时永远问不到。
- 本机验证：`--poll` → `WOB Rainy75 · 2.4 GHz receiver · 86%`，整轮 4.5 秒。

**遗留 / 下一步**

- Kizz 键盘：没有协议资料，插上后跑 `--list` + `--poll` 看走哪个兜底；要专用驱动需要抓包或逆向网页驱动
- Rainy75 蓝牙模式未验证（理论走 Windows 自带蓝牙电量兜底）
- 托盘图标需用户手动从溢出菜单拖到任务栏（Windows 规则，程序无法代劳）
- 可选：`src/hid.cpp` 等 2000 行上游驱动若继续瘦身，可按用户实际设备再砍

**追加（同日）：任务栏文字条 + 选择显示器**

用户希望保留原版"状态栏显示电量"的观感，并能选在哪块显示器上显示。新增 `src/taskbar.{h,cpp}`（约 750 行）：

- 机制沿用上游 `widget.cpp`：分层子窗口（`WS_EX_LAYERED` + `WS_CHILD`）挂在资源管理器的任务栏窗口下——主屏 `Shell_TrayWnd`、副屏每块一个 `Shell_SecondaryTrayWnd`。每条用 GDI 把「Segoe Fluent Icons 设备图标 + 电量数字」画成 alpha（字体/字号与原版一致：Segoe UI Variable Text 13px、图标 16px、闪电 11px）。
- 定位：主屏贴 `TrayNotifyWnd` 左缘并让开小组件按钮；副屏用 UIA 测到的时钟左缘，且不压到任务按钮。UIA 调用跑在独立线程（在 UI 线程调用会和资源管理器互相等待而死锁）。
- 显示器选择：`[taskbar] show = all | main | <显示器 ID>`，菜单里列出正在显示任务栏的副屏；选中的显示器没接时退回主屏。
- 踩坑：**exe 必须带声明 Win10/11 supportedOS 的清单**，否则系统按旧版程序对待，分层子窗口创建直接失败（返回空、错误码 0）。`res/app.manifest` 已补。
- 踩坑：任何在非消息循环线程里创建这些子窗口又 `Sleep` 的代码（如 `--status`）会让资源管理器卡住，必须边等边泵消息。
- 同机验证（`--status`）：Win11 25H2 双屏 150%，主屏条可见在托盘左侧，副屏条可见在时钟左侧。

**追加（2026-12-03）：迈从 G7**

`--poll` 对插着的 G7 没反应：接收器是 `A8A5:2255`，产品名 "MCHOSE G7"，三个迈从驱动都不认识这个 VID。它是和 AJAZZ AJ139 V2 MC 等共用的方案，上游 `misc_mice.cpp` 有现成的 `PollAjazzAj139`，裁剪时没搬过来。

- 协议：集合 `FF01:0010`，64 字节无编号报文，请求 `55 30 A5 2E 2E`，回包 `AA 30 A5 2E 0A 00 00 00 <电量> <充电>`。两个来源对校验字节说法不一（2E / 0B+01 01），G7 实测两种都答，30–190 ms。
- 新增 `src/drivers/ajazz_aj139.cpp`，挂在 `PollMchoseModern` 之后。本机验证：`MCHOSE G7 · 2.4 GHz receiver · 46%`。
- 顺带：`--poll` 没结果时会列出"有厂商集合但没读数"的候选设备，以后加设备先看它。
