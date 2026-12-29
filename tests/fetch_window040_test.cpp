// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── The 68040 instruction-fetch window is not observable ──
// Queue patch 19 lets a 68LC040/68040 read its instruction words from host
// memory (Moira::setFetchWindow, the fetchSpan() delegate) instead of passing
// the MMU and read16() for every word. It must change nothing the CPU does.
// Every case here runs the same program on two CPUs, one with the window and
// one without, and compares after EVERY instruction: the program counter,
// SR, the clock, all sixteen registers, both ATC replacement counters, all
// 128 ATC entries and the whole serialized core (MoiraCompat::
// pomChecksumKeepingWindow, which leaves the window open); the whole RAM
// every 64 instructions and at the end, U and M bits of the descriptors
// included. A case also has to show that the window ran: the windowed CPU
// received spans, and read fewer than half as many code words through
// read16() (the overlay case keeps half its fetches on the bus by design).
//
// Part 1 is the core on a test board (flat 1 MB, one page table set built
// here). The loop straddles two logical pages mapped to non-adjacent frames,
// with an instruction whose extension word crosses them, and alternative
// code in the frames a wrong translation would reach (identity, the second
// root's tables, the overlay ROM), so a stale window executes different
// instructions and the registers part:
//   hits (4K and 8K pages, translation off, ITT0), ATC eviction of the
//   windowed page's own entry from inside it and by calls to its set, PFLUSH (An)/PFLUSHN/PFLUSHA, MOVEC to ITT0, SRP, URP
//   and TC, user mode and back by TRAP, access faults on a fetch (an invalid
//   page and a host bus error), self-modifying code into the windowed page,
//   a host overlay that changes the bytes behind a frame, and a snapshot of
//   another CPU restored mid-window (Moira::copyState).
// Part 2 is the Quadra 605 map and wrapper (Q605Memory, Cpu040) with a
// synthetic ROM: the boot overlay flip, then the overlay raised again by the
// host under an open RAM window (jitMapChanged() must close it).
// Part 3 is the same program on the Duo 280's MSC map and wrapper
// (MscMemory, MscCpu, 68LC040).
//
// Asset-free. Exit 0 = every case identical, nonzero = the first divergence.

#include "MoiraCompat.h"
#ifndef FETCH_WINDOW_CORE_ONLY      // a bare-core build for mutation runs
#include "Cpu040.h"
#include "JitTestConfig.h"
#include "Q605Memory.h"
#include "Q605Profile.h"
#include "MscCpu.h"
#include "MscMemory.h"
#endif

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using moira::u16;
using moira::u32;
using moira::u64;

int failures = 0;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::printf("FAIL: [fetch_window040] " __VA_ARGS__);            \
            std::printf("\n");                                              \
            ++failures;                                                     \
        }                                                                   \
    } while (0)

// ── Part 1: the core on a test board ───────────────────────────────────

constexpr u32 kRam = 1u << 20;
constexpr u32 kNoSpanLo = 0x70000, kNoSpanHi = 0x80000;   // no host span
constexpr u32 kOverlayLo = 0x50000, kOverlayHi = 0x60000; // the overlay's reach

class BoardCpu : public MoiraCompat {
public:
    BoardCpu() : ram(kRam, 0), rom(kRam, 0) { setModel(moira::CPUModel::M68040); }

    std::vector<uint8_t> ram;
    std::vector<uint8_t> rom;       // what kOverlayLo..Hi reads while the overlay is up
    bool overlay = false;
    mutable u64 codeReads = 0;      // read16() of the code frames
    mutable u64 spans = 0;          // fetchSpan() answers with host memory

    // The host side of a board's jitMapChanged(): the bytes behind a frame
    // change meaning, the MMU does not see it.
    void setOverlay(bool on) { overlay = on; closeFetchWindow(); }

    static bool isCode(u32 a) {
        return (a >= 0x10000 && a < 0x14000) || (a >= 0x30000 && a < 0x40000) ||
               (a >= 0x50000 && a < 0x60000);
    }
    uint8_t byte(u32 a) const {
        if (overlay && a >= kOverlayLo && a < kOverlayHi) return rom[a];
        return ram[a];
    }
    [[noreturn]] void berr(u32 a) const { pomBusAddr = a; const_cast<BoardCpu*>(this)->extBusError040(); }

