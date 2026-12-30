// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── native030's runs against the interpreter, boundary by boundary ──
// jit_program_fuzz compares random programs; this gate builds the situations
// a compiled run of the 68030 must refuse or reproduce and that random code
// meets rarely: a cache line whose tag changes, stale cached code, a latch
// that outlives its cache entry or a privilege change, a page the cache may
// not keep, a page boundary, an instruction whose second longword changed, a
// branch whose two paths know different things of the cache.
// Two CPUs run the same program, one on Moira's own loop and bus (the
// oracle), one through the engine under native030 with every run compiled at
// its first visit. Each case sweeps the end of a slice, then a device
// deadline, over every clock value of its program: at each stop, and inside
// each deadline handler, the registers and the checksum of the whole core
// (caches, latch, ATC history bits, cycle budget) must be equal. The
// handler moves the IPL pins. A case states whether runs must have executed.
//
// Asset-free. Exit 0 = OK, 77 = native030 not in this build, else failures.

#include "MoiraCompat.h"
#include "JitTestConfig.h"
#include "jit/JitEngine.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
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

constexpr u32 kRam = 1u << 20;
constexpr u32 kCode = 0x20000;      // logical; the MMU cases map it to kPhys
constexpr u32 kPhys = 0x30000;
constexpr u32 kTables = 0x40000;
// A STERM port from here on, whatever Port says; 64 pages above kPhys, so that
// both share one entry of the port memo (pomNative030Page)
constexpr u32 kFast = 0x70000;
constexpr u32 kData = 0x10000;       // the operands of the data cases, and the page after
// The last megabyte of the address space is the RAM again, as host memory too
constexpr u32 kTop = 0u - kRam;
constexpr u32 kStack = 0x18000;
constexpr u32 kHandler = 0x1000;
constexpr u32 kRestart = 0x1100;

// What terminates a bus cycle, by physical address
struct Port {
    u8 dsack = moira::DSACK_16, sterm = 0;
    bool ciin = false;
    bool split = false;
    u32 inhibited = ~0u;             // the one page whose device asserts CIIN
    u32 device = ~0u;                // the one page that is not host memory
};

class Cpu : public MoiraCompat {
public:
    Cpu() : ram(kRam) { setModel(moira::CPUModel::M68030); }
    std::vector<u8> ram;
    Port port;
    i64 deadline = INT64_MAX, period = 0;
    int calls = 0;
    std::function<void(Cpu&, int)> tick;   // what the handler does, in place of moving the pins
    std::vector<u64> log;            // one digest per handler call
    std::vector<u64> kinds;          // ... with what identifies it
    u16 word(u32 a) const { return u16(ram[a & (kRam - 1)] << 8 | ram[(a + 1) & (kRam - 1)]); }
    void put(u32 a, u16 v) { ram[a & (kRam - 1)] = u8(v >> 8); ram[(a + 1) & (kRam - 1)] = u8(v); }
    void put32(u32 a, u32 v) { put(a, u16(v >> 16)); put(a + 2, u16(v)); }
    void due() {
        log.push_back(pomChecksumKeepingWindow());
        kinds.push_back(u64(getClock()) << 24 | (getPC0() & 0xFFFFFF));
        deadline = INT64_MAX;
        if (tick) tick(*this, calls++);
        else setIPL(calls++ & 1 ? 0 : 3);
        deadline = period ? getClock() + period : INT64_MAX;
    }
    void sync(int cycles) override { clock += cycles; if (clock >= deadline) due(); }
    // What a RTE leaves when its frame says a data cycle was completed and the
    // resumed instruction did not take it: the next read asks for it
    void completeRead(u32 pc, u32 addr, u32 value) {
        dataCycle.pc = pc; dataCycle.addr = addr; dataCycle.data = value;
        dataCycle.ssw = u16(moira::SSW030::RW | 5);                     // a long read, supervisor data
        dataCycle.completed = true;
    }
    // Accesses in the space DFC names, as between the two halves of a MOVES
    void redirectFC(u8 dfc) { setDFC(dfc); fcSource = 2; }
    void forgetHistory() { for (auto& e : mmu.mmu030.atc) e.history = false; }
private:
    // A device's register is a clock: what it answers says when it was read
    bool isDevice(u32 a) const { return (a & ~0xFFFu) == port.device; }
    u8 read8(u32 a) const override { return isDevice(a) ? u8(getClock() >> 1) : ram[a & (kRam - 1)]; }
    u16 read16(u32 a) const override { return isDevice(a) ? u16(getClock() >> 1) : word(a); }
    void write8(u32 a, u8 v) const override { const_cast<Cpu*>(this)->ram[a & (kRam - 1)] = v; }
    void write16(u32 a, u16 v) const override { write8(a, u8(v >> 8)); write8(a + 1, u8(v)); }
    bool odd(u32 a) const { return port.split && (a & 0x800); }
    u8 dsack(u32 a) const override { return a >= kFast ? moira::DSACK_32 : odd(a) ? moira::DSACK_16 : port.dsack; }
    u8 sterm(u32 a) const override { return a >= kFast ? moira::STERM : port.sterm; }
    bool ciin(u32 a) const override { return port.ciin || (a & ~0xFFFu) == port.inhibited; }
    const u8* fetchSpan(u32 phys, u32& len) const override {
        if (phys >= kTop) phys &= kRam - 1;
        const u32 end = phys < port.device ? std::min(kRam, port.device) : kRam;
        len = phys < end && (phys & ~0xFFFu) != port.device ? end - phys : 0;
        return len ? ram.data() + phys : nullptr;
    }
};

struct Setup {
    u32 cacr = 1;                    // EI
    u16 sr = 0x2700;
    Port port;
    int mmu = 0;                     // 0 off, else the page size's log2
    bool ciPage = false;             // the code page's CI bit
    u32 ciData = ~0u;                // another page's
    u32 wpData = ~0u;                // a write-protected page
    u32 moved = ~0u;                 // a page mapped $3000 further
    u32 tt0 = 0;
    u32 at = kCode;
    int slices = 0;                  // slice lengths swept (0: the default)
    bool m040 = false;               // a 68040 under native040, whose runs share the compiler
};

enum class Native { Some, None, Most };

struct Rig {
    std::unique_ptr<Cpu> ref = std::make_unique<Cpu>(), nat = std::make_unique<Cpu>();
    std::unique_ptr<jit::Engine> engine;
    std::string name;
    Setup s;
    bool failed = false;

    Rig(const char* n, const Setup& setup, const std::vector<u16>& code) : name(n), s(setup) {
        for (Cpu* c : {ref.get(), nat.get()}) {
            if (s.m040) c->setModel(moira::CPUModel::M68040);
            for (u32 v = 0; v < 256; v++) c->put32(4 * v, kHandler);
            c->put32(0, kStack);
            c->put32(4, s.at);
            c->put(kHandler, 0x4E73);                                   // RTE
            // An address error starts the program over: MOVEA.L #kStack,A7; JMP
            c->put32(4 * 3, kRestart);
            if (s.wpData != ~0u) c->put32(4 * 2, kRestart);           // ... and so does a refused store
            c->put(kRestart, 0x2E7C); c->put32(kRestart + 2, kStack);
            c->put(kRestart + 6, 0x4EF9); c->put32(kRestart + 8, s.at);
            c->port = s.port;
            const u32 phys = s.mmu ? s.at - kCode + kPhys : s.at;
            for (size_t i = 0; i < code.size(); i++) c->put(phys + 2 * u32(i), code[i]);
            c->reset();
            c->setSR(s.sr);
            c->setISP(kStack); c->setUSP(kStack - 0x1000); c->setMSP(kStack - 0x2000);
            c->setCACR(s.cacr);
            if (s.mmu) mapOn(*c);
            c->setTT0(s.tt0);
            c->setPC(s.at); c->setPC0(s.at);
            c->setIRD(code[0]); c->setIRC(code[1]);
        }
        nat->setFetchWindow(true);
        jit::ResolvedConfig config = testjit::resolveFromEnvironment();
        config.backend = s.m040 ? "native040" : "native030";
        config.fetchWindow = true;
        config.blockCache = false;
        config.hot = 1;
        config.hotExplicit = true;
        jit::MemoryHooks h;
        h.self = nat.get();
        h.codeSpan = [](void* c, u32 p, u32& len) -> const u8* {
            if (p >= kTop) p &= kRam - 1;
            len = p < kRam ? kRam - p : 0;
            return len ? static_cast<Cpu*>(c)->ram.data() + p : nullptr;
        };
        h.dataSpan = [](void* c, u32 p, u32& len, int) -> u8* {
            Cpu& m = *static_cast<Cpu*>(c);
            const u32 page = p & ~0xFFFu;
            len = p < kRam && page != m.port.device ? page + 0x1000 - p : 0;
            return len ? m.ram.data() + p : nullptr;
        };
        engine = std::make_unique<jit::Engine>(*nat, h, s.m040 ? jit::kGuest68040 : jit::kGuest68030, config);
        engine->setEnabled(true);
        engine->setPeriphDeadline(&nat->deadline, [](moira::Moira* c) { static_cast<Cpu*>(c)->due(); });
        engine->setSyncTapsIdle([](void*) { return true; }, nat.get());
    }
    // Two levels of short descriptors, the first megabyte in pages, the rest
    // identity ([B] MC68030UM 9.5, 9.7.1: E, PS, IS 8, TIA 4, TIB)
    void mapOn(Cpu& c) const {
        const u32 ps = u32(s.mmu), tib = 20 - ps, page = 1u << ps;
        c.put32(kTables, (kTables + 0x1000) | 2);
        for (u32 i = 1; i < 16; i++) c.put32(kTables + 4 * i, i << 20 | 1);
        for (u32 j = 0; j < 1u << tib; j++) {
            const u32 log = j << ps;
            const bool code = log + page > kCode && log < kCode + 0x4000;
            const u32 phys = code ? log - kCode + kPhys : log == s.moved ? log + 0x3000 : log;
            c.put32(kTables + 0x1000 + 4 * j, phys | ((code && s.ciPage) || log == s.ciData ? 0x40 : 0) | (log == s.wpData ? 0x14 : 0) | 1);
        }
        c.setCRP(u64(0x7FFF0002) << 32 | kTables);
        c.setTC(0x80000000u | ps << 20 | 8u << 16 | 4u << 12 | tib << 8);
    }
    template <class F> void both(F f) { f(*ref); f(*nat); }
    u32 phys(u32 a) const { return s.mmu ? a - kCode + kPhys : a; }
    // A store into the program, as a guest's or a DMA's: no cache clear
    void patch(u32 a, u16 v) { both([&](Cpu& c) { c.put(phys(a), v); }); }
    void clearICache() { both([&](Cpu& c) { c.setCACR(s.cacr | 8); }); }
    void clearEntry(u32 a) { both([&](Cpu& c) { c.setCAAR(a); c.setCACR(s.cacr | 4); }); }
    void flipSuper() { both([](Cpu& c) { c.setSR(c.getSR() ^ 0x2000); }); }
    u64 native() const {
        const auto& st = engine->stats();
        return st.instrs.load() - st.slowInstrs.load() - st.windowInstrs.load() - st.traceInstrs.load();
    }
    bool same(const std::string& when) {
        if (failed) return false;
        auto bad = [&](const char* what, u64 x, u64 y) {
            std::printf("FAIL: [jit_run030] %s, %s: %s interpreter $%llX native030 $%llX (pc $%08X, clock %lld)\n",
                        name.c_str(), when.c_str(), what, (unsigned long long)x, (unsigned long long)y,
                        ref->getPC0(), (long long)ref->getClock());
            failures++;
            failed = true;
            return false;
        };
        Cpu &a = *ref, &b = *nat;
        const size_t n = std::min(a.log.size(), b.log.size());
        for (size_t i = 0; i < n; i++) {
            if (a.kinds[i] != b.kinds[i]) return bad("handler call (clock, pc0)", a.kinds[i], b.kinds[i]);
            if (a.log[i] != b.log[i]) return bad("core checksum in the handler", a.log[i], b.log[i]);
        }
        if (a.log.size() != b.log.size()) return bad("handler calls", a.log.size(), b.log.size());
        for (Cpu* c : {&a, &b}) { c->log.clear(); c->kinds.clear(); }
        if (a.getPC0() != b.getPC0()) return bad("PC", a.getPC0(), b.getPC0());
        if (a.getClock() != b.getClock()) return bad("clock", u64(a.getClock()), u64(b.getClock()));
        for (int i = 0; i < 8; i++) {
            if (a.getD(i) != b.getD(i)) return bad("Dn", a.getD(i), b.getD(i));
            if (a.getA(i) != b.getA(i)) return bad("An", a.getA(i), b.getA(i));
        }
        if (a.getSR() != b.getSR()) return bad("SR", a.getSR(), b.getSR());
        if (a.getIRD() != b.getIRD()) return bad("IRD", a.getIRD(), b.getIRD());
        if (a.getIRC() != b.getIRC()) return bad("IRC", a.getIRC(), b.getIRC());
        const u64 x = a.pomChecksumKeepingWindow(), y = b.pomChecksumKeepingWindow();
        if (x != y) return bad("core checksum", x, y);
        if (a.ram != b.ram) return bad("memory", 0, 1);
        return true;
    }
    bool run(i64 cycles, const std::string& when) {
        const i64 target = ref->getClock() + cycles;
        ref->executeUntil(target);
        engine->executeUntil(target);
        return same(when);
    }
    // `between` runs before each slice, on both sides
    void sweep(const std::function<void(int)>& between = {}) {
        const int span = s.slices ? s.slices : 260;
        run(3000, "warm-up");
        // The slice's end on every clock value (a run stops where the
        // interpreter's loop does), the program going on from there
        for (int d = 1; d <= span && !failed; d++) {
            if (between) between(d);
            run(d, "slice of " + std::to_string(d));
            if (!failed) run(37, "after a slice of " + std::to_string(d));
        }
        // A deadline on every clock value; the handler runs inside the
        // instruction that reaches it, and moves the pins
        for (int d = 0; d <= span && !failed; d++) {
            if (between) between(d);
            both([&](Cpu& c) { c.deadline = c.getClock() + d; c.period = d % 3 ? 0 : 2 + d; });
            run(span + 40, "deadline at " + std::to_string(d));
        }
        both([](Cpu& c) { c.deadline = INT64_MAX; c.period = 0; });
        run(400, "after the deadlines");
    }
    void finish(Native want) {
        const u64 n = native(), all = engine->stats().instrs.load();
        if (failed) return;
        // Some: a tenth of what ran at least, so that the case met its runs
        // Most: nearly all, so that its reads were in them
        const bool ok = want == Native::None   ? n == 0
                        : want == Native::Most ? n * 10 >= all * 9
                                               : n * 10 >= all;
        if (!ok) {
            std::printf("FAIL: [jit_run030] %s: %llu of %llu instructions in runs, %s expected\n", name.c_str(),
                        (unsigned long long)n, (unsigned long long)all, want == Native::None ? "none" : want == Native::Most ? "nine tenths" : "a tenth");
            failures++;
            return;
        }
        std::printf("[jit_run030] %-34s %8llu instructions, %8llu in runs\n", name.c_str(),
                    (unsigned long long)all, (unsigned long long)n);
    }
};

