// System tray: one icon per device, drawn as text (the battery percentage) with GDI and shown through
// Shell_NotifyIcon. Low = red, charging = blue, sleeping = dimmed. No taskbar child window, no UIA.
#include <windows.h>
#include <dbt.h>
#include <shellapi.h>
#include <windowsx.h>

#include <cstdio>
#include <map>

#include "tray.h"

#include "config.h"
#include "drivers/drivers.h"
#include "poller.h"
#include "taskbar.h"

namespace {

constexpr UINT kMsgTray = WM_APP + 2;  // tray icon callback (legacy form: lParam = mouse message)
constexpr UINT kMenuFirst = WM_APP + 10;
enum {
    kIdRefresh = 0,      kIdLowestOnly, kIdBalloons, kIdAutostart, kIdOpenConfig, kIdExit,
    kIdTrayIcons,        kIdLowBase = 100,
    kIdMonitorBase = 1000  // +0 all taskbars, +1 main only, +2.. one monitor each (g_monitorIds)
};
constexpr UINT_PTR kTimerStrip = 1;

HINSTANCE g_inst = nullptr;
HWND g_wnd = nullptr;
Config* g_cfg = nullptr;
Poller g_poller;
UINT g_taskbarCreated = 0;

struct Icon {
    UINT id = 0;
    std::wstring key;
    std::wstring tip;
    HICON icon = nullptr;
    int percent = -2;  // what was last drawn (-2 = nothing yet)
    int flags = -1;    // charging/asleep state when last drawn
    int color = -1;    // theme / colour when last drawn
};
std::vector<Icon> g_icons;
std::map<std::wstring, int> g_alerted;  // key -> percent when the low-battery balloon was last shown

bool g_lightTheme = false;
std::vector<DeviceStatus> g_devices;  // last poll, for the menu and the tooltip
std::vector<std::wstring> g_monitorIds;  // the menu's "状态栏显示" entries, in menu-id order
bool g_stripAlive = false;               // whether a taskbar strip was visible at the last sync

HICON g_appIcon = nullptr;

bool ReadLightTheme() {
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS)
        return false;
    return v != 0;
}

UINT StableId(const std::wstring& key) {
    unsigned h = 2166136261u;
    for (wchar_t c : key) {
        h ^= (unsigned)c;
        h *= 16777619u;
    }
    return (h % 0x7FFFFFF0u) + 1;  // never 0, never the app icon id range
}

// Renders `text` into a premultiplied 32-bit icon. GDI writes the glyph coverage into the colour
// channels; the alpha channel is derived from it afterwards (GDI itself leaves alpha at 0).
HICON MakeTextIcon(int size, const std::wstring& text, COLORREF color, BYTE alphaScale) {
    HDC screen = GetDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* raw = nullptr;
    HBITMAP maskDib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &raw, nullptr, 0);
    if (!maskDib) {
        ReleaseDC(nullptr, screen);
        return nullptr;
    }
    HDC dc = CreateCompatibleDC(screen);
    HGDIOBJ oldBmp = SelectObject(dc, maskDib);
    memset(raw, 0, (size_t)size * size * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkColor(dc, RGB(0, 0, 0));

    // Largest font height that fits the text into the square.
    std::wstring label = text;
    HFONT font = nullptr;
    for (int h = size - 1; h >= 5; h--) {
        if (font) DeleteObject(font);
        font = CreateFontW(-h, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(dc, font);
        SIZE sz{};
        GetTextExtentPoint32W(dc, label.c_str(), (int)label.size(), &sz);
        if (sz.cx <= size && sz.cy <= size) {
            int x = (size - sz.cx) / 2, y = (size - sz.cy) / 2;
            TextOutW(dc, x, y, label.c_str(), (int)label.size());
            GdiFlush();
            SelectObject(dc, oldFont);
            break;
        }
        SelectObject(dc, oldFont);
        if (label.size() > 1 && label.back() == L'%') {
            label.pop_back();  // no room for the percent sign at this size
            h++;               // try the same height again with the shorter label
        }
    }
    if (font) DeleteObject(font);
    SelectObject(dc, oldBmp);

    // Colour + alpha from the coverage.
    BYTE cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    BYTE* p = (BYTE*)raw;
    for (int i = 0; i < size * size; i++) {
        // anti-aliased white text on black: the three channels carry the coverage
        BYTE cov = (BYTE)((p[0] + p[1] + p[2]) / 3);
        BYTE a = (BYTE)((cov * alphaScale) / 255);
        p[0] = (BYTE)(cb * a / 255);
        p[1] = (BYTE)(cg * a / 255);
        p[2] = (BYTE)(cr * a / 255);
        p[3] = a;
        p += 4;
    }
    DeleteDC(dc);

    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);  // all zero: alpha decides everything
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = maskDib;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(maskDib);
    ReleaseDC(nullptr, screen);
    return icon;
}