    moira::u8 read8(u32 a) const override {
        if (a >= kRam) berr(a);
        return byte(a);
    }
    u16 read16(u32 a) const override {
        if (a + 1 >= kRam) berr(a);
        if (isCode(a)) ++codeReads;
        return u16(byte(a) << 8 | byte(a + 1));
    }
    void write8(u32 a, moira::u8 v) const override {
        if (a >= kRam) berr(a);
        const_cast<BoardCpu*>(this)->ram[a] = v;
    }
    void write16(u32 a, u16 v) const override {
        if (a + 1 >= kRam) berr(a);
        auto& m = const_cast<BoardCpu*>(this)->ram;
        m[a] = moira::u8(v >> 8);
        m[a + 1] = moira::u8(v);
    }
    // The board's contract (src/MoiraCpu.h): plain memory only, nothing under
    // the overlay, nothing in a region the host keeps on the bus.
    const moira::u8* fetchSpan(u32 phys, u32& len) const override {
        len = 0;
        if (phys >= kRam) return nullptr;
        if (phys >= kNoSpanLo && phys < kNoSpanHi) return nullptr;
        if (overlay && phys >= kOverlayLo && phys < kOverlayHi) return nullptr;
        len = kRam - phys;
        ++spans;
        return ram.data() + phys;
    }
};

// Big-endian stores into a byte array.
void put16(std::vector<uint8_t>& m, u32 a, u16 v) { m[a] = uint8_t(v >> 8); m[a + 1] = uint8_t(v); }
void put32(std::vector<uint8_t>& m, u32 a, u32 v) { put16(m, a, u16(v >> 16)); put16(m, a + 2, u16(v)); }
void putWords(std::vector<uint8_t>& m, u32 a, std::initializer_list<u16> w) {
    for (u16 x : w) { put16(m, a, x); a += 2; }
}

// The loop straddles page A = [X - S, X) and page B = [X, X + S).
//   X-$10  ADDQ.L #q,D1          marker A
//   X-$0E  body A (5 words)
//   X-$04  MOVE.L #$11223344,D0  its second extension word is in page B
//   X+$02  marker B
//   X+$04  body B (12 words)
//   X+$1C  DBF D7,X-$10
//   X+$20  BRA.S *
// Three copies of the code differ by the markers only: the primary frames
// ($30000 for A, $52000 for B), the identity frames (logical = physical:
// translation off or a TT match) and the frames of the second root
// ($38000, $58000). A fourth is the overlay's ROM image of $52000.
enum class Copy { Primary, Identity, Second, Overlay };
u16 markerA(Copy c) {
    switch (c) {
        case Copy::Primary:  return 0x5281;   // ADDQ.L #1,D1
        case Copy::Identity: return 0x5481;   // ADDQ.L #2,D1
        case Copy::Second:   return 0x5681;   // ADDQ.L #3,D1
        default:             return 0x5281;
    }
}
u16 markerB(Copy c) {
    switch (c) {
        case Copy::Primary:  return 0xDC81;   // ADD.L D1,D6
        case Copy::Identity: return 0xD3C1;   // ADDA.L D1,A1
        case Copy::Second:   return 0xD7C1;   // ADDA.L D1,A3
        default:             return 0xD9C1;   // ADDA.L D1,A4
    }
}

struct Case {
    const char* name;
    u32 pageSize = 0x1000;
    u32 tc = 0x8000;                // E, 4K pages
    u32 itt0 = 0;
    u32 root = 0x1000;
    std::vector<u16> bodyA = std::vector<u16>(5, 0x4E71);
    std::vector<u16> bodyB = std::vector<u16>(12, 0x4E71);
    std::function<void(BoardCpu&)> regs;                // after reset
    std::function<void(BoardCpu&, int)> hook;           // after each instruction
    int steps = 4000;
};

constexpr u32 kRoot1 = 0x1000, kRoot2 = 0x1400;

// Three-level 68040 tables (MC68040UM 3.2): 128 root entries, 128 pointer
// entries, 64 (4K) or 32 (8K) page entries. The first megabyte is identity
// mapped but for the two code pages, the invalid page $90000 and $A0000,
// which goes to a physical address the board answers with a bus error.
void buildTables(std::vector<uint8_t>& m, u32 root, u32 ptr, u32 pageTables,
                 u32 S, u32 X, u32 frameA, u32 frameB) {
    put32(m, root, ptr | 3);
    for (u32 k = 0; k < 4; k++) put32(m, ptr + 4 * k, (pageTables + 0x100 * k) | 3);
    const u32 perTable = 0x40000 / S;
    for (u32 page = 0; page < kRam / S; page++) {
        u32 phys = page * S;
        u32 logical = page * S;
        u32 d = phys | 1;
        if (logical == X - S) d = frameA | 1;
        if (logical == X) d = frameB | 1;
        if (logical == 0x90000) d = 0;
        if (logical == 0xA0000) d = 0x100000 | 1;
        put32(m, pageTables + 0x100 * (page / perTable) + 4 * (page % perTable), d);
    }
}

