// Runs every driver in order. Vendor drivers go first and claim the devices they handle; the
// generic fallbacks then only look at what is left.
#include <cstdio>
#include <cwchar>

#include "../device.h"
#include "../hid.h"
#include "drivers.h"

std::atomic<bool> g_pollCancel{false};

std::vector<DeviceStatus> PollAllDevices() {
    PollContext ctx;
    ctx.colls = EnumHid();
    PollAtkBitmouse(ctx);     // before Kysona, which would probe the NK NANO dongle with the wrong protocol
    PollAula(ctx);            // before Kysona, which shares the 3554 vendor id and would probe it first
    PollKysona(ctx);
    PollMchose(ctx);
    PollMchoseG3(ctx);
    PollMchoseModern(ctx);
    PollAjazzAj139(ctx);       // the G7 shares its dongle with the AJ139 family; nothing else knows A8A5 / A8A4
    PollRoyalKludge(ctx);
    PollLogitech(ctx);
    PollRazer(ctx);
    PollBluetooth(ctx);       // before the generic HID check: Windows' own level wins for the same device
    PollGenericHid(ctx);
    PollEvisionKeyboard(ctx);  // last: a 2.4G exchange can block for up to 15 s
    return ctx.out;
}

std::wstring DumpHidCollections() {
    std::wstring out = L"VID:PID    IF  UsagePg:Usage  In  Out Feat  Product\n";
    for (const auto& c : EnumHid()) {
        wchar_t line[160];
        swprintf(line, 160, L"%04X:%04X  %2d  %04X:%04X    %3u %3u %3u   ", c.vid, c.pid, c.iface, c.page(), c.usage(), c.inLen(), c.outLen(),
                 c.featLen());
        out += line + HidProduct(c) + L"\n";
    }
    return out;
}