int IconSize() {
    UINT dpi = GetDpiForSystem();
    return GetSystemMetricsForDpi(SM_CXSMICON, dpi);
}

std::wstring TipFor(const DeviceStatus& d) {
    std::wstring pct = d.percent < 0 ? (d.levelText.empty() ? L"--" : d.levelText) : std::to_wstring(d.percent) + L"%";
    std::wstring s = d.name + L" | " + d.via + L" | " + pct;
    if (d.charging) s += L" (charging)";
    if (d.asleep) s += L" (sleeping)";
    if (!d.detail.empty()) s += L" | " + d.detail;
    return s.substr(0, 120);
}

void DrawTrayIcon(Icon& ic, const DeviceStatus& d) {
    int flags = (d.charging ? 1 : 0) | (d.asleep ? 2 : 0);
    int state = g_lightTheme ? 10 : 0;
    state |= d.percent >= 0 && d.percent < g_cfg->lowPercent && !d.charging ? 100 : 0;
    if (ic.icon && ic.percent == d.percent && ic.flags == flags && ic.color == state) return;  // unchanged
    int size = IconSize();
    std::wstring text;
    int color = 0;
    COLORREF rgb;
    if (state & 100) {
        rgb = RGB(232, 17, 35);  // low: red on either theme
    } else if (d.charging) {
        rgb = RGB(0, 120, 215);  // charging: blue
    } else {
        rgb = g_lightTheme ? RGB(0, 0, 0) : RGB(255, 255, 255);
    }
    BYTE alpha = d.asleep ? 110 : 255;
    if (d.percent >= 0) {
        text = std::to_wstring(d.percent) + L"%";
    } else if (!d.levelText.empty()) {
        text = d.levelText;
    } else {
        text = L"--";
    }
    HICON made = MakeTextIcon(size, text, rgb, alpha);
    if (made) {
        if (ic.icon) DestroyIcon(ic.icon);
        ic.icon = made;
    }
    ic.percent = d.percent;
    ic.flags = flags;
    ic.color = state;
    ic.tip = TipFor(d);
}

void NotifyIcon(UINT msg, Icon& ic, UINT flags = NIF_ICON | NIF_TIP) {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof(n);
    n.hWnd = g_wnd;
    n.uID = ic.id;
    n.uFlags = flags | NIF_MESSAGE;
    n.uCallbackMessage = kMsgTray;
    n.hIcon = ic.icon ? ic.icon : g_appIcon;
    wcsncpy_s(n.szTip, ic.tip.c_str(), _TRUNCATE);  // a long name is cut, never an invalid-parameter crash
    Shell_NotifyIconW(msg, &n);
}

