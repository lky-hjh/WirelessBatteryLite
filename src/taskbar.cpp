// The battery levels as a strip inside the taskbar, left of the clock, as the original project does
// (upstream widget.cpp, GPL-3.0). Each strip is a layered child window of one of Explorer's taskbar
// windows: Shell_TrayWnd on the main monitor, one Shell_SecondaryTrayWnd per other monitor (present
// only when Windows is set to show the taskbar on all displays). Windows 11's taskbar is a XAML island
// with no child windows for the clock, the task buttons or the Widgets button, so their positions come
// from UI Automation. Those calls wait for Explorer's UI thread, which in turn waits for our UI thread
// whenever it lays out or sends input to our child window; calling UIA from the UI thread would
// deadlock both, so the lookups run on a thread of their own and the UI thread only reads the results.
#include "taskbar.h"

#include <dbt.h>
#include <uiautomation.h>

#include <algorithm>
#include <climits>
#include <atomic>
#include <cstdarg>
#include <mutex>

#include "bmp.h"
#include "device.h"

namespace {

constexpr const wchar_t* kClass = L"WirelessBatteryLiteStrip";

struct Strip {
    HWND bar = nullptr;    // the taskbar window this strip is a child of
    HWND wnd = nullptr;
    bool primary = false;
    SIZE size{};
    int dpi = 0;
    int lastLeft = INT_MIN;  // client x it was last placed at; INT_MIN = hidden
};

std::vector<Strip> g_strips;
std::vector<DeviceStatus> g_items;
std::wstring g_signature;  // what was last painted
bool g_light = false;
std::wstring g_choice = L"all";

// What the measure thread last reported, for the taskbars it was asked about (all guarded by g_lock).
struct Span {
    HWND bar = nullptr;
    bool measured = false;
    bool hasClock = false;
    int clockLeft = 0;   // screen x
    bool hasTasks = false;
    int tasksRight = 0;  // screen x: right edge of the last task button left of the clock
};
std::mutex g_lock;
HWND g_primary = nullptr;  // primary taskbar to read the Widgets button from (none = null)
std::vector<HWND> g_bars;  // secondary taskbars to measure
RECT g_widgets{};          // the Widgets button on g_primary (screen), empty = unknown
std::vector<Span> g_spans;
HANDLE g_wake = nullptr;   // auto-reset: wakes the measure thread early
HANDLE g_thread = nullptr; // the measure thread, kept so Destroy can wait for it
std::atomic<bool> g_quit{ false };
DWORD g_createError = 0;   // why the last CreateWindowExW failed (diagnostics)
std::atomic<int> g_passes{ 0};  // measure thread loops completed (diagnostics)
std::atomic<long> g_uiaHr{ 0};   // IUIAutomation creation result (diagnostics)
HINSTANCE g_inst = nullptr;
HWND g_owner = nullptr;

int Dpi(HWND bar) {
    UINT d = bar ? GetDpiForWindow(bar) : 0;
    return d ? (int)d : 96;
}
int Px(HWND bar, int v) { return MulDiv(v, Dpi(bar), 96); }

bool IsXamlTaskbar(HWND bar) {  // Windows 11 (Windows 10's taskbar is not supported by the strip)
    return FindWindowExW(bar, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr) != nullptr;
}

std::vector<HWND> SecondaryTaskbars() {
    std::vector<HWND> out;
    for (HWND t = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); t;
         t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr)) {
        RECT r{};
        if (IsWindowVisible(t) && GetWindowRect(t, &r) && r.right - r.left > r.bottom - r.top) out.push_back(t);  // horizontal only
    }
    return out;
}

// A monitor's lasting identity: its device interface name, which survives reboots, Explorer restarts and
// Windows renumbering the displays (falls back to "\\.\DISPLAYn").
std::wstring MonitorId(HWND bar) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromWindow(bar, MONITOR_DEFAULTTONULL);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return L"";
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME) && dd.DeviceID[0]) return dd.DeviceID;
    return mi.szDevice;
}

int MonitorNumber(HWND bar) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    std::wstring dev = mi.szDevice;
    size_t d = dev.find(L"DISPLAY");
    return d == std::wstring::npos ? 0 : _wtoi(dev.c_str() + d + 7);
}

