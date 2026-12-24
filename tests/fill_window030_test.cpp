// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── The 68030's memory shortcuts are not observable ──
// Queue patch 25 gives the 68020/68030 two shortcuts that must change
// nothing the CPU does:
//   MMU030::lookup() answers an access translate() would serve from the ATC
//   without changing any state;
//   a cache fill reads plain memory through a table of physical pages
//   (Moira::fillWindow, the fetchSpan() delegate) instead of the bus.
// jit_program_fuzz's 68030 sets compare a core with the table to one without,
// program by program. This gate holds what they cannot see:
//   Part 1: both sides of a fuzz run use lookup(). Here every answer of
//   lookup() on a random stream of accesses, flushes, transparent translation
//   and table changes is checked against translate() itself: same address,
//   same cache-inhibit bit, and an ATC translate() leaves untouched (history
//   bits included).
//   Part 2: on every 68020/68030 board, a page the table serves reads as
//   read16() reads it and shows a later store, nothing is served while the
//   ROM overlay is up, and each move of the map (overlay raised, overlay
//   dropped, the V8's RAM configuration, the Mac II's 24-bit switch, a save
//   state) leaves no page behind.
//
// Asset-free. Exit 0 = OK, nonzero = failures listed.

#include "Cpu020.h"
#include "Cpu030.h"
#include "IIfxCpu.h"
#include "JitTestConfig.h"
#include "MscCpu.h"
#include "Pb030Cpu.h"
#include "RbvCpu.h"
#include "SaveState.h"
#include "SonoraCpu.h"
#include "VaspCpu.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <type_traits>
#include <vector>

namespace {

using moira::u16;
using moira::u32;
using moira::u64;
using moira::u8;

int failures = 0;
#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::printf("FAIL: [fill_window030] " __VA_ARGS__);             \
            std::printf("\n");                                              \
            ++failures;                                                     \
        }                                                                   \
    } while (0)

// ── Part 1: MMU030::lookup() against MMU030::translate() ───────────────

class TableCpu : public MoiraCompat {
public:
    TableCpu() : ram(1u << 20, 0) { setModel(moira::CPUModel::M68030); }
    mutable std::vector<u8> ram;
    u8 read8(u32 a) const override { return ram[a & 0xFFFFF]; }
    u16 read16(u32 a) const override { return u16(read8(a) << 8 | read8(a + 1)); }
    void write8(u32 a, u8 v) const override { ram[a & 0xFFFFF] = v; }
    void write16(u32 a, u16 v) const override { write8(a, u8(v >> 8)); write8(a + 1, u8(v)); }
    void put32(u32 a, u32 v) { write16(a, u16(v >> 16)); write16(a + 2, u16(v)); }
};

bool sameAtc(const moira::MMU030& m, const std::vector<moira::AtcEntry>& before) {
    for (int i = 0; i < moira::ATC_ENTRIES; i++) {
        const auto &a = m.atc[i], &b = before[size_t(i)];
        if (a.logical != b.logical || a.physical != b.physical || a.fc != b.fc || a.valid != b.valid ||
            a.busError != b.busError || a.wp != b.wp || a.modified != b.modified || a.ci != b.ci ||
            a.history != b.history) return false;
    }
    return true;
}