using Code = std::vector<u16>;
Code operator+(Code a, const Code& b) { a.insert(a.end(), b.begin(), b.end()); return a; }
// BRA.W back to the first word of `c`
Code looped(Code c) {
    const int disp = -int(2 * c.size() + 2);
    return c + Code{0x6000, u16(disp), 0x4E71, 0x4E71};
}

// Register instructions of one, two and three words, a Bcc over one of them
const Code kMixed = {
    0x7001,                   // MOVEQ #1,D0
    0xD280,                   // ADD.L D0,D1
    0x0681, 0x1234, 0x5679,   // ADDI.L #$12345679,D1
    0xE399,                   // ROL.L #1,D1
    0x4841,                   // SWAP D1
    0xB380,                   // EOR.L D1,D0
    0x57C2,                   // SEQ D2
    0x43F9, 0x0001, 0x2345,   // LEA $12345.L,A1
    0x5241,                   // ADDQ.W #1,D1
    0x0801, 0x0003,           // BTST #3,D1
    0x6602,                   // BNE.S *+4
    0x4643,                   // NOT.W D3
    0x9680,                   // SUB.L D0,D3
    0xE26C,                   // LSR.W D1,D4
    0x5A44,                   // ADDQ.W #5,D4
};
// 50 instructions of three words: 300 bytes, so the loop's end takes the
// lines of its start and every lap meets other tags
Code longLoop() {
    Code c;
    for (int i = 0; i < 50; i++) c = c + Code{u16(0x0680 | (i & 3)), u16(i * 0x111), u16(i * 0x2467 + 1)};
    return looped(c);
}
const Port kNarrow{}, kWide{moira::DSACK_32, 0}, kSterm{moira::DSACK_32, moira::STERM},
    kBurst{moira::DSACK_32, u8(moira::STERM | moira::CBACK)};

void linearCases() {
    // Each alignment of the first word, each port's cost
    for (const u32 off : {0u, 2u})
        for (int p = 0; p < 4; p++) {
            Setup s;
            s.at = kCode + 0x40 + off;
            s.port = p == 0 ? kNarrow : p == 1 ? kWide : p == 2 ? kSterm : kBurst;
            static const char* n[] = {"narrow port", "32-bit DSACK port", "STERM port", "burst port, IBE off"};
            Rig r((std::string(n[p]) + (off ? ", +2" : "")).c_str(), s, looped(kMixed));
            r.sweep();
            r.finish(Native::Some);
        }
    {   Setup s; s.port = kBurst; s.cacr = 0x11;                          // EI, IBE
        Rig r("burst", s, looped(kMixed)); r.sweep([&](int) { r.clearICache(); }); r.finish(Native::None); }
    {   Setup s; s.port = kWide; s.port.ciin = true;
        Rig r("CIIN", s, looped(kMixed)); r.sweep(); r.finish(Native::None); }
    {   Setup s; s.port = kWide; s.port.split = true; s.at = kCode + 0x7E0;
        Rig r("two ports in a page", s, looped(kMixed)); r.sweep([&](int) { r.clearICache(); }); r.finish(Native::None); }
    {   Setup s; s.cacr = 0;
        Rig r("cache off", s, looped(kMixed)); r.sweep(); r.finish(Native::None); }
    {   Setup s; s.sr = 0x0700;
        Rig r("user mode", s, looped(kMixed)); r.sweep(); r.finish(Native::Some); }
    {   Setup s; s.sr = 0x2000;                                           // the pins interrupt
        Rig r("interrupts taken", s, looped(kMixed)); r.sweep(); r.finish(Native::Some); }
    // The cache frozen, or off, over a program it already holds
    for (const u32 cacr : {3u, 0u}) {
        Rig r(cacr ? "cache frozen under a loop" : "cache off under a loop", Setup{}, looped(kMixed));
        r.run(3000, "warm-up");
        const u64 before = r.native();
        r.both([&](Cpu& c) { c.setCACR(cacr); });
        r.s.cacr = cacr;
        for (int d = 1; d < 200 && !r.failed; d++) r.run(d, "slice of " + std::to_string(d));
        if (!before || r.native() > before + 64) {
            std::printf("FAIL: [jit_run030] %s: %llu instructions in runs before, %llu after\n", r.name.c_str(),
                        (unsigned long long)before, (unsigned long long)r.native());
            failures++;
        }
    }
    // Entries dropped behind the run's back, one longword or all of them
    {   Setup s; s.at = kCode + 0x42;
        Rig r("clear entry", s, looped(kMixed));
        r.sweep([&](int d) { r.clearEntry(kCode + 0x40 + 4 * u32(d % 14)); }); r.finish(Native::Some); }
    {   Rig r("clear cache", Setup{}, looped(kMixed));
        r.sweep([&](int) { r.clearICache(); }); r.finish(Native::Some); }
    // The latch holds the other mode's longword; the tags name the mode
    for (const u32 off : {0u, 2u}) {
        Setup s; s.at = kCode + off;
        Rig r(off ? "supervisor bit flips, +2" : "supervisor bit flips", s, looped(kMixed));
        r.sweep([&](int) { r.flipSuper(); }); r.finish(Native::Some); }
}

void wordCases() {
    // A store into the loop: the cached words go on running, then a clear
    {   Rig r("stale code in the cache", Setup{}, looped(kMixed));
        const u32 at = kCode + 2 * 12;                                     // ADDQ.W #1,D1
        r.run(3000, "warm-up");
        u64 before = r.native();
        r.patch(at, 0x5641);                                               // ADDQ.W #3,D1
        for (int d = 1; d < 260 && !r.failed; d++) r.run(d, "stale, slice of " + std::to_string(d));
        if (!r.failed && r.native() < before + 1000) {
            std::printf("FAIL: [jit_run030] stale code: the runs stopped on words the cache still serves\n");
            failures++;
        }
        r.clearICache();
        before = r.native();
        for (int d = 1; d < 260 && !r.failed; d++) r.run(d, "cleared, slice of " + std::to_string(d));
        if (!r.failed && r.native() < before + 1000) {
            std::printf("FAIL: [jit_run030] stale code: no run compiled from the new words\n");
            failures++;
        }
        r.finish(Native::Some);
    }
    // Memory already changed when the run is compiled: the cache wins
    {   Rig r("cache older than the snapshot", Setup{}, looped(kMixed));
        r.engine->setEnabled(false);
        r.run(3000, "interpreted");
        r.patch(kCode + 2 * 12, 0x5641);
        r.engine->setEnabled(true);
        for (int d = 1; d < 260 && !r.failed; d++) r.run(d, "slice of " + std::to_string(d));
        r.finish(Native::Some);
    }
    // Each word of the program in turn changed between two harmless values,
    // the cache cleared: a miss reads another word than the one compiled, in
    // the second longword of a three-word instruction among others
    for (const u32 off : {0u, 2u}) {
        Setup s; s.at = kCode + off;
        Code c;
        for (int i = 0; i < 6; i++) c = c + Code{0x0681, 0x1234, 0x5679, 0x5280};   // ADDI.L, ADDQ.L
        Rig r(off ? "memory changes, +2" : "memory changes", s, looped(c));
        r.sweep([&](int d) {
            r.clearICache();
            const u32 i = u32(d) % 6;
            r.patch(s.at + 8 * i + (d & 8 ? 4 : 6), d & 8 ? u16(0x1000 + d) : u16(0x5280 | (d & 7) << 9));
        });
        r.finish(Native::Some);
    }
}

void pageCases() {
    for (const u16 sr : {u16(0x2700), u16(0x0700)}) {
        Setup s; s.mmu = 12; s.sr = sr;
        Rig r(sr & 0x2000 ? "MMU, 4 KB pages" : "MMU, 4 KB pages, user", s, looped(kMixed));
        r.sweep(); r.finish(Native::Some); }
    {   Setup s; s.mmu = 13;
        Rig r("MMU, 8 KB pages", s, looped(kMixed)); r.sweep(); r.finish(Native::Some); }
    {   Setup s; s.mmu = 12; s.ciPage = true;
        Rig r("cache-inhibited page", s, looped(kMixed)); r.sweep(); r.finish(Native::None); }
    {   Setup s; s.mmu = 8; s.at = kCode + 0xF0;                           // across a page
        Rig r("256-byte pages", s, looped(kMixed)); r.sweep(); r.finish(Native::None); }
    // A hit sets the ATC entry's history bit, which only a miss makes
    {   Setup s; s.mmu = 12;
        Rig r("history bits cleared", s, longLoop());
        r.sweep([&](int) { r.both([](Cpu& c) { c.forgetHistory(); }); }); r.finish(Native::Some); }
    // Every space transparent and cache-inhibited by TT0, TC.E clear
    // ([B] MC68030UM 9.7.3: base, mask, E, CI, RWM, FC base, FC mask)
    {   Setup s; s.tt0 = 0x00008507;
        Rig r("transparent translation", s, looped(kMixed)); r.sweep(); r.finish(Native::None); }
    // The same words behind another port: the miss a run was compiled with
    // costs less there, and back
    {   Setup s; s.mmu = 12;
        const Code c = looped(kMixed);
        Rig r("another port behind the page", s, c);
        r.both([&](Cpu& m) { for (size_t i = 0; i < c.size(); i++) m.put(kFast + 2 * u32(i), c[i]); });
        r.sweep([&](int d) {
            r.both([&](Cpu& m) {
                m.put32(kTables + 0x1000 + 4 * (kCode >> 12), (d % 5 < 3 ? kPhys : kFast) | 1);
                m.mmu.mmu030.atcFlush();
            });
            r.clearICache();
        });
        r.finish(Native::Some); }
    // The program's last word is the page's, or its branch leaves the page
    for (const u32 back : {0u, 2u, 4u, 6u, 8u}) {
        Setup s;
        const Code c = looped(kMixed);
        s.at = kCode + 0x1000 - 2 * u32(c.size()) + back;
        Rig r(("page end, " + std::to_string(back) + " bytes over").c_str(), s, c);
        r.sweep(); r.finish(Native::Some); }
    // A conditional branch to the page's last words: at $FFE the second word
    // fetched there is the next page's
    for (const u32 to : {0xFFAu, 0xFFCu, 0xFFEu, 0x1000u})
        for (const int mmu : {0, 12}) {
            Setup s; s.mmu = mmu; s.at = kCode + 0xFD0;
            // ADDQ.L #1,D0; BTST #0,D0; BNE.W to; ADDQ.L #1,D1; BRA.W back; NOPs; at `to`: ADDQ.L #1,D2; BRA.W back
            const u32 at = to - 0xFD0;
            Code c = {0x5280, 0x0800, 0x0000, 0x6600, u16(at - 8), 0x5281, 0x6000, u16(-14)};
            c.resize(at / 2, 0x4E71);
            c = c + Code{0x5282, 0x6000, u16(-int(at + 4)), 0x4E71, 0x4E71};
            Rig r(("branch to page offset " + std::to_string(to) + (mmu ? ", MMU" : "")).c_str(), s, c);
            r.sweep([&](int d) { if (d % 3) r.clearICache(); }); r.finish(Native::Some);
        }
    // Both ways over a page boundary by branches
    {   Setup s; s.at = kCode + 0xFE0;
        // ADDQ.L #1,D0; BTST #0,D0; BNE.W +$30 (next page); ADDQ.L #1,D1; BRA.W back
        Code c = {0x5280, 0x0800, 0x0000, 0x6600, 0x0030, 0x5281, 0x5282, 0x6000, u16(-16), 0x4E71, 0x4E71};
        c.resize(0x38 / 2, 0x4E71);
        c = c + Code{0x5283, 0x5284, 0x6000, u16(-(0x38 + 6)), 0x4E71, 0x4E71};   // $38: BRA.W back
        Rig r("branches over a page", s, c); r.sweep([&](int d) { if (d % 3) r.clearICache(); }); r.finish(Native::Some); }
}

