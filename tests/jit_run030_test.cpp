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
constexpr u32 kStack = 0x18000;
constexpr u32 kHandler = 0x1000;
constexpr u32 kRestart = 0x1100;

// What terminates a bus cycle, by physical address
struct Port { u8 dsack = moira::DSACK_16, sterm = 0; bool ciin = false; bool split = false; };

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
    u8 read8(u32 a) const override { return ram[a & (kRam - 1)]; }
    u16 read16(u32 a) const override { return word(a); }
    void write8(u32 a, u8 v) const override { const_cast<Cpu*>(this)->ram[a & (kRam - 1)] = v; }
    void write16(u32 a, u16 v) const override { write8(a, u8(v >> 8)); write8(a + 1, u8(v)); }
    bool odd(u32 a) const { return port.split && (a & 0x800); }
    u8 dsack(u32 a) const override { return a >= kFast ? moira::DSACK_32 : odd(a) ? moira::DSACK_16 : port.dsack; }
    u8 sterm(u32 a) const override { return a >= kFast ? moira::STERM : port.sterm; }
    bool ciin(u32) const override { return port.ciin; }
    const u8* fetchSpan(u32 phys, u32& len) const override {
        len = phys < kRam ? kRam - phys : 0;
        return len ? ram.data() + phys : nullptr;
    }
};

struct Setup {
    u32 cacr = 1;                    // EI
    u16 sr = 0x2700;
    Port port;
    int mmu = 0;                     // 0 off, else the page size's log2
    bool ciPage = false;             // the code page's CI bit
    u32 tt0 = 0;
    u32 at = kCode;
    int slices = 0;                  // slice lengths swept (0: the default)
};

enum class Native { Some, None };

struct Rig {
    std::unique_ptr<Cpu> ref = std::make_unique<Cpu>(), nat = std::make_unique<Cpu>();
    std::unique_ptr<jit::Engine> engine;
    std::string name;
    Setup s;
    bool failed = false;

    Rig(const char* n, const Setup& setup, const std::vector<u16>& code) : name(n), s(setup) {
        for (Cpu* c : {ref.get(), nat.get()}) {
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
        config.backend = "native030";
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
        engine = std::make_unique<jit::Engine>(*nat, h, jit::kGuest68030, config);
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
            c.put32(kTables + 0x1000 + 4 * j, phys | (code && s.ciPage ? 0x40 : 0) | 1);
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
        const bool ok = want == Native::None ? n == 0 : n * 10 >= all;
        if (!ok) {
            std::printf("FAIL: [jit_run030] %s: %llu of %llu instructions in runs, %s expected\n", name.c_str(),
                        (unsigned long long)n, (unsigned long long)all, want == Native::None ? "none" : "a tenth");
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
    if (failures) {
        std::printf("FAIL: [jit_run030] %d case(s) failed\n", failures);
        return 1;
    }
    std::printf("[jit_run030] OK\n");
    return 0;
}