void partLookup() {
    TableCpu cpu;
    auto& mmu = cpu.mmu.mmu030;
    // Two levels of short descriptors (MC68030UM 9.5): 16 tables of 256
    // pages of 4 KB. A page's properties follow from its number.
    constexpr u32 kTableA = 0x1000, kTableB = 0x2000;
    auto page = [](u32 n) {
        u32 d = ((n * 7 + 3) & 0xFFF) << 12 | 1;      // elsewhere than its logical address
        if (n % 5 == 1) d |= 0x04;                    // WP
        if (n % 10 == 1) d |= 0x10;                   // M, on a protected page
        if (n % 7 == 2) d |= 0x40;                    // CI
        if (n % 11 == 3) d = 0;                       // invalid
        return d;
    };
    for (u32 t = 0; t < 16; t++) cpu.put32(kTableA + 4 * t, (kTableB + 0x400 * t) | 2);
    for (u32 n = 0; n < 4096; n++) cpu.put32(kTableB + 4 * n, page(n));
    mmu.crp = u64(0x7FFF0002) << 32 | kTableA;
    mmu.setTC(0x80C84800);                            // E, 4 KB, IS 8, TIA 4, TIB 8

    std::mt19937 rng(68030);
    long hits[2] = {}, ciHits = 0, asked = 0, refusedHistory = 0;
    for (int i = 0; i < 400000; i++) {
        // A working set that drifts: a few pages take most accesses, the
        // others overflow the 22 entries, so entries are evicted and history
        // bits set and cleared.
        const u32 n = (u32(i) / 4000 * 13 + (rng() % 8 ? rng() % 5 : rng() % 30)) & 0xFFF;
        const u32 addr = n << 12 | (rng() & 0xFFF);
        const u8 fc = u8("\5\6\5\6\5\6\5\5\6\5\6\5\6\1\2\7"[rng() % 16]);
        const bool write = (fc & 3) == 1 && rng() % 4 == 0;
        const bool rmw = (fc & 3) == 1 && rng() % 16 == 0;
        switch (rng() % 2000) {
            case 0: mmu.atcFlush(); break;
            case 1: mmu.atcFlushPage(addr); break;
            case 2: mmu.atcFlush(5, 7); break;
            case 3: mmu.setTT0(0x000F8507 | (rng() % 2 ? 0x400 : 0)); break;  // 16 blocks, any FC, R/W ignored
            case 4: case 5: case 6: mmu.setTT0(0); break;
            case 7: mmu.setTT1(0x00008307); break;                            // block 0, reads
            case 8: case 9: case 10: mmu.setTT1(0); break;
            case 11: mmu.setTC(0x80C84800 & ~0x80000000u); break;
            case 12: case 13: case 14: mmu.setTC(0x80C84800); break;
        }
        const auto* e = mmu.lookup(addr, fc, write || rmw);
        const std::vector<moira::AtcEntry> before(mmu.atc, mmu.atc + moira::ATC_ENTRIES);
        const u32 phys = e ? e->physical | (addr & mmu.pageMask()) : 0;
        const bool ci = e && e->ci;
        bool ciRef = false;
        const auto ref = mmu.translate(addr, fc, write, &ciRef, rmw);
        asked++;
        if (!e) {
            for (const auto& b : before)
                if (b.valid && b.logical == (addr & ~0xFFFu) && b.fc == fc && !b.history) refusedHistory++;
            continue;
        }
        hits[write || rmw]++; ciHits += ci;
        const bool same = ref && *ref == phys && ciRef == ci && sameAtc(mmu, before);
        CHECK(same, "lookup: access %d ($%08X fc %d write %d rmw %d): lookup $%08X ci %d, translate "
              "$%08X ci %d, ATC %s", i, addr, fc, write, rmw, phys, ci, ref ? *ref : 0, ciRef,
              sameAtc(mmu, before) ? "equal" : "changed");
        if (failures > 5) return;
    }
    // The stream has to reach the shortcut and the cases it must refuse.
    CHECK(hits[0] > asked / 8 && hits[1] > asked / 50 && ciHits > 1000 && refusedHistory > 1000,
          "lookup: a weak stream (%ld reads, %ld writes, %ld inhibited, %ld with the history bit "
          "clear, of %ld)", hits[0], hits[1], ciHits, refusedHistory, asked);
    std::printf("[fill_window030] lookup   %ld accesses, served %ld reads %ld writes (%ld cache-inhibited), "
                "refused %ld with a clear history bit\n", asked, hits[0], hits[1], ciHits, refusedHistory);
}

// ── Part 2: the boards ─────────────────────────────────────────────────

template <class Cpu> class Open : public Cpu {
public:
    using Cpu::Cpu;
    const u8* page(u32 phys) { return this->fillWindow(phys); }
    int held() const {
        int n = 0;
        for (const auto& w : this->fillWindows) n += w.tag != 0;
        return n;
    }
    bool armed() const { return this->fetchWindowEnabled; }
};

std::vector<u8> patternRom(u32 size) {
    std::vector<u8> r(size);
    for (u32 i = 0; i < size; i++) r[i] = u8(i * 0x3B + (i >> 12) * 5 + 0xC5);
    return r;
}