void branchCases() {
    for (const u32 off : {0u, 2u, 0xCu, 0xEu}) {
        Setup s; s.at = kCode + 0x80 + off;
        Rig r(("short loop, +" + std::to_string(off)).c_str(), s, {0x5280, 0x5281, 0x60FA, 0x4E71, 0x4E71});
        r.sweep([&](int d) { if (d % 5 == 0) r.clearICache(); }); r.finish(Native::Some); }
    for (int k = 0; k < 4; k++) {
        Setup s; s.at = kCode + 0x20 + (k & 1 ? 2 : 0); s.slices = 700;
        if (k & 2) s.port = kSterm;
        Rig r(("loop over 256 bytes, " + std::to_string(k)).c_str(), s, longLoop());
        r.sweep([&](int d) { if (d % 3 == 0) r.clearEntry(s.at + u32(d) * 4); }); r.finish(Native::Some); }
    // DBcc: MOVE.W #5,D1; ADDQ.L #1,D0; DBRA D1; expired it goes on
    for (const u32 off : {0u, 2u}) {
        Setup s; s.at = kCode + off;
        Rig r(off ? "DBRA, +2" : "DBRA", s, looped({0x323C, 0x0005, 0x5280, 0x5282, 0x51C9, 0xFFFA, 0x5283}));
        r.sweep([&](int d) { if (d % 4 == 0) r.clearEntry(s.at + 4u + (u32(d) & 4)); }); r.finish(Native::Some); }
    // DBNE: the condition true ends it
    {   Rig r("DBNE", Setup{}, looped({0x7209, 0x5380, 0x0800, 0x0002, 0x56C9, 0xFFF8, 0x5283}));
        r.sweep(); r.finish(Native::Some); }
    // ... and its target's words changing: refused before Dn moves
    for (const u32 off : {0u, 2u}) {
        Setup s; s.at = kCode + off;
        Rig r(off ? "DBRA, its target changes, +2" : "DBRA, its target changes", s,
              looped({0x323C, 0x0005, 0x5280, 0x5282, 0x4841, 0x4841, 0x4E71, 0x4E71, 0x51C9, 0xFFF2, 0x5283}));
        r.sweep([&](int d) { r.clearICache(); r.patch(s.at + 4, d & 1 ? 0x5480 : 0x5280); });
        r.finish(Native::Some); }
    // Bcc.S over one word: at +0 its target's longword is the one the path
    // not taken fetches, at +2 the one the latch holds. The cache is cleared
    // or the mode flipped before a slice that may begin on the branch.
    for (const u32 off : {0u, 2u, 4u, 6u})
        for (int k = 0; k < 3; k++) {
            Setup s; s.at = kCode + 0x100 + off;
            Rig r(("Bcc over a word, +" + std::to_string(off) + (k == 0 ? "" : k == 1 ? ", clears" : ", mode flips")).c_str(), s,
                  looped({0x5280, 0x0800, 0x0000, 0x6702, 0x5281, 0x5282, 0x0800, 0x0001, 0x6602, 0x5283, 0x5284}));
            r.sweep([&](int d) {
                if (k == 1) r.clearEntry(s.at + 4 * (u32(d) % 7));
                if (k == 2) r.flipSuper();
            });
            r.finish(Native::Some);
        }
    // The same with a cold cache at each slice, whole
    for (const u32 off : {0u, 2u}) {
        Setup s; s.at = kCode + 0x100 + off;
        Rig r(off ? "Bcc over a word, cold, +2" : "Bcc over a word, cold", s,
              looped({0x5280, 0x0800, 0x0000, 0x4841, 0x6702, 0x5281, 0x5282, 0x4841, 0x6602, 0x5283, 0x5284}));
        r.sweep([&](int) { r.clearICache(); }); r.finish(Native::Some); }
    // Two branches out to one line, which shares its place with the loop's
    {   Setup s; s.at = kCode + 0x200;
        Code c = {0x0804, 0x0000, 0x6700, u16(0x104 - 6), 0x0804, 0x0001, 0x6700, u16(0x10A - 14), 0x5284,
                  0x6000, u16(-20), 0x4E71, 0x4E71};
        c.resize(0x104 / 2, 0x4E71);
        c = c + Code{0x5284, 0x6000, u16(-0x108), 0x5284, 0x6000, u16(-0x10E), 0x4E71, 0x4E71};
        Rig r("two targets on one line", s, c); r.sweep(); r.finish(Native::Some); }
    // Followed BRA, ahead by more than 256 bytes and back
    {   Setup s; s.at = kCode + 0x300;
        Code c = {0x5280, 0x6000, 0x0200 - 4, 0x4E71};
        c.resize(0x200 / 2, 0x4E71);
        c = c + Code{0x5281, 0x4840, 0x6000, u16(-0x206), 0x4E71, 0x4E71};
        Rig r("BRA followed", s, c); r.sweep(); r.finish(Native::Some); }
    // ... into the longword the latch holds, its cache entry gone or the
    // other mode's when the slice begins on it
    for (int k = 0; k < 2; k++) {
        Setup s; s.at = kCode + 0x300;
        Rig r(k ? "BRA followed near, mode flips" : "BRA followed near, clears", s,
              looped({0x5280, 0x6002, 0x4E71, 0x5281, 0x5282, 0x6002, 0x4E71, 0x5283}));
        r.sweep([&](int d) { if (k) r.flipSuper(); else r.clearEntry(s.at + 4 * (u32(d) % 5)); });
        r.finish(Native::Some); }
    // An odd target, taken now and then: the address error is Moira's
    {   Rig r("odd target", Setup{}, looped({0x5280, 0x0800, 0x0003, 0x6700, 0x0004, 0x5281, 0x5282, 0x5283}));
        r.sweep(); r.finish(Native::Some); }
    {   Rig r("odd target taken", Setup{}, looped({0x5280, 0x5281, 0x0800, 0x0002, 0x6700, 0x0003, 0x5282, 0x5283}));
        r.sweep(); r.finish(Native::Some); }
}

// Data reads at every mode, size and alignment, from kData + `at` on; the
// second longword of an operand is in the next page when `at` is $FFE
Code reads(u32 at) {
    const u32 a = kData + at;
    return looped({
        0x43F9, u16(a >> 16), u16(a),       // LEA a.L,A1
        0x7405,                             // MOVEQ #5,D2
        0x2611,                             // MOVE.L (A1),D3
        0x4A51,                             // TST.W (A1)
        0x2A69, 0x0003,                     // MOVEA.L 3(A1),A5
        0x3869, 0x0001,                     // MOVEA.W 1(A1),A4
        0x1031, 0x2004,                     // MOVE.B 4(A1,D2.W),D0
        0x2029, 0x0102,                     // MOVE.L $102(A1),D0
        0x2219, 0x3219, 0x1219,             // MOVE.L/.W/.B (A1)+,D1
        0x1821, 0x3821, 0x2821,             // MOVE.B/.W/.L -(A1),D4
        0xB251,                             // CMP.W (A1),D1
        0xBBD1,                             // CMPA.L (A1),A5
        0xB878, 0x2468,                     // CMP.W $2468.W,D4
        0xB831, 0x2008,                     // CMP.B 8(A1,D2.W),D4
        0xD691, 0x9651, 0xC611, 0x8691,     // ADD.L, SUB.W, AND.B, OR.L (A1),D3
        0x0C91, 0x1234, 0x5678,             // CMPI.L #$12345678,(A1)
        0x0CA9, 0x0001, 0x0203, 0x0010,     // CMPI.L #$10203,$10(A1)
        0x0CB9, 0x0102, 0x0304, u16(a >> 16), u16(a + 0x20),   // CMPI.L #$1020304,a+$20.L
        0x0829, 0x0003, 0x0007,             // BTST #3,7(A1)
        0x0511,                             // BTST D2,(A1)
        0x101F, 0x554F,                     // MOVE.B (A7)+,D0; SUBQ.W #2,A7
    });
}

void dataCases() {
    auto fill = [](Rig& r) {
        r.both([](Cpu& c) { for (u32 i = 0; i < 0x2000; i += 2) c.put(kData + i, u16(i * 0x6D2B + 0x1357)); });
    };
    // Stores no cache is told of (a DMA's): a cached longword is served old;
    // then clears, of the whole cache and of one longword
    auto moves = [](Rig& r, u32 at) {
        return [&r, at](int d) {
            r.both([&](Cpu& c) {
                c.put(kData + at + 2 * (u32(d) % 9), u16(d * 0x1D3));
                if (d % 4 == 1) c.setCACR(r.s.cacr | 0x800);
                if (d % 4 == 2) c.setCACR(r.s.cacr | 8);
                if (d % 4 == 3) { c.setCAAR(kData + at + 4 * (u32(d) % 5)); c.setCACR(r.s.cacr | 0x400); }
            });
        };
    };
    for (const u32 at : {0x40u, 0x41u, 0x42u, 0x43u})
        for (const u32 cacr : {0x101u, 0x301u, 0x2101u}) {        // ED; + FD; + WA
            Setup s; s.cacr = cacr; s.at = kCode + 0x80 + (cacr == 0x301 ? 2 : 0);
            Rig r(("reads at +" + std::to_string(at) + (cacr == 0x301 ? ", frozen" : cacr == 0x2101 ? ", WA" : "")).c_str(), s, reads(at));
            fill(r); r.sweep(moves(r, at)); r.finish(Native::Most); }
    // Off, a read is the bus's, inhibited page or not
    for (const u32 at : {0x40u, 0x41u, 0x42u, 0x43u, 0xFFEu})
        for (const int mmu : {0, 12, 13})
            for (const bool ci : {false, true}) {
                if (ci && !mmu) continue;
                Setup s; s.at = kCode + 0x80; s.mmu = mmu; if (ci) s.ciData = kData;
                Rig r(("data cache off, reads at +" + std::to_string(at) + ", MMU " + std::to_string(mmu) + (ci ? ", CI" : "")).c_str(), s, reads(at));
                fill(r); r.sweep(moves(r, at)); r.finish(at == 0xFFE ? Native::Some : Native::Most); }
    for (int k = 0; k < 3; k++) {
        Setup s; s.mmu = 12; s.at = kCode + 0x80;
        if (k == 0) s.port.device = kData;
        static const char* n[] = {"a device", "ATC flushed", "history cleared"};
        Rig r((std::string("data cache off, ") + n[k]).c_str(), s, reads(0x42)); fill(r);
        r.sweep([&](int d) {
            r.both([&](Cpu& c) {
                c.put(kData + 0x42 + 2 * (u32(d) % 9), u16(d * 0x1D3));
                if (k == 1 && d % 4 == 0) c.mmu.mmu030.atcFlush();
                if (k == 2 && d % 4 == 0) c.forgetHistory();
            });
        });
        r.finish(Native::Some); }
    // Over two pages that are not neighbours in memory, or of two natures
    for (const bool device : {false, true}) {
        Setup s; s.mmu = 12; s.at = kCode + 0x80;
        if (device) s.port.device = kData + 0x1000; else s.moved = kData + 0x1000;
        Rig r(device ? "data cache off, a device in the next page" : "data cache off, the next page elsewhere", s, reads(0xFFE)); fill(r);
        r.both([](Cpu& c) { for (u32 i = 0; i < 0x1000; i += 2) c.put(kData + 0x4000 + i, u16(i * 0x35A7 + 0x2461)); });
        r.sweep(moves(r, 0xFFE)); r.finish(Native::Some); }
    // Turned on and off, frozen, its bursts allowed, its longwords kept
    for (const bool wide : {false, true}) {
        Setup s; s.at = kCode + 0x80; s.mmu = 12; if (wide) s.port = kBurst;
        Rig r(wide ? "reads, data cache on and off, burst port" : "reads, data cache on and off", s, reads(0x42)); fill(r);
        r.sweep([&](int d) {
            static const u32 modes[] = {0x001, 0x101, 0x301, 0x001, 0x1101, 0x201, 0x2101, 0x1001};
            r.both([&](Cpu& c) { c.put(kData + 0x42 + 2 * (u32(d) % 9), u16(d * 0x1D3)); c.setCACR(modes[d / 9 % 8]); });
        });
        r.finish(Native::Some); }
    // Both modes read the same longwords, under their own tags
    for (const int mmu : {0, 12}) {
        Setup s; s.cacr = 0x101; s.mmu = mmu; s.at = kCode + 0x80;
        Rig r(mmu ? "reads, mode flips, MMU" : "reads, mode flips", s, reads(0x42)); fill(r);
        r.both([](Cpu& c) { for (u32 i = 0; i < 16; i += 2) c.put(kStack - 0x1000 + i, 0x4321); });
        r.sweep([&](int d) { r.both([&](Cpu& c) { c.put(kData + 0x42, u16(d)); }); if (d % 3 == 0) r.flipSuper(); });
        r.finish(mmu ? Native::Some : Native::Most); }
    // Over a page's end, the next page like it, inhibited by either side, or
    // a device's
    for (const int mmu : {0, 12, 13})
        for (int k = 0; k < 4; k++) {
            if (k == 1 && !mmu) continue;
            Setup s; s.cacr = 0x101; s.mmu = mmu; s.at = kCode + 0x80;
            const u32 end = mmu == 13 ? 0x2000u : 0x1000u;
            if (k == 1) s.ciData = kData + end;
            if (k == 2) s.port.inhibited = kData + end;
            if (k == 3) s.port.device = kData + end;
            static const char* n[] = {"plain", "cache-inhibited", "CIIN", "a device"};
            Rig r(("reads over a page, MMU " + std::to_string(mmu) + ", next " + n[k]).c_str(), s, reads(end - 2));
            fill(r); r.sweep(moves(r, end - 2)); r.finish(k ? Native::Some : Native::Most); }
    // The operand's own page inhibited; its ATC entry gone, or its history
    // (the instruction cache cleared too: a fetch it serves asks for no
    // translation, so nothing would make the code page provable again); or
    // the page turned inhibited and back, its longwords cached by the other mode
    for (int k = 0; k < 5; k++) {
        Setup s; s.cacr = 0x101; s.mmu = 12; s.at = kCode + 0x80;
        if (k == 0) s.ciData = kData;
        if (k == 1) s.port.inhibited = kData;
        static const char* n[] = {"cache-inhibited page", "CIIN", "ATC flushed", "history cleared", "CI comes and goes"};
        Rig r((std::string("reads, ") + n[k]).c_str(), s, reads(0x42)); fill(r);
        r.sweep([&](int d) {
            r.both([&](Cpu& c) {
                if (d % 2 && k < 4) c.setCACR(r.s.cacr | 0x800);
                if (k >= 2) c.setCACR(r.s.cacr | 8);
                if (k == 2 && d % 16 == 0) c.mmu.mmu030.atcFlush();
                if (k == 3 && d % 16 == 0) c.forgetHistory();
                if (k == 4 && d % 8 == 0) {
                    c.put32(kTables + 0x1000 + 4 * (kData >> 12), kData | (d % 16 ? 0x40 : 0) | 1);
                    c.mmu.mmu030.atcFlush();
                }
            });
            if (k == 4 && d % 8 == 0) r.flipSuper();
        });
        r.finish(Native::Some); }
    // A burst fills four longwords: Moira's
    {   Setup s; s.cacr = 0x1101; s.port = kBurst; s.at = kCode + 0x80;
        Rig r("reads, burst", s, reads(0x42)); fill(r); r.sweep(moves(r, 0x42)); r.finish(Native::Some); }
    // An address whose words changed under the run, both caches empty: the
    // old address must not reach the data cache
    for (const u32 off : {0u, 2u}) {
        Setup s; s.cacr = 0x101; s.at = kCode + 0x100 + off;
        Rig r(off ? "a read's address changes, +2" : "a read's address changes", s,
              looped({0x5280, 0x2239, u16(kData >> 16), u16(kData & 0xFFFF), 0x5281, 0x5282}));
        fill(r);
        r.sweep([&](int d) {
            if (d % 4) return;
            r.patch(s.at + 6, u16((kData & 0xFFFF) + 4 * (u32(d) % 64)));
            r.both([&](Cpu& c) { c.setCACR(s.cacr | 0x808); });
        });
        r.finish(Native::Some); }
}