// "显示器 2（右侧）": the number Windows gives the display and where it sits next to the main one.
std::wstring MonitorLabel(HWND bar) {
    MONITORINFOEXW mi{}, pm{};
    mi.cbSize = pm.cbSize = sizeof(MONITORINFOEXW);
    HMONITOR mon = MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &mi)) return L"其他显示器";
    std::wstring label = L"显示器 " + std::to_wstring(MonitorNumber(bar));
    POINT origin{ 0, 0 };
    if (GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &pm)) {
        int dx = (mi.rcMonitor.left + mi.rcMonitor.right - pm.rcMonitor.left - pm.rcMonitor.right) / 2;
        int dy = (mi.rcMonitor.top + mi.rcMonitor.bottom - pm.rcMonitor.top - pm.rcMonitor.bottom) / 2;
        if (dx || dy) label += std::wstring(L"（") + (abs(dx) >= abs(dy) ? (dx < 0 ? L"左侧" : L"右侧") : (dy < 0 ? L"上方" : L"下方")) + L"）";
    }
    return label;
}

// ---- UI Automation lookups (measure thread only) ----

IUIAutomationCondition* StringCondition(IUIAutomation* uia, PROPERTYID prop, const wchar_t* value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(value);
    IUIAutomationCondition* c = nullptr;
    if (v.bstrVal) uia->CreatePropertyCondition(prop, v, &c);
    VariantClear(&v);
    return c;
}

// Where a Windows 11 taskbar's clock and task buttons are.
Span MeasureSpan(IUIAutomation* uia, HWND bar) {
    Span s;
    s.bar = bar;
    RECT br{};
    IUIAutomationElement* root = nullptr;
    if (!GetWindowRect(bar, &br) || FAILED(uia->ElementFromHandle(bar, &root)) || !root) return s;
    s.measured = true;
    auto inBar = [&](const RECT& r) { return r.right > r.left && r.left >= br.left && r.right <= br.right; };
    if (IUIAutomationCondition* clock = StringCondition(uia, UIA_AutomationIdPropertyId, L"SystemTrayIcon")) {
        IUIAutomationElementArray* all = nullptr;
        int n = 0;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, clock, &all)) && all && SUCCEEDED(all->get_Length(&n)))
            for (int i = 0; i < n; i++) {  // leftmost of the clock area's buttons
                IUIAutomationElement* el = nullptr;
                RECT r{};
                if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r) &&
                    (!s.hasClock || r.left < s.clockLeft)) {
                    s.clockLeft = r.left;
                    s.hasClock = true;
                }
                if (el) el->Release();
            }
        if (all) all->Release();
        clock->Release();
    }
    if (IUIAutomationCondition* task = StringCondition(uia, UIA_ClassNamePropertyId, L"Taskbar.TaskListButtonAutomationPeer")) {
        IUIAutomationElementArray* all = nullptr;
        int n = 0;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, task, &all)) && all && SUCCEEDED(all->get_Length(&n)))
            for (int i = 0; i < n; i++) {
                IUIAutomationElement* el = nullptr;
                RECT r{};
                if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r) &&
                    (!s.hasClock || r.right <= s.clockLeft) && (!s.hasTasks || r.right > s.tasksRight)) {
                    s.tasksRight = r.right;
                    s.hasTasks = true;
                }
                if (el) el->Release();
            }
        if (all) all->Release();
        task->Release();
    }
    root->Release();
    return s;
}

