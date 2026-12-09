// Evision keyboards on the shared 320F receiver / cable pair: ATK V75X and WOB Rainy75.
//   Channel: vendor collection FF1C:0092, report id 04 (32-byte reports on the V75X, 64 on the Rainy75).
//   Input report 04: [04][..][..][1A][len][off off][status][percent][state]
//     status FE/FF = rejected; percent 0..100; state 1 (or 2 on the V75X) = charging.
//
// ATK V75X (receiver "ATK V75X 2.4G Dongle", cable "ATK V75X"): output report 04, 31 payload bytes:
//   [04][seq lo][seq hi][1A][00 ...]; the reply echoes the sequence bytes.
// From HaloBattery (github.com/HeyOkay/HaloBattery, providers/atk_keyboard.py, MIT) and ATK HUB 3.2.29's
// Evision keyboard driver (keyboard-info.util-*.js). HaloBattery only asks over the receiver while the
// keyboard is being typed on, so a sleeping keyboard is not woken; this app asks at most every
// 10 minutes over the receiver instead (every poll on the cable, which powers the keyboard anyway).
//
// WOB Rainy75 (receiver 320F:5088, cable 320F:5055; the receiver calls itself "Wireless Gaming Keyboard"):
//   Request 04 20 00 1A 06 00 00 00 zero-padded to the report length (checksum 20 = 1A + 06, command 1A,
//   payload length 06, offset 0). Reply: [1..2] is a checksum field and need not echo the request,
//   [7] status, [8] percent, [9] charging (1 = active). Over 2.4G the first request usually gets no
//   reply and later ones answer after 5.5-7 s (measured on a Rainy75 RGB: "04 20 00 1A 06 00 00 00 56 00"
//   = 86 %), so the request is repeated every 1.5 s inside one 15 s window, first match wins. The
//   vendor command shares the radio with the key reports: every frame is sent only after 300 ms without
//   keyboard/mouse input (github.com/zzixxxx/Rainy75Desktop, reverse engineered from WOB's web driver;
//   Rainy75-RGB-Driver-beta.exe).
// Both exchanges are read-only.
#include "drivers.h"

#include <algorithm>
#include <cwctype>
#include <map>