// Data writes of every kind, from kData + `at` on, the stack `sp` bytes under
// kStack: each instruction that stores, over what the reads before it cached
Code writes(u32 at, u32 sp) {
    const u32 a = kData + at, top = kStack - sp;
    return looped({
        0x2E7C, u16(top >> 16), u16(top),   // MOVEA.L #top,A7
        0x43F9, u16(a >> 16), u16(a),       // LEA a.L,A1
        0x45F9, u16(a >> 16), u16(a + 8),   // LEA a+8.L,A2
        0x7405,                             // MOVEQ #5,D2
        0x2611, 0x2829, 0x0006,             // MOVE.L (A1),D3; MOVE.L 6(A1),D4
        0x5283,                             // ADDQ.L #1,D3
        0x2283, 0x3283, 0x1283,             // MOVE.L/.W/.B D3,(A1)
        0x3343, 0x0005, 0x1343, 0x0007,     // MOVE.W D3,5(A1); MOVE.B D3,7(A1)
        0x2389, 0x2004,                     // MOVE.L A1,4(A1,D2.W)
        0x24C4, 0x34C4, 0x14C4,             // MOVE.L/.W/.B D4,(A2)+
        0x1504, 0x3504, 0x2504,             // MOVE.B/.W/.L D4,-(A2)
        0x23C3, u16(a >> 16), u16(a + 0x30),   // MOVE.L D3,a+$30.L
        0x31C3, 0x2468,                     // MOVE.W D3,$2468.W
        0x4291, 0x4269, 0x0009, 0x421A, 0x5389,   // CLR.L (A1); CLR.W 9(A1); CLR.B (A2)+; SUBQ.L #1,A1
        0x5289,                             // ADDQ.L #1,A1
        0xD791, 0x9751, 0xC711, 0x8791, 0xB791,   // ADD.L, SUB.W, AND.B, OR.L, EOR.L D3,(A1)
        0xD969, 0x000B,                     // ADD.W D4,11(A1)
        0x22DA, 0x3352, 0x0003, 0x12E2,     // MOVE.L (A2)+,(A1)+; MOVE.W (A2),3(A1); MOVE.B -(A2),(A1)+
        0x2321, 0x2499,                     // MOVE.L -(A1),-(A1); MOVE.L (A1)+,(A2)
        0x32D9, 0x2321,                     // MOVE.W (A1)+,(A1)+; MOVE.L -(A1),-(A1)
        0x5889,                             // ADDQ.L #4,A1
        0x48D2, 0x001F, 0x4892, 0x0218,     // MOVEM.L D0-D4,(A2); MOVEM.W D3-D4/A1,(A2)
        0x48E7, 0xF8C1, 0x4CDF, 0x831F,     // MOVEM.L D0-D4/A0-A1/A7,-(A7); MOVEM.L (A7)+,D0-D4/A0-A1/A7
        0x4C92, 0x0060, 0x48A2, 0x1860,     // MOVEM.W (A2),D5-D6; MOVEM.W D3-D4/A1-A2,-(A2)
        0x4E55, 0xFFF6, 0x4E5D,             // LINK A5,#-10; UNLK A5
        0x4851, 0x4869, 0x0012, 0x486F, 0x0002, 0x4878, 0x1234,   // PEA (A1), 18(A1), 2(A7), $1234.W
        0x2F0F, 0x2E5F,                     // MOVE.L A7,-(A7); MOVEA.L (A7)+,A7
        0x40C7,                             // MOVE SR,D7
    });
}

void writeCases() {
    auto fill = [](Rig& r) {
        r.both([](Cpu& c) { for (u32 i = 0; i < 0x2000; i += 2) c.put(kData + i, u16(i * 0x6D2B + 0x1357)); });
    };
    auto clears = [](Rig& r, u32 at) {
        return [&r, at](int d) {
            r.both([&](Cpu& c) {
                if (d % 4 == 1) c.setCACR(r.s.cacr | 0x800);
                if (d % 4 == 2) c.setCACR(r.s.cacr | 8);
                if (d % 4 == 3) { c.setCAAR(kData + at + 4 * (u32(d) % 13)); c.setCACR(r.s.cacr | 0x400); }
            });
        };
    };
    for (const u32 at : {0x40u, 0x41u, 0x42u, 0x43u})
        for (const u32 cacr : {0x101u, 0x2101u, 0x2301u})          // ED; + WA; + FD
            for (const int mmu : {0, 12}) {
                Setup s; s.cacr = cacr; s.mmu = mmu; s.slices = 420; s.at = kCode + 0x80 + (at & 2);
                Rig r(("writes at +" + std::to_string(at) + (cacr == 0x101 ? "" : cacr == 0x2101 ? ", WA" : ", frozen") + (mmu ? ", MMU" : "")).c_str(),
                      s, writes(at, at & 2 ? 2 : 0));
                fill(r); r.sweep(clears(r, at)); r.finish(cacr == 0x2301 ? Native::None : Native::Most); }
    // The data cache off: the bus alone
    for (const u32 at : {0x40u, 0x41u, 0x42u, 0x43u})
        for (const int k : {0, 1, 2}) {
            Setup s; s.mmu = k ? 12 : 0; s.slices = 420; s.at = kCode + 0x80 + (at & 2); if (k == 2) s.ciData = kData;
            Rig r(("data cache off, writes at +" + std::to_string(at) + (k == 2 ? ", CI" : k ? ", MMU" : "")).c_str(), s, writes(at, at & 2 ? 2 : 0));
            fill(r); r.sweep(clears(r, at)); r.finish(Native::Most); }
    {   Setup s; s.slices = 420; s.at = kCode + 0x80;
        Rig r("writes, data cache on and off", s, writes(0x42, 0)); fill(r);
        r.sweep([&](int d) {
            static const u32 modes[] = {0x001, 0x101, 0x2101, 0x001, 0x2301, 0x2101};
            r.both([&](Cpu& c) { c.setCACR(modes[d / 11 % 6]); });
        });
        r.finish(Native::Some); }
    // CACR.WA turned over under the compiled runs, and the freeze bit
    {   Setup s; s.cacr = 0x101; s.slices = 420; s.at = kCode + 0x80;
        Rig r("writes, WA and FD change", s, writes(0x42, 0)); fill(r);
        r.sweep([&](int d) { r.both([&](Cpu& c) { c.setCACR(0x101 | (d / 16 & 1 ? 0x2000 : 0) | (d % 16 == 3 ? 0x200 : 0) | (d % 5 ? 0 : 0x800)); }); });
        r.finish(Native::Some); }
    // User and supervisor under their own tags and function codes (less its
    // MOVE SR,D7, privileged: user mode would do nothing but take the trap)
    for (const int mmu : {0, 12}) {
        Setup s; s.cacr = 0x2101; s.mmu = mmu; s.slices = 420; s.at = kCode + 0x80;
        Code c = writes(0x42, 0);
        c[c.size() - 5] = 0x7E07;
        Rig r(mmu ? "writes, mode flips, MMU" : "writes, mode flips", s, c); fill(r);
        r.sweep([&](int d) { if (d % 3 == 0) r.flipSuper(); }); r.finish(Native::Some); }
    // Over a page's end, the next page plain, protected, inhibited or a device's
    for (const int mmu : {0, 12, 13})
        for (int k = 0; k < 5; k++)
            for (const u32 back : {2u, 14u}) {
                if ((k == 1 || k == 2 || k == 4) && !mmu) continue;
                Setup s; s.cacr = 0x2101; s.mmu = mmu; s.slices = 420; s.at = kCode + 0x80;
                const u32 end = mmu == 13 ? 0x2000u : 0x1000u;
                if (k == 1) s.wpData = kData + end;
                if (k == 2) s.ciData = kData + end;
                if (k == 3) s.port.device = kData + end;
                if (k == 4) s.moved = kData + end;
                static const char* n[] = {"plain", "write-protected", "cache-inhibited", "a device", "elsewhere"};
                Rig r(("writes over a page, MMU " + std::to_string(mmu) + ", next " + n[k] + ", -" + std::to_string(back)).c_str(), s, writes(end - back, 0));
                fill(r); r.sweep(clears(r, end - back)); r.finish(Native::Some); }
    // The page's entry gone, its history, its M bit, its protection or its
    // physical page changed behind runs that hold it
    for (int k = 0; k < 6; k++) {
        Setup s; s.cacr = 0x2101; s.mmu = 12; s.slices = 420; s.at = kCode + 0x80;
        static const char* n[] = {"ATC flushed", "history cleared", "M cleared", "protection comes and goes", "another physical page", "CI comes and goes"};
        Rig r((std::string("writes, ") + n[k]).c_str(), s, writes(0x42, 0)); fill(r);
        r.sweep([&](int d) {
            if (d % 8) return;
            r.both([&](Cpu& c) {
                const u32 at = kTables + 0x1000 + 4 * (kData >> 12);
                const bool on = d % 16;
                c.setCACR(s.cacr | 0x808);
                if (k == 1) { c.forgetHistory(); return; }
                if (k == 2) c.put32(at, kData | 1);
                if (k == 3) c.put32(at, kData | (on ? 0x14 : 0) | 1);
                if (k == 4) c.put32(at, (on ? kData + 0x3000 : kData) | 1);
                if (k == 5) c.put32(at, kData | (on ? 0x40 : 0) | 1);
                c.mmu.mmu030.atcFlush();
            });
        });
        r.finish(Native::Some); }
    // TT0 over every space, or TC off and on, under runs compiled without
    for (int k = 0; k < 2; k++) {
        Setup s; s.cacr = 0x2101; s.mmu = 12; s.slices = 420; s.at = kCode + 0x80;
        Rig r(k ? "writes, TC off and on" : "writes, TT0 on and off", s, writes(0x42, 0)); fill(r);
        if (k) r.both([&](Cpu& c) { for (u32 i = 0; i < 0x400; i += 2) c.put(kCode + i, c.word(kPhys + i)); });
        const u32 tc = r.ref->mmu.mmu030.tc;
        r.sweep([&](int d) {
            r.both([&](Cpu& c) { if (k) c.setTC(d % 8 < 3 ? tc & 0x7FFFFFFF : tc); else c.setTT0(d % 8 < 3 ? 0x00FF8507 : 0); });
        });
        r.finish(Native::Some); }
    // A program that stores into itself: the word after, its own extension
    // word, the word its queue holds, further on; the caches cleared or not
    for (const u32 off : {0u, 2u})
        for (int k = 0; k < 8; k++)
            for (const bool clear : {false, true}) {
                Setup s; s.cacr = 0x2101; s.at = kCode + 0x100 + off;
                // ADDI.W #$200,D1; ANDI.W #$E00,D1; ORI.W #$5080,D1; MOVE.W D1,d(A0); ADDQs,
                // one of which takes another register at each lap
                Code c = looped({0x41F9, u16(s.at >> 16), u16(s.at), 0x0641, 0x0200, 0x0241, 0x0E00, 0x0041, 0x5080, 0x3141,
                                 u16(20 + 2 * k), 0x5280, 0x5280, 0x5280, 0x5280, 0x5280, 0x5280, 0x5280});
                Rig r(("a store into the run, word " + std::to_string(k) + ", +" + std::to_string(off) + (clear ? ", clears" : "")).c_str(), s, c);
                r.sweep([&](int d) {
                    // (its extension word changed: put back)
                    if (k == 0) r.patch(s.at + 20, 20);
                    if (clear && d % 3) r.clearICache();
                });
                r.finish(Native::Some); }
}

// MOVEM: a list stored over the instruction's own next words, uncached; a load
// that ends the address space, in host memory or not
void movemCases() {
    for (const u32 off : {0u, 2u}) {
        Setup s; s.cacr = 0x2101; s.at = kCode + 0x100 + off;
        const u32 to = s.at + 22;
        // LEA to.L,A0; EORI.L #$02000200,D1; MOVEM.L D1/D3,(A0); NOP... : D1 and D3 hold ADDQs
        Rig r(off ? "MOVEM over its next words, +2" : "MOVEM over its next words", s,
              looped({0x41F9, u16(to >> 16), u16(to), 0x0A81, 0x0200, 0x0200, 0x4E71, 0x48D0, 0x000A, 0x4E71, 0x4E71,
                      0x5280, 0x5280, 0x5284, 0x5284, 0x4E71}));
        r.both([](Cpu& c) { c.setD(1, 0x52805280); c.setD(3, 0x52845284); });
        r.sweep([&](int d) { if (d % 3) r.clearICache(); });
        r.finish(Native::Some); }
    for (const bool hosted : {true, false})
        for (const u32 at : {0xFFF0u, 0xFFEEu, 0xFFF8u}) {
            Setup s; s.cacr = 0x101; s.at = kCode + 0x80;
            if (!hosted) s.port.device = kRam - 0x1000;
            Rig r(("MOVEM loads at the top, " + std::to_string(at) + (hosted ? "" : ", no host memory")).c_str(), s,
                  looped({0x41F8, u16(at), 0x4CD0, 0x000F, 0x4C98, 0x0030, 0x5280, 0x41F8, 0xFFFC, 0x4C90, 0x0040,
                          0x41F8, 0xFFFA, 0x4C90, 0x0080, 0x5281}));
            r.both([](Cpu& c) { for (u32 i = 2; i < 0x40; i += 2) c.put(kRam - i, u16(i * 0x1357)); });
            r.sweep([&](int d) { if (d % 3 == 0) r.both([&](Cpu& c) { c.setCACR(s.cacr | 0x800); }); });
            r.finish(Native::Some); }
}

// The two states of Moira::pomNative030Ready() no guest program reaches at an
// instruction boundary by itself, set by hand
void pendingCases() {
    // MOVEA.L #kData,A0; ADDQs; MOVE.L (A0),D0; ADD.L D0,D1
    const Code c = looped({0x207C, u16(kData >> 16), u16(kData), 0x5282, 0x5283, 0x2010, 0xD280});
    for (const int k : {0, 1, 2}) {               // (2: an interrupt check due as well)
        const bool match = k != 1;
        Setup s; s.cacr = 0x101; s.at = kCode + 0x40;
        Rig r(k == 2 ? "a completed read, SR written" : match ? "a completed read" : "a completed read, another PC", s, c);
        r.both([](Cpu& m) { m.put32(kData, 0x01020304); });
        r.sweep([&](int d) {
            if (k == 2) r.both([](Cpu& m) { m.setSR(m.getSR()); });
            if (d % 2) r.both([&](Cpu& m) { m.completeRead(match ? s.at + 10 : 0x100, kData, 0x11110000u + u32(d)); });
        });
        r.finish(Native::Some); }
    { Setup s; s.cacr = 0x101; s.at = kCode + 0x40;
      Rig r("accesses redirected to DFC", s, c);
      r.both([](Cpu& m) { m.redirectFC(1); });
      r.sweep(); r.finish(Native::None); }
}

