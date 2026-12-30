// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Wait loops made in one step, against the interpreter ──
// The engine makes the turns of a loop that waits on a device register in one
// step (src/jit/JitPollSkip.h). Here two CPUs run each such loop, one on
// Moira's own loop, one through the engine: the register changes at instants
// drawn beforehand, slices end and device deadlines fall anywhere, the
// deadline handler moves the interrupt level. At each slice's end and inside
// each handler the clock, the devices' last tick and the whole core must be
// equal. A register is read either beside the devices' time or after a tick()
// of theirs, as the boards do both. The loops the step may take must be taken,
// and those it may not (a write, a moving address, a counter the test itself
// reads) never.
//
// Asset-free. Exit 0 = OK, 77 = no native backend in this build.

#include "MoiraCompat.h"
#include "JitTestConfig.h"
#include "jit/JitEngine.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using moira::i64;
using moira::u16;
using moira::u32;
using moira::u64;
using moira::u8;

int failures = 0;

constexpr u32 kRam = 1u << 18, kCode = 0x4000, kStack = 0x8000, kHandler = 0x1000;
constexpr u32 kDevice = 0x100000;                // one page, outside the RAM

struct Random {
    u32 s;
    u32 operator()(u32 n) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s % n; }
};

class Cpu : public MoiraCompat {
public:
    explicit Cpu(bool m040) : ram(kRam) { setModel(m040 ? moira::CPUModel::M68040 : moira::CPUModel::M68030); }
    std::vector<u8> ram;
    std::vector<i64> flips;                      // when the register's value changes
    bool ticks = false;                          // a read ticks the devices first
    mutable i64 periph = 0;                      // their last tick
    mutable i64 read = 0;                        // the register's last read
    i64 deadline = INT64_MAX;
    Random at{0x5EED1};
    std::vector<u64> log;
    long skipped = 0;
    void put(u32 a, u16 v) { ram[a] = u8(v >> 8); ram[a + 1] = u8(v); }
    void put32(u32 a, u32 v) { put(a, u16(v >> 16)); put(a + 2, u16(v)); }
    size_t flip(i64 t) const { return size_t(std::upper_bound(flips.begin(), flips.end(), t) - flips.begin()); }
    void due() {
        periph = clock;
        log.push_back(pomChecksumKeepingWindow() ^ u64(clock) << 20);
        setIPL(at(3) ? 0 : 3);
        deadline = clock + 40 + at(6000);
    }
    void sync(int cycles) override { clock += cycles; if (clock >= deadline) due(); }
private:
    u8 device() const { if (ticks) periph = clock; read = clock; return flip(clock) & 1 ? 0xFF : 0x00; }
    static bool isDevice(u32 a) { return a >> 12 == kDevice >> 12; }
    u8 read8(u32 a) const override { return isDevice(a) ? device() : a < kRam ? ram[a] : 0xFF; }
    u16 read16(u32 a) const override { return u16(read8(a) << 8 | read8(a + 1)); }
    void write8(u32 a, u8 v) const override { if (a < kRam) const_cast<Cpu*>(this)->ram[a] = v; }
    void write16(u32 a, u16 v) const override { write8(a, u8(v >> 8)); write8(a + 1, u8(v)); }
    u8 dsack(u32) const override { return moira::DSACK_16; }
    bool ciin(u32 a) const override { return isDevice(a); }
    const u8* fetchSpan(u32 a, u32& len) const override { len = a < kRam ? kRam - a : 0; return len ? ram.data() + a : nullptr; }
};

struct Loop {
    const char* name;
    bool taken;                                  // the step must take it; else must not
    std::vector<u16> code;                       // A3: the device page, A0: a register in it
};

// Every loop ends when the bit is set (or its counter runs out); what follows
// starts it over, a word of RAM one more.
const std::vector<Loop> kLoops = {
    {"BTST #6,$40(A3) / DBNE D1", true, {0x082B, 0x0006, 0x0040, 0x56C9, 0xFFF8}},
    {"MOVE.B $804(A3),D0 / BTST #1,D0 / BEQ.S", true, {0x102B, 0x0804, 0x0800, 0x0001, 0x67F6}},
    {"BTST #0,(A0) / DBF D1", true, {0x0810, 0x0000, 0x51C9, 0xFFFA}},
    {"BTST #0,(A0) / BEQ.S", true, {0x0810, 0x0000, 0x67FA}},
    {"TST.B $100010.L / BPL.W", true, {0x4A39, 0x0010, 0x0010, 0x6A00, 0xFFF8}},
    {"BTST D2,(A0) / BEQ.S", true, {0x0510, 0x67FC}},
    {"CMPI.B #$FF,(A0) / BNE.S", true, {0x0C10, 0x00FF, 0x66FA}},
    {"MOVE.B (A0),D0 / ANDI.B #4,D0 / BEQ.S", true, {0x1010, 0x0200, 0x0004, 0x67F8}},
    {"MOVE.B (A0),D0 / MOVE.B D0,(A1) / BEQ.S", false, {0x1010, 0x1280, 0x67FA}},
    {"MOVE.B (A0),D0 / ADDQ.L #1,D3 / TST.B D0 / BEQ.S", false, {0x1010, 0x5283, 0x4A00, 0x67F8}},
    {"MOVE.B (A0),D1 / BTST #0,D1 / DBNE D1", false, {0x1210, 0x0801, 0x0000, 0x56C9, 0xFFF8}},
};

