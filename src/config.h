#pragma once
// One portable ini next to the exe. Every key is optional; missing keys use the defaults below.
#include <map>
#include <set>
#include <string>

struct Config {
    int intervalSec = 30;     // [poll] interval_sec
    int lowPercent = 15;      // [alert] low_percent
    bool lowestOnly = false;   // [ui] icons = per_device | lowest_only
    bool balloons = true;      // [alert] balloons = 1 | 0
    // [names] 320F:5088 = WOB Rainy75. The two below are the built-in defaults for the devices this
    // build was made for; an ini entry overrides them and an empty value removes them.
    std::map<std::wstring, std::wstring> names = {{L"320F:5088", L"WOB Rainy75"}, {L"373B:10C9", L"ATK 鼠标"}};
    std::set<std::wstring> hidden;               // [devices] hide = VID:PID, VID:PID
    std::wstring taskbar = L"all";               // [taskbar] show = all | main | a monitor id
    bool trayIcons = true;                      // [ui] tray_icons = 1 | 0 (0: only the taskbar strip)

    std::wstring path;  // where it was loaded from (exe directory)

    // create = write the documented file first when it does not exist yet (the tray app does; the command-line
    // tools only read).
    static Config Load(bool create = true);
    bool Save() const;

    // "VID:PID" (uppercase hex) for a device, the key used by [names] and [devices] hide.
    static std::wstring IdOf(const struct DeviceStatus& d);
};