void callCases() {
    // A jump back to the longword the latch held at the run's entry, its cache
    // entry gone: a miss
    for (const u32 off : {0u, 2u})
        for (int k = 0; k < 2; k++) {
            Setup s; s.cacr = 0x2101; s.at = kCode + 0x40 + off;
            const Code jump = {0x4EF9, u16(s.at >> 16), u16(s.at)}, call = {0x4EB9, u16(s.at >> 16), u16(s.at)};
            Rig r((std::string(k ? "JSR" : "JMP") + " to the run's start" + (off ? ", +2" : "")).c_str(), s,
                  Code{0x5280, 0x5281, 0x5282} + (k ? call : jump) + Code{0x4E71, 0x4E71});
            r.sweep([&](int d) {
                r.clearEntry(s.at + 4 * (u32(d) % 2));
                r.both([](Cpu& c) { c.setA(7, kStack); });
            });
            r.finish(Native::Most); }
    // A callee whose second word is the next page's: plain, inhibited
    // there, or behind a faster port
    for (int k = 0; k < 4; k++) {
        Setup s; s.cacr = 0x2101; s.at = kCode + 0x40; s.mmu = k >= 2 ? 12 : 0;
        if (k == 1) s.port.inhibited = kCode + 0x2000;
        if (k == 2) s.ciData = kCode + 0x2000;
        const u32 f = 0x2000 - 2 - 0x40;
        Code c = {0x2E7C, 0x0001, 0x8000, 0x5280, 0x5283, 0x5284, 0x4840, 0x4841, 0x5285, 0x6100, u16(f - 20), 0x5281, 0x60E6};
        c.resize(f / 2, 0x4E71);
        c = c + Code{0x5282, 0x4E75, 0x4E71, 0x4E71};
        Rig r(k == 0 ? "a callee over a page's end" : k == 1 ? "a callee over a page's end, CIIN" : k == 2 ? "a callee over a page's end, CI"
                                                     : "a callee over a page's end, faster", s, c);
        if (k == 3) r.both([&](Cpu& m) {
            for (u32 i = 0; i < 0x20; i += 2) m.put(kFast + i, m.word(kPhys + 0x2000 + i));
            m.put32(kTables + 0x1000 + 4 * ((kCode + 0x2000) >> 12), kFast | 1);
        });
        r.sweep([&](int d) { if (d % 2) r.clearICache(); }); r.finish(Native::Some); }
    // BSR.B, BSR.W, BSR.L, JSR and JMP in each mode, RTS; the callee `gap`
    // bytes ahead: in the page, over its end, in another one
    for (const u32 at : {0x40u, 0x42u, 0xF00u})
        for (const u32 gap : {0x80u, 0xC2u, 0xFEu, 0x1000u, 0x1102u})
            for (const int mmu : {0, 12}) {
                Setup s; s.cacr = 0x2101; s.mmu = mmu; s.slices = 420; s.at = kCode + at;
                const u32 f = s.at + gap;
                Code c = {
                    0x2E7C, 0x0001, u16(0x8000 - (at & 2)),    // MOVEA.L #kStack,A7
                    0x41F9, u16(f >> 16), u16(f),              // LEA f.L,A0
                    0x7404,                                    // MOVEQ #4,D2
                    0x4E90, 0x4EA8, 0x0004, 0x4EB0, 0x20FC,    // JSR (A0); 4(A0); -4(A0,D2.W)
                    0x4EB9, u16(f >> 16), u16(f)};             // JSR f.L
                auto rel = [&] { return u16(f - (s.at + 2 * u32(c.size()))); };
                c.push_back(0x6100); c.push_back(rel());                                   // BSR.W
                c.push_back(0x61FF); { const u32 d = f - (s.at + 2 * u32(c.size())); c.push_back(u16(d >> 16)); c.push_back(u16(d)); }
                c.push_back(0x4EBA); c.push_back(rel());                                   // JSR f(PC)
                c = c + Code{0x6102, 0x6004, 0x5287, 0x4E75};                              // BSR.S; BRA.S over; ADDQ.L; RTS
                const u32 back = s.at;
                c = c + Code{0x4EF9, u16(back >> 16), u16(back), 0x4E71};                  // JMP back.L
                c.resize(gap / 2, 0x4E71);
                c = c + Code{0x5280, 0x5281, 0x5282, 0x5382, 0x4E75, 0x4E71, 0x4E71};     // the callee
                Rig r(("calls, +" + std::to_string(at) + ", " + std::to_string(gap) + " ahead" + (mmu ? ", MMU" : "")).c_str(), s, c);
                r.sweep([&](int d) {
                    if (d % 4 == 1) r.clearICache();
                    if (d % 4 == 2) r.clearEntry(f + 4 * (u32(d) % 3));
                    if (d % 4 == 3) r.both([&](Cpu& m) { m.setCACR(s.cacr | 0x800); });
                    if (mmu && d % 32 == 0) r.both([](Cpu& m) { m.mmu.mmu030.atcFlush(); m.setCACR(0x2101 | 0x808); });
                });
                // (a callee whose first word is a page's last begins outside the runs)
                r.finish((f & 0xFFF) == 0xFFE ? Native::Some : Native::Most); }
    // From run to run by a target known at run time: the word after the two
    // of the queue changed, or the page's ATC entry gone while the cache holds
    // those two and not the next
    for (int k = 0; k < 2; k++)
        for (const u32 off : {0u, 2u}) {
            Setup s; s.cacr = 0x2101; s.mmu = 12; s.at = kCode + 0x40;
            const u32 f = (k ? 0x1000 : 0x40) + off;                       // from s.at
            Code c = {0x2E7C, 0x0001, 0x8000, 0x41FA, u16(f - 8), 0x5280, 0x5281, 0x4E90, 0x5282, 0x5283, 0x4840, 0x60E8};
            c.resize(f / 2, 0x4E71);
            c = c + Code{0x5284, 0x5285, 0x5286, 0x5287, 0x5284, 0x5285, 0x4E75, 0x4E71, 0x4E71};
            Rig r((std::string(k ? "a callee, ATC flushed" : "a callee's third word changed") + (off ? ", +2" : "")).c_str(), s, c);
            r.sweep([&](int d) {
                if (!k) { r.patch(s.at + f + 4, d % 4 < 2 ? 0x5286 : 0x5486); r.clearICache(); return; }
                r.clearEntry(s.at + f + 4 + 4 * (u32(d) % 2));
                r.both([](Cpu& m) { m.mmu.mmu030.atcFlush(); });
            });
            r.finish(Native::Some); }
    // The callee's page inhibited, behind another port, or a device's
    for (int k = 0; k < 3; k++) {
        Setup s; s.cacr = 0x2101; s.at = kCode + 0x40;
        if (k == 0) s.port.inhibited = kCode + 0x1000;
        if (k == 1) s.port.split = true;
        if (k == 1) { s.port.dsack = moira::DSACK_32; }
        const u32 f = 0x1000;        // from s.at: $40 bytes into the next page
        Code c = {0x2E7C, 0x0001, 0x8000, 0x5280, 0x5283, 0x5284, 0x4840, 0x4841, 0x5285, 0x6100, u16(f - 20), 0x5281, 0x60E6};
        c.resize(f / 2, 0x4E71);
        c = c + Code{0x5282, 0x4E75, 0x4E71, 0x4E71};
        Rig r(k == 0 ? "a callee under CIIN" : k == 1 ? "a callee's page of two ports" : "a callee, plain", s, c);
        r.sweep([&](int d) { if (d % 2) r.clearICache(); }); r.finish(k == 1 ? Native::None : Native::Some); }
    // A return address, odd now and then; a stack over a page's end, or on one
    // that takes no store
    {   Setup s; s.cacr = 0x2101; s.at = kCode + 0x40;
        Rig r("an odd return address", s, looped({0x2E7C, 0x0001, 0x8000, 0x5280, 0x487A, 0x0006, 0x4E75, 0x5281, 0x5282, 0x5283}));
        r.sweep([&](int d) { r.patch(s.at + 10, d % 7 == 6 ? 5 : 6); if (d % 2) r.clearICache(); }); r.finish(Native::Some); }
    for (int k = 0; k < 4; k++)
        for (const u32 sp : {0u, 2u}) {
            Setup s; s.cacr = 0x2101; s.mmu = 12; s.at = kCode + 0x40;
            if (k == 1) s.wpData = 0x11000;
            if (k == 2) s.ciData = 0x11000;
            if (k == 3) s.port.device = 0x11000;
            // MOVEA.L #$12002,A7: the pushes at $11FFE, then on under it
            Rig r(("a stack over a page's end, " + std::to_string(k) + ", +" + std::to_string(sp)).c_str(), s,
                  looped({0x2E7C, 0x0001, u16(0x2002 + sp), 0x5280, 0x6106, 0x5281, 0x5282, 0x6008, 0x6102, 0x4E75, 0x5283, 0x4E75, 0x4E71}));
            r.sweep([&](int d) { if (d % 8 == 1) r.both([&](Cpu& m) { m.setCACR(s.cacr | 0x808); }); });
            // (protected, the fault's own frame has nowhere to go: both halt;
            // the device's clock as a return address: mostly odd)
            r.finish(k == 1 || (k == 3 && !sp) ? Native::None : Native::Some); }
    // The return address pushed over the callee's own words, uncached
    {   Setup s; s.cacr = 0x2101; s.at = kCode + 0x40;
        const u32 f = s.at + 0x20;
        Code c = {0x2E7C, u16(f >> 16), u16(f + 4), 0x5280, 0x23FC, 0x5281, 0x5282, u16(f >> 16), u16(f), 0x6100, u16(0x20 - 20), 0x5283, 0x60E8};
        c.resize(0x20 / 2, 0x4E71);
        c = c + Code{0x5281, 0x5282, 0x4EF9, u16(s.at >> 16), u16(s.at), 0x4E71, 0x4E71};
        Rig r("a push over the callee", s, c); r.sweep([&](int d) { if (d % 2) r.clearICache(); }); r.finish(Native::Some); }
}

// Slices of every length, the engine's count of instructions against what ran
void counted(Rig& r) {
    for (int d = 1; d < 400 && !r.failed; d++) {
        const u64 before = r.engine->stats().instrs.load();
        const i64 target = r.ref->getClock() + d;
        u64 ran = 0;
        for (; r.ref->getClock() < target; ran++) r.ref->execute();
        r.engine->executeUntil(target);
        if (!r.same("slice of " + std::to_string(d))) break;
        if (const u64 told = r.engine->stats().instrs.load() - before; told != ran) {
            std::printf("FAIL: [jit_run030] %s, slice of %d: %llu instructions ran, %llu counted\n", r.name.c_str(), d,
                        (unsigned long long)ran, (unsigned long long)told);
            failures++;
            r.failed = true;
        }
    }
}