DWORD WINAPI MeasureThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IUIAutomation* uia = nullptr;
    IUIAutomationElement* btn = nullptr;
    HWND btnBar = nullptr;
    for (;;) {
        WaitForSingleObject(g_wake, 5000);  // the Widgets weather text changes its width now and then
        if (g_quit) break;
        HWND primary;
        std::vector<HWND> bars;
        {
            std::lock_guard<std::mutex> l(g_lock);
            primary = g_primary;
            bars = g_bars;
        }
        if (btn && primary != btnBar) {
            btn->Release();
            btn = nullptr;
        }
        btnBar = primary;
        RECT r{};
        // Created whether or not a strip sits on the main taskbar: with "show = <one monitor>" there is no
        // primary strip at all, yet the secondary bars still have to be measured.
        if (!uia) g_uiaHr = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&uia);
        if (primary && IsWindow(primary)) {
            if (uia && !btn) {  // found once per taskbar; its rectangle is re-read below
                IUIAutomationElement* root = nullptr;
                if (SUCCEEDED(uia->ElementFromHandle(primary, &root)) && root) {
                    IUIAutomationCondition* cond = StringCondition(uia, UIA_AutomationIdPropertyId, L"WidgetsButton");
                    if (cond) {
                        root->FindFirst(TreeScope_Descendants, cond, &btn);
                        cond->Release();
                    }
                    root->Release();
                }
            }
            if (btn && FAILED(btn->get_CurrentBoundingRectangle(&r))) {
                btn->Release();  // stale (Widgets turned off, Explorer restarted): look it up again
                btn = nullptr;
                r = {};
            }
        }
        std::vector<Span> spans;
        if (uia)
            for (HWND t : bars)
                if (IsWindow(t) && IsXamlTaskbar(t)) spans.push_back(MeasureSpan(uia, t));
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_widgets = r;
            g_spans = std::move(spans);
        }
        g_passes++;
        if (g_quit) break;
    }
    if (btn) btn->Release();
    if (uia) uia->Release();
    CoUninitialize();
    return 0;
}

RECT WidgetsButtonRect(HWND bar) {
    std::lock_guard<std::mutex> l(g_lock);
    return bar == g_primary ? g_widgets : RECT{};
}

// ---- Drawing ----

// Creates a font, falling back to `fallback` (at `fallbackPx` pixels, when not 0) if the preferred face
// is not installed (GDI would silently substitute something else).
HFONT MakeFont(int px, int weight, const wchar_t* face, const wchar_t* fallback, int fallbackPx = 0) {
    for (const wchar_t* f : { face, fallback }) {
        int h = (f == fallback && fallbackPx > 0) ? fallbackPx : px;
        HFONT hFont = CreateFontW(-h, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  ANTIALIASED_QUALITY, DEFAULT_PITCH, f);
        if (!hFont) continue;
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ o = SelectObject(dc, hFont);
        wchar_t got[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, o);
        DeleteDC(dc);
        if (!_wcsicmp(got, f) || f == fallback) return hFont;
        DeleteObject(hFont);
    }
    return nullptr;
}

// Grayscale coverage of one run of text.
struct Mask {
    int w = 0, h = 0;
    std::vector<BYTE> a;
};

Mask RenderMask(const std::wstring& s, HFONT font) {
    Mask m;
    if (!font || s.empty()) return m;
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ of = SelectObject(dc, font);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    if (sz.cx > 0 && sz.cy > 0) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = sz.cx;
        bi.bmiHeader.biHeight = -sz.cy;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp) {
            HGDIOBJ ob = SelectObject(dc, bmp);
            memset(bits, 0, (size_t)sz.cx * sz.cy * 4);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            SetBkColor(dc, RGB(0, 0, 0));
            TextOutW(dc, 0, 0, s.c_str(), (int)s.size());
            GdiFlush();
            m.w = sz.cx;
            m.h = sz.cy;
            m.a.resize((size_t)m.w * m.h);
            const BYTE* p = (const BYTE*)bits;
            for (size_t i = 0; i < m.a.size(); i++) m.a[i] = (BYTE)((p[i * 4] + p[i * 4 + 1] + p[i * 4 + 2]) / 3);
            SelectObject(dc, ob);
            DeleteObject(bmp);
        }
    }
    SelectObject(dc, of);
    DeleteDC(dc);
    return m;
}

// Source-over one mask, in a colour, onto the premultiplied ARGB canvas.
void Blend(std::vector<BYTE>& px, int W, int H, const Mask& m, int x, int y, COLORREF c, BYTE alphaScale) {
    for (int j = 0; j < m.h; j++) {
        int Y = y + j;
        if (Y < 0 || Y >= H) continue;
        for (int i = 0; i < m.w; i++) {
            int X = x + i;
            if (X < 0 || X >= W) continue;
            BYTE a = (BYTE)(m.a[(size_t)j * m.w + i] * alphaScale / 255);
            if (!a) continue;
            BYTE* p = &px[(size_t)(Y * W + X) * 4];
            int ia = 255 - a;
            p[0] = (BYTE)((GetBValue(c) * a + p[0] * ia) / 255);
            p[1] = (BYTE)((GetGValue(c) * a + p[1] * ia) / 255);
            p[2] = (BYTE)((GetRValue(c) * a + p[2] * ia) / 255);
            p[3] = (BYTE)(a + p[3] * ia / 255);
        }
    }
}

