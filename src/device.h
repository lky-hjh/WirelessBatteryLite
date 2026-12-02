#pragma once
#include <atomic>
#include <string>
#include <vector>

// Set while the owner of a poll is shutting down. Exchanges that can wait for seconds (a receiver that
// answers late) check it and give up instead of running to their deadline. Cleared when a poll starts.
extern std::atomic<bool> g_pollCancel;

enum class DeviceKind { Other, Mouse, Headset, Keyboard, Gamepad, Phone };

// One battery-powered device, as seen during a single poll.
struct DeviceStatus {
    std::wstring key;          // stable identity across polls (used for the tray icon id)
    std::wstring name;         // human readable name
    std::wstring via;          // "2.4 GHz receiver", "Bluetooth", "USB cable", ...
    DeviceKind kind = DeviceKind::Other;
    int  percent    = -1;      // 0..100, or -1 when unknown right now
    std::wstring detail;       // extra breakdown for the tooltip, e.g. "L 80%, R 75%, case 40%"
    std::wstring levelText;    // set when the device only reports coarse levels ("Low", "Full"...)
    bool charging   = false;
    bool asleep     = false;   // receiver answered but the device is sleeping (keep last value)
    bool connected  = true;    // false: receiver present, device switched off (hidden)
    int  millivolts = 0;       // battery voltage when reported (0 = unknown)
    int  graceSec   = 0;       // keep showing the last value this long if the device stops answering
    unsigned short vid = 0;    // USB / Bluetooth HID vendor id
    unsigned short pid = 0;    // ... and product id (filled by PollContext::Add)
};

// Queries every supported device. Blocking (can take a few seconds); call from a worker thread.
std::vector<DeviceStatus> PollAllDevices();

// Prints every HID collection (for adding support for new devices).
std::wstring DumpHidCollections();
