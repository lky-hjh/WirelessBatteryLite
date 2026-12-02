#include "poller.h"

#include <map>

#include "drivers/drivers.h"

void Poller::Start(HWND msgWnd, int intervalSec) {
    wnd_ = msgWnd;
    intervalMs_ = intervalSec * 1000;
    wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // manual reset
    quit_ = false;
    g_pollCancel = false;
    thread_ = std::thread([this] { Run(); });
}

void Poller::SetInterval(int sec) { intervalMs_ = sec * 1000; }

void Poller::RequestNow() {
    if (wake_) SetEvent(wake_);
}

void Poller::Stop() {
    quit_ = true;
    g_pollCancel = true;  // an exchange in progress gives up now instead of at its deadline
    if (wake_) SetEvent(wake_);
    if (thread_.joinable()) thread_.join();
    if (wake_) {
        CloseHandle(wake_);
        wake_ = nullptr;
    }
}

void Poller::Run() {
    struct Kept {
        DeviceStatus s;
        ULONGLONG seen;
    };
    std::map<std::wstring, Kept> last;
    for (;;) {
        ResetEvent(wake_);
        g_pollCancel = false;  // before the quit check: Stop() either sees this poll coming, or its cancel stays set
        if (quit_) return;
        std::vector<DeviceStatus> fresh = PollAllDevices();
        ULONGLONG now = GetTickCount64();
        std::vector<DeviceStatus> out;
        std::map<std::wstring, bool> seenNow;
        for (auto& d : fresh) {
            if (!d.connected) continue;  // receiver present, device switched off: hide it
            last[d.key] = { d, now };
            seenNow[d.key] = true;
            out.push_back(d);
        }
        // Devices that stopped answering: keep the last value for their grace period (at least a minute).
        for (auto it = last.begin(); it != last.end();) {
            if (seenNow[it->first]) {
                ++it;
                continue;
            }
            int grace = it->second.s.graceSec > 60 ? it->second.s.graceSec : 60;
            if (now - it->second.seen > (ULONGLONG)grace * 1000) {
                it = last.erase(it);
                continue;
            }
            DeviceStatus d = it->second.s;
            d.asleep = true;
            out.push_back(d);
            ++it;
        }
        auto* payload = new std::vector<DeviceStatus>(std::move(out));
        PostMessageW(wnd_, kMsgDone, 0, (LPARAM)payload);
        if (quit_) {
            delete payload;  // the window is gone; nothing will take it
            return;
        }
        WaitForSingleObject(wake_, (DWORD)intervalMs_.load());
        if (quit_) return;
    }
}