// Runs that lead to runs: links in the page, targets known at run time, the
// deadline's handler between two instructions of one
void chainCases() {
    // The page's ATC entry gone under code the instruction cache serves
    // whole, or but for one longword; one of its longwords being what stands
    // in for the page (pomNative030NoPage())
    for (int k = 0; k < 4; k++) {
        Setup s; s.mmu = 12; s.at = kCode + 0x40;
        Rig r(k == 0 ? "no ATC entry, cached" : k == 1 ? "no ATC entry, a longword cleared"
              : k == 2 ? "no ATC entry, the blank's own word" : "history cleared, a longword cleared", s,
              k == 2 ? looped({0x5280, 0x0681, 0x4AFC, 0x4AFC, 0x5282, 0x5283, 0x4840}) : looped(kMixed));
        r.sweep([&](int d) {
            if (k && d % 3 == 0) r.clearEntry(s.at + 4 * (u32(d / 3) % 5));
            r.both([&](Cpu& c) { if (k == 3) c.forgetHistory(); else c.mmu.mmu030.atcFlush(); });
        });
        r.finish(Native::Some); }
    // JSR, JMP and BSR.L to a line that their own second extension word takes
    // from the cache between the target's proof and its fetch
    for (int k = 0; k < 3; k++)
        for (const u32 more : {0u, 4u, 8u, 0xEu}) {
            Setup s; s.cacr = 0x2101; s.at = kCode + 0x40;
            const u32 f = kCode + 0x150 + more, call = kCode + 0x4C;
            Code c = {0x2E7C, 0x0001, 0x8000, 0x5280, 0x5283, 0x5284};
            if (k == 2) c = c + Code{0x61FF, u16((f - call - 2) >> 16), u16(f - call - 2)};
            else c = c + Code{u16(k ? 0x4EF9 : 0x4EB9), u16(f >> 16), u16(f)};
            c = c + Code{0x5281, 0x60E8, 0x4E71};
            c.resize((f - s.at) / 2, 0x4E71);
            if (k == 1) c = c + Code{0x5282, 0x4EF9, u16(s.at >> 16), u16(s.at), 0x4E71, 0x4E71};
            else c = c + Code{0x5282, 0x4E75, 0x4E71, 0x4E71};
            Rig r((std::string(k == 0 ? "JSR" : k == 1 ? "JMP" : "BSR.L") + " evicts its target's line, +" + std::to_string(more)).c_str(), s, c);
            r.sweep([&](int d) { if (d % 5 == 4) r.clearEntry(f); }); r.finish(Native::Most); }
    // Branches from run to run, forth and back, over a loop of its own, a
    // call and an operand that is a device's now and then; words of the later
    // runs changed, the caches cleared, the modes that drop runs
    const u32 dev = kData + 0x3000;
    const Code net = {
        0x5280,                         // 00 ADDQ.L #1,D0
        0x0800, 0x0000,                 // 02 BTST #0,D0
        0x6602,                         // 06 BNE.S 0A
        0x5281,                         // 08 ADDQ.L #1,D1
        0x0810, 0x0001,                 // 0A BTST #1,(A0)
        0x6702,                         // 0E BEQ.S 12
        0x5282,                         // 10 ADDQ.L #1,D2
        0x2018,                         // 12 MOVE.L (A0)+,D0
        0x5988,                         // 14 SUBQ.L #4,A0
        0x7602,                         // 16 MOVEQ #2,D3
        0x5284, 0x51CB, 0xFFFC,         // 18 ADDQ.L #1,D4; DBRA D3,18
        0x6106,                         // 1E BSR.S 26
        0x4A45, 0x6702,                 // 20 TST.W D5; BEQ.S 26
        0x5285,                         // 24 ADDQ.L #1,D5
        0x5286, 0x0806, 0x0000, 0x6702, // 26 ADDQ.L #1,D6; BTST #0,D6; BEQ.S 30
        0x4E75,                         // 2E RTS
        0x2E7C, 0x0001, 0x8000,         // 30 MOVEA.L #kStack,A7
        0x4847,                         // 36 SWAP D7
    };
    for (const u32 cacr : {0x1u, 0x2101u})
        for (const int mmu : {0, 12})
            for (int k = 0; k < 5; k++) {
                Setup s; s.cacr = cacr; s.mmu = mmu; s.at = kCode + 0x40; s.port.device = dev;
                static const char* n[] = {"", ", a device", ", words change", ", clears", ", modes"};
                Rig r((std::string("runs in a chain") + (cacr == 1 ? ", cache off" : "") + (mmu ? ", MMU" : "") + n[k]).c_str(), s, looped(net));
                r.both([](Cpu& c) { c.setA(0, kData); c.setA(7, kStack - 64); });
                r.sweep([&](int d) {
                    r.both([&](Cpu& c) {
                        c.put32(kData, 0x02000000u ^ u32(d) * 0x01010101u);
                        if (k == 1) c.setA(0, d % 7 < 4 ? kData : dev);
                        if (k == 3 && d % 3 == 0) c.setCACR(cacr | (d % 2 ? 8 : 0x808));
                        if (k == 3 && d % 11 == 0) c.mmu.mmu030.atcFlush();
                        if (k == 4) c.setCACR(d / 7 % 3 == 0 ? cacr : d / 7 % 3 == 1 ? 0x101 : 1);
                    });
                    if (k == 2) {
                        static const u32 at[] = {0x08, 0x10, 0x18, 0x24, 0x26, 0x36};
                        r.patch(s.at + at[d % 6], u16(0x5280 | (d >> 2 & 7) << 9 | (d % 6)));
                        if (d % 2) r.clearICache();
                    }
                });
                r.finish(k == 1 ? Native::Some : Native::Most); }
    // Refused on a device by a run whose predecessor's last fetch missed
    for (const u32 cacr : {0x1u, 0x2101u}) {
        Setup s; s.cacr = cacr; s.at = kCode + 0x40; s.port.device = dev; s.slices = 420;
        Rig r(cacr == 1 ? "a chain ends on a device after a miss, cache off" : "a chain ends on a device after a miss", s, looped(net));
        r.both([](Cpu& c) { c.setA(0, kData); c.setA(7, kStack - 64); });
        r.sweep([&](int d) {
            r.both([&](Cpu& c) { c.put32(kData, u32(d) * 0x01010101u); c.setA(0, d % 2 ? dev : kData); });
            r.clearEntry(s.at + 4 * (u32(d / 2) % 14));
        });
        r.finish(Native::Some); }
    // What the engine counts is what ran
    for (int prog = 0; prog < 3; prog++) {
        Setup s; s.cacr = 0x2101; s.at = kCode + 0x40;
        static const char* n[] = {"count: runs in a chain", "count: a loop", "count: writes"};
        Rig r(n[prog], s, prog == 0 ? looped(net) : prog == 1 ? looped({0x7005, 0x5281, 0x5380, 0x66FA, 0x5282, 0x6002, 0x4E71, 0x5283}) : writes(0x42, 0));
        r.both([](Cpu& c) { c.setA(0, kData); c.setA(7, kStack - 64); });
        r.run(3000, "warm-up");
        counted(r);
        r.finish(Native::Most); }
    // The handler leaves the pins alone and the run goes on; or it moves them
    // now and then, drops the caches' enable, moves the map, asks for a flush
    // of the code, takes time of its own, or writes the program and its data
    for (int prog = 0; prog < 3; prog++)
        for (int k = 0; k < 8; k++) {
            // (7: /CDIS again, no data cache whose state would tell)
            Setup s; s.cacr = k == 7 ? 1 : 0x2101; s.mmu = k & 1 ? 12 : 0; s.at = kCode + 0x40; s.slices = 160;
            static const char* n[] = {"nothing", "pins", "/CDIS", "the map", "a flush", "time", "stores", "/CDIS, no data cache"};
            static const char* p[] = {"runs in a chain", "reads", "writes"};
            Rig r((std::string("a deadline in ") + p[prog] + ": " + n[k]).c_str(), s, prog == 0 ? looped(net) : prog == 1 ? reads(0x42) : writes(0x42, 0));
            r.both([](Cpu& c) { for (u32 i = 0; i < 0x2000; i += 2) c.put(kData + i, u16(i * 0x6D2B + 0x1357)); c.setA(0, kData); c.setA(7, kStack - 64); });
            jit::Engine* engine = r.engine.get();
            Cpu* nat = r.nat.get();
            r.both([&](Cpu& c) {
                c.tick = [=](Cpu& m, int call) {
                    if (k == 1 && call % 3 == 0) m.setIPL(call % 2 ? 0 : 3);
                    if ((k == 2 || k == 7) && call % 4 < 2) m.setCDIS(call % 4 == 0);
                    if (k == 3 && call % 3 == 0) m.pomJitMapMoved();
                    if (k == 4 && call % 25 == 0 && &m == nat) engine->flushAll();
                    if (k == 5) m.sync(1 + call % 9);
                    if (k == 6) {
                        m.put32(kData + 4 * (u32(call) % 24), u32(call) * 0x01234567u);
                        if (prog == 0 && call % 4 == 0) m.put(s.at + 0x36, u16(0x5280 | (call >> 2 & 7) << 9 | 7));
                    }
                };
            });
            for (int p2 = 3; p2 < 60 && !r.failed; p2++) {
                r.both([&](Cpu& c) { c.deadline = c.getClock() + p2; c.period = p2; });
                r.run(900 + p2, "deadlines every " + std::to_string(p2));
            }
            r.sweep();
            r.finish(Native::Some); }
}

// native040's links (AArch64): the same, over the words in memory alone
void links040() {
    const u32 dev = kData + 0x3000, at = kCode + 0x40;
    // Two callers of one subroutine that starts with an operand of (A0), by
    // BSR, JSR (A2) and JSR abs.L; branches between runs, a loop
    const Code net = {
        0x5280,                         // 00 ADDQ.L #1,D0
        0x0800, 0x0000,                 // 02 BTST #0,D0
        0x6602,                         // 06 BNE.S 0A
        0x5281,                         // 08 ADDQ.L #1,D1
        0x6124,                         // 0A BSR.S 30
        0x5282,                         // 0C ADDQ.L #1,D2
        0x7602,                         // 0E MOVEQ #2,D3
        0x5284, 0x5383, 0x66FA,         // 10 ADDQ.L #1,D4; SUBQ.L #1,D3; BNE.S 10
        0x45F9, u16((at + 0x30) >> 16), u16(at + 0x30),   // 16 LEA 30.L,A2
        0x4E92,                         // 1C JSR (A2)
        0x4845, 0x5285,                 // 1E SWAP D5; ADDQ.L #1,D5
        0x4EB9, u16((at + 0x30) >> 16), u16(at + 0x30),   // 22 JSR 30.L
        0x5286,                         // 28 ADDQ.L #1,D6
        0x6014,                         // 2A BRA.S 40
        0x4E71, 0x4E71,
        0x2E10,                         // 30 MOVE.L (A0),D7
        0x0807, 0x0001, 0x6702,         // 32 BTST #1,D7; BEQ.S 3A
        0x5289,                         // 38 ADDQ.L #1,A1
        0x5287,                         // 3A ADDQ.L #1,D7
        0x4E75, 0x4E71,                 // 3C RTS
        0x4847,                         // 40 SWAP D7
    };
    for (int k = 0; k < 4; k++) {
        Setup s; s.m040 = true; s.at = at; s.port.device = dev;
        static const char* n[] = {"", ", a device", ", words change", ", a data word changes"};
        Rig r((std::string("68040, runs in a chain") + n[k]).c_str(), s, looped(net));
        r.both([](Cpu& c) { c.setA(0, kData); c.setA(7, kStack - 64); });
        r.sweep([&](int d) {
            r.both([&](Cpu& c) {
                if (k != 2) c.put32(kData, u32(d) * 0x01010101u);
                if (k == 1) c.setA(0, d % 7 < 4 ? kData : dev);
            });
            if (k == 2) {
                static const u32 w[] = {0x08, 0x0C, 0x10, 0x20, 0x28, 0x3A, 0x40};
                r.patch(at + w[d % 7], u16(0x5280 | (d >> 3 & 7) << 9 | (d % 7)));
            }
        });
        r.finish(k == 2 ? Native::Some : Native::Most); }
    // A run stores into the one it leads to, each lap another word
    {   Setup s; s.m040 = true; s.at = at;
        Rig r("68040, a run changes the next", s, looped({0x5280, 0x0240, 0x0E00, 0x0040, 0x5281, 0x33C0, u16((at + 0x40) >> 16), u16(at + 0x40),
              0x0640, 0x0200, 0x6006, 0x4E71, 0x4E71, 0x4E71, 0x5282, 0x5283, 0x6004, 0x4E71, 0x4E71, 0x5284, 0x6008, 0x4E71,
              0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x5281, 0x5285}));
        r.sweep(); r.finish(Native::Some); }
    // The words compared: runs of 1 to 9 ADDQs reached by a link, each word
    // of the program changed in turn
    for (u32 len = 1; len < 10; len++) {
        Setup s; s.m040 = true; s.at = at;
        Code c = {0x5280, 0x0240, 0x0E00, 0x7E01, 0x6604, 0x44FC, 0x0000};   // ... MOVEQ #1,D7; BNE.S, always taken; the first run ends there
        for (u32 i = 0; i < len; i++) c.push_back(u16(0x5281 + (i & 3)));
        Rig r(("68040, a linked run of " + std::to_string(len) + " changes").c_str(), s, looped(c));
        r.sweep([&](int d) {
            if (d % 2) return;                     // (a slice to link again)
            const u32 i = u32(d / 2) % len;
            r.patch(at + 14 + 2 * i, u16(0x5281 + (i & 3) + ((u32(d) * 5 & 7) << 9)));
        });
        r.finish(Native::Some); }
    // ... and the words after it, the queue's at its exit: MOVE #n,CCR is no run's
    for (u32 len = 1; len < 5; len++) {
        Setup s; s.m040 = true; s.at = at;
        Code c = {0x5280, 0x0240, 0x0E00, 0x7E01, 0x6604, 0x44FC, 0x0000};   // ... MOVEQ #1,D7; BNE.S, always taken; the first run ends there
        for (u32 i = 0; i < len; i++) c.push_back(u16(0x5281 + (i & 3)));
        Rig r(("68040, the word after a linked run of " + std::to_string(len) + " changes").c_str(), s, looped(c + Code{0x44FC, 0x0000, 0x40C6}));
        r.sweep([&](int d) { if (d % 2 == 0) r.patch(at + 16 + 2 * len, u16(d / 2 & 31)); });
        r.finish(Native::Some); }
    // Two loops, one behind the other
    {   Setup s; s.m040 = true; s.at = at;
        Rig r("68040, a loop leads to a loop", s, looped({0x7603, 0x6002, 0x4E71, 0x5284, 0x5383, 0x66FA, 0x5282, 0x5380, 0x0800, 0x0001, 0x66F6, 0x5285}));
        r.run(3000, "warm-up"); counted(r); r.sweep(); r.finish(Native::Most); }
    // A linked run stores into its own words, ahead: every eighth lap, others
    {   Setup s; s.m040 = true; s.at = at;
        Code c = {0x0646, 0x0040, 0x3006, 0x0240, 0x0E00, 0x0040, 0x5281, 0x7E01, 0x6604, 0x44FC, 0x0000,
                  0x5282, 0x33C0, u16((at + 0x24) >> 16), u16(at + 0x24), 0x5283, 0x5282, 0x5284, 0x5281, 0x5285, 0x7E01};
        c = c + Code{u16(0x6600 | (-int(2 * c.size() + 2) & 0xFF)), 0x4E71, 0x4E71};   // (BNE: a BRA would be followed)
        Rig r("68040, a linked run changes itself", s, c);
        r.sweep(); r.finish(Native::Some); }
    for (int k = 0; k < 5; k++) {
        Setup s; s.m040 = true; s.at = at; s.slices = 160;
        static const char* n[] = {"nothing", "pins", "a flush", "time", "stores"};
        Rig r((std::string("68040, a deadline in runs in a chain: ") + n[k]).c_str(), s, looped(net));
        r.both([](Cpu& c) { c.setA(0, kData); c.setA(7, kStack - 64); });
        jit::Engine* engine = r.engine.get();
        Cpu* nat = r.nat.get();
        r.both([&](Cpu& c) {
            c.tick = [=](Cpu& m, int call) {
                if (k == 1 && call % 3 == 0) m.setIPL(call % 2 ? 0 : 3);
                if (k == 2 && call % 25 == 0 && &m == nat) engine->flushAll();
                if (k == 3) m.sync(1 + call % 9);
                if (k == 4) { m.put32(kData, u32(call) * 0x01234567u); if (call % 4 == 0) m.put(at + 0x40, u16(0x5280 | (call >> 2 & 7) << 9 | 7)); }
            };
        });
        for (int p = 3; p < 60 && !r.failed; p++) {
            r.both([&](Cpu& c) { c.deadline = c.getClock() + p; c.period = p; });
            r.run(900 + p, "deadlines every " + std::to_string(p));
        }
        r.sweep();
        r.finish(Native::Some); }
    // ... whose device writes the words two runs further: JMP (A2) to f, BRA.W to g
    {   Setup s; s.m040 = true; s.at = at; s.slices = 160;
        Rig r("68040, a deadline in runs in a chain: the target's words", s, Code{0x45F9, u16((at + 0x300) >> 16), u16(at + 0x300), 0x5280, 0x4ED2});
        r.both([&](Cpu& c) {
            u32 a = at + 0x300; for (const u16 w : Code{0x5281, 0x5282, 0x6000, 0x01FA}) { c.put(a, w); a += 2; }   // f
            a = at + 0x500; for (const u16 w : Code{0x5283, 0x5284, 0x6000, u16(-0x506)}) { c.put(a, w); a += 2; }   // g
            c.tick = [=](Cpu& m, int call) { m.put(at + (call & 1 ? 0x300 : 0x500) + (call & 2), u16(0x5280 | (call >> 2 & 7) << 9 | (call >> 2 & 3))); };
        });
        for (int p = 3; p < 60 && !r.failed; p++) {
            r.both([&](Cpu& c) { c.deadline = c.getClock() + p; c.period = p; });
            r.run(900 + p, "deadlines every " + std::to_string(p));
        }
        r.finish(Native::Some); }
    {   Setup s; s.m040 = true; s.at = at;
        Rig r("68040, count", s, looped(net));
        r.both([](Cpu& c) { c.setA(0, kData); c.setA(7, kStack - 64); });
        r.run(3000, "warm-up");
        counted(r); r.finish(Native::Most); }
}