// A NOP of a body is an ADDA.L D1,An in the other copies (the copy's own
// marker register), so every word a stale window could serve differs.
u16 filler(Copy c, u16 w) {
    if (w != 0x4E71) return w;
    switch (c) {
        case Copy::Identity: return 0xD3C1;
        case Copy::Second:   return 0xD7C1;
        case Copy::Overlay:  return 0xD9C1;
        default:             return w;
    }
}

void writeLoop(std::vector<uint8_t>& m, u32 base, u32 X, const Case& c, Copy copy) {
    // base: where X lands in this copy (the copy's frame of page B).
    auto at = [&](int off) { return base + u32(off); };
    put16(m, at(-0x10), markerA(copy));
    for (int i = 0; i < 5; i++) put16(m, at(-0x0E + 2 * i), filler(copy, c.bodyA[i]));
    putWords(m, at(-0x04), { 0x203C, 0x1122, 0x3344 });
    put16(m, at(0x02), markerB(copy));
    for (int i = 0; i < 12; i++) put16(m, at(0x04 + 2 * i), filler(copy, c.bodyB[i]));
    putWords(m, at(0x1C), { 0x51CF, 0xFFD2, 0x60FE });
    (void)X;
}

void build(BoardCpu& cpu, const Case& c) {
    auto& m = cpu.ram;
    const u32 S = c.pageSize, X = 0x10000 + S;
    // Vectors: SSP, PC, access fault, TRAP #0; the rest spin at $4600.
    for (u32 v = 2; v < 256; v++) put32(m, 4 * v, 0x4600);
    put32(m, 0, 0xF000);
    put32(m, 4, 0x4100);
    put32(m, 8, 0x4500);
    put32(m, 0x80, 0x4400);
    putWords(m, 0x4600, { 0x60FE });
    putWords(m, 0x4400, { 0x0057, 0x2000, 0x4E73 });     // ORI.W #$2000,(A7); RTE
    putWords(m, 0x4500, { 0x2F4D, 0x0002, 0x4E73 });     // MOVE.L A5,2(A7); RTE
    // Init: stacks, root pointers, DFC/SFC = 6, ITT0, TC, then the loop.
    putWords(m, 0x4100, {
        0x2E7C, 0x0000, 0xF000,                          // MOVEA.L #$F000,A7
        0x207C, 0x0000, 0xE000,                          // MOVEA.L #$E000,A0
        0x4E60,                                          // MOVE A0,USP
        0x203C, u16(c.root >> 16), u16(c.root),          // MOVE.L #root,D0
        0x4E7B, 0x0806, 0x4E7B, 0x0807,                  // MOVEC D0,URP; MOVEC D0,SRP
        0x7006, 0x4E7B, 0x0001, 0x4E7B, 0x0000,          // MOVEQ #6,D0; DFC; SFC
        0x203C, u16(c.itt0 >> 16), u16(c.itt0),
        0x4E7B, 0x0004,                                  // MOVEC D0,ITT0
        0x203C, u16(c.tc >> 16), u16(c.tc),
        0x4E7B, 0x0003,                                  // MOVEC D0,TC
        0x4EF9, u16((X - 0x10) >> 16), u16(X - 0x10) }); // JMP loop
    // Two table sets: the first maps A, B to $30000, $52000, the second to
    // $38000, $58000 (all aligned to 8K, so both page sizes share them).
    buildTables(m, kRoot1, 0x1200, 0x2000, S, X, 0x30000, 0x52000);
    buildTables(m, kRoot2, 0x1600, 0x2400, S, X, 0x38000, 0x58000);
    writeLoop(m, 0x52000, X, c, Copy::Primary);
    writeLoop(m, X, X, c, Copy::Identity);
    writeLoop(m, 0x58000, X, c, Copy::Second);
    // Page A's copies: the part before X lands at the end of each A frame.
    auto copyA = [&](u32 frameA, Copy copy) {
        std::vector<uint8_t> tmp(kRam, 0);
        writeLoop(tmp, 0x52000, X, c, copy);
        for (u32 i = 0; i < 0x10; i++) m[frameA + S - 0x10 + i] = tmp[0x52000 - 0x10 + i];
    };
    copyA(0x30000, Copy::Primary);
    copyA(0x38000, Copy::Second);
    // RTS stubs for the eviction case (one in the region without a span).
    for (u32 a : { 0x21000u, 0x41000u, 0x61000u, 0x71000u }) put16(m, a, 0x4E75);
    // The overlay's ROM: the board's RAM with the fourth copy of page B.
    cpu.rom = m;
    writeLoop(cpu.rom, 0x52000, X, c, Copy::Overlay);
}