void run(const Loop& loop, bool m040, bool ticks, u32 seed) {
    auto ref = std::make_unique<Cpu>(m040), nat = std::make_unique<Cpu>(m040);
    Random r{seed};
    std::vector<i64> flips;
    for (i64 t = 0; t < 400000;) flips.push_back(t += 30 + r(r(4) ? 9000 : 200));
    std::vector<u16> code = loop.code;
    for (int w : {0x5279, 0x0000, 0x2000, 0x323C, int(200 + r(3000))}) code.push_back(u16(w));   // ADDQ.W #1,$2000.L; MOVE.W #n,D1
    code.push_back(0x6000); code.push_back(u16(-2 * int(code.size())));                         // BRA.W to the loop
    for (Cpu* c : {ref.get(), nat.get()}) {
        for (u32 v = 0; v < 256; v++) c->put32(4 * v, kHandler);
        c->put32(0, kStack); c->put32(4, kCode);
        c->put(kHandler, 0x4E73);                                                            // RTE
        for (size_t i = 0; i < code.size(); i++) c->put(kCode + 2 * u32(i), code[i]);
        c->flips = flips;
        c->ticks = ticks;
        c->reset();
        c->setSR(0x2000);
        c->setCACR(m040 ? 0x8000 : 1);
        c->setA(0, kDevice + 0x10); c->setA(1, 0x3000); c->setA(3, kDevice);
        c->setD(1, 0x12340000u | r(1) | 500); c->setD(2, 5);
        c->deadline = 1000;
    }
    nat->setFetchWindow(true);
    if (m040) ref->setFetchWindow(true);
    jit::ResolvedConfig config = testjit::resolveFromEnvironment();
    config.backend = m040 ? "native040" : "native030";
    config.fetchWindow = true;
    config.blockCache = false;
    config.hot = 1;
    config.hotExplicit = true;
    jit::MemoryHooks h;
    h.self = nat.get();
    h.codeSpan = [](void* c, u32 p, u32& len) -> const u8* {
        len = p < kRam ? kRam - p : 0;
        return len ? static_cast<Cpu*>(c)->ram.data() + p : nullptr;
    };
    h.dataSpan = [](void* c, u32 p, u32& len, int) -> u8* {
        len = p < kRam ? kRam - p : 0;
        return len ? static_cast<Cpu*>(c)->ram.data() + p : nullptr;
    };
    jit::Engine engine(*nat, h, m040 ? jit::kGuest68040 : jit::kGuest68030, config);
    engine.setEnabled(true);
    engine.setPeriphDeadline(&nat->deadline, [](moira::Moira* c) { static_cast<Cpu*>(c)->due(); });
    engine.setSyncTapsIdle([](void*) { return true; }, nat.get());
    nat->pomPeriphClock = &nat->periph;
    // What a board answers through MoiraCpu::hookPollLoops()
    nat->pomPollHold = [](moira::Moira* m) -> i64 {
        auto& c = *static_cast<Cpu*>(m);
        const size_t i = c.flip(c.read);
        return i < c.flips.size() ? c.flips[i] : INT64_MAX;
    };
    nat->pomPollSkipped = [](moira::Moira* m, u32 turns, i64 by, bool ticked) {
        auto& c = *static_cast<Cpu*>(m);
        c.skipped += turns;
        if (ticked) c.periph += by;
        c.read += by;
        c.setClock(c.getClock() + by);
    };
    for (i64 target = 0; target < 380000;) {
        target += 1 + r(r(3) ? 20000 : 300);
        ref->executeUntil(target);
        engine.executeUntil(target);
        const bool same = ref->getClock() == nat->getClock() && ref->periph == nat->periph && ref->log == nat->log &&
                          ref->pomChecksumKeepingWindow() == nat->pomChecksumKeepingWindow() && ref->ram == nat->ram;
        if (same) continue;
        std::printf("FAIL: [jit_poll_skip] 68%s, %s%s, seed %u: clock %lld and %lld, tick %lld and %lld, D1 $%X and $%X, pc $%X and $%X\n",
                    m040 ? "040" : "030", loop.name, ticks ? ", ticking" : "", seed, (long long)ref->getClock(), (long long)nat->getClock(),
                    (long long)ref->periph, (long long)nat->periph, ref->getD(1), nat->getD(1), ref->getPC0(), nat->getPC0());
        failures++;
        return;
    }
    if (loop.taken != (nat->skipped > 0)) {
        std::printf("FAIL: [jit_poll_skip] 68%s, %s%s: %ld turns made in one step\n", m040 ? "040" : "030", loop.name, ticks ? ", ticking" : "", nat->skipped);
        failures++;
    }
    static long total = 0, loops = 0;
    total += nat->skipped;
    if (++loops % (kLoops.size() * 2) == 0) { std::printf("  68%s: %ld turns made in one step\n", m040 ? "040" : "030", total); total = 0; }
}

}  // namespace

int main() {
    bool any = false;
    for (const bool m040 : {false, true}) {
        const char* name = m040 ? "native040" : "native030";
        {
            Cpu probe(m040);
            jit::ResolvedConfig config = testjit::resolveFromEnvironment();
            config.backend = name;
            jit::Engine engine(probe, jit::MemoryHooks{}, m040 ? jit::kGuest68040 : jit::kGuest68030, config);
            if (std::string(engine.backendName()) != name) { std::printf("  %s: not in this build\n", name); continue; }
        }
        any = true;
        for (u32 seed = 1; seed <= 8; seed++)
            for (const Loop& loop : kLoops)
                for (const bool ticks : {false, true}) run(loop, m040, ticks, seed * 0x9E3779B1u);
    }
    if (!any) { std::printf("SKIP: [jit_poll_skip] no native backend\n"); return 77; }
    std::printf("jit_poll_skip_test: %s\n", failures ? "FAIL" : "OK");
    return failures ? 1 : 0;
}