// DBcc's two ways on, which charge before they fetch: the counter at zero,
// the condition met, a DBT, a DBRA to itself; the words after changed or
// gone from the cache, another mode's
void dbccCases() {
    for (const bool m040 : {false, true})
        for (const u32 off : {0u, 2u})
            for (int k = 0; k < 4; k++) {
                if (m040 && k == 2) continue;
                Setup s; s.m040 = m040; s.at = kCode + 0x40 + off;
                if (m040) s.cacr = 0;
                if (k == 3) s.port = kWide;
                static const char* n[] = {"", ", words change", ", entries cleared, mode flips", ", 32-bit port"};
                const Code c = looped({0x7201, 0x5280, 0x51C9, 0xFFFC, 0x5282,               // MOVEQ #1,D1; ADDQ; DBRA D1; ADDQ
                                       0x7205, 0x5283, 0x0803, 0x0001, 0x56C9, 0xFFF8, 0x5284,   // ... BTST #1,D3; DBNE D1
                                       0x50C9, 0x0004, 0x5285, 0x5286,                        // DBT D1
                                       0x7A03, 0x51CD, 0xFFFE, 0x5287, 0x4840});               // DBRA D5 to itself
                Rig r(((m040 ? "68040, DBcc" : "DBcc") + std::string(off ? ", +2" : "") + n[k]).c_str(), s, c);
                r.sweep([&](int d) {
                    static const u32 after[] = {8, 22, 28, 38};
                    if (k == 1) {
                        r.patch(s.at + after[d % 4], u16(0x5282 | (d & 16 ? 0x200 : 0)));
                        if (!m040) { if (d % 3) r.clearEntry(s.at + after[d % 4]); else r.clearICache(); }
                    }
                    if (k == 2) { r.clearEntry(s.at + 4 * (u32(d) % 12)); if (d % 5 == 0) r.flipSuper(); }
                });
                r.finish(m040 || k ? Native::Some : Native::Most); }
}

// RTD with a displacement of each sign, and MOVE16, whose lines overlap, meet
// a page's end or are the run's own code's; the 68030 has no MOVE16
void rtdMove16Cases() {
    for (const u32 off : {0u, 2u}) {
        Setup s; s.m040 = true; s.cacr = 0; s.at = kCode + 0x40 + off;
        // MOVEA.L #kStack,A7; MOVE.L D0,-(A7); BSR f; ADDQ.L #1,D1; BSR g; ADDQ.L #4,A7; BRA the start; f: RTD #4; g: ADDQ.L; RTD #-4
        Rig r(off ? "68040, RTD, +2" : "68040, RTD", s,
              Code{0x2E7C, u16(kStack >> 16), u16(kStack), 0x2F00, 0x6100, 0x000E, 0x5281, 0x6100, 0x000C, 0x588F, 0x60EA, 0x4E71,
                   0x4E74, 0x0004, 0x5282, 0x4E74, 0xFFFC, 0x4E71, 0x4E71});
        r.sweep(); r.finish(Native::Most); }
    for (const u32 from : {0x40u, 0x48u, 0xFF0u, 0xFE0u}) {
        Setup s; s.m040 = true; s.cacr = 0; s.at = kCode + 0x40;
        const u32 a = kData + from;
        Rig r(("68040, MOVE16 from +" + std::to_string(from)).c_str(), s,
              looped({0x41F9, u16(a >> 16), u16(a), 0x43F9, u16(a >> 16), u16(a + 0x11), 0x5280,
                      0xF620, 0x9000, 0xF621, 0x8000, 0xF620, 0x8000, 0x5281, 0x2010}));
        r.both([](Cpu& c) { for (u32 i = 0; i < 0x1100; i += 2) c.put(kData + i, u16(i * 0x6D2B + 0x1357)); });
        r.sweep([&](int d) { r.both([&](Cpu& c) { c.put(a + 2 * (u32(d) % 24), u16(d * 0x1D3)); }); });
        r.finish(Native::Some); }
}

// A run that ends `tail` words before the end of the address space, on a JMP
// no run holds: with two, the address after the words it leaves in the queue
// is 0 (CHANGELOG 2026-12-26)
void topCases() {
    for (const bool m040 : {false, true})
        for (const u32 tail : {2u, 3u, 4u}) {
            Code c{0x207C, 0, 0, 0x5280, 0x5281, 0x4840, 0x5282, 0x5283, 0x4ED0};   // MOVEA.L #start,A0; ...; JMP (A0)
            for (u32 i = 1; i < tail; i++) c.push_back(u16(0x7001 + i));
            Setup s; s.m040 = m040; s.at = 0u - 2 * u32(c.size());
            c[1] = u16(s.at >> 16); c[2] = u16(s.at);
            Rig r((std::string(m040 ? "68040, " : "") + "end of the address space, " + std::to_string(tail)).c_str(), s, c);
            r.sweep(); r.finish(Native::Some); }
}

}  // namespace

// The instructions a run makes through C++ (JitBackendNativeAux.inl): bits,
// immediates and quick counts in memory, CMPM, operands relative to the PC and
// in the full format, a pointer in memory, JSR through one; and, `super`,
// the status register's
Code helped(u32 at, bool super) {
    const u32 a = kData + at;
    const u16 hi = u16(a >> 16), lo = u16(a);
    Code c = {
        0x43F9, hi, lo, 0x45F9, hi, u16(lo + 8), 0x7405,   // LEA a.L,A1; LEA a+8.L,A2; MOVEQ #5,D2
        0x08D1, 0x0003, 0x059A, 0x0869, 0x0001, 0x0005,    // BSET #3,(A1); BCLR D2,(A2)+; BCHG #1,5(A1)
        0x07E2, 0x08B9, 0x0007, hi, u16(lo + 0x30),        // BSET D3,-(A2); BCLR #7,a+$30.L
        0x5291, 0x5769, 0x0006, 0x501A, 0x55A2,            // ADDQ.L #1,(A1); SUBQ.W #3,6(A1); ADDQ.B #8,(A2)+; SUBQ.L #2,-(A2)
        0x0691, 0x1234, 0x5679, 0x0269, 0x0F0F, 0x0009,    // ADDI.L #,(A1); ANDI.W #,9(A1)
        0x001A, 0x0081, 0x0AA2, 0x00FF, 0xFF00,            // ORI.B #,(A2)+; EORI.L #,-(A2)
        0x0479, 0x0007, hi, u16(lo + 0x20),                // SUBI.W #7,a+$20.L
        0xB589, 0xB549, 0xB509,                            // CMPM.L/.W/.B (A1)+,(A2)+
        0x43F9, hi, lo, 0x45F9, hi, u16(lo + 0x108), 0xB589,   // ... two longwords for one line's place
        0x43F9, hi, lo,
        0x203A, 0xFFF0, 0xB0BA, 0xFFE8, 0x323B, 0x20E0,    // MOVE.L d(PC),D0; CMP.L d(PC),D0; MOVE.W d(PC,D2.W),D1
        0x4ABA, 0xFFE1, 0x32BA, 0xFFD8, 0x237A, 0xFFD0, 0x0003,   // TST.L d(PC); MOVE.W d(PC),(A1); MOVE.L d(PC),3(A1)
        0xD03B, 0x20C0, 0x31FA, 0xFFC8, 0x2468,            // ADD.B d(PC,D2.W),D0; MOVE.W d(PC),$2468.W
        0x47FB, 0x2120, 0x0010,                            // LEA (16.W,PC,D2.W),A3
        0x2031, 0x2320, 0x0002, 0xB3B1, 0x2320, 0x0008,    // MOVE.L (2.W,A1,D2.W*2),D0; EOR.L D1,(8.W,A1,D2.W*2)
        0x2349, 0x0020, 0x2631, 0x2126, 0x0020, 0x0004,    // MOVE.L A1,32(A1); MOVE.L ([32,A1],D2.W,4),D3
        0xD771, 0x0161, 0x0020, 0xB071, 0x0161, 0x0020,    // ADD.W D3,([32,A1]); CMP.W ([32,A1]),D0
        0x41FA, 0x0010, 0x2348, 0x0024,                    // LEA rts(PC),A0; MOVE.L A0,36(A1)
        0x4EB1, 0x0161, 0x0024, 0x6002, 0x4E75,            // JSR ([36,A1]); BRA.S over; rts: RTS
        0x7A00, 0x4EFB, 0x5002, 0x5280,                    // MOVEQ #0,D5; JMP 2(PC,D5.W); ADDQ.L #1,D0
    };
    if (super)
        c = c + Code{0x40E7, 0x007C, 0x0700, 0x46DF,       // MOVE SR,-(A7); ORI #$700,SR; MOVE (A7)+,SR
                     0x40C7, 0x46C7, 0x027C, 0xF8FF, 0x5280,   // MOVE SR,D7; MOVE D7,SR; ANDI #$F8FF,SR; ADDQ.L #1,D0
                     0x3E3C, 0x3700, 0x46C7, 0x5280, 0x3E3C, 0x2700, 0x46C7,   // the master stack and back: MOVE #$3700,D7; MOVE D7,SR ...
                     0x0A7C, 0x0015, 0x5280, 0x46FC, 0x2700};  // EORI #$15,SR; ADDQ.L #1,D0; MOVE #$2700,SR
    return looped(c);
}

void helpedCases() {
    auto fill = [](Rig& r) {
        r.both([](Cpu& c) { for (u32 i = 0; i < 0x2000; i += 2) c.put(kData + i, u16(i * 0x6D2B + 0x1357)); });
    };
    auto between = [](Rig& r, u32 at) {
        return [&r, at](int d) {
            r.both([&](Cpu& c) {
                c.put(kData + at + 2 * (u32(d) % 24), u16(d * 0x1D3));
                if (r.s.m040) return;
                if (d % 4 == 1) c.setCACR(r.s.cacr | 0x800);
                if (d % 4 == 2) c.setCACR(r.s.cacr | 8);
                if (d % 4 == 3) { c.setCAAR(kData + at + 4 * (u32(d) % 13)); c.setCACR(r.s.cacr | 0x400); }
            });
        };
    };
    for (const u32 at : {0x40u, 0x41u, 0x42u, 0x43u}) {
        for (const u32 cacr : {0x001u, 0x101u, 0x2101u})
            for (const int mmu : {0, 12}) {
                Setup s; s.cacr = cacr; s.mmu = mmu; s.slices = 420; s.at = kCode + 0x80 + (at & 2);
                Rig r(("helped at +" + std::to_string(at) + (cacr == 1 ? ", no data cache" : cacr == 0x101 ? "" : ", WA") + (mmu ? ", MMU" : "")).c_str(),
                      s, helped(at, true));
                fill(r); r.sweep(between(r, at)); r.finish(Native::Some); }
        Setup s; s.m040 = true; s.cacr = 0; s.slices = 420; s.at = kCode + 0x80 + (at & 2);
        Rig r(("68040, helped at +" + std::to_string(at)).c_str(), s, helped(at, true));
        fill(r); r.sweep(between(r, at)); r.finish(Native::Some);
    }
    for (const int mmu : {0, 12}) {
        Setup s; s.cacr = 0x2101; s.mmu = mmu; s.slices = 420; s.at = kCode + 0x80;
        Rig r(mmu ? "helped, mode flips, MMU" : "helped, mode flips", s, helped(0x42, false)); fill(r);
        r.sweep([&](int d) { if (d % 3 == 0) r.flipSuper(); }); r.finish(Native::Some); }
    // Over a page's end
    for (int k = 0; k < 4; k++)
        for (u32 back : {2u, 14u, 34u}) {
            if (k == 3) back = 0x28 + (back >> 3);   // (the pointers stay in memory)
            Setup s; s.cacr = 0x2101; s.mmu = 12; s.slices = 420; s.at = kCode + 0x80;
            const u32 end = 0x1000u;
            if (k == 1) s.wpData = kData + end;
            if (k == 2) s.ciData = kData + end;
            if (k == 3) s.port.device = kData + end;
            static const char* n[] = {"plain", "write-protected", "cache-inhibited", "a device"};
            Rig r((std::string("helped over a page, next ") + n[k] + ", -" + std::to_string(back)).c_str(), s, helped(end - back, true));
            fill(r); r.sweep(between(r, end - back)); r.finish(Native::Some); }
    // A bit of the program changed by itself: the instruction after, its own
    // extension words, further on
    for (const bool m040 : {false, true})
        for (int k = 0; k < 6; k++) {
            Setup s; s.m040 = m040; s.cacr = m040 ? 0 : 0x2101; s.at = kCode + 0x100;
            // LEA s.at.L,A0; BCHG #1,d(A0), over the register of an ADDQ
            Code c = looped({0x41F9, u16(s.at >> 16), u16(s.at), 0x0868, 0x0001, u16(13 + 2 * k), 0x5280, 0x5280, 0x5280,
                             0x5280, 0x5280, 0x5280, 0x5280});
            Rig r((std::string(m040 ? "68040, " : "") + "a bit of the run changed, word " + std::to_string(k)).c_str(), s, c);
            r.sweep(); r.finish(Native::Some); }
    // JSR (bd.L,PC), whose own words end where they take the target's line
    // out of the cache, or not; another call, of the same target, brings the
    // line back before each lap
    for (u32 off = 0; off < 16; off += 2) {
        Setup s; s.at = kCode + 0x100;
        Code c(off / 2, 0x5280);
        c = c + Code{0x4EBB, 0x0170, 0x0000, u16(0x110 - off - 2), 0x5281, 0x6000, u16(0x120 - off - 12)};
        c.resize(0x110 / 2, 0x4E71);
        c = c + Code{0x4E75, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71,
                     0x61EE, 0x5282, 0x6000, u16(-0x126), 0x4E71, 0x4E71};   // BSR.S the RTS; ADDQ.L #1,D2; BRA the start
        Rig r(("JSR over a line, +" + std::to_string(off)).c_str(), s, c);
        r.sweep(); r.finish(Native::Some); }
    // The status register's alone, the cache cleared before a slice that may
    // begin on them (MOVE to SR fetches again what the latch holds), or in
    // user mode, where each takes the trap
    for (const u32 off : {0u, 2u})
        for (int k = 0; k < 2; k++) {
            Setup s; s.at = kCode + 0x100 + off;
            Rig r((std::string("SR written, ") + (k ? "mode flips, +" : "clears, +") + std::to_string(off)).c_str(), s,
                  looped({0x3E3C, 0x2700, 0x46C7, 0x5280, 0x3F07, 0x5281, 0x46DF, 0x5282, 0x007C, 0x0010, 0x5283, 0x40E7, 0x548F}));
            r.sweep([&](int d) { if (!k) r.clearEntry(s.at + 4 * (u32(d) % 7)); else if (d % 3 == 0) r.flipSuper(); });
            r.finish(Native::Some); }
    // Operands relative to the PC, the code page's ATC entry gone while the
    // instruction cache still serves the run
    {   Setup s; s.mmu = 12; s.at = kCode + 0x100;
        Rig r("PC-relative, ATC flushed", s, looped({0x5280, 0x5281, 0x203A, 0xFFF8, 0xD280, 0x5282, 0x323B, 0x00F0, 0xD481}));
        r.sweep([&](int) { r.both([](Cpu& c) { c.mmu.mmu030.atcFlush(); }); }); r.finish(Native::Some); }
    // Level 7 again and again: each is taken, the pins having left it between
    for (const bool m040 : {false, true}) {
        Setup s; s.m040 = m040; s.at = kCode + 0x100; if (m040) s.cacr = 0;
        Rig r(m040 ? "68040, level 7 again" : "level 7 again", s, looped(kMixed));
        r.both([](Cpu& c) { c.tick = [](Cpu& m, int n) { m.setIPL(n & 1 ? 0 : 7); }; });
        r.sweep(); r.finish(Native::Some); }
    // BRA to another page, ahead and back
    for (const int mmu : {0, 12}) {
        Setup s; s.mmu = mmu; s.at = kCode + 0xE00;
        Code c = {0x5280, 0x6000, 0x0400 - 4, 0x4E71};
        c.resize(0x400 / 2, 0x4E71);
        c = c + Code{0x5281, 0x4840, 0x6000, u16(-0x406), 0x4E71, 0x4E71};
        Rig r(mmu ? "BRA to another page, MMU" : "BRA to another page", s, c);
        r.sweep([&](int d) { if (d % 5 == 0) r.clearICache(); }); r.finish(Native::Most); }
}