struct Snapshot {
    std::vector<u32> v;
    u64 core;
};

Snapshot snap(BoardCpu& cpu) {
    Snapshot s;
    s.v = { cpu.getPC(), cpu.getSR(), u32(cpu.getClock()), u32(cpu.getClock() >> 32),
            cpu.mmu.mmu040.icounter, cpu.mmu.mmu040.dcounter, cpu.getUSP(), cpu.getISP() };
    for (int i = 0; i < 8; i++) { s.v.push_back(cpu.getD(i)); s.v.push_back(cpu.getA(i)); }
    for (const auto* atc : { cpu.mmu.mmu040.iatc, cpu.mmu.mmu040.datc })
        for (int i = 0; i < moira::ATC040_ENTRIES; i++)
            s.v.insert(s.v.end(), { atc[i].logical, atc[i].physical, atc[i].status,
                                    u32(atc[i].super), u32(atc[i].valid) });
    s.core = cpu.pomChecksumKeepingWindow();
    return s;
}

void runCase(const Case& c, bool expectServed = true) {
    BoardCpu ref, win;
    win.setFetchWindow(true);
    for (BoardCpu* cpu : { &ref, &win }) {
        build(*cpu, c);
        cpu->reset();
        if (c.regs) c.regs(*cpu);
    }
    int diverged = -1;
    for (int i = 0; i < c.steps && diverged < 0; i++) {
        for (BoardCpu* cpu : { &ref, &win }) {
            cpu->execute();
            if (c.hook) c.hook(*cpu, i);
        }
        const Snapshot r = snap(ref), w = snap(win);
        if (r.v != w.v || r.core != w.core) {
            diverged = i;
            size_t k = 0;
            while (k < r.v.size() && r.v[k] == w.v[k]) k++;
            CHECK(false, "%s: diverged after instruction %d (PC ref $%08X win $%08X; "
                  "first differing item %zu: ref $%X win $%X; core %s)", c.name, i,
                  ref.getPC(), win.getPC(), k, k < r.v.size() ? r.v[k] : 0,
                  k < w.v.size() ? w.v[k] : 0, r.core == w.core ? "equal" : "differs");
        }
        if (diverged < 0 && (i % 64 == 63) && ref.ram != win.ram) {
            diverged = i;
            CHECK(false, "%s: RAM differs after instruction %d", c.name, i);
        }
    }
    if (diverged >= 0) return;
    CHECK(ref.ram == win.ram, "%s: RAM differs at the end", c.name);
    CHECK(ref.spans == 0, "%s: the reference CPU received %llu spans", c.name,
          (unsigned long long)ref.spans);
    if (expectServed) {
        CHECK(win.spans > 0, "%s: the window never opened", c.name);
        CHECK(win.codeReads * 2 < ref.codeReads, "%s: the window served too little "
              "(code read16 %llu with, %llu without)", c.name,
              (unsigned long long)win.codeReads, (unsigned long long)ref.codeReads);
    }
    CHECK(ref.getD(1) != 0, "%s: the loop never ran", c.name);
    std::printf("[fetch_window040] %-22s ok: %d instructions, clock %lld, D1=%u D6=$%X "
                "A1=$%X A3=$%X A4=$%X, spans %llu, code read16 %llu with / %llu without\n",
                c.name, c.steps, (long long)ref.getClock(), ref.getD(1), ref.getD(6),
                ref.getA(1), ref.getA(3), ref.getA(4), (unsigned long long)win.spans,
                (unsigned long long)win.codeReads, (unsigned long long)ref.codeReads);
}