wchar_t Glyph(DeviceKind k) {
    switch (k) {
        case DeviceKind::Headset:  return 0xE7F6;  // Headphone
        case DeviceKind::Mouse:    return 0xE962;  // Mouse
        case DeviceKind::Keyboard: return 0xE765;  // KeyboardClassic
        case DeviceKind::Gamepad:  return 0xE7FC;  // Game
        case DeviceKind::Phone:    return 0xE8EA;  // CellPhone
        default:                   return 0xE772;  // Devices
    }
}
constexpr wchar_t kBolt = 0xE945;  // LightningBolt

int g_low = 15;  // below this the number is red; kept in step with the tray menu by SetItems

// The strip for `items` at `dpi`, as tall as the taskbar (`H`): premultiplied ARGB, top-down.
bool PaintBuffer(int dpi, int H, const std::vector<DeviceStatus>& items, bool light, std::vector<BYTE>& px, SIZE& sz) {
    auto px1 = [&](int v) { return MulDiv(v, dpi, 96); };
    // The taskbar's own typeface and the icon font its system icons come from (same sizes as the original).
    HFONT text = MakeFont(px1(13), FW_NORMAL, L"Segoe UI Variable Text", L"Segoe UI", px1(12));
    HFONT icon = MakeFont(px1(16), FW_NORMAL, L"Segoe Fluent Icons", L"Segoe MDL2 Assets");
    HFONT bolt = MakeFont(px1(11), FW_NORMAL, L"Segoe Fluent Icons", L"Segoe MDL2 Assets");
    if (!text || !icon || !bolt) {
        if (text) DeleteObject(text);
        if (icon) DeleteObject(icon);
        if (bolt) DeleteObject(bolt);
        return false;
    }
    struct Run {
        Mask m;
        COLORREF color;
        BYTE alpha;
    };
    struct Item {
        std::vector<Run> runs;
    };
    std::vector<Item> parts;
    COLORREF ink = light ? RGB(0, 0, 0) : RGB(255, 255, 255);
    for (const auto& d : items) {
        bool low = d.percent >= 0 && d.percent < g_low && !d.charging;
        COLORREF color = low ? RGB(232, 17, 35) : d.charging ? RGB(0, 120, 215) : ink;
        BYTE alpha = d.asleep ? 110 : 255;
        std::wstring number = d.percent >= 0 ? std::to_wstring(d.percent) + L"%" : (!d.levelText.empty() ? d.levelText : L"--");
        Item it;
        it.runs.push_back({ RenderMask(std::wstring(1, Glyph(d.kind)), icon), ink, alpha });
        it.runs.push_back({ RenderMask(number, text), color, alpha });
        if (d.charging) it.runs.push_back({ RenderMask(std::wstring(1, kBolt), bolt), color, alpha });
        if (it.runs[0].m.w && it.runs[1].m.w) parts.push_back(it);
    }
    DeleteObject(text);
    DeleteObject(icon);
    DeleteObject(bolt);
    if (parts.empty()) return false;  // nothing to show

    int gap = px1(4), space = px1(12), pad = px1(8);
    int W = pad * 2;
    for (auto& it : parts) {
        for (auto& r : it.runs) W += r.m.w + gap;
        W += space - gap;
    }
    W = std::max(W - space, 1);
    px.assign((size_t)W * H * 4, 0);
    int x = pad;
    for (auto& it : parts) {
        for (auto& r : it.runs) {
            if (r.m.w) Blend(px, W, H, r.m, x, (H - r.m.h) / 2, r.color, r.alpha);
            x += r.m.w + gap;
        }
        x += space - gap;
    }
    sz = { W, H };
    return true;
}