namespace {

constexpr USHORT kVid = 0x320F, kReceiver = 0x5088, kCable = 0x5055;
constexpr ULONGLONG kReceiverIntervalMs = 10 * 60 * 1000;  // over the receiver: ask at most every 10 min
constexpr ULONGLONG kRetryUnknownMs = 60 * 1000;           // ... but retry every minute until the first reading
constexpr ULONGLONG kCableIntervalMs = 30 * 1000;
constexpr int kResendMs = 1500;                             // measured: the first request often gets no reply at all,
constexpr int kWindowMs = 15000;                            // later ones answer after 5.5-7 s; 15 s / 1.5 s covers it
constexpr DWORD kIdleMs = 300;                               // never send while the user is typing ...
constexpr ULONGLONG kIdleMaxWaitMs = 3000;                  // ... for more than 3 s

struct Cache {
    ULONGLONG lastAsk = 0;
    int percent = -1;
    bool charging = false;
};
std::map<USHORT, Cache> g_cache;

bool IsAtkName(const std::wstring& name) { return _wcsnicmp(name.c_str(), L"ATK", 3) == 0; }

std::wstring Hex(const std::vector<BYTE>& b) {
    std::wstring s;
    wchar_t two[4];
    for (size_t i = 0; i < b.size() && i < 72; i++) {
        swprintf(two, 4, L"%02X ", b[i]);
        s += two;
        if ((i + 1) % 16 == 0) s += L"\n      ";
    }
    return s;
}

// Waits (without blocking longer than kIdleMaxWaitMs) for kIdleMs without keyboard/mouse input, so a
// vendor frame is not sent in the middle of a key press on the keyboard being queried. A user who is
// active for the whole time must not starve the exchange: after kIdleMaxWaitMs the frame goes out anyway.
bool WaitForIdle(ULONGLONG deadline) {
    ULONGLONG giveUp = (std::min)(deadline, GetTickCount64() + kIdleMaxWaitMs);
    for (;;) {
        if (g_pollCancel || GetTickCount64() >= giveUp) return true;
        LASTINPUTINFO li{ sizeof(li) };
        // Both are 32-bit tick counts: their difference stays right across the wrap at 49.7 days of uptime
        // (LASTINPUTINFO carries GetTickCount()'s value, not GetTickCount64()'s).
        DWORD idle = GetLastInputInfo(&li) ? GetTickCount() - li.dwTime : kIdleMs;
        if (idle >= kIdleMs) return true;
        Sleep(50);
    }
}

// True when a frame is byte-for-byte the request that was just written, zero-padded to the report
// length -- i.e. the receiver echoing it back (or an empty answer), not a battery reply. Such a frame
// passes every check below and its [8] reads as 0 %, so it has to be dropped explicitly. A real reply
// always differs in at least one byte: the percent, the charging flag or the status byte. The cost is
// that a genuine "0 % and not charging" answer is indistinguishable from an echo and is skipped too,
// which is the safe direction: the last reading is kept instead of showing a false 0 %.
bool IsEchoOfRequest(const std::vector<BYTE>& frame, const std::vector<BYTE>& req) {
    if (frame.size() < req.size()) return false;
    for (size_t i = 0; i < frame.size(); i++) {
        BYTE want = i < req.size() ? req[i] : 0;
        if (frame[i] != want) return false;
    }
    return true;
}

// One request; on the receiver it is repeated every kResendMs until the deadline.
bool ReadBattery(const HidColl& c, bool atkVariant, int& percent, bool& charging) {
    HidDev d;
    if (!d.Open(c)) return false;
    std::vector<BYTE> req;
    if (atkVariant) {
        static USHORT seq = 0;
        seq = (USHORT)(seq % 0xFFFF + 1);
        req.assign(32, 0);
        req[1] = (BYTE)(seq & 0xFF);
        req[2] = (BYTE)(seq >> 8);
        req[3] = 0x1A;
    } else {
        req.assign(8, 0);
        req[1] = 0x20;  // checksum of the request: 1A + 06
        req[3] = 0x1A;  // battery command
        req[4] = 0x06;  // payload length
        req[5] = 0x00;  // offset
        req[6] = 0x00;
    }
    req[0] = 0x04;
    bool receiver = c.pid == kReceiver;
    ULONGLONG end = GetTickCount64() + (receiver ? kWindowMs : 1000);
    ULONGLONG nextSend = 0;
    d.Flush();
    for (;;) {
        if (g_pollCancel) return false;  // the app is quitting: do not sit out the rest of the window
        ULONGLONG now = GetTickCount64();
        if ((LONGLONG)end - (LONGLONG)now <= 0) return false;
        if (now >= nextSend) {
            if (receiver) WaitForIdle(end);  // skip the typing; after 3 s of activity send anyway
            if (!d.Write(req)) return false;
            nextSend = GetTickCount64() + kResendMs;
            continue;
        }
        ULONGLONG waitUntil = nextSend < end ? nextSend : end;
        int left = (int)((LONGLONG)waitUntil - (LONGLONG)GetTickCount64());
        if (left <= 0) continue;
        std::vector<BYTE> r;
        int n = d.Read(r, left);
        if (n < 10 || r[0] != 0x04 || r[3] != 0x1A) continue;
        if (IsEchoOfRequest(r, req)) continue;  // our own request coming back: not a reply
        if (r[7] == 0xFE || r[7] == 0xFF) return false;  // rejected
        if (r[8] > 100) continue;
        if (atkVariant) {
            if (r[1] != req[1] || r[2] != req[2] || r[5] || r[6]) continue;  // echo of another request
            if (r[9] > 2) return false;
            percent = r[8];
            charging = r[9] == 1 || r[9] == 2;
        } else {
            percent = r[8];
            charging = r[9] == 1;
        }
        return true;
    }
}

std::wstring CleanName(const std::wstring& raw, bool atkVariant, bool cable) {
    std::wstring name = raw;
    while (!name.empty() && iswspace(name.back())) name.pop_back();
    if (atkVariant) {
        size_t cut = name.rfind(L" Dongle");
        if (cable && cut != std::wstring::npos) name.resize(cut);
        return name;
    }
    std::wstring lower = name;
    for (auto& ch : lower) ch = towlower(ch);
    if (lower.find(L"rainy") != std::wstring::npos) {
        // "WOB Rainy75 2.4G Dongle" / "WOB Rainy75" -> "WOB Rainy75"
        for (const wchar_t* suffix : { L" Dongle", L" Receiver", L" 2.4G" }) {
            size_t l = wcslen(suffix);
            if (name.size() > l && name.compare(name.size() - l, l, suffix) == 0) name.resize(name.size() - l);
        }
        return name;
    }
    // No model in the product string: the receiver calls itself "Wireless Gaming Keyboard". The protocol
    // is WOB's, so use the model it was reverse engineered from (the [names] section can override it).
    return L"WOB Rainy75";
}

bool FindChannel(PollContext& ctx, USHORT pid, const HidColl** out, bool* atkVariant, std::wstring* name) {
    for (const HidColl* c : ctx.Find(kVid, pid, [](const HidColl& c) {
             return c.page() == 0xFF1C && c.usage() == 0x0092 && c.outLen() >= 32 && c.inLen() >= 32;
         })) {
        std::wstring raw = HidProduct(*c);
        *out = c;
        *name = raw;
        *atkVariant = IsAtkName(raw);
        return true;
    }
    return false;
}

}  // namespace

