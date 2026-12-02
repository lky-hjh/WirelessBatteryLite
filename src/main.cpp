// WirelessBattery Lite: entry point and the command-line tools.
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>

#include "config.h"
#include "device.h"
#include "drivers/drivers.h"
#include "taskbar.h"
#include "tray.h"

namespace {

void Print(const std::wstring& s) { fputs(WideToUtf8(s).c_str(), stdout); }

// Command-line tools print to the console. A GUI-subsystem process started from a console has no
// usable stdout: attach to the parent console and use CONOUT$. An already redirected stdout (pipe,
// file) is used as is.
void UseParentConsole() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
        SetConsoleOutputCP(CP_UTF8);
        return;  // a console already
    }
    if (h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN) {
        SetConsoleOutputCP(CP_UTF8);
        return;  // redirected to a pipe or file
    }
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    SetConsoleOutputCP(CP_UTF8);
#pragma warning(push)
#pragma warning(disable : 4996)  // freopen_s cannot target stdout/stderr on MSVC (both expand to pointer expressions)
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
#pragma warning(pop)
}

// When nothing reported a level, the products worth a driver are the ones with a vendor-defined
// collection: either no driver knows them, or the device did not answer (asleep, another mode).
void PrintCandidates() {
    struct Cand {
        USHORT vid, pid;
        std::wstring name;
    };
    std::vector<Cand> cands;
    for (const auto& c : EnumHid()) {
        if (c.page() < 0xFF00) continue;
        bool known = false;
        for (const auto& k : cands) known = known || (k.vid == c.vid && k.pid == c.pid);
        if (known) continue;
        cands.push_back({ c.vid, c.pid, HidProduct(c) });
    }
    if (cands.empty()) return;
    Print(L"no reading from these either (no driver yet, or the device did not answer) -- the candidates for a new driver:\n");
    for (const auto& k : cands) Print(L"  " + Hex4(k.vid) + L":" + Hex4(k.pid) + L"  " + (k.name.empty() ? L"?" : k.name) + L"\n");
}

void PrintPoll() {
    std::vector<DeviceStatus> devices = PollAllDevices();
    if (devices.empty()) {
        Print(L"no supported device found\n");
        PrintCandidates();
        return;
    }
    Config cfg = Config::Load(false);  // the same names and hide list as the tray app shows
    for (auto& d : devices) {
        auto it = cfg.names.find(Config::IdOf(d));
        if (it != cfg.names.end() && !it->second.empty()) d.name = it->second;
        std::wstring line = d.name + L" | " + d.via + L" | " + Config::IdOf(d) + L" | ";
        line += d.percent >= 0 ? std::to_wstring(d.percent) + L"%" : (d.levelText.empty() ? L"?" : d.levelText);
        if (d.charging) line += L" (charging)";
        if (d.asleep) line += L" (sleeping)";
        if (!d.connected) line += L" (off)";
        if (!d.detail.empty()) line += L" | " + d.detail;
        Print(line + L"\n");
    }
}

void Usage() {
    Print(L"WirelessBattery Lite\n"
          L"  (no argument)  tray app: one icon per device\n"
          L"  --list         every HID collection (vid:pid, interface, usage page, report sizes)\n"
          L"  --poll         poll every supported device once and print the readings\n"
          L"  --probe        raw battery exchange with the Evision keyboard (ATK V75X / WOB Rainy75)\n"
          L"  --icon-test    render sample tray icons and taskbar strip to BMPs (default icon-test*.bmp)\n"
          L"  --status       where the taskbar strips are placed (monitors, clock, widgets button)\n"
          L"  --quit         stop the running tray app\n");
}

}  // namespace

int APIENTRY wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    // Before any window: a strip is a child of Explorer's per-monitor-aware taskbar, and a process may only
    // parent such a child when it is per-monitor aware itself.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1) {
        UseParentConsole();
        int rc = 0;  // 0 = done, 1 = the command ran and failed, 2 = unknown command (CI fails on both)
        std::wstring a = argv[1];
        if (a == L"--list") {
            Print(DumpHidCollections());
        } else if (a == L"--poll" || a == L"--report") {
            PrintPoll();
        } else if (a == L"--probe") {
            Print(ProbeEvisionKeyboard());
        } else if (a == L"--icon-test") {
            std::wstring out = argc > 2 ? argv[2] : L"icon-test.bmp";
            size_t dot = out.find_last_of(L'.');
            std::wstring strip = dot == std::wstring::npos ? out + L"-strip" : out.substr(0, dot) + L"-strip" + out.substr(dot);
            bool ok = tray::RenderTest(out) && taskbar::RenderTest(strip);
            Print(ok ? L"written " + out + L" and " + strip + L"\n" : L"failed\n");
            rc = ok ? 0 : 1;
        } else if (a == L"--status") {
            taskbar::Init(GetModuleHandleW(nullptr), nullptr);
            Config cfg = Config::Load(false);
            taskbar::SetTheme(false);
            taskbar::SetMonitorChoice(cfg.taskbar);
            Print(L"taskbar choice: " + cfg.taskbar + L"\n" + taskbar::DebugText());
            taskbar::Destroy();
        } else if (a == L"--quit") {
            HWND h = FindWindowW(tray::kWindowClass, nullptr);
            if (h) PostMessageW(h, WM_CLOSE, 0, 0);
        } else {
            Usage();
            rc = 2;
        }
        fflush(stdout);
        return rc;
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\WirelessBatteryLite");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {  // already running: show its menu instead
        HWND h = FindWindowW(tray::kWindowClass, nullptr);
        if (h) PostMessageW(h, tray::kMsgShowMenu, 0, 0);
        return 0;
    }
    Config cfg = Config::Load();
    int rc = tray::Run(cfg);
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return rc;
}