void Balloon(Icon& ic, const std::wstring& title, const std::wstring& text) {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof(n);
    n.hWnd = g_wnd;
    n.uID = ic.id;
    n.uFlags = NIF_INFO;
    wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
    n.dwInfoFlags = NIIF_WARNING;
    n.uTimeout = 10000;
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

void RemoveAllIcons() {
    for (auto& ic : g_icons) {
        NOTIFYICONDATAW n{};
        n.cbSize = sizeof(n);
        n.hWnd = g_wnd;
        n.uID = ic.id;
        Shell_NotifyIconW(NIM_DELETE, &n);
        if (ic.icon) DestroyIcon(ic.icon);
    }
    g_icons.clear();
}

void UpdateIcons(const std::vector<DeviceStatus>& devices) {
    g_devices = devices;
    // Apply the user's name overrides and ignore list.
    std::vector<DeviceStatus> shown;
    for (auto d : devices) {
        std::wstring id = Config::IdOf(d);
        if (g_cfg->hidden.count(id)) continue;
        auto it = g_cfg->names.find(id);
        if (it != g_cfg->names.end() && !it->second.empty()) d.name = it->second;
        shown.push_back(d);
    }
    if (g_cfg->lowestOnly && shown.size() > 1) {
        size_t best = 0;
        for (size_t i = 1; i < shown.size(); i++) {
            if (shown[i].percent < 0) continue;
            if (shown[best].percent < 0 || shown[i].percent < shown[best].percent) best = i;
        }
        std::vector<DeviceStatus> one{ shown[best] };
        shown = one;
    }

    // The taskbar strip always shows the devices; the tray icons are optional while it is up.
    taskbar::SetItems(shown, g_cfg->lowPercent);
    if (!g_cfg->trayIcons && taskbar::Alive()) {
        for (auto& old : g_icons) {
            NOTIFYICONDATAW n{};
            n.cbSize = sizeof(n);
            n.hWnd = g_wnd;
            n.uID = old.id;
            Shell_NotifyIconW(NIM_DELETE, &n);
            DestroyIcon(old.icon);
        }
        g_icons.clear();
        return;
    }

    std::vector<Icon> next;
    for (auto& d : shown) {
        Icon* prev = nullptr;
        for (auto& ic : g_icons)
            if (ic.key == d.key) prev = &ic;
        Icon ic;
        if (prev) {
            ic = *prev;  // keeps id and the old bitmap
            prev->icon = nullptr;  // ownership moved
        } else {
            ic.id = StableId(d.key);
        }
        ic.key = d.key;
        DrawTrayIcon(ic, d);
        if (!prev) {
            NotifyIcon(NIM_ADD, ic);
        } else {
            NotifyIcon(NIM_MODIFY, ic);
        }
        next.push_back(ic);
    }
    // Icons for devices that are gone.
    for (auto& old : g_icons) {
        if (old.icon) {
            NOTIFYICONDATAW n{};
            n.cbSize = sizeof(n);
            n.hWnd = g_wnd;
            n.uID = old.id;
            Shell_NotifyIconW(NIM_DELETE, &n);
            DestroyIcon(old.icon);
        }
    }
    g_icons = next;

    // Low battery balloons: once per crossing of the threshold.
    if (g_cfg->balloons) {
        for (auto& ic : g_icons) {
            const DeviceStatus* d = nullptr;
            for (auto& s : shown)
                if (s.key == ic.key) d = &s;
            if (!d) continue;
            if (d->percent >= 0 && d->percent < g_cfg->lowPercent && !d->charging) {
                // A device not seen before counts as "was fine": one that is already low when the app starts,
                // or after the threshold menu cleared the history, warns once as well.
                auto prev = g_alerted.find(ic.key);
                if (prev == g_alerted.end() || prev->second >= g_cfg->lowPercent) {
                    Balloon(ic, L"电量低", d->name.substr(0, 120) + L" 电量 " + std::to_wstring(d->percent) + L"%");
                }
                g_alerted[ic.key] = d->percent;
            } else {
                g_alerted[ic.key] = 101;
            }
        }
    }
}

void ReaddIcons() {
    for (auto& ic : g_icons) {
        ic.color = -1;  // force a redraw (DPI or theme may have changed)
        const DeviceStatus* d = nullptr;
        for (auto& s : g_devices)
            if (s.key == ic.key) d = &s;
        if (d) DrawTrayIcon(ic, *d);
        NotifyIcon(NIM_ADD, ic);
    }
}

bool AutostartEnabled() {
    wchar_t buf[MAX_PATH * 2];
    DWORD size = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"WirelessBatteryLite",
                        RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS;
}

void SetAutostart(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k) !=
        ERROR_SUCCESS)
        return;
    if (on) {
        wchar_t exe[MAX_PATH * 2], quoted[MAX_PATH * 4];
        GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
        swprintf(quoted, MAX_PATH * 4, L"\"%s\"", exe);
        RegSetValueExW(k, L"WirelessBatteryLite", 0, REG_SZ, (BYTE*)quoted, (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, L"WirelessBatteryLite");
    }
    RegCloseKey(k);
}

constexpr UINT Checked(bool on) { return on ? MF_CHECKED : 0; }