void PollEvisionKeyboard(PollContext& ctx) {
    for (USHORT pid : { kCable, kReceiver }) {  // the cable wins when both are connected
        if (ctx.IsClaimed(kVid, pid)) continue;
        const HidColl* c = nullptr;
        bool atkVariant = false;
        std::wstring raw;
        if (!FindChannel(ctx, pid, &c, &atkVariant, &raw)) continue;
        bool cable = pid == kCable;
        Cache& cache = g_cache[pid];
        ULONGLONG now = GetTickCount64();
        ULONGLONG interval = cable ? kCableIntervalMs : (cache.percent < 0 ? kRetryUnknownMs : kReceiverIntervalMs);
        bool ask = !cache.lastAsk || now - cache.lastAsk >= interval;
        int percent = -1;
        bool charging = false;
        if (ask) {
            cache.lastAsk = now;
            if (ReadBattery(*c, atkVariant, percent, charging)) {
                cache.percent = percent;
                cache.charging = charging;
            }
        }
        if (cache.percent < 0 && !ask) continue;  // never answered: nothing to show yet
        DeviceStatus s;
        s.key = L"evision_keyboard";  // one entry for the keyboard on either connection
        s.name = CleanName(raw, atkVariant, cable);
        s.kind = DeviceKind::Keyboard;
        s.via = cable ? L"USB cable" : L"2.4 GHz receiver";
        s.graceSec = 1800;
        if (ask && percent < 0) {
            // No reply this time (asleep, off, busy or the user is typing): keep showing the last
            // reading instead of dropping to "--". percent stays -1 only when nothing was ever read.
            s.percent = cache.percent;
            s.charging = cache.charging;
            s.asleep = true;
        } else {
            s.percent = ask ? percent : cache.percent;
            s.charging = ask ? charging : cache.charging;
            if (s.percent < 0) s.asleep = true;
        }
        ctx.Add(s, kVid, pid);
        if (cable) ctx.Claim(kVid, kReceiver);
        return;
    }
}