template <class Mem, class Cpu, class Drop, class... Moves>
void board(const char* name, Mem& mem, Open<Cpu>& cpu, u32 romSize, u32 romBase, Drop drop, Moves... moves) {
    constexpr bool glue = std::is_same_v<Mem, MacIIMemory>;
    CHECK(mem.loadRom(patternRom(romSize)), "%s: the board refuses the ROM", name);
    mem.setCpu(&cpu);
    mem.reset();
    CHECK(cpu.armed(), "%s: the wrapper does not arm the table", name);
    CHECK(!cpu.page(0x2000), "%s: memory served under the ROM overlay", name);
    // A read of the ROM drops the overlay, so the ROM must stay on the bus
    // (not on the GLUE, whose overlay goes with a VIA1 write).
    CHECK(glue || !cpu.page(romBase), "%s: ROM served under the ROM overlay", name);
    CHECK(cpu.held() > 0, "%s: a refusal is not remembered", name);
    drop(mem);
    CHECK(cpu.held() == 0, "%s: dropping the overlay leaves %d page(s)", name, cpu.held());

    // Fill RAM through the bus, then compare every page served with read16().
    // The addresses cover RAM, its end and mirrors, ROM and a slice of I/O space.
    for (u32 a = 0; a < 0x4000; a += 2) mem.write16(a, u16(a * 0x9E37 + 0x1234));
    int served = 0, rom = 0;
    auto sweep = [&](u32 from, u32 to) {
        for (u32 p = from; p < to; p += 0x1000) {
            const u8* host = cpu.page(p);
            if (!host) continue;
            served++; rom += p >= romBase && p < romBase + 0x100000;
            for (u32 i = 0; i < 0x1000; i += 2) {
                const u16 bus = mem.read16(p + i), direct = u16(host[i] << 8 | host[i + 1]);
                if (bus == direct) continue;
                CHECK(false, "%s: $%08X reads $%04X, the table $%04X", name, p + i, bus, direct);
                return;
            }
        }
    };
    sweep(0, 0xB00000);
    if (romBase >= 0x1000000) sweep(romBase, romBase + 0x200000);
    CHECK(served > 512 && rom > 64, "%s: %d pages served, %d of ROM", name, served, rom);

    const u8* host = cpu.page(0x2000);
    mem.write16(0x2010, 0xBEEF);
    CHECK(host && host[0x10] == 0xBE && host[0x11] == 0xEF, "%s: a store is not visible", name);

    // Each move of the map empties the table.
    int n = 0;
    auto move = [&](auto& change) {
        CHECK(cpu.page(0x2000) != nullptr && cpu.held() > 0, "%s: move %d: nothing to forget", name, n);
        change(mem);
        CHECK(cpu.held() == 0, "%s: move %d leaves %d page(s)", name, n, cpu.held());
        n++;
    };
    (move(moves), ...);
    std::vector<uint8_t> state;
    sav::Writer w(state);
    mem.visit(w);
    auto load = [&](Mem& m) { sav::Reader r(state.data(), state.size()); m.visit(r); };
    move(load);
    auto raise = [](Mem& m) { m.reset(); };
    move(raise);
    CHECK(!cpu.page(0x2000), "%s: memory served under the raised overlay", name);
    std::printf("[fill_window030] %-8s %d pages served (%d of ROM), %d map moves\n", name, served, rom, n);
}

void partBoards() {
    const pom68k::CoreConfig core = pom68k::defaultCoreConfig();
    jit::ResolvedConfig jc = testjit::resolveFromEnvironment();
    jc.fetchWindow = true;
    auto romRead = [](auto& m) { (void)m.read16(0x40000000); };

    {   auto m = std::make_unique<V8Memory>(core);
        Open<Cpu030> c(*m, jc, core.cpu);
        // The RAM configuration register is VIA2-space: the pseudo-VIA's $01.
        board("V8", *m, c, 0x80000, 0xA00000, [](auto& v) { (void)v.read16(0xA00000); },
              [](auto& v) { v.write8(0xF26001, 0x04); }, [](auto& v) { v.write8(0xF26001, 0xC4); });
    }
    {   auto m = std::make_unique<RbvMemory>(core);
        Open<RbvCpu> c(*m, jc, core.cpu);
        board("RBV", *m, c, RbvMemory::kRomSize, 0x40000000, romRead);
    }
    {   auto m = std::make_unique<VaspMemory>(core);
        Open<VaspCpu> c(*m, jc, core.cpu);
        board("VASP", *m, c, VaspMemory::kRomSize, 0x40000000, romRead);
    }
    {   auto m = std::make_unique<SonoraMemory>(core);
        Open<SonoraCpu> c(*m, jc, core.cpu);
        board("Sonora", *m, c, SonoraMemory::kRomSize, 0x40000000, romRead);
    }
    {   auto m = std::make_unique<MscMemory>(core);
        Open<MscCpu> c(*m, jc, core.cpu);
        board("MSC", *m, c, MscMemory::kRomSize, 0x40000000, romRead);
    }
    {   auto m = std::make_unique<Pb030Memory>(core);
        Open<Pb030Cpu> c(*m, jc, core.cpu);
        board("Pb030", *m, c, Pb030Memory::kRomSize, 0x40000000, romRead);
    }
    {   auto m = std::make_unique<IIfxMemory>(core);
        Open<IIfxCpu> c(*m, jc);
        board("IIfx", *m, c, IIfxMemory::kRomSize, 0x40000000, romRead);
    }
    // The GLUE drops its overlay on a VIA1 port A write with PA4 low, and
    // VIA2 PB3 low selects the 24-bit map.
    for (const bool is030 : { false, true }) {
        auto m = std::make_unique<MacIIMemory>(core, 0x800000u,
                     is030 ? MacIIMemory::Model::IIx : MacIIMemory::Model::MacII);
        Open<Cpu020> c(*m, jc, core.cpu, true, is030);
        board(is030 ? "IIx" : "Mac II", *m, c, MacIIMemory::kRomSize, 0x40000000,
              [](auto& v) { v.write8(0x50F01E00, 0x00); },
              [](auto& v) { v.write8(0x50F02400, 0x08); v.write8(0x50F02000, 0x00); });
    }
}

}  // namespace

int main() {
    partLookup();
    partBoards();
    if (failures) {
        std::printf("FAIL: [fill_window030] %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("[fill_window030] OK\n");
    return 0;
}
