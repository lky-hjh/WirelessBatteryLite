#pragma once
#include <windows.h>

#include <string>

struct Config;  // config.h

namespace tray {
// Posted to the tray window when the exe is launched again while it is already running: shows the menu.
constexpr UINT kMsgShowMenu = WM_APP + 3;
constexpr wchar_t kWindowClass[] = L"WirelessBatteryLiteTray";
// Creates the hidden window and the tray icons, polls in the background, runs until Exit is chosen.
int Run(Config& cfg);
// Diagnostics for `--icon-test`: sample icons as a BMP.
bool RenderTest(const std::wstring& path);
}
