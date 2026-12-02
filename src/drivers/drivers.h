#pragma once
// Each driver looks at the enumerated HID collections, talks to the devices it recognises and
// appends what it finds. A driver claims a device (vendor/product id) once it has handled it so
// that the fallbacks further down the chain do not report it twice.
#include <set>
#include <utility>
#include <vector>

#include "../device.h"
#include "../hid.h"

struct PollContext
{
    std::vector<HidColl> colls;
    std::set<std::pair<USHORT, USHORT>> claimed;
    std::set<std::wstring> btContainers; // container ids PollBluetooth already reported
    std::vector<DeviceStatus> out;

    bool IsClaimed(USHORT vid, USHORT pid) const { return claimed.count({vid, pid}) != 0; }
    void Claim(USHORT vid, USHORT pid) { claimed.insert({vid, pid}); }
    void Add(const DeviceStatus &s, USHORT vid, USHORT pid)
    {
        out.push_back(s);
        if (!out.back().vid) out.back().vid = vid;
        if (!out.back().pid) out.back().pid = pid;
        Claim(vid, pid);
    }
    // Distinct (vid, pid) pairs for a vendor that are not claimed yet.
    std::vector<std::pair<USHORT, USHORT>> Products(USHORT vid) const
    {
        std::set<std::pair<USHORT, USHORT>> s;
        for (const auto &c : colls)
            if (c.vid == vid && !IsClaimed(c.vid, c.pid))
                s.insert({c.vid, c.pid});
        return {s.begin(), s.end()};
    }
    // Collections of one product, optionally filtered.
    template <class Pred>
    std::vector<const HidColl *> Find(USHORT vid, USHORT pid, Pred pred) const
    {
        std::vector<const HidColl *> r;
        for (const auto &c : colls)
            if (c.vid == vid && c.pid == pid && pred(c))
                r.push_back(&c);
        return r;
    }
};

// Vendor drivers (run in this order by PollAllDevices).
void PollAtkBitmouse(PollContext& ctx);    // ATK / VXE NearLink mice on the "NK mouse NANO dongle" (373B), BITMOUSE protocol
void PollEvisionKeyboard(PollContext& ctx);  // ATK V75X and WOB Rainy75 keyboards (320F:5088 receiver, 5055 cable)
void PollAula(PollContext& ctx);          // AULA / MCHOSE keyboards (before Kysona, which shares the 3554 vendor id)
void PollKysona(PollContext& ctx);        // ATK / VXE mice on 373B dongles (Kysona report-08 protocol)
void PollMchose(PollContext& ctx);       // MCHOSE L7 / M7 / A7 / K7 families (VID 5253)
void PollMchoseG3(PollContext& ctx);      // MCHOSE G3 V2 (VID 3837)
void PollMchoseModern(PollContext& ctx); // MCHOSE K7 V2 Ultra+ and other new-family mice (3837 receiver)
void PollAjazzAj139(PollContext& ctx);    // MCHOSE G7, AJAZZ AJ139 V2 MC and siblings on the shared 2255 dongle (A8A5 / A8A4)
void PollRoyalKludge(PollContext& ctx);  // Royal Kludge MG6 Pro (VID 2E3C, QiWang protocol)
void PollLogitech(PollContext& ctx);     // HID++ 1.0 / 2.0: Unifying, Bolt, Lightspeed, Bluetooth
void PollRazer(PollContext& ctx);        // Razer feature-report protocol
// Fallbacks.
void PollGenericHid(PollContext& ctx);   // standard HID battery (usage page 06)
void PollBluetooth(PollContext& ctx);     // battery level Windows already knows for Bluetooth devices

// Diagnostics for `--probe`: raw Evision keyboard battery exchange.
std::wstring ProbeEvisionKeyboard();