void Paint(Strip& s) {
    s.dpi = Dpi(s.bar);
    RECT bar{};
    if (!GetWindowRect(s.bar, &bar)) return;
    int H = bar.bottom - bar.top;
    std::vector<BYTE> px;
    SIZE sz{};
    if (H <= 0 || !PaintBuffer(s.dpi, H, g_items, g_light, px, sz)) {
        ShowWindow(s.wnd, SW_HIDE);
        s.lastLeft = INT_MIN;
        return;
    }
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = sz.cx;
    bi.bmiHeader.biHeight = -sz.cy;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp) {
        memcpy(bits, px.data(), px.size());
        HGDIOBJ ob = SelectObject(mem, bmp);
        POINT src{ 0, 0 };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(s.wnd, screen, nullptr, &sz, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, ob);
        DeleteObject(bmp);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    s.size = sz;
    s.lastLeft = INT_MIN;  // force a re-position with the new size
}

void PaintAll() {
    for (auto& s : g_strips) Paint(s);
}

// ---- Placement ----

void Hide(Strip& s) {
    if (s.lastLeft != INT_MIN || IsWindowVisible(s.wnd)) ShowWindow(s.wnd, SW_HIDE);
    s.lastLeft = INT_MIN;
}

// Left of the tray (main taskbar) or of the clock (secondary ones), or hidden when that spot is unknown or
// taken by task buttons: never guess and cover something.
void Position(Strip& s) {
    RECT bar{};
    if (!GetWindowRect(s.bar, &bar) || !IsXamlTaskbar(s.bar) || (GetWindowLongW(s.bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) ||
        bar.bottom - bar.top > bar.right - bar.left) {  // vertical taskbar: not supported
        Hide(s);
        return;
    }
    if (s.dpi != Dpi(s.bar) || s.size.cy != bar.bottom - bar.top) Paint(s);
    int right = 0, minLeft = bar.left;
    bool known = false;
    if (s.primary) {
        HWND tray = FindWindowExW(s.bar, nullptr, L"TrayNotifyWnd", nullptr);
        RECT tr{};
        if (!tray || !IsWindowVisible(tray) || !GetWindowRect(tray, &tr)) {
            Hide(s);
            return;
        }
        int edge = tr.left;
        RECT wb = WidgetsButtonRect(s.bar);  // step past the Widgets (weather) button when it sits there
        if (wb.right > wb.left && wb.right > edge - s.size.cx - Px(s.bar, 2) && wb.left < edge) edge = wb.left;
        right = edge;
        known = true;
    } else {
        std::lock_guard<std::mutex> l(g_lock);
        for (const auto& sp : g_spans)
            if (sp.bar == s.bar && sp.measured) {
                right = sp.hasClock ? sp.clockLeft : bar.right - Px(s.bar, 8);
                if (sp.hasTasks) minLeft = sp.tasksRight + Px(s.bar, 4);
                known = true;
            }
    }
    int left = right - s.size.cx - Px(s.bar, 2);
    if (!known || s.size.cx <= 0 || left < minLeft) {
        Hide(s);
        return;
    }
    POINT p{ left, bar.top };
    ScreenToClient(s.bar, &p);
    bool covered = GetWindow(s.wnd, GW_HWNDPREV) != nullptr;
    if (!covered && p.x == s.lastLeft) return;
    s.lastLeft = p.x;
    SetWindowPos(s.wnd, HWND_TOP, p.x, 0, s.size.cx, s.size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

LRESULT CALLBACK StripProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
            PostMessageW(g_owner, taskbar::kMsgClick, 0, 0);
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

std::wstring SignatureOf(const std::vector<DeviceStatus>& items) {
    std::wstring s = g_light ? L"1" : L"0";
    wchar_t line[64];
    for (const auto& d : items) {
        swprintf(line, 64, L"|%s:%d:%d:%d:%d:%s", d.key.c_str(), d.percent, d.charging ? 1 : 0, d.asleep ? 1 : 0, (int)d.kind,
                 d.levelText.c_str());
        s += line;
    }
    return s;
}

}  // namespace

namespace taskbar {

void Init(HINSTANCE inst, HWND owner) {
    g_inst = inst;
    g_owner = owner;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = StripProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    g_quit = false;
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = g_wake ? CreateThread(nullptr, 0, MeasureThread, nullptr, 0, nullptr) : nullptr;
}

void Destroy() {
    g_quit = true;
    for (auto& s : g_strips)
        if (s.wnd && IsWindow(s.wnd)) DestroyWindow(s.wnd);
    g_strips.clear();
    if (g_wake) SetEvent(g_wake);
    // The measure thread may be inside a UI Automation call that waits for Explorer, which in turn may
    // wait for this thread: pump messages while it finishes, but never wait for long. The loop that
    // dispatched to the owner window is over by now; what is left to dispatch is harmless (Sync returns
    // at once while g_quit is set).
    if (g_thread) {
        ULONGLONG until = GetTickCount64() + 1500;
        while (WaitForSingleObject(g_thread, 0) != WAIT_OBJECT_0 && GetTickCount64() < until) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    if (g_wake) {
        CloseHandle(g_wake);
        g_wake = nullptr;
    }
}

bool Alive() {
    for (const auto& s : g_strips)
        if (s.wnd && IsWindow(s.wnd) && IsWindowVisible(s.wnd)) return true;
    return false;
}

void SetTheme(bool light) {
    g_light = light;
    g_signature.clear();
    PaintAll();
    for (auto& s : g_strips) Position(s);
}

void SetItems(const std::vector<DeviceStatus>& items, int lowPercent) {
    g_items = items;
    g_low = lowPercent;
    std::wstring sig = SignatureOf(items);
    if (sig == g_signature) return;
    g_signature = sig;
    PaintAll();
    for (auto& s : g_strips) Position(s);
}

void SetMonitorChoice(const std::wstring& choice) {
    g_choice = choice.empty() ? L"all" : choice;
    Sync();
}

std::vector<MonitorOption> Monitors() {
    std::vector<MonitorOption> out;
    for (HWND b : SecondaryTaskbars()) out.push_back({ MonitorId(b), MonitorLabel(b) });
    std::sort(out.begin(), out.end(), [](const MonitorOption& a, const MonitorOption& b) { return a.label < b.label; });
    return out;
}

int MonitorCount() { return GetSystemMetrics(SM_CMONITORS); }

void Sync() {
    if (g_quit) return;  // shutting down: a timer message dispatched meanwhile must not make new strips
    // Explorer restarted, or a monitor went away: its child windows went with it.
    for (auto it = g_strips.begin(); it != g_strips.end();) {
        if (!IsWindow(it->bar) || !IsWindow(it->wnd)) {
            if (IsWindow(it->wnd)) DestroyWindow(it->wnd);
            it = g_strips.erase(it);
        } else {
            ++it;
        }
    }
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (primary && !FindWindowExW(primary, nullptr, L"TrayNotifyWnd", nullptr)) primary = nullptr;
    std::vector<HWND> secondary = SecondaryTaskbars();
    bool specific = g_choice != L"all" && g_choice != L"main";

    // Which taskbars get a strip, the main one first.
    std::vector<std::pair<HWND, bool>> want;
    if (specific) {
        for (HWND b : secondary)
            if (MonitorId(b) == g_choice) {
                want.push_back({ b, false });
                break;
            }
        if (want.empty() && primary) want.push_back({ primary, true });  // that monitor shows no taskbar of its own: the main one keeps the levels visible
    } else {
        if (primary) want.push_back({ primary, true });
        if (g_choice == L"all")
            for (HWND b : secondary) want.push_back({ b, false });
    }
    for (auto it = g_strips.begin(); it != g_strips.end();) {
        bool keep = false;
        for (auto& w : want) keep = keep || w.first == it->bar;
        if (keep) {
            ++it;
            continue;
        }
        DestroyWindow(it->wnd);
        it = g_strips.erase(it);
    }
    for (auto& w : want) {
        bool have = false;
        for (const auto& s : g_strips) have = have || s.bar == w.first;
        if (have) continue;
        Strip s;
        s.bar = w.first;
        s.primary = w.second;
        s.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, kClass, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 1, 1,
                                s.bar, nullptr, g_inst, nullptr);
        if (!s.wnd) {
            g_createError = GetLastError();
            continue;
        }
        Paint(s);
        g_strips.push_back(s);
    }

    // Tell the measure thread what to look at; it re-measures every 5 s from then on.
    HWND newPrimary = nullptr;
    std::vector<HWND> bars;
    for (const auto& s : g_strips) {
        if (s.primary) newPrimary = s.bar; else bars.push_back(s.bar);
    }
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (newPrimary != g_primary || bars != g_bars) {
            g_primary = newPrimary;
            g_bars = bars;
            g_widgets = RECT{};
            g_spans.clear();
            SetEvent(g_wake);
        }
    }
    for (auto& s : g_strips) Position(s);
}

bool RenderTest(const std::wstring& path) {
    std::vector<DeviceStatus> items(3);
    items[0].key = L"a";
    items[0].kind = DeviceKind::Keyboard;
    items[0].percent = 86;
    items[1].key = L"b";
    items[1].kind = DeviceKind::Mouse;
    items[1].percent = 12;  // low: red
    items[2].key = L"c";
    items[2].kind = DeviceKind::Headset;
    items[2].percent = 70;
    items[2].charging = true;  // blue, with a bolt
    const int scale = 8, H = 48, pad = 6;    const COLORREF bg[2] = { RGB(32, 32, 32), RGB(243, 243, 243) };
    bool savedLight = g_light, savedLow = g_low;
    g_low = 15;
    std::vector<std::vector<BYTE>> pxs;
    std::vector<int> widths;
    for (int theme = 0; theme < 2; theme++) {
        std::vector<BYTE> px;
        SIZE sz{};
        g_light = theme != 0;
        if (!PaintBuffer(96, H, items, g_light, px, sz)) {
            g_light = savedLight;
            g_low = savedLow;
            return false;
        }
        pxs.push_back(std::move(px));
        widths.push_back(sz.cx);
    }
    g_light = savedLight;
    g_low = savedLow;
    int W = *std::max_element(widths.begin(), widths.end());
    int rowW = (W + pad * 2) * scale, rowH = (H + pad * 2) * scale;
    // bottom-up rows, as BMP stores them
    std::vector<BYTE> rgb((size_t)rowW * rowH * 2 * 3);
    auto at = [&](int theme, int y, int x) { return &rgb[((size_t)(theme * rowH + (rowH - 1 - y)) * rowW + x) * 3]; };
    for (int theme = 0; theme < 2; theme++) {
        COLORREF b = bg[theme];
        BYTE fill[3] = { GetBValue(b), GetGValue(b), GetRValue(b) };
        for (int y = 0; y < rowH; y++)
            for (int x = 0; x < rowW; x++) memcpy(at(theme, y, x), fill, 3);
        const BYTE* px = pxs[theme].data();
        int w = widths[theme];
        for (int y = 0; y < H * scale; y++)
            for (int x = 0; x < w * scale; x++) {
                const BYTE* s = &px[((size_t)(y / scale) * w + x / scale) * 4];
                int ia = 255 - s[3];
                BYTE* d = at(theme, pad * scale + y, pad * scale + x);
                d[0] = (BYTE)(s[0] + GetBValue(b) * ia / 255);
                d[1] = (BYTE)(s[1] + GetGValue(b) * ia / 255);
                d[2] = (BYTE)(s[2] + GetRValue(b) * ia / 255);
            }
    }
    return WriteBmp24(path, rowW, rowH * 2, rgb);
}

std::wstring DebugText() {
    // Creates the strips with sample content, waits for one measurement, then reports what became of them.
    std::wstring out;
    auto add = [&](const wchar_t* fmt, ...) {
        wchar_t line[512];
        va_list args;
        va_start(args, fmt);
        _vsnwprintf_s(line, 512, _TRUNCATE, fmt, args);
        va_end(args);
        out += line;
    };
    std::vector<DeviceStatus> items(1);
    items[0].key = L"sample";
    items[0].kind = DeviceKind::Keyboard;
    items[0].percent = 86;
    SetItems(items, 15);
    Sync();
    add(L"after the first sync: %d strip(s)\n", (int)g_strips.size());
    std::vector<HWND> first;
    for (const auto& s : g_strips) first.push_back(s.wnd);
    // Wait while pumping messages: Explorer sends messages to our child windows and waits for answers, and
    // the measure thread's UI Automation calls wait for Explorer. A plain Sleep() here deadlocks the taskbar.
    {
        // The first UI Automation lookup is slow (COM start-up, then Explorer), and the measure thread only
        // learns about secondary bars after the first sync: give it a second pass before judging placement.
        ULONGLONG until = GetTickCount64() + 9000;
        while (GetTickCount64() < until) {
            {  // stop as soon as every bar we asked about has been measured
                std::lock_guard<std::mutex> l(g_lock);
                if (g_passes >= 2 && g_spans.size() >= g_bars.size() && !g_bars.empty()) break;
            }
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
    }
    Sync();
    add(L"measure thread: %d pass(es), IUIAutomation hr=0x%08lX\n", g_passes.load(), (unsigned long)g_uiaHr.load());
    add(L"after the second sync: %d strip(s)\n", (int)g_strips.size());
    for (HWND w : first) add(L"  window %p from the first sync: %s\n", (void*)w, IsWindow(w) ? L"alive" : L"DESTROYED");

    add(L"monitors connected: %d\n", MonitorCount());
    HWND prim = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT pr{};
    if (prim) GetWindowRect(prim, &pr);
    add(L"primary taskbar: %s [%ld,%ld,%ld,%ld] children:", prim ? L"found" : L"NOT FOUND", pr.left, pr.top, pr.right,
        pr.bottom);
    if (prim)
        for (HWND c = FindWindowExW(prim, nullptr, nullptr, nullptr); c; c = FindWindowExW(prim, c, nullptr, nullptr)) {
            wchar_t cls[128] = {};
            GetClassNameW(c, cls, 128);
            add(L"\n  %s %s", cls, IsWindowVisible(c) ? L"(visible)" : L"(hidden)");
        }
    out += L"\n";
    WNDCLASSW wcc{};
    add(L"strip class registered: %s  last create error: %lu\n", GetClassInfoW(g_inst, kClass, &wcc) ? L"yes" : L"no",
        g_createError);
    for (const auto& mo : Monitors()) add(L"secondary taskbar: %s  id=%s\n", mo.label.c_str(), mo.id.c_str());
    for (HWND b : SecondaryTaskbars()) {  // what the strip has to hang itself under, and whether it passes the XAML check
        RECT r{};
        GetWindowRect(b, &r);
        add(L"secondary bar %p [%ld,%ld,%ld,%ld] xaml=%s children:", (void*)b, r.left, r.top, r.right, r.bottom,
            IsXamlTaskbar(b) ? L"yes" : L"no");
        for (HWND c = FindWindowExW(b, nullptr, nullptr, nullptr); c; c = FindWindowExW(b, c, nullptr, nullptr)) {
            wchar_t cls[128] = {};
            GetClassNameW(c, cls, 128);
            add(L"\n  %s %s", cls, IsWindowVisible(c) ? L"(visible)" : L"(hidden)");
        }
        out += L"\n";
    }

    RECT wb{};
    std::vector<Span> spans;
    {
        std::lock_guard<std::mutex> l(g_lock);
        wb = g_widgets;
        spans = g_spans;
    }
    add(L"widgets button (primary): %s [%ld,%ld,%ld,%ld]\n", g_primary ? L"watched" : L"not watched", wb.left, wb.top,
        wb.right, wb.bottom);
    for (const auto& sp : spans)
        add(L"span on %p: measured=%d clockLeft=%d tasksRight=%d\n", (void*)sp.bar, sp.measured ? 1 : 0,
            sp.hasClock ? sp.clockLeft : -1, sp.hasTasks ? sp.tasksRight : -1);
    for (const auto& s : g_strips) {
        RECT bar{}, wnd{};
        GetWindowRect(s.bar, &bar);
        GetWindowRect(s.wnd, &wnd);
        add(L"strip %s on [%ld,%ld,%ld,%ld]: %dx%d at [%ld,%ld] %s\n", s.primary ? L"primary" : L"mirror", bar.left, bar.top,
            bar.right, bar.bottom, s.size.cx, s.size.cy, wnd.left, wnd.top, IsWindowVisible(s.wnd) ? L"VISIBLE" : L"hidden");
    }
    return out;
}

}  // namespace taskbar
