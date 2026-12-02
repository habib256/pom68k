// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Moira M68020 @ 15.6672 MHz on the Mac II GLUE map (functional accuracy).
// Shared wrapper plumbing (bus forwarders, hooks, sync): MoiraCpu.h.

#pragma once
#include "CoreConfig.h"
#include "MacIIMemory.h"
#include "MoiraCpu.h"
#include <cstdint>

class Cpu020 : public pom68k::MoiraCpu<Cpu020, MacIIMemory> {
public:
    // is030 = the IIx/IIcx/SE-30 variant: a 68030 (built-in PMMU + 68882) on
    // the same Mac II GLUE board, sharing the mac2fdhd ROM. The GLUE still
    // does the 24-bit remap (MacIIMemory::physAddr via VIA2 PB3); the 030's
    // own PMMU stays transparent until the ROM enables it.
    explicit Cpu020(MacIIMemory& mem, const jit::ResolvedConfig& jitConfig,
                    const pom68k::CoreCpuConfig& cpuConfig,
                    bool withFpu = true, bool is030 = false);

    void hardReset();

    // ── JIT engine (src/jit/POM68K_JIT.md) ──────────────────────────────
    // Only this wrapper's 68030 models (IIx, IIcx, SE/30) are served: the
    // ATC probe and mmuFetchWord, the same path as the LC II. Off by
    // default for this family. The plain 68020 (Mac II, II FDHD) gets no
    // engine and no window: its instruction cache owns every fetch, the
    // engine handed the work straight back, and arming the window cost the
    // interpreter 4.2 % (jit::Engine::executionAvailable, CHANGELOG
    // 2026-11-21 (eighth)).
    void setEngine(int e) { jit_.setEnabled(e != 0); pomJitDisarm(); }

    void runCycles(moira::i64 n);
    void stall(int cycles);
    void flushTicks();
    // No i-cache throughput overlay on this core, so the core clock IS
    // machine time — the accessor exists so bus/wire models (E-clock, the
    // PIC1654S co-step) read the same idiom on every machine (Moira030Cpu.h).
    moira::i64 machineClock() const { return clock; }

    // ── Save states (chunk "CPU ") — the Cpu030 wrapper pattern ─────────
    // periphDeadline_ is real scheduling state, not a cache: a restore that
    // dropped it would run the fan-out on a stale deadline until the next
    // flush. The savestate gates catch the omission — that is why the
    // contract in TODO § Fidélité names this line explicitly.
    // The /CDIS byte in the CPU payload is a copy of a board line: after a
    // load the board re-drives it from the restored VIA2 PB0
    // (MacIIMemory::updateCdis), so a stale or inconsistent copy never
    // outlives the load, whichever of the two chunks is restored last.
    template <class Ar> void visit(Ar& ar) {
        visitCpuCommon(ar);
        ar(lastPeriphClock_, periphDeadline_);
        if constexpr (Ar::loading) mem_.updateCdis();
    }

private:
    friend pom68k::MoiraCpu<Cpu020, MacIIMemory>;
    bool eventDriven_ = false;
    int cacrFlushPolicy_ = -1;      // -1 = the board's own answer (didChangeCACR)
    moira::u16 read16OnReset(moira::u32 addr) const override;
    void didChangeCACR(moira::u32 value) override;
    // The port width of the addressed device, asked by Moira for both
    // models of this wrapper: the 68020 (Mac II, II FDHD) and the 68030
    // (IIx, IIcx, SE/30). Every model on its Core::C68020 path consults it
    // for data reads and writes (readBus/writeBus, readLongSplit), for the
    // 020/030 cache fills and for the code-fetch charge (readInstr: +4 on a
    // port narrower than 32 bits); on the 68030 a 32-bit answer also makes
    // a line burst-fillable (Cache::burstEnabled, with CACR IBE/DBE). A
    // 32-bit long still reaches the board as two read16 calls
    // (MoiraCompat::read32), so only the charge and the split differ.
    // [B] Guide to the Macintosh Family Hardware 2nd ed., PDF pp. 136, 173,
    // 177: the GLUE generates DSACKx; RAM and ROM answer as a 32-bit port
    // (Designing Cards and Drivers 3rd ed., PDF p. 358: the SE/30 answers
    // RAM with /DSACK0 and /DSACK1), every I/O device address with /DSACK0
    // alone, an 8-bit port. STERM is pulled up (IIcx 050-0245-A sheet 1,
    // SE/30 050-0253-01), so no cycle of these boards can burst.
    // Not modelled per region: 32 bits everywhere, so I/O is answered as a
    // 32-bit port, and Moira would burst-fill a line the board cannot. The
    // burst is unreached at the Finder: the 97221136 ROM never sets IBE or
    // DBE, and System 7.0 on the SE/30 writes CACR = $2109.
    // docs/CACHE_BUS_030.md holds the per-region table and the plan.
    // [F] Unknown: the NuBus slot space's width and termination through
    // the NuChip. Settled by: the Mac II/IIx schematics or a bus capture.
    moira::u8 dsack(moira::u32) const override { return moira::DSACK_32; }
    // Inline: this is the tail of every sync() charge (MoiraCpu::sync).
    void catchUp() { if (clock >= periphDeadline_) [[unlikely]] flushTicks(); }

    moira::i64 periphDeadline_ = 0;
    void schedulePeriphDeadline();
    // Upper bound on the computed deadline, and the cadence the JIT is
    // paced at. Was the fixed batch until 2026-08-13.
    static constexpr int kPeriphBatch = 64;
};
