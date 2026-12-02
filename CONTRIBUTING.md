# 贡献指南

感谢你对 WirelessBattery Lite 感兴趣。这是一个纯 Win32 / C++17 的小工具，没有第三方依赖，改动尽量保持小而聚焦。

## 开发环境

- Windows 10/11
- Visual Studio（"使用 C++ 的桌面开发"工作负载：MSVC x64 + Windows SDK）
- 直接运行 `build.bat` 即可编译出 `WirelessBatteryLite.exe`，不需要 vcvars64，也不需要 MinGW

## 提交改动

1. Fork 并新建分支，从 `main` 切出
2. 改完后本地跑一遍 `build.bat`，确认编译通过；涉及设备的改动请用 `--list` / `--poll` / `--probe` 实测
3. 提交 Pull Request，说明改了什么、在什么设备上验证过（型号 + 连接方式：接收器 / 有线 / 蓝牙）

CI 会在 `windows-latest` 上编译一次并跑 `--icon-test` 冒烟测试，PR 合并前需要通过。

## 新增设备驱动

流程见 README 的「添加新设备」。要点：

- **只读**：不要向设备写入任何会改变其状态的数据（DPI、回报率、灯光等）
- **精确匹配** VID:PID 或专用的 vendor-defined 集合（usage page `FFxx`），不要宽松匹配
- 每次 HID 读写**必须带超时**，并且不能阻塞 UI 线程
- 新驱动在 `src/drivers/drivers.h` 声明、`src/drivers/registry.cpp` 按顺序调用；可能长时间阻塞的驱动放在最后

## 报告问题

请附上：设备型号与连接方式、Windows 版本，以及 `WirelessBatteryLite.exe --list` 和 `--poll` 的输出。

## 许可证

贡献内容视为以 GPL-3.0-or-later 授权（与仓库现有许可证一致）。