void partCore() {
    auto loopCount = [](BoardCpu& cpu) { cpu.setD(7, 0x7FFF); };

    { Case c; c.name = "hits 4K"; c.regs = loopCount; runCase(c); }
    { Case c; c.name = "hits 8K"; c.pageSize = 0x2000; c.tc = 0xC000; c.regs = loopCount; runCase(c); }
    { Case c; c.name = "translation off"; c.tc = 0; c.regs = loopCount; runCase(c); }
    { Case c; c.name = "ITT0 match"; c.itt0 = 0x0000C000; c.regs = loopCount; runCase(c); }

    {   // The windowed page's own ATC entry evicted while the window is on
        // it: four program-space reads, MOVE.L (0,PC,Dn.L),D0, from pages
        // of its set (bits 12-15 = 1). The next fetch must walk again and
        // put the translation back, as it does without the window.
        Case c; c.name = "ATC eviction in page";
        c.bodyB = { 0x203B, 0x2800, 0x203B, 0x3800, 0x203B, 0x4800, 0x203B, 0x5800,
                    0x4E71, 0x4E71, 0x4E71, 0x4E71 };
        c.regs = [](BoardCpu& cpu) {
            cpu.setD(7, 0x7FFF);
            const u32 X = 0x11000, target[] = { 0x21000, 0x41000, 0x61000, 0x71000 };
            for (u32 k = 0; k < 4; k++) cpu.setD(int(2 + k), target[k] - (X + 6 + 4 * k));
        };
        runCase(c);
    }
    {   // The windowed page's set (bits 12-15 = 1) filled from four other
        // pages each pass; $71000 has no host span (a negative window).
        Case c; c.name = "ATC eviction by JSR";
        c.bodyB = { 0x4EB9, 0x0002, 0x1000, 0x4EB9, 0x0004, 0x1000,
                    0x4EB9, 0x0006, 0x1000, 0x4EB9, 0x0007, 0x1000 };
        c.regs = loopCount;
        runCase(c);
    }
    {   // PFLUSH (A4) on page B, PFLUSHN (A3) on page A (DFC = 6), PFLUSHA.
        Case c; c.name = "PFLUSH";
        c.bodyA = { 0xF50C, 0xF503, 0x4E71, 0x4E71, 0x4E71 };
        c.bodyB = { 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71,
                    0xF518, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71 };
        c.regs = [](BoardCpu& cpu) {
            cpu.setD(7, 0x7FFF); cpu.setA(4, 0x11000); cpu.setA(3, 0x10000);
        };
        runCase(c);
    }
    {   // MOVEC: ITT0 toggled on page A (a match sends page B to its identity
        // frame); SRP and URP toggled between the two roots on page B, the
        // fetches after them still served by the ATC (MC68040UM 3.1.1), then
        // TC rewritten (an ATC flush: the new root takes effect).
        Case c; c.name = "MOVEC ITT0 SRP URP TC";
        c.bodyA = { 0xB982, 0x4E7B, 0x2004, 0x4E71, 0x4E71 };
        c.bodyB = { 0xBB83, 0x4E7B, 0x3807, 0x4E71, 0x4E7B, 0x3806,
                    0x4E71, 0x4E71, 0x4E7B, 0xE003, 0x4E71, 0x4E71 };
        c.regs = [](BoardCpu& cpu) {
            cpu.setD(7, 0x7FFF); cpu.setD(2, 0); cpu.setD(4, 0x0000C000);
            cpu.setD(3, kRoot1); cpu.setD(5, kRoot1 ^ kRoot2); cpu.setA(6, 0x8000);
        };
        runCase(c);
    }
    {   // The root pointers alone: the old translation stays in the ATC
        // until it is replaced (here: never, no flush, no eviction).
        Case c; c.name = "SRP URP without flush";
        c.bodyB = { 0xBB83, 0x4E7B, 0x3807, 0x4E7B, 0x3806, 0x4E71,
                    0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71 };
        c.regs = [](BoardCpu& cpu) {
            cpu.setD(7, 0x7FFF); cpu.setD(3, kRoot1); cpu.setD(5, kRoot1 ^ kRoot2);
        };
        runCase(c);
    }
    {   // User mode on page A and back by TRAP #0; on page B, a fetch from
        // an invalid page and one the board answers with a bus error, each
        // resumed by the access fault handler at A5.
        Case c; c.name = "user mode and faults";
        const u32 X = 0x11000;
        c.bodyA = { 0x027C, 0xDFFF, 0x4E40, 0x4E71, 0x4E71 };
        c.bodyB = { 0x4BF9, u16((X + 0x10) >> 16), u16(X + 0x10), 0x4EF9, 0x0009, 0x0000,
                    0x4BF9, u16((X + 0x1C) >> 16), u16(X + 0x1C), 0x4EF9, 0x000A, 0x0000 };
        c.regs = loopCount;
        runCase(c);
    }
    {   // EOR.W D3,(A2) turns the ADDQ.L #1,D1 three words ahead (same page,
        // not yet prefetched) into ADDQ.L #2,D1 and back on each pass.
        Case c; c.name = "self-modifying code";
        c.bodyB = { 0xB752, 0x4E71, 0x4E71, 0x5281, 0x4E71, 0x4E71,
                    0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71, 0x4E71 };
        c.regs = [](BoardCpu& cpu) {
            cpu.setD(7, 0x7FFF); cpu.setD(3, 0x0600); cpu.setA(2, 0x1100A);
        };
        runCase(c);
    }
    {   // The host raises and lowers an overlay over page B's frame every 150
        // instructions, closing the window as a board's jitMapChanged() does.
        Case c; c.name = "host overlay";
        c.regs = loopCount;
        c.hook = [](BoardCpu& cpu, int i) {
            if (i % 150 == 149) cpu.setOverlay(!cpu.overlay);
        };
        runCase(c);
    }
    {   // A snapshot of a CPU that runs the same program through the second
        // root (page B in another frame, other code there) is restored into
        // both CPUs mid-window, with its RAM.
        auto donor = std::make_shared<BoardCpu>();
        Case d; d.root = kRoot2;
        build(*donor, d);
        donor->reset();
        donor->setD(7, 0x7FFF);
        for (int i = 0; i < 130; i++) donor->execute();
        Case c; c.name = "snapshot restored";
        c.regs = loopCount;
        // Restored once, at the first boundary past 1000 where the CPU is in
        // the donor's code page, so a window left open would serve the next
        // words from the wrong frame.
        auto done = std::make_shared<std::vector<const BoardCpu*>>();
        c.hook = [donor, done](BoardCpu& cpu, int i) {
            if (i < 1000 || std::find(done->begin(), done->end(), &cpu) != done->end()) return;
            if ((cpu.getPC() & ~0xFFFu) != (donor->getPC() & ~0xFFFu)) return;
            done->push_back(&cpu);
            cpu.ram = donor->ram;
            cpu.copyState(*donor);
        };
        runCase(c);
    }
}

