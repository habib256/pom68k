// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── A board's word on its next event ──
// The CPU wrappers sleep until Memory::cyclesToNextEvent() (EventBounds.h):
// nothing the machine can see may move before it. Two boards take the same
// accesses; one is ticked in one step to the event announced and over it, the
// other cycle by cycle. Before the event the interrupt level must not move;
// at it, one cycle early and one late, the two must hold the same state, byte
// for byte as a save state has it. The accesses arm what has a time of its
// own: both 6522s' timers and shift registers, the sound chip, the SCC, the
// floppy controller, the mouse.
//
// No asset is required; the ADB and power firmwares are run where they are
// found, and the boards with a PIC1654S transceiver need theirs. Exit 0 = OK.

#include "CentrisMemory.h"
#include "MacIIMemory.h"
#include "MscMemory.h"
#include "Pb030Memory.h"
#include "RbvMemory.h"
#include "SaveState.h"
#include "SonoraMemory.h"
#include "VaspMemory.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace {

int failures = 0;

struct Random {
    uint32_t s = 0x2F6E2B1;
    uint32_t operator()(uint32_t n) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s % n; }
};

template <class Memory> std::vector<uint8_t> state(Memory& m) {
    std::vector<uint8_t> out;
    sav::Writer w(out);
    m.visit(w);
    return out;
}

struct Map { uint32_t scc, swim, via2; };        // offsets in the I/O page; 0: none

// One access both boards take: a device armed, or read
template <class Memory> void access(Memory& a, Memory& b, const Map& at, Random& r) {
    uint32_t addr = 0x50F00000;
    uint8_t v = uint8_t(r(256));
    bool read = r(4) == 0;
    switch (r(at.swim ? 8 : 7)) {
        case 0: case 1: case 2: {                // a 6522: T1, T2, SR, ACR, IER
            static constexpr uint8_t kRegs[] = {4, 5, 8, 9, 10, 11, 14, 13};
            const unsigned reg = kRegs[r(8)];
            if (reg == 5 || reg == 9) v &= 3;    // (a short count, or it never ends)
            if (reg == 14) v |= 0x80;
            addr += (at.via2 && r(2) ? at.via2 : 0) + reg * 0x200;
            break;
        }
        case 3: case 4: {                        // the sound chip: mode, FIFO, IRQ enables
            static constexpr uint16_t kRegs[] = {0x000, 0x400, 0x801, 0x803, 0x804, 0x806, 0xF09, 0xF29};
            const unsigned reg = kRegs[r(8)];
            if (reg == 0x801) v = uint8_t(r(3));
            if (reg == 0xF09 || reg == 0xF29) v &= 1;
            addr += 0x14000 + reg;
            break;
        }
        case 5: case 6:                          // the SCC, control and data
            addr += at.scc + 2 * r(4);
            break;
        default:
            addr += at.swim + 0x200 * r(16);
            break;
    }
    if (read) { (void)a.read8(addr); (void)b.read8(addr); }
    else { a.write8(addr, v); b.write8(addr, v); }
}

template <class Make> void board(const char* name, const Map& at, Make make, bool transceiver = false) {
    auto lump = make(), fine = make();
    // A power manager takes the host's clock when it is built: not on the
    // same second for both, now and then.
    if constexpr (requires { lump->setRtcSeconds(0); }) { lump->setRtcSeconds(0xB0000000); fine->setRtcSeconds(0xB0000000); }
    // The ADB transceiver's byte model, which stands in without the firmware
    // dump, keeps a cadence and no time: its board promises a batch, no more.
    if constexpr (requires { lump->adbVia().lle(); }) {
        if (transceiver && !lump->adbVia().lle()) { std::printf("  %-12s not run: no ADB transceiver firmware here\n", name); return; }
    }
    Random r;
    long events = 0, cycles = 0, longest = 0;
    auto bad = [&](const char* what, long d) {
        std::printf("FAIL: [event_bounds] %s: %s (event %ld, announced %ld cycles ahead)\n", name, what, events, d);
        failures++;
    };
    const int before = failures;
    for (int round = 0; round < 400 && failures == before; round++) {
        for (uint32_t n = r(4); n; n--) access(*lump, *fine, at, r);
        lump->updateIrq(); fine->updateIrq();
        for (int e = 0; e < 3 && failures == before; e++, events++) {
            const int d = lump->cyclesToNextEvent();
            if (d < 1) { bad("a bound under one cycle", d); break; }
            const int now = std::min(d, 40000), level = fine->iplLevel();
            if (now > 1) lump->tick(now - 1);
            for (int i = 1; i < now; i++) {
                fine->tick(1);
                if (fine->iplLevel() != level) { bad("the interrupt level moved before the event", d); break; }
            }
            if (failures == before && lump->iplLevel() != level) bad("... in one step", d);
            const bool look = round % 8 == 0;
            if (failures == before && look && state(*lump) != state(*fine)) bad("one step and single cycles differ before the event", d);
            lump->tick(1); fine->tick(1);
            if (failures == before && lump->iplLevel() != fine->iplLevel()) bad("the interrupt level differs at the event", d);
            if (failures == before && look && state(*lump) != state(*fine)) bad("the states differ at the event", d);
            cycles += now;
            longest = std::max(longest, long(d));
        }
    }
    if (failures == before)
        std::printf("  %-12s %ld events over %ld cycles, the farthest %ld ahead\n", name, events, cycles, longest);
}

}  // namespace

int main() {
    const auto& core = pom68k::defaultCoreConfig();
    constexpr uint32_t kRam = 0x200000;
    const Map v8{0x4000, 0x16000, 0};
    board("IIsi", v8, [&] { return std::make_unique<RbvMemory>(core, kRam); });
    board("IIci", v8, [&] { return std::make_unique<RbvMemory>(core, kRam, 25000000, true); }, true);
    board("LC III", v8, [&] { return std::make_unique<SonoraMemory>(core, kRam); });
    board("IIvx", v8, [&] { return std::make_unique<VaspMemory>(core, kRam); });
    board("Mac II", {0x4000, 0x16000, 0x2000}, [&] { return std::make_unique<MacIIMemory>(core, kRam); }, true);
    board("Duo 230", {0x4000, 0, 0}, [&] { return std::make_unique<MscMemory>(core, kRam); });
    board("PowerBook 170", v8, [&] { return std::make_unique<Pb030Memory>(core, kRam); });
    board("Centris 650", {0xC000, 0x1E000, 0}, [&] { return std::make_unique<CentrisMemory>(core, kRam); }, true);
    std::printf("event_bounds_test: %s\n", failures ? "FAIL" : "OK");
    return failures ? 1 : 0;
}