void ShowMenu() {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kIdRefresh, L"立即刷新");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | Checked(g_cfg->lowestOnly), kIdLowestOnly, L"只显示电量最低的设备");
    AppendMenuW(m, MF_STRING | Checked(g_cfg->balloons), kIdBalloons, L"低电量气泡通知");
    // While no strip is visible the icons are the only way to see the levels, so they stay on and the item says so
    // instead of looking stuck.
    bool stripUp = taskbar::Alive();
    bool iconsOn = g_cfg->trayIcons || !stripUp;
    AppendMenuW(m, MF_STRING | Checked(iconsOn) | (stripUp ? 0 : MF_DISABLED), kIdTrayIcons, L"托盘图标也显示电量");
    if (!stripUp) AppendMenuW(m, MF_STRING | MF_DISABLED, 0, L"    任务栏条不可见，图标保留");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // Which taskbars carry the battery strip.
    HMENU sub = CreateMenu();
    AppendMenuW(sub, MF_STRING | Checked(g_cfg->taskbar == L"all"), kIdMonitorBase, L"所有显示器的任务栏");
    AppendMenuW(sub, MF_STRING | Checked(g_cfg->taskbar == L"main"), kIdMonitorBase + 1, L"仅主显示器");
    std::vector<taskbar::MonitorOption> monitors = taskbar::Monitors();
    g_monitorIds.clear();
    if (!monitors.empty()) AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
    for (const auto& mo : monitors) {
        g_monitorIds.push_back(mo.id);
        AppendMenuW(sub, MF_STRING | Checked(g_cfg->taskbar == mo.id), kIdMonitorBase + 2 + (int)g_monitorIds.size() - 1,
                    (mo.label + L"的任务栏").c_str());
    }
    if (taskbar::MonitorCount() > (int)monitors.size() + 1)
        AppendMenuW(sub, MF_STRING | MF_DISABLED, 0, L"其他显示器：先在系统设置里开启“在所有显示器上显示任务栏”");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"任务栏显示位置");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU low = CreateMenu();
    for (int v : { 10, 15, 20, 30, 50 })
        AppendMenuW(low, MF_STRING | Checked(g_cfg->lowPercent == v), kIdLowBase + v, (std::to_wstring(v) + L" %").c_str());
    AppendMenuW(m, MF_POPUP, (UINT_PTR)low, L"低电量阈值");
    AppendMenuW(m, MF_STRING | Checked(AutostartEnabled()), kIdAutostart, L"开机自启");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kIdOpenConfig, L"打开配置文件");
    AppendMenuW(m, MF_STRING, kIdExit, L"退出");
    SetForegroundWindow(g_wnd);
    int cmd = TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (cmd == kIdRefresh) {
        g_poller.RequestNow();
    } else if (cmd == kIdLowestOnly) {
        g_cfg->lowestOnly = !g_cfg->lowestOnly;
        g_cfg->Save();
        RemoveAllIcons();  // rebuilt from the last poll, which also drops the icons of hidden devices
        UpdateIcons(g_devices);
    } else if (cmd == kIdBalloons) {
        g_cfg->balloons = !g_cfg->balloons;
        g_cfg->Save();
    } else if (cmd == kIdTrayIcons) {
        g_cfg->trayIcons = !g_cfg->trayIcons;
        g_cfg->Save();
        UpdateIcons(g_devices);  // removes or re-adds the icons
    } else if (cmd >= kIdMonitorBase) {
        int n = cmd - kIdMonitorBase;
        g_cfg->taskbar = n == 0 ? L"all" : n == 1 ? L"main" : g_monitorIds[n - 2];
        g_cfg->Save();
        taskbar::SetMonitorChoice(g_cfg->taskbar);
        g_stripAlive = taskbar::Alive();
        UpdateIcons(g_devices);
    } else if (cmd == kIdAutostart) {
        SetAutostart(!AutostartEnabled());
    } else if (cmd == kIdOpenConfig) {
        bool present = GetFileAttributesW(g_cfg->path.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (!present) present = g_cfg->Save();  // deleted meanwhile: put the documented default back
        if (!present) {
            MessageBoxW(g_wnd, (L"配置文件不存在，而且无法在下面这个位置创建（目录对当前用户只读）:\n" + g_cfg->path +
                               L"\n请把程序放到当前用户可写的目录，或给该目录添加修改权限。")
                            .c_str(),
                        L"WirelessBattery Lite", MB_OK | MB_ICONWARNING);
            return;
        }
        HINSTANCE h = ShellExecuteW(nullptr, nullptr, g_cfg->path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if ((INT_PTR)h <= 32) {  // e.g. no app is associated with .ini (31)
            MessageBoxW(g_wnd, (L"无法打开配置文件:\n" + g_cfg->path).c_str(), L"WirelessBattery Lite",
                        MB_OK | MB_ICONWARNING);
        }
    } else if (cmd >= kIdLowBase) {
        g_cfg->lowPercent = cmd - kIdLowBase;
        g_cfg->Save();
        g_alerted.clear();
        UpdateIcons(g_devices);
    } else if (cmd == kIdExit) {
        DestroyWindow(g_wnd);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case tray::kMsgShowMenu:
            ShowMenu();
            return 0;
        case taskbar::kMsgClick:
            ShowMenu();
            return 0;
        case WM_TIMER:
            if (wp == kTimerStrip) {
                taskbar::Sync();  // a monitor or its taskbar came or went, Explorer restarted
                bool alive = taskbar::Alive();
                if (alive != g_stripAlive) {  // the tray icons step in whenever no strip is visible
                    g_stripAlive = alive;
                    UpdateIcons(g_devices);
                }
            }
            return 0;
        case kMsgTray:
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) ShowMenu();
            return 0;
        case Poller::kMsgDone: {
            auto* devices = (std::vector<DeviceStatus>*)lp;
            if (!devices) return 0;
            UpdateIcons(*devices);
            delete devices;
            return 0;
        }
        case WM_DEVICECHANGE:
            if (wp == DBT_DEVICEREMOVECOMPLETE || wp == DBT_DEVICEARRIVAL) g_poller.RequestNow();
            return 0;
        case WM_SETTINGCHANGE:
            if (lp && wcscmp((wchar_t*)lp, L"ImmersiveColorSet") == 0) {
                g_lightTheme = ReadLightTheme();
                for (auto& ic : g_icons) ic.color = -1;
                taskbar::SetTheme(g_lightTheme);
                UpdateIcons(g_devices);
            }
            return 0;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE:
            for (auto& ic : g_icons) ic.color = -1;
            taskbar::Sync();
            taskbar::SetTheme(g_lightTheme);
            UpdateIcons(g_devices);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            if (msg == g_taskbarCreated) {
                ReaddIcons();
                taskbar::Sync();  // Explorer restarted: the strips were its child windows and must be made again
                return 0;
            }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

namespace tray {

// Diagnostics for `--icon-test`: renders sample icons at every tray size over dark and light taskbar
// colours, magnified, and writes them as a 24-bit BMP. Lets the text icon be checked without a tray.
bool RenderTest(const std::wstring& path) {
    const int sizes[] = { 16, 20, 24, 32 };
    const int scale = 6, pad = 6;
    struct Sample { const wchar_t* text; COLORREF color; BYTE alpha; };
    const Sample samples[] = {
        { L"93%", RGB(255, 255, 255), 255 }, { L"12%", RGB(232, 17, 35), 255 }, { L"100%", RGB(0, 120, 215), 255 },
        { L"86%", RGB(255, 255, 255), 110 }, { L"--", RGB(255, 255, 255), 255 },
    };
    const COLORREF bg[2] = { RGB(32, 32, 32), RGB(243, 243, 243) };
    int cellW = 32 * scale, cellH = 32 * scale;
    int cols = (int)(sizeof(sizes) / sizeof(sizes[0])), rows = (int)(sizeof(samples) / sizeof(samples[0])) * 2;
    int W = cols * (cellW + pad) + pad, H = rows * (cellH + pad) + pad;
    std::vector<BYTE> px((size_t)W * H * 3);
    for (int r = 0; r < rows; r++) {
        int theme = r % 2;
        const Sample& s = samples[r / 2];
        for (int c = 0; c < cols; c++) {
            int size = sizes[c];
            HICON ic = MakeTextIcon(size, s.text, theme ? RGB(0, 0, 0) : s.color, s.alpha);
            int ox = pad + c * (cellW + pad) + (cellW - size * scale) / 2;
            int oy = pad + r * (cellH + pad) + (cellH - size * scale) / 2;
            if (!ic) continue;
            // Read the icon back through its bitmap: DrawIconEx onto a DIB, blended over the background.
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = size;
            bi.bmiHeader.biHeight = -size;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            void* raw = nullptr;
            HDC screen = GetDC(nullptr);
            HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &raw, nullptr, 0);
            HDC dc = CreateCompatibleDC(screen);
            HGDIOBJ old = SelectObject(dc, dib);
            COLORREF b = bg[theme];
            HBRUSH br = CreateSolidBrush(b);
            RECT rc{ 0, 0, size, size };
            FillRect(dc, &rc, br);
            DrawIconEx(dc, 0, 0, ic, size, size, 0, nullptr, DI_NORMAL);
            GdiFlush();
            BYTE* p = (BYTE*)raw;
            for (int y = 0; y < size * scale; y++)
                for (int x = 0; x < size * scale; x++) {
                    BYTE* s2 = p + ((y / scale) * size + x / scale) * 4;  // top-down DIB
                    int X = ox + x, Y = oy + y;
                    BYTE* d = &px[((size_t)(H - 1 - Y) * W + X) * 3];
                    d[0] = s2[0]; d[1] = s2[1]; d[2] = s2[2];
                }
            DeleteObject(br);
            SelectObject(dc, old);
            DeleteDC(dc);
            DeleteObject(dib);
            ReleaseDC(nullptr, screen);
            DestroyIcon(ic);
        }
    }
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + (DWORD)px.size();
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih);
    ih.biWidth = W;
    ih.biHeight = H;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biCompression = BI_RGB;
    // rows are padded to 4 bytes
    int stride = (W * 3 + 3) & ~3;
    std::vector<BYTE> rowsb((size_t)stride * H);
    for (int y = 0; y < H; y++) memcpy(rowsb.data() + (size_t)y * stride, px.data() + (size_t)y * W * 3, (size_t)W * 3);
    fh.bfSize = fh.bfOffBits + (DWORD)rowsb.size();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    fwrite(rowsb.data(), 1, rowsb.size(), f);
    fclose(f);
    return true;
}

int Run(Config& cfg) {
    g_cfg = &cfg;
    g_inst = GetModuleHandleW(nullptr);
    g_lightTheme = ReadLightTheme();
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_appIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(1));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_inst;
    wc.lpszClassName = tray::kWindowClass;
    wc.hIcon = g_appIcon;
    RegisterClassExW(&wc);
    g_wnd = CreateWindowExW(0, wc.lpszClassName, L"WirelessBattery Lite", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr,
                            g_inst, nullptr);
    if (!g_wnd) return 1;

    // Wake up when a HID device is plugged in or unplugged.
    DEV_BROADCAST_DEVICEINTERFACE filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    HidD_GetHidGuid(&filter.dbcc_classguid);
    HDEVNOTIFY notify = RegisterDeviceNotificationW(g_wnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);

    g_poller.Start(g_wnd, cfg.intervalSec);
    taskbar::Init(g_inst, g_wnd);
    taskbar::SetTheme(g_lightTheme);
    taskbar::SetMonitorChoice(cfg.taskbar);  // creates the strips and starts the measure thread's work
    SetTimer(g_wnd, kTimerStrip, 1000, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    int rc = (int)msg.wParam;
    KillTimer(g_wnd, kTimerStrip);
    UnregisterDeviceNotification(notify);
    g_poller.Stop();
    taskbar::Destroy();
    // Drop any poll result that arrived after the window stopped processing messages.
    MSG m{};
    while (PeekMessageW(&m, g_wnd, Poller::kMsgDone, Poller::kMsgDone, PM_REMOVE)) delete (std::vector<DeviceStatus>*)m.lParam;
    for (auto& ic : g_icons) {
        NOTIFYICONDATAW n{};
        n.cbSize = sizeof(n);
        n.hWnd = g_wnd;
        n.uID = ic.id;
        Shell_NotifyIconW(NIM_DELETE, &n);
        if (ic.icon) DestroyIcon(ic.icon);
    }
    DestroyWindow(g_wnd);
    UnregisterClassW(wc.lpszClassName, g_inst);
    return rc;
}

}  // namespace
