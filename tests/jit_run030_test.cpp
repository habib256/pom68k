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
    std::vector<u64> log;            // one digest per handler call
    std::vector<u64> kinds;          // ... with what identifies it
    u16 word(u32 a) const { return u16(ram[a & (kRam - 1)] << 8 | ram[(a + 1) & (kRam - 1)]); }
    void put(u32 a, u16 v) { ram[a & (kRam - 1)] = u8(v >> 8); ram[(a + 1) & (kRam - 1)] = u8(v); }
    void put32(u32 a, u32 v) { put(a, u16(v >> 16)); put(a + 2, u16(v)); }
    void due() {
        log.push_back(pomChecksumKeepingWindow());
        kinds.push_back(u64(getClock()) << 24 | (getPC0() & 0xFFFFFF));
        setIPL(calls++ & 1 ? 0 : 3);
        deadline = period ? getClock() + period : INT64_MAX;
    }
    void sync(int cycles) override { clock += cycles; if (clock >= deadline) due(); }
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
            const u32 phys = code ? log - kCode + kPhys : log;
            c.put32(kTables + 0x1000 + 4 * j, phys | ((code && s.ciPage) || log == s.ciData ? 0x40 : 0) | 1);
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
    // DBcc: MOVE.W #5,D1; ADDQ.L #1,D0; DBRA D1; its expiry is Moira's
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
    // Off, a read is the bus's, at the port's cost
    {   Setup s; s.at = kCode + 0x80;
        Rig r("data cache off", s, reads(0x42)); fill(r); r.sweep(); r.finish(Native::None); }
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
    topCases();
    if (failures) {
        std::printf("FAIL: [jit_run030] %d case(s) failed\n", failures);
        return 1;
    }
    std::printf("[jit_run030] OK\n");
    return 0;
}