// ── The window moved by a native run (CpuSeam::pomDirectWindowTo()) ────
// It serves what the next fetch of the core would, or leaves everything as
// it is. Each guard alone decides one of the cases below.
class SeamCpu : public BoardCpu {
public:
    static constexpr u32 kNarrowLo = 0x40000, kNarrowHi = 0x50000;
    moira::u8 dsack(u32 a) const override {
        return a >= kNarrowLo && a < kNarrowHi ? moira::DSACK_16 : moira::DSACK_32;
    }
    void window(u32 page, bool atc) {
        fetchWindow = {ram.data() + page, page, 0xFFF, mmu.mmu040.epoch, bool(reg.sr.s), atc, false};
    }
    void page(u32 logical, u32 phys, bool super, u32 status = moira::MMUSR040_RESIDENT) {
        mmu.mmu040.atcInsert(logical, super ? 6 : 2, phys, status);
    }
    // The physical address the window serves `pc` from; ~0 when refused
    u32 to(u32 pc) {
        const moira::FetchWindow old = fetchWindow;
        const u64 bus = codeReads;
        const auto icounter = mmu.mmu040.icounter;
        const u32 epoch = mmu.mmu040.epoch;
        const bool ok = pomDirectWindowTo(pc);
        CHECK(codeReads == bus && mmu.mmu040.icounter == icounter && mmu.mmu040.epoch == epoch,
              "windowTo $%X changed the bus or the MMU", pc);
        if (!ok) {
            CHECK(fetchWindow.host == old.host && fetchWindow.base == old.base, "windowTo $%X: refused, window moved", pc);
            return ~0u;
        }
        CHECK(fetchWindow.super == bool(reg.sr.s) && fetchWindow.epoch == epoch, "windowTo $%X: a window the core would not use", pc);
        return u32(fetchWindow.host - ram.data()) + (pc - fetchWindow.base);
    }
};