std::wstring ProbeEvisionKeyboard() {
    std::wstring out = L"Evision keyboard channel (320F:5088 receiver / 5055 cable, FF1C:0092):\n";
    PollContext ctx;
    ctx.colls = EnumHid();
    bool found = false;
    for (USHORT pid : { kCable, kReceiver }) {
        const HidColl* c = nullptr;
        bool atkVariant = false;
        std::wstring raw;
        if (!FindChannel(ctx, pid, &c, &atkVariant, &raw)) continue;
        found = true;
        wchar_t line[256];
        swprintf(line, 256, L"  %04X:%04X  iface %d  %04X:%04X  in %u out %u  product \"%s\"  (%s variant)\n", c->vid, c->pid, c->iface,
                 c->page(), c->usage(), c->inLen(), c->outLen(), raw.c_str(), atkVariant ? L"ATK" : L"Rainy");
        out += line;

        // Verbose exchange: the same request as ReadBattery, but every report is logged.
        std::vector<BYTE> req(8, 0);
        req[0] = 0x04;
        if (atkVariant) {
            req.assign(32, 0);
            req[1] = 0x11;
            req[2] = 0x22;
            req[3] = 0x1A;
        } else {
            req[1] = 0x20;
            req[3] = 0x1A;
            req[4] = 0x06;
        }
        HidDev d;
        if (!d.Open(*c)) {
            out += L"  open failed\n";
            continue;
        }
        d.Flush();
        bool wrote = d.Write(req);
        swprintf(line, 256, L"  request (%d bytes): %s\n", (int)req.size(), Hex(req).c_str());
        out += line;
        swprintf(line, 256, L"  WriteFile: %s\n", wrote ? L"ok" : L"FAILED");
        out += line;
        if (!wrote) {
            // Collections without an interrupt OUT pipe: HidD_SetOutputReport instead.
            std::vector<BYTE> r;
            int n = d.SetOutputAndRead(req, r, 2000);
            swprintf(line, 256, L"  SetOutputAndRead: %d bytes %s\n", n, n > 0 ? Hex(r).c_str() : L"");
            out += line;
            if (n <= 0) continue;
        }
        ULONGLONG end = GetTickCount64() + 20000;
        int frames = 0;
        ULONGLONG nextSend = GetTickCount64() + 1500;
        while ((LONGLONG)end - (LONGLONG)GetTickCount64() > 0) {
            ULONGLONG now = GetTickCount64();
            if (now >= nextSend) {
                d.Write(req);
                nextSend = now + 1500;
            }
            int left = (int)((LONGLONG)(nextSend < end ? nextSend : end) - (LONGLONG)GetTickCount64());
            if (left <= 0) continue;
            std::vector<BYTE> r;
            int n = d.Read(r, left);
            if (n <= 0) continue;
            frames++;
            swprintf(line, 256, L"  frame #%d after %llu ms (%d bytes): %s\n", frames, GetTickCount64() - (end - 20000), n,
                     Hex(r).c_str());
            out += line;
            if (frames >= 12) break;
        }
        swprintf(line, 256, L"  frames received: %d\n", frames);
        out += line;
        d.Close();
        // The real exchange path, for comparison.
        LASTINPUTINFO li{ sizeof(li) };
        DWORD idleBefore = 0;  // how long the user had been idle when the exchange began
        if (GetLastInputInfo(&li)) idleBefore = GetTickCount() - li.dwTime;
        int percent = -1;
        bool charging = false;
        ULONGLONG t0 = GetTickCount64();
        bool ok = ReadBattery(*c, atkVariant, percent, charging);
        swprintf(line, 256, L"  ReadBattery: %s percent=%d charging=%d (%llu ms), idle before=%lu ms\n", ok ? L"OK" : L"no reply",
                 percent, charging ? 1 : 0, GetTickCount64() - t0, (unsigned long)idleBefore);
        out += line;
    }
    if (!found) out += L"  channel not found: receiver unplugged, or the keyboard is in Bluetooth mode\n";
    return out;
}
