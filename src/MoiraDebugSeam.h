// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── The debugger's seam in the CPU wrappers ──
// Moira already carries the debugger primitives (MoiraDebugger.h): the
// breakpoint list and the soft stop are evaluated at the end of execute(),
// AFTER an instruction has retired and before the next one starts, and a
// match calls a virtual delegate. This class is the one place every POM68K
// wrapper (the MoiraCpu family and Cpu68k alike) turns that delegate into a
// call on a host-supplied hook, and the one place a disassembly can be told
// where its opcode words come from.
//
// Two contracts, both deliberately narrow:
//
//   - The stop hook runs ON THE MACHINE THREAD, inside execute(), at an
//     instruction boundary. It may block (DebugSession.h serves the GUI
//     while it does); it must not run guest code or touch the bus.
//     Nothing calls it unless State::CHECK_BP is set, which only the
//     debugger's own breakpoint list and soft stop do — a session without
//     a debugger pays nothing. The access and exception notices
//     (cpuAccess/cpuException) arrive MID-instruction from Moira's
//     watchpoint and catchpoint sites; they never block, and a stop they
//     decide on is delivered through cpuStopped() as a soft stop.
//   - `disassembleWith` routes Moira's read16Dasm through a caller-supplied
//     fetch for the duration of one call. Moira's own read16Dasm reads the
//     PHYSICAL live bus (Cpu68k) or a physical peek8 (MoiraCpu); the
//     debugger needs logical, translated, side-effect-free words instead.
//
// Gate: tests/debug_session_test.cpp, tests/debug_inspection_test.cpp.

#pragma once
#include "MoiraCompat.h"
#include <optional>

namespace pom68k::dbg {

// Implemented by the host-side adapter (DebugCpuTarget.h). `soft` is a
// single-step stop; otherwise a breakpoint matched. `pc` is the address of
// the instruction about to execute.
class StopHook {
public:
    virtual void cpuStopped(bool soft, moira::u32 pc) = 0;
    // Mid-instruction notices: they must NOT block. A watched address is
    // about to be accessed (`bytes` wide; `program` = instruction-stream
    // read), or the CPU just entered the handler of exception `vector`
    // with its frame stacked. The adapter decides whether to stop and, if
    // so, arms a soft stop that cpuStopped() delivers at the end of this
    // execute() — after the instruction, at the handler's first one.
    virtual void cpuAccess(moira::u32, int /*bytes*/, bool /*write*/,
                           bool /*program*/) {}
    virtual void cpuException(moira::u8 /*vector*/) {}

protected:
    ~StopHook() = default;
};

} // namespace pom68k::dbg

class MoiraDebugSeam : public MoiraCompat {
public:
    void setDebugStopHook(pom68k::dbg::StopHook* hook) { debugHook_ = hook; }

    // One disassembly whose opcode words come from `fetch(ctx, addr)`.
    // Returns Moira's instruction length in bytes.
    using DasmFetch = moira::u16 (*)(void* ctx, moira::u32 addr);
    int disassembleWith(char* out, moira::u32 addr, DasmFetch fetch,
                        void* ctx) const {
        dasmFetch_ = fetch;
        dasmCtx_ = ctx;
        const int n = disassemble(out, addr);
        dasmFetch_ = nullptr;
        dasmCtx_ = nullptr;
        return n;
    }

    // A side-effect-free logical→physical translation of a data address, as
    // Dirk's MMU would make it: MMU::peek() looks in the ATC first, then
    // walks the tables without touching the ATC's replacement state or
    // raising a fault.
    // It reads descriptors with read16Dasm(), so a disassembly fetch in
    // progress is set aside: descriptor addresses are physical, and the
    // debugger's logical fetch would translate them again.
    std::optional<moira::u32> debugTranslate(moira::u32 laddr, bool super) const {
        const DasmFetch fetch = dasmFetch_;
        dasmFetch_ = nullptr;
        const auto phys = mmu.peek(laddr, moira::u8(super ? 5 : 1));
        dasmFetch_ = fetch;
        return phys;
    }
    bool debugTranslate(moira::u32 laddr, bool super, moira::u32& phys) const {
        const auto p = debugTranslate(laddr, super);
        if (p) phys = *p;
        return p.has_value();
    }

    // ── Debugger edits, at an instruction boundary (DebugCpuTarget.h) ──
    // A new PC with the two words a boundary holds in the prefetch queue:
    // IRD = the opcode at `pc`, IRC = the word after it. The caller reads
    // them side-effect-free; Debugger::jump() would refill through the
    // live bus instead (timed, IPL-polling, device reads). The fetch
    // window is disarmed so the next fetch revalidates.
    void debugSetPc(moira::u32 pc, moira::u16 ird, moira::u16 irc) {
        // Dirk's boundary convention (Moira::jump): PC0 is the instruction,
        // PC the word in IRC.
        reg.pc0 = pc;
        reg.pc = pc + 2;
        queue.ird = ird;
        queue.irc = irc;
        pomJitDisarm();
    }
    // The address map moved under the CPU (a debugger MMU edit): empty
    // both ATCs, move the JIT's map generation (its DTLB with it) and drop
    // both fetch windows: the engine's view and the core's (queue patch 20;
    // the ATC flush moves its epoch, a register edit may not).
    void debugMapChanged() {
        pomFlushAtcs();
        pomJitMapMoved();
        pomJitDisarm();
        closeFetchWindow();
    }
    // An SR edit is not an SR-writing instruction. Dirk's setSR() arms no
    // deferred trace or IRQ delay, so the edit is a plain setSR().
    void debugSetSr(moira::u16 sr) { setSR(sr); }

protected:
    void didReachSoftstop(moira::u32 addr) override {
        if (debugHook_) debugHook_->cpuStopped(true, addr);
    }
    void didReachBreakpoint(moira::u32 addr) override {
        if (debugHook_) debugHook_->cpuStopped(false, addr);
    }
    // The access the CPU is about to make (queue patch "Report the kind of
    // access to a watchpoint delegate": the size, the direction and whether
    // it is an opcode fetch).
    void didReachWatchpoint(moira::u32 addr, moira::Size size, bool write,
                            bool program) override {
        if (debugHook_) debugHook_->cpuAccess(addr, int(size), write, program);
    }
    void didReachCatchpoint(moira::u8 vector) override {
        if (debugHook_) debugHook_->cpuException(vector);
    }

    // Wrappers that override read16Dasm call this first.
    bool dasmOverride(moira::u32 addr, moira::u16& word) const {
        if (!dasmFetch_) return false;
        word = dasmFetch_(dasmCtx_, addr);
        return true;
    }
    moira::u16 read16Dasm(moira::u32 addr) const override {
        moira::u16 word = 0;
        if (dasmOverride(addr, word)) return word;
        return moira::Moira::read16Dasm(addr);
    }

private:
    pom68k::dbg::StopHook* debugHook_ = nullptr;
    mutable DasmFetch dasmFetch_ = nullptr;
    mutable void* dasmCtx_ = nullptr;
};