void partWindowTo() {
    auto is = [](const char* what, u32 got, u32 want) {
        CHECK(got == want, "windowTo, %s: $%X, expected $%X", what, got, want);
    };
    SeamCpu c;
    build(c, Case{});
    c.setFetchWindow(true);
    c.reset();
    c.setSR(0x2700);
    c.closeFetchWindow();                           // (reset() prefetched)
    is("no window open", c.to(0x10000), ~0u);
    c.window(0x4000, false);
    is("translation off", c.to(0x10010), 0x10010);
    is("the page's last word", c.to(0x10FFE), ~0u);
    is("an odd address", c.to(0x10011), ~0u);
    is("no host memory", c.to(0x70000), ~0u);
    is("a narrower port", c.to(0x40000), ~0u);

    c.setTC040(0x8000);
    c.page(0x20000, 0x30000, true);
    c.page(0x20000, 0x52000, false);
    c.page(0x21000, 0x31000, true, moira::MMUSR040_RESIDENT | moira::MMUSR040_SUPERVISOR_ONLY);
    c.page(0x21000, 0x31000, false, moira::MMUSR040_RESIDENT | moira::MMUSR040_SUPERVISOR_ONLY);
    c.page(0x22000, 0x32000, true, 0);
    c.window(0x4000, true);
    is("supervisor page", c.to(0x20010), 0x30010);
    is("no ATC entry", c.to(0x23000), ~0u);
    is("a page not resident", c.to(0x22000), ~0u);
    is("supervisor-only, supervisor", c.to(0x21000), 0x31000);
    c.setSR(0);
    is("the same page in user mode", c.to(0x20010), 0x52010);
    is("supervisor-only, user", c.to(0x21000), ~0u);
    c.setSR(0x2700);
    is("back in supervisor mode", c.to(0x20010), 0x30010);
    c.page(0x20000, 0x38000, true);                 // the entry is another
    c.mmu.mmu040.atcFlush();
    is("after a flush", c.to(0x20010), ~0u);
    c.page(0x20000, 0x38000, true);
    is("another frame", c.to(0x20010), 0x38010);
    c.setITT0(0x0000C000);                          // $00xxxxxx transparent
    c.window(0x4000, true);
    is("a TT page from an ATC page", c.to(0x20010), ~0u);
    c.window(0x4000, false);
    is("a TT page from a TT page", c.to(0x20010), 0x20010);

    c.setTC040(0);
    c.window(0x4000, false);
    is("the overlay's frame, down", c.to(0x50000), 0x50000);
    c.window(0x4000, false);
    c.overlay = true; c.pomJitMapMoved();
    is("the overlay's frame, up", c.to(0x50000), ~0u);
    std::printf("[fetch_window040] a native run's window  ok\n");
}

// ── Part 2: the Quadra 605 map and wrapper, synthetic ROM ──────────────
#ifndef FETCH_WINDOW_CORE_ONLY

// The ROM of the overlay cases. Reset vectors: SSP $2000, PC $40000100.
// ROM $100: JMP $3000 (the first fetch from the ROM window drops the boot
// overlay). RAM $3000: the loop. While the overlay is up, $3000 reads ROM
// $3000: another loop that leaves through the ROM window ($40000200:
// JMP $3000), which drops the overlay again.
std::vector<uint8_t> overlayRom() {
    std::vector<uint8_t> rom(1u << 20, 0xFF);
    put32(rom, 0, 0x2000);
    put32(rom, 4, 0x40000100);
    putWords(rom, 0x100, { 0x4EF9, 0x0000, 0x3000 });
    putWords(rom, 0x200, { 0x4EF9, 0x0000, 0x3000 });
    putWords(rom, 0x3000, { 0x5481, 0xDA81, 0x4EF9, 0x4000, 0x0200 });
    return rom;
}

template <class Mem> void writeOverlayLoop(Mem& m) {
    (void)m.read8(0x40000000);                  // drop the overlay to write RAM
    static const u16 loop[] = { 0x5281, 0xDC81, 0x60FA };   // ADDQ; ADD.L; BRA.S
    for (u32 a = 0x3000; a < 0x3006; a += 2) m.write16(a, loop[(a - 0x3000) / 2]);
}

