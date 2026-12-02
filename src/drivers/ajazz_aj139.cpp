// Mice on the shared "2255" dongle: VID A8A5 = 2.4 GHz receiver, A8A4 = USB cable, the same PID for
// several brands (AJAZZ AJ139 V2 MC, K-snake X11, NJ07 / NJ08 V2, MCHOSE G7), so the device's own
// product string is the name.
//   Channel: vendor collection FF01:0010, unnumbered 64-byte input/output reports.
//   Request: output report [00 = no report id][55][30][A5][chk][...]
//   Reply:   input report [AA][30][A5][checksum echo][0A][00 00 or 01 01, as sent][00][percent][usb power],
//            then zero padding to 64 bytes. Unrelated AA FA / AA ED reports are skipped.
//   The two sources disagree on the request's checksum byte 3: werquess sends the low byte of
//   sum(bytes 4..63) (2E), nico2525nn sends 0B with 01 01 in bytes 5..6, so both are tried.
// Verified on a real MCHOSE G7 receiver (A8A5:2255, product "MCHOSE G7"): both variants answer
// within 30-190 ms, e.g. request 55 30 A5 2E 2E -> AA 30 A5 2E 0A 00 00 00 2E 00 ... = 46 %, byte 9 = 0
// on battery. From github.com/werquess/ajazz-aj139-macos (PROTOCOL.md) and
// github.com/nico2525nn/AjazzAJ139V2.
// Read-only: one status query, no writes to the mouse's settings.
#include "drivers.h"

namespace {

constexpr USHORT kPid = 0x2255;
constexpr USHORT kVidReceiver = 0xA8A5, kVidCable = 0xA8A4;

bool IsBattery(const std::vector<BYTE>& r) { return r.size() > 9 && r[0] == 0xAA && r[1] == 0x30; }

// Reads until a report matches, or the timeout. `ok` is false when no matching report came.
bool ReadUntil(HidDev& d, std::vector<BYTE>& r, int timeoutMs) {
    ULONGLONG end = GetTickCount64() + timeoutMs;
    while ((LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
        if (g_pollCancel) return false;
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (d.Read(r, left) < 0) return false;
        if (IsBattery(r)) return true;
    }
    return false;
}

struct Variant {
    std::vector<BYTE> request;
    int replyMs;
};
// 2E first: it answered on the G7; a model that only knows the other one costs one 700 ms wait once,
// after which the variant that worked is tried first.
const Variant kVariants[] = {
    { { 0x00, 0x55, 0x30, 0xA5, 0x2E, 0x2E }, 700 },
    { { 0x00, 0x55, 0x30, 0xA5, 0x0B, 0x2E, 0x01, 0x01 }, 800 },
};
int g_lastVariant = 0;  // index into kVariants

}  // namespace

void PollAjazzAj139(PollContext& ctx) {
    for (USHORT vid : { kVidReceiver, kVidCable }) {
        if (ctx.IsClaimed(vid, kPid)) continue;
        for (const HidColl* c : ctx.Find(vid, kPid, [](const HidColl& c) {
                 return c.page() == 0xFF01 && c.usage() == 0x0010 && c.outLen() >= 65 && c.inLen() >= 65;
             })) {
            HidDev d;
            if (!d.Open(*c)) continue;  // held by another program just now: the next poll tries again
            std::vector<BYTE> r;
            d.Flush();
            bool ok = false;
            for (int attempt = 0; attempt < 2 && !ok; attempt++) {  // the remembered variant, then the other one
                const Variant& v = kVariants[(g_lastVariant + attempt) % 2];
                if (d.Write(v.request) && ReadUntil(d, r, v.replyMs)) {
                    ok = true;
                    g_lastVariant = (g_lastVariant + attempt) % 2;
                }
                d.Flush();
            }
            if (!ok || r[8] > 100) continue;
            bool cable = vid == kVidCable;
            DeviceStatus s;
            s.key = L"aj139:" + Hex4(vid) + L":" + Hex4(kPid);
            s.name = HidProduct(*c);
            if (s.name.empty()) s.name = L"Wireless mouse";
            s.kind = DeviceKind::Mouse;
            s.via = cable ? L"USB cable" : L"2.4 GHz receiver";
            s.charging = r[9] != 0;
            s.connected = cable || r[8] > 0;  // 0 from the receiver: the mouse is off or out of range
            if (s.connected) s.percent = r[8];
            ctx.Add(s, vid, kPid);
            break;
        }
    }
}