// A-line traps in a run: the frame, the vector through the data cache, the
// handler's first word off the bus and the second through the instruction
// cache; the frame popped, so that the handler goes on in runs
void trapCases() {
    constexpr u32 kVectors = kData + 0x800;
    struct Shape { const char* name; u32 handler; };                       // its offset from the program's start
    for (const Shape h : {Shape{"", 0x200}, Shape{", handler +2", 0x202}, Shape{", over a page", 0xEFE}, Shape{", next word", 0x0A}})
        for (const u32 cacr : {0x001u, 0x101u, 0x2101u, 0u})               // (0: a 68040)
            for (const int mmu : {0, 12}) {
                if ((h.handler == 0x0A && cacr == 0x101) || (!cacr && mmu)) continue;
                Setup s; s.cacr = cacr; s.mmu = mmu; s.m040 = !cacr;
                // (the next word: in the longword the latch holds; over a page: the next one's port is wide)
                s.at = (h.handler == 0xEFE && !mmu ? kFast - 0x1000 : kCode) + 0x100 + (h.handler == 0x0A ? 2 : 0);
                // four instructions, the trap, and right behind it (popping the frame) the rest
                Code c = {0x5280, 0x5281, 0x4840, 0xD280, 0xA0DD};
                if (h.handler != 0x0A) c = looped(c);
                c.resize(h.handler / 2, 0x4E71);
                const Code body = {0x508F, 0x2C2F, 0xFFFA, 0x5282, 0x4842, 0xD486};   // ADDQ.L #8,A7; MOVE.L -6(A7),D6; ...
                c = c + body;
                c = c + Code{0x6000, u16(-int(2 * c.size() + 2)), 0x4E71, 0x4E71};
                const u32 other = u32(c.size()) * 2;                       // a second handler
                c = c + Code{0x5283, 0x508F, 0x5284};
                c = c + Code{0x6000, u16(-int(2 * c.size() + 2)), 0x4E71, 0x4E71};
                for (int k = 0; k < 3; k++) {
                    static const char* n[] = {"", ", mode flips", ", vector inhibited"};
                    if (k == 2 && (!mmu || h.handler != 0x200 || cacr != 0x2101)) continue;
                    Setup t = s;
                    if (k == 2) t.ciData = kVectors & ~0xFFFu;
                    Rig r((std::string(cacr ? "A-line" : "68040, A-line") + h.name + (!cacr ? "" : cacr == 1 ? ", no data cache" : cacr == 0x101 ? "" : ", WA") +
                           (mmu ? ", MMU" : "") + n[k]).c_str(), t, c);
                    r.both([&](Cpu& m) {
                        for (u32 i = 0; i < 0x200; i += 4) m.put32(kVectors + i, s.at + h.handler);
                        m.setVBR(kVectors);
                    });
                    r.sweep([&](int d) {
                        r.both([&](Cpu& m) {
                            // the vector on every place of the cache, the frame on several; memory
                            // changed behind it; entries dropped
                            const u32 j = u32(d) / 8, at = kVectors + 4 * (j & 1 ? 36 + j / 2 % 9 : j * 5 % 64);
                            m.setVBR(at + (d % 7 == 0));
                            if (s.m040) {
                                // the frame over the vector, which is then the trap's own address
                                for (u32 i = 0; i < 0x200; i += 4) m.put32(kVectors + i, s.at + h.handler);
                                if (d % 6 == 5) m.setA(7, at + 40 - 2 + 8);
                            }
                            if (d % 3 == 0) m.setA(7, (d % 9 ? kStack - 0x40 : (kStack - 0x40) & ~0xFFFu) + 2 * (u32(d) % 11));
                            if (d % 4 == 1) m.put32(at + 40, s.at + (d & 16 ? other : h.handler));
                            if (d % 5 == 2) m.setCACR(s.cacr | 0x800);
                            if (d % 5 == 4 || (h.handler == 0x0A && d % 2)) { m.setCAAR(s.at + h.handler + 2); m.setCACR(s.cacr | (d % 5 == 4 && d % 2 ? 8 : 4)); }
                        });
                        if (k == 1 && d % 2) r.flipSuper();
                    });
                    r.finish(Native::Some);
                }
            }
}

// Stores to and reads from a page the data cache may not keep: by its
// descriptor, by the board's CIIN, by neither (the control). What the cache
// already holds of it was read while the descriptor allowed it, so that a
// store meets a hit as well as a miss, with WA and without, whole or in part.
void uncachedCases() {
    for (const u32 cacr : {0x2101u, 0x0101u, 0x0001u})
        for (const u32 off : {0u, 1u, 2u, 0xEu})
            for (int k = 0; k < 3; k++) {
                Setup s; s.cacr = cacr; s.at = kCode + 0x40; s.slices = 320; s.mmu = k == 1 ? 0 : 12;
                if (k == 1) s.port.inhibited = kData;
                const Code c = {
                    0x207C, 0x0001, u16(0x0100 + off),   // MOVEA.L #kData+$100+off,A0
                    0x43E8, 0x0040,                      // LEA $40(A0),A1
                    0x2E7C, 0x0001, u16(0x0200 + (off & 2)),   // MOVEA.L #..,A7
                    0x2080, 0x3140, 0x0006, 0x1140, 0x0009, 0x2140, 0x000E,   // MOVE.L, .W, .B, .L D0,d(A0)
                    0x2210, 0x3428, 0x0006, 0x1628, 0x0009, 0x2828, 0x000E,   // ... and back
                    0x5290, 0x5368, 0x0012, 0x4628, 0x0015, 0x42A8, 0x0018,   // ADDQ.L, SUBQ.W, NOT.B, CLR.L
                    0x48E8, 0x000F, 0x001C, 0x4CE8, 0x00F0, 0x001A,           // MOVEM.L D0-D3 there, D4-D7 back
                    0x22D8, 0x32D8, 0x12D8, 0x2318,      // MOVE (A0)+,(A1)+ in L, W, B; (A0)+,-(A1)
                    0x4850, 0x221F, 0x6102, 0x6002, 0x4E75,   // PEA (A0); MOVE.L (A7)+,D1; BSR.S; BRA.S; RTS
                    0xD681, 0xE398, 0x5280,              // ADD.L D1,D3; ROL.L #1,D0; ADDQ.L #1,D0
                };
                static const char* n[] = {"a page CI now and then", "a page under CIIN", "a page cached throughout"};
                char name[80];
                std::snprintf(name, sizeof name, "%s, +%u, CACR $%04X", n[k], unsigned(off), unsigned(cacr));
                Rig r(name, s, looped(c));
                r.both([](Cpu& m) { for (int i = 0; i < 8; i++) m.setD(i, 0x01234567u * u32(i + 3)); });
                r.sweep([&](int d) {
                    if (k == 0) r.both([&](Cpu& m) {
                        m.put32(kTables + 0x1000 + 4 * (kData >> 12), kData | (d % 3 ? 0x40 : 0) | 1);
                        m.mmu.mmu030.atcFlush();
                    });
                    if (d % 16 == 5) r.both([&](Cpu& m) { m.setCACR(s.cacr | 0x800); });
                });
                r.finish(Native::Some); }
}

// ADDX, SUBX, the multiplications and divisions (by zero and overflowing
// ones among them, which are Moira's), the bit fields of a register, PEA
// with an index
void arithmeticCases() {
    const Code sums = {
        0xD981, 0xD942, 0xD903, 0x9981, 0x9942, 0x9903, 0xD180, 0x9786,   // ADDX, SUBX Dy,Dx in L, W, B
        0xD080, 0xD382, 0xE28C, 0x9D85};
    const Code products = {
        0xCAC1, 0xCBC2, 0xCBFC, 0xFEDC, 0xCAFC, 0x8001, 0xCDD0, 0xCCD8, 0xCDE8, 0x0002,   // MULU, MULS.W: Dn, #, (A0), (A0)+, 2(A0)
        0x4C01, 0x2000, 0x4C01, 0x2800, 0x4C01, 0x2403, 0x4C10, 0x2C03, 0x4C01, 0x2402, 0x4C28, 0x6C05, 0x0004, 0x5282};
    const Code quotients = {
        0x8AC1, 0x8BC2, 0x8BFC, 0x0007, 0x8AFC, 0xFFFE, 0x8CD0, 0x8DE8, 0x0004,           // DIVU, DIVS.W
        0x4C41, 0x2002, 0x4C41, 0x2003, 0x4C41, 0x2C03, 0x4C41, 0x2803, 0x4C41, 0x2403, 0x4C50, 0x6005, 0x4C68, 0x2C03, 0x0004};
    const Code fields = {
        0xE8C1, 0x2105, 0xE9C1, 0x3822, 0xEAC1, 0x2105, 0xEBC1, 0x47E0, 0xECC1, 0x0823, 0xEDC1, 0x5822,
        0xEEC1, 0x0025, 0xEFC1, 0x6822, 0xE9C4, 0x7000, 0xEDC5, 0x3108, 0x5281, 0xEFC2, 0x1105};
    const Code pushes = {
        0x2E7C, 0x0001, 0x8000, 0x4870, 0x00FC, 0x4870, 0x1A10, 0x487B, 0x2004, 0x4870, 0x8904, 0x5280,
        0x4870, 0x0120, 0x1234, 0x4870, 0x0151};
    const Code* const all[] = {&sums, &products, &quotients, &fields, &pushes};
    static const char* const n[] = {"ADDX, SUBX", "MULU, MULS", "DIVU, DIVS", "bit fields", "PEA with an index"};
    static constexpr u32 kV[] = {0, 1, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0x0000FFFF, 0x00010000, 0xFFFF8000};
    for (int k = 0; k < 5; k++)
        for (int p = 0; p < 6; p++) {
            Setup s; s.at = kCode + 0x40 + (p & 1) * 2; s.slices = 700;
            s.m040 = p >= 4;
            if (!s.m040) s.cacr = 0x2101;
            s.port = p < 2 ? kNarrow : p < 4 ? kSterm : Port{};
            Rig r((std::string(s.m040 ? "68040, " : "") + n[k] + (p & 1 ? ", +2" : "") + (p == 2 || p == 3 ? ", STERM port" : "")).c_str(),
                  s, looped(*all[k]));
            r.both([](Cpu& m) { m.put32(kData, 0x00030001); m.put32(kData + 4, 0xFFFE8001); m.setA(0, kData); });
            r.sweep([&](int d) {
                r.both([&](Cpu& m) {
                    u32 x = u32(d) * 0x9E3779B1u;
                    for (int i = 0; i < 8; i++, x = (x ^ x >> 15) * 0x2C1B3C6Du)
                        m.setD(i, x >> 28 < 6 ? kV[x >> 25 & 7] : x >> 28 < 10 ? x & 0x3FF : x);
                    if (k == 1 || k == 2) m.setA(0, kData);
                });
                if (d % 4 == 1 && !s.m040) r.clearICache();
            });
            r.finish(Native::Some); }
}

int main() {
    {   Rig probe("probe", Setup{}, looped(kMixed));
        if (std::string(probe.engine->backendName()) != "native030") {
            std::printf("[jit_run030] SKIP: native030 is not in this build (%s)\n", probe.engine->backendName());
            return 77;
        }
    }
    linearCases();
    wordCases();
    pageCases();
    branchCases();
    dataCases();
    writeCases();
    helpedCases();
    trapCases();
    movemCases();
    pendingCases();
    callCases();
    chainCases();
    links040();
    dbccCases();
    rtdMove16Cases();
    topCases();
    uncachedCases();
    arithmeticCases();
    if (failures) {
        std::printf("FAIL: [jit_run030] %d case(s) failed\n", failures);
        return 1;
    }
    std::printf("[jit_run030] OK\n");
    return 0;
}
