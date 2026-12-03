[![build](https://github.com/lky-hjh/WirelessBatteryLite/actions/workflows/build.yml/badge.svg)](https://github.com/lky-hjh/WirelessBatteryLite/actions/workflows/build.yml) [![License: GPL-3.0-or-later](https://img.shields.io/badge/License-GPL--3.0--or--later-blue.svg)](LICENSE)

# WirelessBattery Lite

**下载**：[Releases](https://github.com/lky-hjh/WirelessBatteryLite/releases/latest) 里的单个 `WirelessBatteryLite.exe`，放到当前用户可写的目录双击即可，不需要安装。

Windows 10/11 小程序：显示无线鼠标 / 键盘 / 耳机的电量。可以显示在系统托盘（每设备一个图标），
也可以像原版一样显示在任务栏里（时钟左边的「图标 + 电量」），并且可以选在哪块显示器的任务栏上显示。
纯 C++17 + Win32，无运行时依赖，不需要厂商驱动软件。

是 [whfy2003/Wireless-Device-Battery-Monitor-Multi-language-ver-](https://github.com/whfy2003/Wireless-Device-Battery-Monitor-Multi-language-ver-)（GPL-3.0）的精简版，设计见 `docs/LITE_PLAN.md`。

## 功能

- **任务栏文字条**（Win11）：时钟左边显示「键盘图标 86% · 鼠标图标 60%」，低电量红色、充电蓝色带闪电；点它弹出菜单
- **选择显示器**：所有显示器的任务栏 / 仅主显示器 / 指定某一台
- 托盘图标显示电量数字（可以关掉只留任务栏条），悬停看详情，低电量气泡提醒
- 30 秒轮询 + 设备插拔即时刷新；设备休眠后保留最后读数
- 单 exe 便携，配置是 exe 同目录的一个 ini

## 支持的设备

| 品牌 | 型号 / 连接 | 协议 |
|---|---|---|
| ATK / VXE | 鼠标（NK NANO dongle 等 373B 接收器）、VXE Dragonfly R1 | Kysona report-08 |
| ATK | V75X 键盘（接收器 320F:5088 / 有线 320F:5055） | Evision report 04 |
| **WOB** | **Rainy75 键盘（接收器 320F:5088 / 有线 320F:5055）** | Evision report 04，命令 1A |
| 迈从 MCHOSE | L7 / M7 / A7 / K7 系列鼠标，G3 V2，K7 V2 Ultra+；K99 V2 / G75 Pro / X75 等键盘 | 厂商 feature report |
| **迈从 MCHOSE** | **G7 鼠标（接收器 A8A5:2255）**；同 PID 的 AJAZZ AJ139 V2 MC 等 | 55 30 A5 状态查询 |
| RK | MG6 Pro（接收器 2E3C:00A6 / 00E6，有线 00A5 / 00E5） | QiWang |
| 罗技 | Unifying / Bolt / Lightspeed / 蓝牙 / 有线鼠标键盘 | HID++ 1.0 / 2.0 |
| 雷蛇 | 无线鼠标键盘 | feature report |
| 通用 | 标准 HID 电量（usage page 06）、Windows 已知电量的蓝牙设备 | 兜底 |

**Rainy75 注意**：2.4G 模式下接收器每 5 秒轮询一次键盘，一次查询要等 4–8 秒才有回包，所以程序**每 10 分钟才问一次**（有线模式每 30 秒）。发送前会避开正在打字的时刻。蓝牙模式暂不支持。

## 构建

需要 Visual Studio 的"使用 C++ 的桌面开发"工作负载（MSVC x64 + Windows SDK）。不需要 MinGW。

```
build.bat
```

产物 `WirelessBatteryLite.exe`。脚本用 vswhere 定位工具链，再按目录推导 include/lib 路径，不依赖 vcvars64.bat。

## 命令行

| 命令 | 说明 |
|---|---|
| `WirelessBatteryLite.exe` | 启动托盘程序 |
| `--list` | 列出所有 HID 集合（VID:PID、接口、usage page、报文长度），加新设备用 |
| `--poll` | 对所有支持的设备轮询一次并打印 |
| `--probe` | 对 Evision 键盘（ATK V75X / Rainy75）做一次原始电量查询，逐帧打印 |
| `--icon-test [文件.bmp]` | 渲染示例托盘图标和任务栏文字条到 BMP |
| `--status` | 诊断任务栏条：测到的显示器、时钟 / 任务按钮位置，每条状态栏条放在哪、是否可见 |
| `--quit` | 退出正在运行的托盘程序 |

## 任务栏显示

- 只支持 **Windows 11**（Win10 的任务栏是另一套结构，没做；Win10 上仍可用托盘图标）。
- 要显示在副屏：先在 Windows 设置 → 个性化 → 任务栏里开启「在所有显示器上显示任务栏」，托盘菜单的「任务栏显示位置」里才会列出那台显示器。
- 选了某台显示器但它此时没接：自动退回主显示器显示，不会消失。
- 任务栏左对齐且开很多窗口时，如果文字条的位置被任务按钮占住，副屏上会暂时隐藏（宁可不显示也不遮挡）。
- 挂了小组件（天气）按钮时文字条会自动让开它。
- 资源管理器重启后会自动重新挂上。

## 配置 `WirelessBatteryLite.ini`

首次启动时在 exe 同目录自动生成（exe 可以单独拷走运行；目录不可写时放到 `%APPDATA%\WirelessBatteryLite\`）；托盘菜单「打开配置文件」可直接打开，改动在重启程序后生效。

```ini
[poll]
interval_sec=30         ; 轮询间隔（秒）
[alert]
low_percent=15          ; 低电量阈值
balloons=1              ; 低电量气泡
[ui]
icons=per_device        ; per_device = 每设备一个图标；lowest_only = 只显示电量最低的
tray_icons=1            ; 1 = 托盘图标也显示；0 = 只在任务栏显示
[names]
320F:5088=WOB Rainy75   ; 按 "VID:PID" 改名（--poll 可查）；写空值恢复驱动默认名
[devices]
hide=046D:C52B          ; 不显示的设备，逗号分隔
[taskbar]
show=all                ; all = 所有显示器；main = 仅主显示器；显示器 ID（用托盘菜单选）
```

托盘右键菜单也能改阈值 / 只显示最低 / 任务栏显示位置 / 开机自启 / 打开配置。

## 添加新设备

1. 插上设备，运行 `--list` 找到 VID:PID 和 vendor-defined 集合（usage page `FFxx`）的报文长度
2. 找协议：上游仓库 `CONTRIBUTING.md`、HeadsetControl、Solaar、OpenRazer、厂商网页驱动的 WebHID 逆向项目
3. 在 `src/drivers/` 新建驱动（参考 `evision_keyboard.cpp`，几十行即可），在 `drivers.h` 声明、`registry.cpp` 调用
4. 规则：**只读**、精确匹配 VID:PID 或专用集合、每次读写必须带超时

## 贡献

提 PR 前请看 [CONTRIBUTING.md](CONTRIBUTING.md)。编译只需 `build.bat`；CI 每次推送都会编译并跑冒烟测试。

## 许可证与致谢

GPL-3.0-or-later（继承自上游项目）。`src/hid.*`、各厂商驱动、`res/app.ico` 均来自上游，在此致谢。

### 来源与修改说明

本项目派生自 whfy2003/Wireless-Device-Battery-Monitor-Multi-language-ver-（GPL-3.0-or-later，它是 krisgfx9/Wireless-Device-Battery-Monitor 的 fork；原仓库已删除），基于其提交 `285d642`（v1.0.8，2026-11-18），于 2026-12 起修改而来。各文件情况：

| 文件 | 相对上游 |
|---|---|
| `src/hid.cpp`、`src/platform_compat.h`、`src/drivers/{aula,generic,logitech,mchose,mchose_g3,mchose_modern,razer,royal_kludge}.cpp`、`res/app.ico` | 原样使用 |
| `src/hid.h` | 小幅修改 |
| `src/main.cpp`、`src/drivers/drivers.h`、`res/app.rc`、`res/app.manifest` | 基于上游文件重写 |
| `src/drivers/kysona.cpp`、`src/drivers/atk_bitmouse.cpp` | 裁剪修改（只保留 ATK 接收器相关部分） |
| `src/drivers/ajazz_aj139.cpp` | 裁剪修改（取自上游 `misc_mice.cpp` 的 `PollAjazzAj139`；名称改用设备自己的产品字符串，先试上次成功的请求变体） |
| `src/tray.*`、`src/taskbar.*` | 新写；`taskbar.cpp` 的挂载机制参考上游 `widget.cpp` |
| 其余文件（`config.*`、`poller.*`、`device.h`、`bmp.h`、`registry.cpp`、`evision_keyboard.cpp`） | 新增 |

与上游相比的取舍：去掉多语言、安装包、Linux 支持、HeadsetControl 集成和品牌主题，新增 ATK 鼠标 / ATK V75X / WOB Rainy75 驱动，见 `docs/LITE_PLAN.md`。本项目与上游作者无关联，未获得其背书。

- [whfy2003/Wireless-Device-Battery-Monitor-Multi-language-ver-](https://github.com/whfy2003/Wireless-Device-Battery-Monitor-Multi-language-ver-) — 上游项目
- [zzixxxx/Rainy75Desktop](https://github.com/zzixxxx/Rainy75Desktop) — Rainy75 电量查询协议参考
- [HeyOkay/HaloBattery](https://github.com/HeyOkay/HaloBattery) — ATK V75X 键盘协议参考
