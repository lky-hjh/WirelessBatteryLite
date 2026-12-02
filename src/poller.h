#pragma once
// Background polling thread: runs PollAllDevices(), keeps the last value for a while when a device stops
// answering, and hands the result to the UI thread.
#include <windows.h>

#include <atomic>
#include <thread>
#include <vector>

#include "device.h"

class Poller {
public:
    static constexpr UINT kMsgDone = WM_APP + 1;  // lParam = new std::vector<DeviceStatus> (receiver deletes)

    void Start(HWND msgWnd, int intervalSec);
    void SetInterval(int sec);
    void RequestNow();  // poll again as soon as the current exchange finishes
    void Stop();

private:
    void Run();

    HWND wnd_ = nullptr;
    HANDLE wake_ = nullptr;
    std::atomic<int> intervalMs_{30000};
    std::atomic<bool> quit_{false};
    std::thread thread_;
};