// Both CPUs run the overlay program; the host raises the overlay with no CPU
// reset (the board's reset() re-arms it and calls jitMapChanged()) under an
// open RAM window, and the two must agree after every instruction.
template <class Mem, class Cpu>
void overlayDiff(const char* name, Mem& memRef, Mem& memWin, Cpu& ref, Cpu& win) {
    memRef.setCpu(&ref);
    memWin.setCpu(&win);
    ref.setEngine(0);
    win.setEngine(0);
    ref.hardReset();
    win.hardReset();
    for (int g = 0; memRef.cpuHeld() && g < 400000; g++) memRef.tick(1000);
    for (int g = 0; memWin.cpuHeld() && g < 400000; g++) memWin.tick(1000);

    int flips = 0;
    for (int i = 0; i < 6000; i++) {
        ref.execute();
        win.execute();
        if (i % 1000 == 500) { memRef.reset(); memWin.reset(); flips++; }
        const bool same = ref.getPC() == win.getPC() && ref.getClock() == win.getClock() &&
                          ref.getD(1) == win.getD(1) && ref.getD(5) == win.getD(5) &&
                          ref.getD(6) == win.getD(6) && ref.getSR() == win.getSR() &&
                          ref.pomChecksumKeepingWindow() == win.pomChecksumKeepingWindow();
        if (!same) {
            CHECK(false, "%s: diverged after instruction %d (PC ref $%08X win $%08X, "
                  "D1 ref %u win %u, clock ref %lld win %lld)", name, i, ref.getPC(),
                  win.getPC(), ref.getD(1), win.getD(1), (long long)ref.getClock(),
                  (long long)win.getClock());
            return;
        }
    }
    CHECK(ref.getD(5) != 0, "%s: the overlay loop never ran (D5 = 0)", name);
    CHECK(ref.pomFetchSpans == 0, "%s: the reference received spans", name);
    CHECK(win.pomFetchSpans > 0, "%s: the window never opened", name);
    std::printf("[fetch_window040] %-8s overlay       ok: 6000 instructions, %d overlay raises, "
                "D1=%u D5=$%X D6=$%X, spans %llu\n", name, flips, ref.getD(1), ref.getD(5),
                ref.getD(6), (unsigned long long)win.pomFetchSpans);
}

void partQ605() {
    std::vector<uint8_t> rom = overlayRom();
    pom68k::CoreConfig core = q605Core();
    core.firmware.cudaLle = false;              // asset-free: the HLE Cuda
    jit::ResolvedConfig on = testjit::resolveFromEnvironment();
    jit::ResolvedConfig off = on;
    on.fetchWindow = true;
    off.fetchWindow = false;

    auto makeMem = [&]() {
        auto m = std::make_unique<Q605Memory>(core, 8u << 20);
        m->loadRom(rom);
        writeOverlayLoop(*m);
        return m;
    };
    auto memRef = makeMem(), memWin = makeMem();
    Cpu040 ref(*memRef, off, core.cpu, core.diagnostics);
    Cpu040 win(*memWin, on, core.cpu, core.diagnostics);
    overlayDiff("Q605", *memRef, *memWin, ref, win);
}

// The Duo 280's 68LC040 on the MSC map (MscMemory, MscCpu): the same ROM
// and loop. The MSC drops its overlay at a read of the ROM window
// ($4xxxxxxx) like the MEMCjr, and MscMemory::reset() re-arms it; the window
// is armed by MscCpu since 2026-12-16 (it never opened on this board before)
// and MscMemory::jitMapChanged() must close it.
void partDuo280() {
    std::vector<uint8_t> rom = overlayRom();
    jit::ResolvedConfig on = testjit::resolveFromEnvironment();
    jit::ResolvedConfig off = on;
    on.fetchWindow = true;
    off.fetchWindow = false;
    const pom68k::CoreConfig core = pom68k::defaultCoreConfig();
    auto makeMem = [&]() {
        auto m = std::make_unique<MscMemory>(core, 8u << 20, MscMemory::kCpuHz230,
                                             MscMemory::kIdDuo280);
        m->loadRom(rom);
        writeOverlayLoop(*m);
        return m;
    };
    auto memRef = makeMem(), memWin = makeMem();
    MscCpu ref(*memRef, off, core.cpu);
    MscCpu win(*memWin, on, core.cpu);
    overlayDiff("Duo 280", *memRef, *memWin, ref, win);
}

#else
void partQ605() {}
void partDuo280() {}
#endif

}  // namespace

int main() {
    partCore();
    partWindowTo();
    partQ605();
    partDuo280();
    if (failures) {
        std::printf("FAIL: [fetch_window040] %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("[fetch_window040] OK — window and no window identical in every case\n");
    return 0;
}
