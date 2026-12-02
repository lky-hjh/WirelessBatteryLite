#include "config.h"

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <sstream>

#include "device.h"
#include "hid.h"  // Hex4

namespace {

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::wstring ToUpper(const std::wstring& s) {
    std::wstring r = s;
    for (auto& ch : r) ch = towupper(ch);
    return r;
}

std::wstring ReadText(const std::wstring& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return L"";
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() >= 2 && (BYTE)bytes[0] == 0xFF && (BYTE)bytes[1] == 0xFE) {
        // UTF-16 LE with BOM (what Notepad writes by default for "Unicode")
        std::wstring w(bytes.size() / 2 - 1, L'\0');
        memcpy(w.data(), bytes.data() + 2, w.size() * sizeof(wchar_t));
        return w;
    }
    return Utf8ToWide(bytes);
}

std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? p : p.substr(0, slash + 1);
}

// The whole file, regenerated from the current values: the menu rewrites it without losing the comments.
std::wstring Render(const Config& c) {
    std::wostringstream f;
    f << LR"Ini(; WirelessBattery Lite 配置。放在 exe 同目录。所有项都可省略。
; [names] 用 "VID:PID" 给设备改名；VID:PID 可用 `WirelessBatteryLite.exe --poll` 查看.

[poll]
interval_sec=)Ini" << c.intervalSec << LR"Ini(

[alert]
; 低于这个百分比变红、弹气泡
low_percent=)Ini" << c.lowPercent << L"\nballoons=" << (c.balloons ? 1 : 0) << LR"Ini(

[ui]
; per_device = 每个设备一个托盘图标；lowest_only = 只显示电量最低的那个
icons=)Ini" << (c.lowestOnly ? L"lowest_only" : L"per_device") << LR"Ini(
; 1 = 托盘图标也显示电量；0 = 只在任务栏显示（点击任务栏上的数字可打开菜单）
tray_icons=)Ini" << (c.trayIcons ? 1 : 0) << LR"Ini(

[taskbar]
; 任务栏上的电量显示在哪块显示器的任务栏：all = 所有显示器；main = 仅主显示器；
; 其他显示器要先把系统设置里的"在所有显示器上显示任务栏"打开，再用托盘菜单选择（这里存的是显示器 ID）。
show=)Ini" << c.taskbar << LR"Ini(

[names]
; "VID:PID=名字" 可覆盖内置名称；写空值（VID:PID=）恢复驱动默认名
)Ini";
    if (c.names.empty()) {
        f << L"; 320F:5088=WOB Rainy75\n";
    } else {
        for (auto& n : c.names) f << n.first << L"=" << n.second << L"\n";
    }
    f << LR"Ini(
[devices]
; 不想显示的设备，逗号分隔
)Ini";
    if (c.hidden.empty()) {
        f << L"; hide=046D:C52B\n";
    } else {
        f << L"hide=";
        bool first = true;
        for (auto& h : c.hidden) {
            if (!first) f << L",";
            f << h;
            first = false;
        }
        f << L"\n";
    }
    return f.str();
}

bool WriteAll(const std::wstring& path, const std::wstring& text) {
    size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);  // no-op when it exists
    std::string utf8 = WideToUtf8(text);
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(utf8.data(), (std::streamsize)utf8.size());
    return (bool)out;
}

std::wstring AppDataPath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (!n || n >= sizeof(buf) / sizeof(buf[0])) return L"";
    return std::wstring(buf, n) + L"\\WirelessBatteryLite\\WirelessBatteryLite.ini";
}

}  // namespace

std::wstring Config::IdOf(const DeviceStatus& d) {
    if (!d.vid) return L"";
    return Hex4(d.vid) + L":" + Hex4(d.pid);
}

Config Config::Load(bool create) {
    Config cfg;
    cfg.path = ExePath() + L"WirelessBatteryLite.ini";
    bool existed = GetFileAttributesW(cfg.path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!existed && create && !cfg.Save()) {
        // The exe may sit in a directory this user cannot write to (e.g. created elevated, no Modify
        // grant): keep the exe portable everywhere else and keep the settings in %APPDATA% there.
        std::wstring roaming = AppDataPath();
        if (!roaming.empty()) {
            cfg.path = roaming;
            existed = GetFileAttributesW(roaming.c_str()) != INVALID_FILE_ATTRIBUTES;
            if (!existed) cfg.Save();
        }
    }
    std::wstring text = ReadText(cfg.path);
    std::wstring section;
    std::wistringstream in(text);
    std::wstring line;
    while (std::getline(in, line)) {
        std::wstring t = Trim(line);
        if (t.empty() || t[0] == L';' || t[0] == L'#') continue;
        for (const wchar_t* c : { L" ;", L"\t;", L" #", L"\t#" }) {  // an inline comment ("interval_sec=30 ; s")
            size_t at = t.find(c);
            if (at != std::wstring::npos) t = Trim(t.substr(0, at));
        }
        if (t.empty()) continue;
        if (t.front() == L'[' && t.back() == L']') {
            section = ToUpper(Trim(t.substr(1, t.size() - 2)));
            continue;
        }
        size_t eq = t.find(L'=');
        std::wstring key = eq == std::wstring::npos ? t : ToUpper(Trim(t.substr(0, eq)));
        std::wstring val = eq == std::wstring::npos ? L"" : Trim(t.substr(eq + 1));
        if (section == L"POLL" && key == L"INTERVAL_SEC") {
            int v = _wtoi(val.c_str());
            if (v >= 5 && v <= 3600) cfg.intervalSec = v;
        } else if (section == L"ALERT" && key == L"LOW_PERCENT") {
            int v = _wtoi(val.c_str());
            if (v >= 1 && v <= 99) cfg.lowPercent = v;
        } else if (section == L"ALERT" && key == L"BALLOONS") {
            cfg.balloons = val != L"0";
        } else if (section == L"UI" && key == L"ICONS") {
            cfg.lowestOnly = ToUpper(val) == L"LOWEST_ONLY";
        } else if (section == L"TASKBAR" && key == L"SHOW") {
            if (!val.empty()) cfg.taskbar = val;
        } else if (section == L"UI" && key == L"TRAY_ICONS") {
            cfg.trayIcons = val != L"0";
        } else if (section == L"NAMES" && eq != std::wstring::npos) {
            // an entry overrides the built-in name; an empty value puts the driver's own name back
            if (val.empty()) cfg.names.erase(ToUpper(key));
            else cfg.names[ToUpper(key)] = val;
        } else if (section == L"DEVICES" && key == L"HIDE") {
            std::wistringstream items(val);
            std::wstring id;
            while (std::getline(items, id, L',')) {
                std::wstring t2 = ToUpper(Trim(id));
                if (!t2.empty()) cfg.hidden.insert(t2);
            }
        }
    }
    return cfg;
}

bool Config::Save() const { return WriteAll(path, Render(*this)); }
