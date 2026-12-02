#pragma once
#include <windows.h>

#include <string>
#include <vector>

struct DeviceStatus;

// The battery levels as text inside the taskbar, left of the clock, like the original project. One
// strip window per taskbar (the main one and one per secondary monitor); which ones is up to the user.
namespace taskbar {

constexpr UINT kMsgClick = WM_APP + 4;  // posted to the owner window when a strip is clicked

struct MonitorOption {
    std::wstring id;     // what [taskbar] show = stores
    std::wstring label;  // "显示器 2（右侧）"
};

void Init(HINSTANCE inst, HWND owner);
void Destroy();
bool Alive();
void SetTheme(bool light);
// The devices to show (already filtered and renamed by the tray); painted only when something changed.
void SetItems(const std::vector<DeviceStatus>& items, int lowPercent);
void SetMonitorChoice(const std::wstring& choice);  // "all", "main" or a monitor id
std::vector<MonitorOption> Monitors();  // the secondary monitors that currently show a taskbar
int MonitorCount();                    // every connected monitor, taskbar or not
void Sync();  // call about once a second and on display changes: new or gone taskbars, Explorer restart

// Diagnostics: paints sample strips over dark and light taskbar colours into a 24-bit BMP.
bool RenderTest(const std::wstring& path);
// Diagnostics (`--status`): one sync with sample content in this process, then what was placed where.
std::wstring DebugText();

}  // namespace taskbar
