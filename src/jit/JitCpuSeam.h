// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The CPU side of the JIT, above Dirk Hoffmann's Moira ──
// The fork's core carried the engine's seam itself (~66 `pomJit*` members in
// its Moira.h). Dirk's core carries none, and stage S1 of the rebuild
// (TODO.md § Phase 2) adds none to it: this class is everything the engine
// may ask of the CPU, written from his public and protected interface alone.
// jit::Engine, the block recorder and the `threaded` backend talk to a
// CpuSeam; MoiraCompat derives from it, so every CPU wrapper and every test
// CPU is one.
//
// What S1 is, and what it is not:
//   * EXECUTION is his. pomJitStep() is Moira::execute(): one instruction
//     or one exception with his whole boundary contract (prefetch queue,
//     trace, interrupts, restart record, cycle budget). The engine decides
//     only how many of them to run and when to look again, so it is the
//     interpreter by construction and the lockstep gates prove it.
//   * The CODE WINDOW below is a view, not a fetch path. The engine uses
//     it to PEEK the words it is about to trace (opcode class, branch
//     length, the block's embedded copy) and to pin a recorded block to a
//     (logical page, physical page, length) triple. A stale view can
//     therefore misclassify a trace, never change what is executed.
//   * The FETCH path of a 68040 is the core's own window since stage S2b:
//     queue patch 19 (Moira::setFetchWindow, the fetchSpan() delegate in
//     src/MoiraCpu.h, armed by Moira040Cpu under both engines) serves his
//     readInstr from the board's RAM/ROM spans while the MMU epoch
//     (MMU040::epoch) and the supervisor bit hold, advancing the ATC
//     replacement counter as translate() would. The view below checks the
//     same epoch.
//   * No data window, no access thunk (owner's ruling Q7, 2026-12-04):
//     pomJitProbeData refuses, so an engine that asks gets "not plain
//     memory" and the instruction stays whole on the interpreter.
//   * No 68040 cache model (his core has none): the constants below say so
//     in the engine's own vocabulary.
//
// Translation changes are seen at the instruction that makes them
// (mayMoveMap, below), at the Mac layer's own map moves (pomJitMapMoved)
// and, on the 68040, by the MMU epoch of queue patch 19, which also moves
// when an instruction-ATC entry is replaced (a descriptor rewritten under a
// live entry without PFLUSH takes effect exactly then, on his core as on
// the silicon, MC68040UM 3.1.1, 3.3). The 68030 has no epoch: its window
// is not rebuilt (stage S2c).

#pragma once
#include "Moira.h"
#include "JitGuard.h"

// The per-instruction helpers of the direct step, which GCC 15 left out of
// line in direct040's handlers (95 calls in the release jit_bench); Clang
// inlines them unasked. Forced: −4.1 % for direct040 on the Quadra 605
// bench on the x86-64 host (CHANGELOG 2026-12-18 (sixth))
#if defined(__GNUC__) && !defined(__clang__)
#define POM_SEAM_INLINE [[gnu::always_inline]] inline
#else
#define POM_SEAM_INLINE inline
#endif

// Forced on every compiler, and a byte swap: MSVC spells them otherwise
#if defined(_MSC_VER) && !defined(__clang__)
#include <cstdlib>
#define POM_ALWAYS_INLINE __forceinline
#define POM_INLINE_LAMBDA
#define pomSwap32 _byteswap_ulong
#else
#define POM_ALWAYS_INLINE __attribute__((always_inline)) inline
#define POM_INLINE_LAMBDA __attribute__((always_inline))
#define pomSwap32 __builtin_bswap32
#endif

#include <cstdint>
#include <cstring>

namespace jit {

struct CodeGuard;

class CpuSeam : public moira::Moira {
public:
    using u8 = moira::u8;
    using u16 = moira::u16;
    using u32 = moira::u32;
    using i64 = moira::i64;

    // ── Instruction boundary ────────────────────────────────────────────
    // His `flags` word is zero on the fast path only. State::MMU stays set
    // while a translation is on and State::SAVE_REGS from reset on the
    // models that restart: both are steady states of a running Macintosh,
    // not business for the interpreter alone. Everything else (a pending
    // interrupt, trace, STOP, HALT, logging, break-, watch- and
    // catchpoints) is.
    bool pomJitIdle() const {
        return (flags & ~(moira::State::MMU | moira::State::SAVE_REGS)) == 0;
    }
    // The boundary after an SR write, whose check finds no interrupt: Moira's
    // execute() would only clear the request (checkForIrq()) and run the
    // instruction. True when that is done here and an instruction must follow
    // at once: every other flag, a level pending or not yet sampled, a level 7
    // taken, a late write fault and a data cycle to resume are execute()'s.
    bool pomSettleIrqCheck() {
        if ((flags & ~(moira::State::MMU | moira::State::SAVE_REGS)) != moira::State::CHECK_IRQ) return false;
        if (reg.ipl != ipl || reg.ipl > reg.sr.ipl || reg.ipl == 7 || nmiTaken || writeBacks.count ||
            dataCycle.completed) return false;
        flags &= ~moira::State::CHECK_IRQ;
        return true;
    }
    // An SR value a run may set and go on from: no trace, the same stacks
    // (S, M), and no interrupt for the check that follows it to find
    bool pomSrSettles(u16 sr) const {
        const int level = sr >> 8 & 7;
        return (sr & 0xE000) == 0x2000 && bool(sr & 0x1000) == bool(reg.sr.m) && ipl <= level && ipl != 7 &&
               !nmiTaken && !writeBacks.count;
    }
    // ... setSR() of it, less the check, which the exit asks for (pomArmIrqCheck())
    void pomSetSrSettled(u16 sr) { reg.sr.ipl = sr >> 8 & 7; setCCR(u8(sr)); }
    void pomArmIrqCheck() { flags |= moira::State::CHECK_IRQ; }
    bool pomJitSuper() const { return bool(reg.sr.s); }

    // One instruction, or one exception, exactly as his executeUntil()
    // would have run it. The opcode about to run is the head of his
    // prefetch queue: when it is one that can move a logical-to-physical
    // mapping, everything derived from the old mapping dies here, at the
    // source, as the fork's core did in its register writers. An interrupt
    // taken in its place costs one spurious invalidation.
    void pomJitStep() {
        const u16 opcode = queue.ird;
        execute();
        if (mayMoveMap(opcode)) [[unlikely]] pomJitMapMoved();
    }
    // The fork's entry returned false when the instruction took an
    // exception. His execute() processes it inside and does not report it:
    // the recorder reads a transfer of control off the program counter
    // instead (Engine::record, EndReason::Discontinuity), and `threaded`
    // compares the program counter before every instruction.
    bool pomJitExecOne() { pomJitStep(); return true; }

    // MOVEC to a control register (TC, the root pointers and the TT
    // registers are among them), the 68030's PMOVE/PFLUSH/PLOAD/PTEST and
    // the 68040's PFLUSH/PTEST. A superset on purpose: a false positive is
    // one re-proved window.
    static bool mayMoveMap(u16 opcode) {
        return opcode == 0x4E7B ||                 // MOVEC Rn,Rc
               (opcode & 0xFFC0) == 0xF000 ||      // 68030 MMU group
               (opcode & 0xFF00) == 0xF500;        // 68040 PFLUSH, PTEST
    }

    // ── Stage S4a: direct execution of register-only 68040 instructions ──
    // What a one-word register-to-register instruction does on his core, at
    // the boundary jit::direct040Backend() needs (src/jit/POM68K_JIT.md, S4a):
    //   AVAILABILITY clears budget.penalty; the handler changes registers
    //   and flags; prefetch() moves irc to ird and reads the next word
    //   through readInstr(), which sets the function code pins to user
    //   program, samples the IPL lines on a POLL prefetch and, with the
    //   fetch window covering the address (queue patch 19), advances the
    //   instruction ATC's replacement counter and charges the narrow-port
    //   penalty; CYCLES_68020 hands the table cost plus the penalty to
    //   syncCyclePenalty(); execute() then advances pc0. advancePC0(),
    //   setFC() and inFetchWindow() are private in his Moira.h, so their
    //   bodies are repeated here; the locksteps hold them to his.
    // Ready: the next word comes from the core's own window, and no state
    // that execute()'s slow path reads around the handler is live.
    bool pomDirectReady() const { return pomDirectCovers(reg.pc + 2); }
    // inFetchWindow(addr) with host memory behind it: readInstr() would
    // serve this word from the window. dataCycle is the 68020/68030's
    // completed bus-error cycle, which execute() tests around the handler.
    bool pomDirectCovers(u32 addr) const {
        if constexpr (!MOIRA_FETCH_WINDOW) return false;
        return fetchWindow.host != nullptr && !dataCycle.completed &&
               (addr & 1) == 0 && addr - fetchWindow.base < fetchWindow.limit &&
               fetchWindow.epoch == mmu.mmu040.epoch &&
               fetchWindow.super == reg.sr.s && fcSource == 0;
    }
    // pomDirectCovers() of each of the `words` words from `addr` (words >= 1),
    // for an instruction's extension words and its prefetch: the terms that
    // do not depend on the address once, the parity of the first word (every
    // word has it), and the range of the first and the last word. Exact: the
    // range is the interval [base, base + limit) and limit is a page mask
    // (openFetchWindow), far below 2^32 - 2 * words, so a run of words whose
    // first offset is below limit cannot wrap before its last; the first and
    // the last inside means every word between them is. A closed window has
    // no host and a limit of 0.
    bool pomDirectCoversSpan(u32 addr, u32 words) const { return pomDirectCoversSpanInline(addr, words); }
    // ...forced inline, for a caller that asks at every step (native040's run entry)
    POM_SEAM_INLINE bool pomDirectCoversSpanInline(u32 addr, u32 words) const {
        if constexpr (!MOIRA_FETCH_WINDOW) return false;
        const u32 limit = fetchWindow.limit;
        return fetchWindow.host != nullptr && !dataCycle.completed && (addr & 1) == 0 &&
               addr - fetchWindow.base < limit &&
               addr + 2 * (words - 1) - fetchWindow.base < limit &&
               fetchWindow.epoch == mmu.mmu040.epoch &&
               fetchWindow.super == reg.sr.s && fcSource == 0;
    }
    // readInstr<C68020, poll ? POLL : 0>(addr) on its window path.
    u16 pomDirectReadInstr(u32 addr, bool poll) {
        if constexpr (MOIRA_EMULATE_FC) fcl = moira::FC::USER_PROG;
        if (poll) reg.ipl = ipl;
        if (fetchWindow.atc) mmu.mmu040.atcAccess(moira::FC::USER_PROG);
        if (fetchWindow.narrow) budget.penalty += 4;
        const u8* p = fetchWindow.host + (addr - fetchWindow.base);
        return u16(p[0] << 8 | p[1]);
    }
    void pomDirectSetReadBuffer() { readBuffer = queue.irc; }
    // Moves the fetch window to the page of `pc`, as Moira's next fetch there
    // would open it (openFetchWindow()), when that fetch changes nothing but
    // what the window repeats: a resident ATC entry, a TT match or no MMU, and
    // host memory. False with nothing changed: a table search, a fault, a
    // device, the page's last words, or a window whose fetches count or cost
    // otherwise than this one's (a run's exit makes them all alike). The last
    // pages are kept, each for as long as Moira's own window would serve it
    // (epoch, supervisor bit) and the board's map stands (pomJitMmuGen, which
    // moves wherever a 68040 board calls closeFetchWindow()).
    static constexpr u32 kPomWindows = 64;
    struct PomWindow { moira::FetchWindow w{}; u32 gen = 0; };
    PomWindow pomWindows[kPomWindows];
    bool pomDirectWindowTo(u32 pc) {
        if (!fetchWindow.host || fcSource != 0 || dataCycle.completed || (pc & 1)) return false;
        const auto& m = mmu.mmu040;
        const bool super = reg.sr.s;
        PomWindow& k = pomWindows[pc >> 12 & (kPomWindows - 1)];
        if (!k.w.host || pc - k.w.base >= k.w.limit || k.w.epoch != m.epoch || k.w.super != super ||
            k.gen != pomJitMmuGen) {
            const u32 mask = m.pageMask();
            const u8 fc = super ? 6 : 2;
            const bool atc = mmu.isEnabled() && !m.testTT(pc, fc, false);
            u32 phys = pc;
            if (atc) {
                const auto* e = m.atcFind(pc, fc);
                if (!e || !(e->status & moira::MMUSR040_RESIDENT) ||
                    (!super && (e->status & moira::MMUSR040_SUPERVISOR_ONLY))) return false;
                phys = e->physical | (pc & mask);
            }
            u32 len = 0;
            const u8* host = fetchSpan(phys & ~mask, len);
            if (!host || len <= mask) return false;
            k = {{host, pc & ~mask, mask, m.epoch, super, atc, moira::portSize(dsack(phys)) != 4}, pomJitMmuGen};
        }
        if (pc + 2 - k.w.base >= k.w.limit || k.w.atc != fetchWindow.atc || k.w.narrow != fetchWindow.narrow) return false;
        fetchWindow = k.w;
        return true;
    }
    // The host bytes of an operand in program space (relative to the PC) in
    // the window's page, whose translation it shares; else null
    const u8* pomDirectProgHost(u32 addr, u32 size) const {
        const u32 off = addr - fetchWindow.base;
        return off <= fetchWindow.limit && off + size - 1 <= fetchWindow.limit ? fetchWindow.host + off : nullptr;
    }
    // A word of the window, no side effect (the caller has established pomDirectCovers)
    u16 pomDirectPeek(u32 addr) const {
        const u8* p = fetchWindow.host + (addr - fetchWindow.base);
        return u16(p[0] << 8 | p[1]);
    }
    // computeEA's SKIP_LAST_RD: the extension word is consumed, not refilled
    void pomDirectSkipExt() { reg.pc += 2; }
    // readExt<C68020>()
    void pomDirectReadExt() { reg.pc += 2; queue.irc = pomDirectReadInstr(reg.pc, false); }
    // fetchFirstAt<C68020>(newpc, ...)
    void pomDirectFetchFirstAt(u32 newpc) {
        reg.pc = newpc;
        iCache.flushLatch();
        queue.irc = pomDirectReadInstr(reg.pc, false);
    }
    // changeOfFlow<C68020>()
    void pomDirectChangeOfFlow() {
        if (reg.sr.t0 && !reg.sr.t1) flags |= moira::State::TRACE_EXC;
    }
    moira::i64 pomClock() const { return clock; }
    moira::Registers& pomReg() { return reg; }
    // prefetch<C68020, POLL>() through the window. The caller has
    // established pomDirectReady().
    POM_SEAM_INLINE void pomDirectPrefetchPoll() {
        reg.pc += 2;
        queue.ird = queue.irc;
        queue.irc = pomDirectReadInstr(reg.pc, true);
        readBuffer = queue.irc;
    }
    void pomDirectBegin() { budget.penalty = 0; }
    // computeEAfull's budget.penalty += penaltyCycles(ext), after its reads
    void pomDirectPenalty(int cycles) { budget.penalty += cycles; }
    // pomDirectEnd() in two halves, for an instruction whose handler
    // charges its cycles before its last prefetch (execBitFieldDn): the
    // charge (the deadline handler may run in it, before the prefetch
    // samples the IPL; that fetch's narrow-port penalty is not in it), then,
    // after the prefetch, the program counters
    void pomDirectChargeOnly(int cycles) {
        if (pomBatchDeadline) pomDirectCharge(cycles + budget.penalty);
        else syncCyclePenalty(cycles + budget.penalty);
    }
    void pomDirectEndCharged() {
        reg.prev_pc0 = reg.pc0;
        reg.pc0 = reg.pc - 2;
    }
    // execute() at an idle boundary (pomJitIdle(): flags hold at most MMU
    // and SAVE_REGS): the handler, the register snapshot a fault restores,
    // the completed data cycle of a resumed instruction, advancePC0().
    void pomDirectExecute() {
        const bool resumes = dataCycle.completed && dataCycle.pc == reg.pc0;
        const u16 op = queue.ird;
        if (flags) {
            const moira::Registers snapshot = reg;
            try { (this->*exec[op])(op); }
            catch (const std::exception& exc) { processException(exc, &snapshot); }
        } else {
            try { (this->*exec[op])(op); }
            catch (const std::exception& exc) { processException(exc); }
        }
        if (resumes && dataCycle.pc == reg.pc0) dataCycle.completed = false;
        advancePC0();
        if (mayMoveMap(op)) [[unlikely]] pomJitMapMoved();
    }
    POM_SEAM_INLINE void pomDirectEnd(int cycles) {
        if (pomBatchDeadline) pomDirectCharge(cycles + budget.penalty);
        else syncCyclePenalty(cycles + budget.penalty);
        reg.prev_pc0 = reg.pc0;
        reg.pc0 = reg.pc - 2;
    }
    // ── The turns of a wait loop made in one step (JitPollSkip.h) ──
    // Set by a wrapper whose board answers (MoiraCpu::hookPollLoops): the
    // clock until which the register read last holds, what the skipped turns
    // leave besides the CPU's registers, and the devices' last tick.
    i64 (*pomPollHold)(moira::Moira*) = nullptr;
    void (*pomPollSkipped)(moira::Moira*, u32 turns, i64 by, bool ticked) = nullptr;
    const i64* pomPeriphClock = nullptr;
    struct PomPoll {          // the CPU as the last turn's read left it
        u32 head = 1, next = 0, done = 0, length = 0, r[16] = {};
        u16 sr = 0;
        u8 seen = 0, ipl = 0, icounter = 0, dcounter = 0, turns = 0;   // turns: looked at since `head`, kNever: no loop's read
        static constexpr u8 kNever = 0xFF;
        struct Time { i64 clock = 0, periph = 0; int accumulated = 0, stalled = 0; } at[4];   // newest first
    } pomPoll;
    bool pomDeviceLoad = false;                  // a direct step was a load outside plain memory
    uint32_t pomPollSkip(uint32_t done, int64_t clockTarget);
    bool pomPollWord(u32 a, u16& w);
    // Set by the engine at every direct window (Engine::runDirectWindow):
    // the wrapper's next device deadline and its handler, when the wrapper
    // says no tap listens to its sync() (Engine::setSyncTapsIdle); null
    // otherwise.
    const moira::i64* pomBatchDeadline = nullptr;
    void (*pomBatchDue)(moira::Moira*) = nullptr;
    // Moira::syncCyclePenalty() (Moira.cpp: whole bus cycles spent, a stalled
    // instruction count, the debt bound) with the wrapper's sync() inlined as
    // it runs when no tap listens (MoiraCpu::sync, Moira040Cpu::catchUp): the
    // clock advanced, and the deadline handler — flushTicks(), the same as
    // catchUp's — called only once the deadline is reached.
    void pomDirectCharge(int cycles) {
        constexpr int maxStalled = 4, minAccum = -454;
        budget.accumulated += cycles;
        int step;
        if (budget.accumulated >= 2) {
            step = budget.accumulated & ~1;
            budget.accumulated -= step;
            budget.stalled = 0;
        } else {
            pomDirectStalls++;
            if (++budget.stalled < maxStalled) return;
            budget.stalled = 0;
            budget.accumulated -= 2;
            if (budget.accumulated < minAccum) budget.accumulated = minAccum;
            step = 2;
        }
        clock += step;
        if (clock >= *pomBatchDeadline) pomBatchDue(this);
    }

    // ── Stage S5: his state as a code generator addresses it ─────────
    // Displacements from the object's address, taken from a live object
    // (no offsetof on a class that is not standard layout): every field a
    // native run of src/jit/backends/JitBackendNative040.inl reads or
    // writes. The types the generated loads and stores assume are asserted
    // there, beside the code that assumes them.
    struct PomNativeLayout {
        u32 clock, r, pc, pc0, prevPc0, srT1, srT0, srS, srX, srN, srZ, srV, srC,
            regIpl, irc, ird, penalty, accumulated, stalled, ipl, fcl, readBuffer,
            writeBuffer, flags, fwHost, fwBase, fwLimit, fwNarrow, fwAtc, icounter, batchDeadline,
            batchDue, target, dcounter, srM, srIpl, fpcr, fpsr, fpReset, fpTrap, fpUnimp;
    };
    PomNativeLayout pomNativeLayout() const {
        const char* self = reinterpret_cast<const char*>(this);
        auto at = [self](const void* p) { return u32(static_cast<const char*>(p) - self); };
        return {at(&clock), at(&reg.r[0]), at(&reg.pc), at(&reg.pc0), at(&reg.prev_pc0),
                at(&reg.sr.t1), at(&reg.sr.t0), at(&reg.sr.s), at(&reg.sr.x), at(&reg.sr.n),
                at(&reg.sr.z), at(&reg.sr.v), at(&reg.sr.c), at(&reg.ipl), at(&queue.irc),
                at(&queue.ird), at(&budget.penalty), at(&budget.accumulated),
                at(&budget.stalled), at(&ipl), at(&fcl), at(&readBuffer), at(&writeBuffer), at(&flags),
                at(&fetchWindow.host), at(&fetchWindow.base), at(&fetchWindow.limit),
                at(&fetchWindow.narrow), at(&fetchWindow.atc), at(&mmu.mmu040.icounter),
                at(&pomBatchDeadline), at(&pomBatchDue), at(&pomDirectTarget),
                at(&mmu.mmu040.dcounter), at(&reg.sr.m), at(&reg.sr.ipl),
                at(&fpu.fpcr), at(&fpu.fpsr), at(&fpu.resetState), at(&fpu.pendingTrap), at(&fpu.unimp.valid)};
    }
    // Everything a native run's data TLB entry was proved under, besides
    // the entry's own page: pomDirectProbe()'s memo conditions (the data
    // translation epoch, which moves with every ATC, TT or TC change, and
    // the supervisor bit), the board's map generation, the data-TLB flush
    // epoch (a page gaining translated code, a map move), and the probe's
    // own preconditions (no MOVES source, no restarted data cycle).
    struct PomNativeDataKey {
        u32 depoch = ~0u, gen = 0, dtlb = 0;
        bool super = false, open = false, mmu = false;
        bool operator==(const PomNativeDataKey&) const = default;
    };
    PomNativeDataKey pomNativeDataKey() const {
        return {mmu.mmu040.depoch, pomJitMmuGen, pomJitDtlbEpoch, bool(reg.sr.s),
                fcSource == 0 && !dataCycle.completed, mmu.isEnabled()};
    }
    // pomNativeDataKey() == k, field by field without building the key,
    // the data translation epoch (the field that moves) first
    POM_SEAM_INLINE bool pomNativeDataKeyHolds(const PomNativeDataKey& k) const {
        return mmu.mmu040.depoch == k.depoch && pomJitMmuGen == k.gen && pomJitDtlbEpoch == k.dtlb &&
               bool(reg.sr.s) == k.super && (fcSource == 0 && !dataCycle.completed) == k.open &&
               mmu.isEnabled() == k.mmu;
    }
    // A native run's exit (JitBackendNative040.inl): the state
    // direct040 leaves after the instruction completed at pc0Done, of which
    // the run kept only the clock and budget.accumulated (stored before):
    // the function code pins of its last bus cycle, the queue (readBuffer
    // its irc), the narrow-port penalty of its `f` fetches, the instruction
    // ATC counter's step for the `cumF` words fetched since the run's entry
    // when the window's translation is an ATC hit, the IPL sampled; then
    // pomDirectEnd()'s program counters, or, at the deadline, the handler
    // between them as pomDirectCharge() runs it.
    void pomNativeExit(u32 pc, u16 ird, u16 irc, u32 pc0Done, u32 prevPc0, u32 f, u32 cumF,
                       bool fclData, bool due, u32 cumD = 0, int extra = 0) {
        if constexpr (MOIRA_EMULATE_FC) fcl = fclData ? moira::FC::USER_DATA : moira::FC::USER_PROG;
        reg.pc = pc;
        queue.ird = ird;
        queue.irc = irc;
        readBuffer = irc;
        budget.penalty = (fetchWindow.narrow ? 4 : 0) * int(f) + extra;
        mmu.mmu040.icounter = u8((mmu.mmu040.icounter + (fetchWindow.atc ? cumF : 0)) & 3);
        if (cumD && mmu.isEnabled()) mmu.mmu040.dcounter = u8((mmu.mmu040.dcounter + cumD) & 3);
        reg.ipl = ipl;
        if (!due) {
            reg.prev_pc0 = pc0Done;
            reg.pc0 = pc - 2;
            return;
        }
        reg.pc0 = pc0Done;
        reg.prev_pc0 = prevPc0;
        pomBatchDue(this);
        reg.prev_pc0 = reg.pc0;
        reg.pc0 = reg.pc - 2;
    }
    // ── Stage S6b: the 68030's fetches, for native030's runs ─────────
    // The instruction cache as the runs read and fill it
    // (src/jit/backends/JitBackendNative030A64.inl). Its tags, valid bits and
    // latch are private: their addresses come from ICache::serialize(), which
    // hands every one of them by reference. Refused unless the three arrays
    // lie behind each other as the emitted code addresses them.
    struct PomICache030 {
        static constexpr u32 kTags = 256, kValid = 512;   // from data[0], in bytes
        u32* data = nullptr;
        u32* latchAddr = nullptr;
        u32* latchData = nullptr;
    };
    PomICache030 pomICache;
    PomICache030 pomDCache;   // the data cache, laid out alike (no latch)
    bool pomNative030Bind() {
        struct Fields {
            char* at[194] = {};
            int n = 0;
            Fields& operator<<(u32& v) { return put(&v); }
            Fields& operator<<(bool& v) { return put(&v); }
            Fields& put(void* p) { if (n < 194) at[n] = static_cast<char*>(p); n++; return *this; }
        } f;
        iCache.serialize(f);
        if (f.n != 194 || sizeof(bool) != 1 || cpuModel != moira::CPUModel::M68030) return false;
        auto laidOut = [](const Fields& c) {
            char* const base = c.at[0];
            if (reinterpret_cast<uintptr_t>(base) & 3) return false;
            for (int i = 0; i < 64; i++)
                if (c.at[3 * i] != base + 4 * i ||
                    (i < 16 && c.at[3 * i + 1] != base + PomICache030::kTags + 4 * i) ||
                    c.at[3 * i + 2] != base + PomICache030::kValid + i) return false;
            return true;
        };
        Fields g;
        dCache.serialize(g);
        if (g.n != 192 || !laidOut(f) || !laidOut(g)) return false;
        char* const base = f.at[0];
        pomDCache = {reinterpret_cast<u32*>(g.at[0]), nullptr, nullptr};
        pomICache = {reinterpret_cast<u32*>(base), reinterpret_cast<u32*>(f.at[192]),
                     reinterpret_cast<u32*>(f.at[193])};
        return true;
    }
    // What a miss costs on a physical page (Moira::readInstr(): the fill, plus
    // the port's penalty), and whether its device takes a burst. 0: the page's
    // fetches are Moira's (CIIN, or two answers in one page). A board answers
    // by the address alone and alike over a page (MoiraInterface.h,
    // fetchSpan()), so an entry is never stale; both ends are asked.
    struct PomPort030 { u32 tag = 0; moira::u8 cost = 0; bool burst = false; };
    static constexpr int kPomPorts030 = 64;
    PomPort030 pomNative030Port(u32 page) const {
        auto ask = [this](u32 a) {
            const bool wide = moira::portSize(dsack(a)) == 4;
            const auto s = sterm(a);
            const int cost = ciin(a) ? 0 : !wide ? 6 : (s & moira::STERM) ? 2 : 3;
            return PomPort030{0, moira::u8(cost),
                              wide && (s & (moira::STERM | moira::CBACK)) == (moira::STERM | moira::CBACK)};
        };
        PomPort030 p = ask(page);
        const PomPort030 q = ask(page + 0xFFC);
        if (p.cost != q.cost || p.burst != q.burst) p.cost = 0;
        p.tag = (page >> 12) + 1;
        return p;
    }
    // No state but the instruction cache decides a fetch, and a miss may
    // insert: what a run assumes of the CPU besides its page.
    bool pomNative030Ready() const {
        return cpuModel == moira::CPUModel::M68030 && fcSource == 0 && !dataCycle.completed &&
               iCache.emulated && iCache.active && !iCache.frozen;
    }
    // MMU030::lookup(), which looks at the line of the last hit alone, or the
    // same answer from the other lines: translate() would find that line too,
    // and with its history bit set change nothing but that hint, which is not
    // state. (Code the instruction cache serves asks for no translation, so
    // nothing else would bring the hint back to its page.)
    const moira::AtcEntry* pomAtc030(u32 addr, u8 fc, bool update) const {
        const auto& m = mmu.mmu030;
        if (const auto* e = m.lookup(addr, fc, update)) [[likely]] return e;
        if (!m.isEnabled() || ((m.tt0 | m.tt1) & 0x8000)) return nullptr;
        for (const auto& e : m.atc) {
            if (!e.valid || e.logical != (addr & ~m.pageMask()) || e.fc != fc) continue;
            return e.history && !e.busError && (!update || (e.modified && !e.wp)) ? &e : nullptr;
        }
        return nullptr;
    }
    // The host bytes of the 4 KB logical page around `addr`, when every miss
    // in it is served without changing the MMU (an ATC hit with its history
    // bit set, or no translation), fills one longword of the cache from host
    // memory and costs `cost`; else null. No side effect on the CPU.
    // (`entry`: the ATC entry it rests on, or a blank one)
    const u8* pomNative030Page(u32 addr, PomPort030* ports, u32& cost, const moira::AtcEntry** entry = nullptr) {
        const auto& m = mmu.mmu030;
        u32 phys = addr;
        if (entry) *entry = &pomNoAtc;
        if (m.isEnabled()) {
            const auto* e = pomAtc030(addr, reg.sr.s ? 6 : 2, false);
            if (entry) *entry = e;
            if (!e || e->ci || m.pageMask() < 0xFFF) return nullptr;
            phys = e->physical | (addr & m.pageMask());
        } else if ((m.tt0 | m.tt1) & 0x8000) {
            return nullptr;
        }
        phys &= ~0xFFFu;
        PomPort030& p = ports[(phys >> 12) % kPomPorts030];
        if (p.tag != (phys >> 12) + 1) p = pomNative030Port(phys);
        if (!p.cost || (p.burst && (reg.cacr & moira::CACR::IBE))) return nullptr;
        cost = p.cost;
        return fillWindow(phys);
    }
    // What a run entered without its page (above, null) finds in its place:
    // no longword of the run, so that a fetch the cache does not serve
    // leaves it before the instruction, which Moira then runs, its table
    // search included. A cached loop whose ATC entry went runs on: a hit asks
    // for no translation (served()).
    static constexpr u32 kPomNoCode = 0x4AFC4AFC;   // ILLEGAL, twice: the same in either byte pair
    static const u8* pomNative030NoPage() {
        struct Page { alignas(8) u8 b[4096]; };
        static const Page p = [] { Page q; for (u32 i = 0; i < 4096; i++) q.b[i] = u8(kPomNoCode >> (24 - 8 * (i & 3))); return q; }();
        return p.b;
    }
    // Whether the instruction cache serves the longword at `base`
    bool pomICacheHolds(u32 base) const {
        const u32 slot = base >> 2 & 63;
        return reinterpret_cast<const bool*>(pomICache.data)[PomICache030::kValid + slot] &&
               pomICache.data[PomICache030::kTags / 4 + (slot >> 2)] == ((base & ~0xFFu) | u32(bool(reg.sr.s)));
    }
    // The data reads of a run go through the data cache; off, a read is a bus
    // cycle at the operand's size, which costs nothing either (Moira::readBus():
    // the instruction's cycles hold it), and so is a write.
    bool pomNative030DataReady() const { return dCache.active; }
    // A 4 KB logical page whose stores Moira::writeDataCache() would send to
    // plain memory, or whose longwords DCache::read() would take from it,
    // without changing the MMU: `delta` + a logical address is its host byte for as long as `entry` still holds `pages` and `state`
    // (compared at each use: Moira replaces ATC entries without telling)
    // and PomKey030 holds (compared at a run's entry). MMU off: `entry` is a
    // blank one of our own.
    struct PomPage030 {
        u32 page = ~0u, inhibited = 0;   // (the page's CI bit, for a store under a cache)
        uintptr_t delta = 0;
        const moira::AtcEntry* entry = nullptr;
        uint64_t pages = 0, state = 0;    // logical and physical; fc .. history, << 8
        uint64_t pad[3] = {};
    };
    static_assert(sizeof(PomPage030) == 64 && offsetof(PomPage030, inhibited) == 4 && offsetof(PomPage030, delta) == 8 &&
                  offsetof(PomPage030, entry) == 16 && offsetof(PomPage030, pages) == 24 &&
                  offsetof(PomPage030, state) == 32 && sizeof(moira::AtcEntry) == 16 &&
                  offsetof(moira::AtcEntry, physical) == 4 && offsetof(moira::AtcEntry, fc) == 8 &&
                  offsetof(moira::AtcEntry, history) == 14, "the emitted store's layout");
    struct PomKey030 {
        u32 tc = 0, tt0 = 0, tt1 = 0, gen = 0, dtlb = 0;
        bool super = false, set = false;
        u8 cache = 0;   // the data cache on, bursts allowed (data, instructions)
        bool operator==(const PomKey030&) const = default;
    };
    PomKey030 pomKey030() const {
        const auto& m = mmu.mmu030;
        return {m.tc, m.tt0, m.tt1, pomJitMmuGen, pomJitDtlbEpoch, bool(reg.sr.s), true,
                u8(u8(dCache.active) | (reg.cacr & moira::CACR::DBE ? 2 : 0) | (reg.cacr & moira::CACR::IBE ? 4 : 0))};
    }
    alignas(8) moira::AtcEntry pomNoAtc{};
    bool pomHolds030(const PomPage030& p) const {
        uint64_t pages, state;
        std::memcpy(&pages, p.entry, 8);
        std::memcpy(&state, reinterpret_cast<const char*>(p.entry) + 8, 8);
        return pages == p.pages && state << 8 == p.state;
    }
    void pomKeep030(PomPage030& p, u32 addr, const u8* host, const moira::AtcEntry* e) const {
        p.page = addr >> 12;
        p.delta = reinterpret_cast<uintptr_t>(host) - addr;
        p.entry = e;
        std::memcpy(&p.pages, e, 8);
        std::memcpy(&p.state, reinterpret_cast<const char*>(e) + 8, 8);
        p.state <<= 8;               // the padding byte out
    }
    static constexpr u32 kPomPages030 = 32;
    PomPage030 pomReads030[kPomPages030];   // emptied when PomKey030 moves
    // A data read of `size` bytes as Moira::readDataCache() makes it, when
    // nothing in it can fail, reach a device or change the MMU: each longword
    // it needs is in the cache, or its page is an ATC hit that changes nothing
    // (or not translated), not inhibited by either side, not bursting, and
    // host memory. Proved for both longwords before the first is read: a
    // longword not held is then inserted, as DCache::read() does. 1 << 32 | the operand, else 0 with nothing
    // changed.
    // (`act` false: the value alone, nothing read.)
    // The usual one here: inside a page, each longword in the cache or its
    // page proved before.
    POM_ALWAYS_INLINE uint64_t pomNative030Read(u32 addr, u32 size, PomPort030* ports, bool act = true) {
        if (const u32 last = addr + size - 1; dCache.active && !((addr ^ last) >> 12) && !(act && dCache.frozen)) [[likely]] {
            const bool super = reg.sr.s;
            const u32 base = addr & ~3u, off = addr & 3;
            u32* const data = pomDCache.data;
            u8* const valid = reinterpret_cast<u8*>(data) + PomICache030::kValid;
            const u32 tag = (addr & ~0xFFu) | u32(super), tag2 = (last & ~0xFFu) | u32(super);
            const u32 s1 = addr >> 2 & 63, s2 = last >> 2 & 63;
            const bool h1 = valid[s1] && data[PomICache030::kTags / 4 + (s1 >> 2)] == tag;
            const bool h2 = s2 == s1 ? h1 : valid[s2] && data[PomICache030::kTags / 4 + (s2 >> 2)] == tag2;
            const PomPage030& known = pomReads030[addr >> 12 & (kPomPages030 - 1)];
            if ((h1 && h2) || (known.page == addr >> 12 && pomHolds030(known))) [[likely]] {
                auto take = [&](bool held, u32 a, u32 slot, u32 t) POM_INLINE_LAMBDA {
                    if (held) return data[slot];
                    u32 v;
                    std::memcpy(&v, reinterpret_cast<const u8*>(known.delta + a), 4);
                    v = pomSwap32(v);
                    if (!act) return v;
                    u32& tagAt = data[PomICache030::kTags / 4 + (slot >> 2)];
                    if (tagAt != t) { std::memset(valid + (slot & ~3u), 0, 4); tagAt = t; }
                    data[slot] = v;
                    valid[slot] = 1;
                    return v;
                };
                // (both proved before the first goes in, and the first leaves
                // the second where it is: same tag, or another line)
                const u32 v1 = take(h1, base, s1, tag);
                const u32 v2 = s2 == s1 ? 0 : take(h2, last & ~3u, s2, tag2);
                const uint64_t both = uint64_t(v1) << 32 | v2;
                const u32 mask = size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu;
                return uint64_t(1) << 32 | (u32(both >> (64 - 8 * off - 8 * size)) & mask);
            }
        }
        return pomNative030ReadAny(addr, size, ports, act);
    }
    [[gnu::noinline]] uint64_t pomNative030ReadAny(u32 addr, u32 size, PomPort030* ports, bool act) {
        const bool super = reg.sr.s;
        const u8 fc = super ? 5 : 1;
        const u32 base = addr & ~3u, off = addr & 3;
        const bool spans = off + size > 4;
        const auto& m = mmu.mmu030;
        if (!dCache.active) return pomNative030ReadBus(addr, size);
        const bool bus = pomBusReads030[addr >> 12 & (kPomPages030 - 1)].page == addr >> 12;
        if (bus)
            if (const uint64_t v = pomNative030ReadUncached(addr, size, ports)) return v;
        bool inhibited = false;
        auto provable = [&](u32 a, u32& value) {
            const u32 slot = a >> 2 & 63;
            const u32 tag = pomDCache.data[PomICache030::kTags / 4 + (slot >> 2)];
            if (reinterpret_cast<const bool*>(pomDCache.data)[PomICache030::kValid + slot] &&
                tag == ((a & ~0xFFu) | u32(super))) { value = pomDCache.data[slot]; return true; }
            PomPage030& known = pomReads030[a >> 12 & (kPomPages030 - 1)];
            auto be = [](const u8* h) { return u32(h[0]) << 24 | u32(h[1]) << 16 | u32(h[2]) << 8 | h[3]; };
            if (known.page == a >> 12 && pomHolds030(known)) [[likely]] {
                value = be(reinterpret_cast<const u8*>(known.delta + a));
                return true;
            }
            u32 phys = a;
            const moira::AtcEntry* e = &pomNoAtc;
            if (m.isEnabled()) {
                e = pomAtc030(a, fc, false);
                if (!e) return false;
                if (e->ci) { inhibited = true; return false; }
                phys = e->physical | (a & m.pageMask());
            } else if ((m.tt0 | m.tt1) & 0x8000) {
                return false;
            }
            PomPort030& p = ports[(phys >> 12) % kPomPorts030];
            if (p.tag != (phys >> 12) + 1) p = pomNative030Port(phys & ~0xFFFu);
            if (!p.cost) { inhibited = true; return false; }
            if (p.burst && (reg.cacr & moira::CACR::DBE)) return false;
            const u8* p8 = fillWindow(phys);
            if (!p8) return false;
            value = be(p8);
            // (a page under 4 KB: asked each time)
            if (!m.isEnabled() || m.pageMask() >= 0xFFF) pomKeep030(known, a, p8, e);
            return true;
        };
        u32 v1 = 0, v2 = 0;
        if (!provable(base, v1) || (spans && !provable(base + 4, v2)))
            return bus || !inhibited ? 0 : pomNative030ReadUncached(addr, size, ports);
        if (act && !dCache.frozen) {
            auto insert = [&](u32 a, u32 value) {
                const u32 slot = a >> 2 & 63, tag = (a & ~0xFFu) | u32(super);
                u32& held = pomDCache.data[PomICache030::kTags / 4 + (slot >> 2)];
                u8* valid = reinterpret_cast<u8*>(pomDCache.data) + PomICache030::kValid;
                if (held != tag) { std::memset(valid + (slot & ~3u), 0, 4); held = tag; }
                pomDCache.data[slot] = value;
                valid[slot] = 1;
            };
            insert(base, v1);
            if (spans) insert(base + 4, v2);
        }
        const uint64_t window = uint64_t(v1) << 32 | v2;
        const u32 mask = size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu;
        return uint64_t(1) << 32 | (u32(window >> (64 - 8 * off - 8 * size)) & mask);
    }
    // ... in a page the MMU or the board keeps out of the cache: a longword it
    // lacks there sends the whole operand to the bus and changes nothing
    // (DCache::read()). One 4 KB page of plain memory, the framebuffer
    // included; 0: not that.
    uint64_t pomNative030ReadUncached(u32 addr, u32 size, PomPort030* ports) {
        const u32 last = addr + size - 1;
        const auto& m = mmu.mmu030;
        if ((addr ^ last) >> 12) return 0;
        auto held = [&](u32 a) {
            const u32 slot = a >> 2 & 63;
            return reinterpret_cast<const bool*>(pomDCache.data)[PomICache030::kValid + slot] &&
                   pomDCache.data[PomICache030::kTags / 4 + (slot >> 2)] == ((a & ~0xFFu) | u32(bool(reg.sr.s)));
        };
        if (held(addr) && held(last)) return 0;
        PomPage030& known = pomBusReads030[addr >> 12 & (kPomPages030 - 1)];
        if (known.page != addr >> 12 || !pomHolds030(known)) {
            u32 phys = addr;
            const moira::AtcEntry* e = &pomNoAtc;
            if (m.isEnabled()) {
                e = pomAtc030(addr, reg.sr.s ? 5 : 1, false);
                if (!e || m.pageMask() < 0xFFF) return 0;
                phys = e->physical | (addr & m.pageMask());
            } else if ((m.tt0 | m.tt1) & 0x8000) {
                return 0;
            }
            if (!e->ci) {
                PomPort030& p = ports[(phys >> 12) % kPomPorts030];
                if (p.tag != (phys >> 12) + 1) p = pomNative030Port(phys & ~0xFFFu);
                if (p.cost || !ciin(phys & ~0xFFFu) || !ciin(phys | 0xFFC)) return 0;
            }
            u32 len = 0;
            const u8* host = pomDataSpanFn ? pomDataSpanFn(pomDataSpanSelf, phys & ~0xFFFu, len, false) : nullptr;
            const bool plain = host && len >= 0x1000;
            pomKeep030(known, addr, plain ? host + (addr & 0xFFF) : nullptr, e);
            known.inhibited = !plain;        // (a device's: not asked again)
        }
        if (known.inhibited) return 0;
        const u8* p = reinterpret_cast<const u8*>(known.delta + addr);
        u32 v = 0;
        for (u32 i = 0; i < size; i++) v = v << 8 | p[i];
        return uint64_t(1) << 32 | v;
    }
    // Whether every longword of the page of `addr` can be read so, as far as
    // the pages proved before tell
    bool pomNative030ReadsPage(u32 addr) const {
        const PomPage030& known = pomReads030[addr >> 12 & (kPomPages030 - 1)];
        return known.page == addr >> 12 && pomHolds030(known);
    }
    // ... with the data cache off: Moira::readBus() from host memory, in one
    // 4 KB page whose ATC entry changes nothing (inhibited or not)
    uint64_t pomNative030ReadBus(u32 addr, u32 size) {
        const auto& m = mmu.mmu030;
        if ((addr ^ (addr + size - 1)) >> 12) return 0;
        PomPage030& known = pomReads030[addr >> 12 & (kPomPages030 - 1)];
        if (known.page != addr >> 12 || !pomHolds030(known)) {
            u32 phys = addr;
            const moira::AtcEntry* e = &pomNoAtc;
            if (m.isEnabled()) {
                e = pomAtc030(addr, reg.sr.s ? 5 : 1, false);
                if (!e || m.pageMask() < 0xFFF) return 0;
                phys = e->physical | (addr & m.pageMask());
            } else if ((m.tt0 | m.tt1) & 0x8000) {
                return 0;
            }
            const u8* host = fillWindow(phys & ~0xFFFu);
            if (!host) return 0;
            pomKeep030(known, addr, host + (addr & 0xFFF), e);
        }
        const u8* p = reinterpret_cast<const u8*>(known.delta + addr);
        u32 v = 0;
        for (u32 i = 0; i < size; i++) v = v << 8 | p[i];
        return uint64_t(1) << 32 | v;
    }
    // ── Data writes ──
    // The write-through cache reflects a store (DCache::write()): frozen, or
    // with another CACR.WA than the run was compiled with, it does so otherwise.
    bool pomNative030WriteReady(bool allocate) const {
        return dCache.active && !dCache.frozen && bool(reg.cacr & moira::CACR::WA) == allocate;
    }
    bool pomNative030Allocates() const { return reg.cacr & moira::CACR::WA; }
    // The two and the freeze, as one number (0: the cache off)
    u8 pomNative030Mode() const {
        return dCache.active ? u8(1 | (reg.cacr & moira::CACR::WA ? 2 : 0) | (dCache.frozen ? 4 : 0)) : u8(0);
    }
    // The page of a store at `addr`, no side effect. False: a table search, a
    // write-protected or unmodified page, a page under 4 KB, a device, ROM, or
    // a page that holds translated code. An inhibited one says so
    // (`inhibited`): the cache takes such a store otherwise.
    bool pomNative030Store(u32 addr, PomPage030& s) {
        const auto& m = mmu.mmu030;
        const moira::AtcEntry* e = &pomNoAtc;
        u32 phys = addr;
        if (m.isEnabled()) {
            e = pomAtc030(addr, reg.sr.s ? 5 : 1, true);
            if (!e || m.pageMask() < 0xFFF) return false;
            phys = e->physical | (addr & m.pageMask());
        } else if ((m.tt0 | m.tt1) & 0x8000) {
            return false;
        }
        if (pomGuard && pomGuard->live) return false;
        u32 len = 0;
        uint8_t* host = pomDataSpanFn ? pomDataSpanFn(pomDataSpanSelf, phys & ~0xFFFu, len, true) : nullptr;
        if (!host || len < 0x1000) return false;
        pomKeep030(s, addr, host + (addr & 0xFFF), e);
        s.inhibited = e->ci && dCache.active;
        return true;
    }
    // What the cache does with a store made (Moira::writeDataCache())
    void pomNative030Cache(u32 addr, u32 size, u32 value, bool ci = false) {
        if (!dCache.active) return;
        const u32 off = addr & 3;
        const uint64_t mask = (size == 4 ? 0xFFFFFFFFull : size == 2 ? 0xFFFFull : 0xFFull) << (64 - 8 * off - 8 * size);
        const uint64_t data = (uint64_t(value) << (64 - 8 * off - 8 * size)) & mask;
        pomNative030CacheLong(addr, u32(mask >> 32), u32(data >> 32), ci);
        if (u32(mask)) pomNative030CacheLong(addr + 4, u32(mask), u32(data), ci);
    }
    // DCache::write(): a hit takes the bytes; a miss, with CACR.WA, allocates
    // a whole longword and drops a partial one's valid bit. In an inhibited
    // page a miss changes nothing, and a whole longword's hit is dropped (WA).
    void pomNative030CacheLong(u32 addr, u32 mask, u32 value, bool ci) {
        u32* const cached = pomDCache.data;
        u8* const valid = reinterpret_cast<u8*>(cached) + PomICache030::kValid;
        const u32 slot = addr >> 2 & 63, tag = (addr & ~0xFFu) | u32(bool(reg.sr.s));
        u32& held = cached[PomICache030::kTags / 4 + (slot >> 2)];
        if (valid[slot] && held == tag) {
            if (ci && mask == 0xFFFFFFFFu && (reg.cacr & moira::CACR::WA)) valid[slot] = 0;
            else cached[slot] = (cached[slot] & ~mask) | (value & mask);
            return;
        }
        if (ci || !(reg.cacr & moira::CACR::WA) || dCache.frozen) return;
        if (mask != 0xFFFFFFFFu) { valid[slot] = 0; return; }
        if (held != tag) { std::memset(valid + (slot & ~3u), 0, 4); held = tag; }
        cached[slot] = value;
        valid[slot] = 1;
    }
    // ── A change of flow ──
    // Both fetches at `target` served by the cache, or as pomNative030Page()
    // allows them. (The first one's fill leaves a second longword the cache
    // holds: it is of the same line and tag, or of another line. A word the
    // instruction fetches itself between this proof and the change of flow,
    // at `between`, may take a line away: nothing is held in that line.)
    // `page(address, cost)`: pomNative030Page()'s answer; `host`: the pages of
    // the words the cache does not hold.
    struct PomFlow030 { u32 pc = 0, cost[2] = {}; u16 words[2] = {}; const u8* host[2] = {}; };
    template <class Page>
    bool pomNative030Target(u32 target, PomFlow030& f, u32 between, Page page) {
        f.pc = target;
        if (target & 1) return false;
        auto holds = [&](u32 a) {
            const u32 d = a ^ between;
            return ((between & 1) || (d & 0xF0) || !(d & ~0xFFu)) && pomICacheHolds(a & ~3u);
        };
        const bool first = holds(target);
        f.host[0] = f.host[1] = nullptr;
        if (!first && !(f.host[0] = page(target, f.cost[0]))) return false;
        const u32 second = target + 2;
        if (holds(second)) return true;
        if (!first && (second & 0xFFF)) { f.cost[1] = f.cost[0]; f.host[1] = f.host[0]; return true; }
        return (f.host[1] = page(second, f.cost[1])) != nullptr;
    }
    // ... to an exception's handler, as jumpToVector() goes there: the first
    // word is a bus read past the cache, the second a fetch, the latch as it
    // was (`latched`: its address)
    template <class Page>
    bool pomNative030Handler(u32 target, PomFlow030& f, u32 latched, Page page) {
        const u32 second = target + 2;
        if ((target & 1) || (second & ~3u) == latched) return false;
        f.pc = target;
        f.cost[0] = f.cost[1] = 0;
        f.host[1] = nullptr;
        if (!(f.host[0] = page(target, f.cost[0]))) return false;
        if (second & 0xFFF) { f.cost[1] = f.cost[0]; f.host[1] = f.host[0]; return true; }
        return (f.host[1] = page(second, f.cost[1])) != nullptr;
    }
    // No software trap nor catchpoint is set (the debugger's, tested by the
    // exceptions alone)
    bool pomNoTrapWatch() const { return debugger.swTraps.traps.empty() && !debugger.catchpoints.elements(); }
    // ... made, as fullPrefetch() does: the words, the latch, and what the
    // misses cost (ICache::fill(), its longword from the page proved).
    // `handler`: pomNative030Handler()'s
    int pomNative030Flow(PomFlow030& f, bool handler = false) {
        u32* const cached = pomICache.data;
        u8* const valid = reinterpret_cast<u8*>(cached) + PomICache030::kValid;
        const u32 super = u32(bool(reg.sr.s));
        int penalty = 0;
        u32 at = 1, v = 0;
        if (handler) {
            const u8* p = f.host[0] + (f.pc & 0xFFF);
            f.words[0] = u16(p[0] << 8 | p[1]);
        }
        for (u32 i = handler; i < 2; i++) {
            const u32 a = f.pc + 2 * i;
            if (at != (a & ~3u)) {
                at = a & ~3u;
                const u32 slot = a >> 2 & 63, tag = (a & ~0xFFu) | super;
                u32& held = cached[PomICache030::kTags / 4 + (slot >> 2)];
                if (valid[slot] && held == tag) v = cached[slot];
                else {
                    std::memcpy(&v, f.host[i] + (at & 0xFFF), 4);
                    v = pomSwap32(v);
                    if (held != tag) { std::memset(valid + (slot & ~3u), 0, 4); held = tag; }
                    cached[slot] = v;
                    valid[slot] = 1;
                    penalty += int(f.cost[i]);
                }
            }
            f.words[i] = u16(a & 2 ? v : v >> 16);
        }
        *pomICache.latchAddr = at;
        *pomICache.latchData = v;
        return penalty;
    }
    // pomNativeExit() for the 68030: `latch` is the longword at pc, the last
    // one fetched, `penalty` the fills of the instruction completed at pc0Done.
    void pomNativeExit030(u32 pc, u16 ird, u16 irc, u32 latch, u32 pc0Done, u32 prevPc0, int penalty,
                          bool fclData, bool due) {
        if constexpr (MOIRA_EMULATE_FC) fcl = fclData ? moira::FC::USER_DATA : moira::FC::USER_PROG;
        reg.pc = pc;
        queue.ird = ird;
        queue.irc = irc;
        readBuffer = irc;
        *pomICache.latchAddr = pc & ~3u;
        *pomICache.latchData = latch;
        budget.penalty = penalty;
        reg.ipl = ipl;
        if (!due) {
            reg.prev_pc0 = pc0Done;
            reg.pc0 = pc - 2;
            return;
        }
        reg.pc0 = pc0Done;
        reg.prev_pc0 = prevPc0;
        pomBatchDue(this);
        reg.prev_pc0 = reg.pc0;
        reg.pc0 = reg.pc - 2;
    }

    // The host byte of a window address (the caller has established
    // pomDirectCoversSpan for the bytes it reads)
    const u8* pomDirectHostAt(u32 addr) const { return fetchWindow.host + (addr - fetchWindow.base); }
    // pomDirectCharge()'s stalled branch, for a native run that has added
    // the cycles to budget.accumulated and found it below 2: 2 when the
    // deadline is reached (the caller runs the handler), 1 at the slice's
    // end, else 0.
    int pomDirectChargeStalled() {
        constexpr int maxStalled = 4, minAccum = -454;
        pomNativeStalls++;
        if (++budget.stalled >= maxStalled) {
            budget.stalled = 0;
            budget.accumulated -= 2;
            if (budget.accumulated < minAccum) budget.accumulated = minAccum;
            clock += 2;
            if (clock >= *pomBatchDeadline) return 2;
        }
        return clock >= pomDirectTarget ? 1 : 0;
    }
    // pomDirectCharge() for a native run entered in debt, at its first
    // charge: the same arithmetic on the clock and the budget, the handler
    // left to the caller's exit. 2: the deadline is reached; else 1.
    int pomNativeChargeDebt(int cycles) {
        budget.accumulated += cycles;
        if (budget.accumulated >= 2) {
            const int step = budget.accumulated & ~1;
            budget.accumulated -= step;
            budget.stalled = 0;
            clock += step;
            return clock >= *pomBatchDeadline ? 2 : 1;
        }
        return pomDirectChargeStalled() == 2 ? 2 : 1;
    }
    // The stalled branch taken, by pomDirectCharge() (direct040's steps) and
    // by pomDirectChargeStalled() (native runs only): jit_program_fuzz
    // --debt's proof that the backend it judges took it
    uint64_t pomDirectStalls = 0, pomNativeStalls = 0;
    // Indexed operands in the 68020's full format that direct040 formed
    // itself, and of them the memory-indirect ones (JSR): jit_program_fuzz
    // --fullext's proof that it ran them
    uint64_t pomDirectFullExt = 0, pomDirectFullIndirect = 0;
    // The end of the engine's current slice (Engine::runDirectWindow): a
    // run of several instructions stops where the window loop would have.
    i64 pomDirectTarget = 0;
    // The backend instance whose direct step runs on this CPU (set by
    // Engine::adoptBackend): a direct step is a plain function.
    void* pomDirectBackend = nullptr;
    // POM68K_JIT_HOT when it was given (0: the backend's own threshold)
    int pomDirectHot = 0;

    // ── Stage S4b: direct data accesses (68040) ──────────────────────
    // The board's dataSpan() and the engine's write guard, set by the
    // engine (jit::Engine's constructor).
    uint8_t* (*pomDataSpanFn)(void*, u32, u32&, int) = nullptr;
    void* pomDataSpanSelf = nullptr;
    CodeGuard* pomGuard = nullptr;

    // Where a data access of `size` bytes at `logical` lands when it takes
    // translate()'s inline ATC hit (or no translation) and plain memory:
    // the host bytes, else null. No side effect. The conditions are those of
    // MMU040::translate()'s inline path (no TT match, a resident entry, no
    // protection or privilege fault, no first write to an unmodified page),
    // with the operand inside one page and even-aligned, and the board's
    // dataSpan() for the physical address.
    // The last translation each (direction, ATC set) proved, with what it
    // was proved under. Reused only while every input of the check below
    // is unchanged — TC, DTT0, DTT1, the supervisor bit and the ATC entry
    // itself (an address is mapped by at most one entry, so a live entry
    // with the same fields is the one atcFind() would return) — and
    // recomputed otherwise. A cache of a deduction, not state.
    struct PomDirectMemo {
        const moira::Atc040Entry* e = nullptr;
        u32 page = 1, phys = 0, status = 0, dtt0 = 0, dtt1 = 0, tc = 0, depoch = 0;
        bool super = false;
    };
    PomDirectMemo pomDirectMemo[2][16];
    // The last access a transparent translation took away from the probe,
    // per direction: a TT match depends on A31-A24, the TT registers, TC's
    // enable and the supervisor bit only (MC68040UM 3.1.3), so the refusal
    // holds while they do. Device registers live under a TT on the Quadras.
    struct PomDirectTtMemo { u32 hi = 1, dtt0 = 0, dtt1 = 0, tc = 0, depoch = 0; bool super = false, valid = false; };
    PomDirectTtMemo pomDirectTtMemo[2];
    // The last physical page the board's dataSpan() refused, per direction
    // (a device page): its answer holds while the map generation does
    // (pomJitMmuGen moves with every map move and host-byte change).
    struct PomDirectIoMemo { u32 page = 1, gen = 0; bool valid = false; };
    PomDirectIoMemo pomDirectIoMemo[2];
    // The span the board's dataSpan() answered inside a physical page, per
    // (direction, page): [base, base + len) is host bytes at `host`, under
    // map generation `gen`. The boards move the generation when their map
    // moves (jitMapChanged(): the overlay, a ROM reload; a save-state load),
    // so a hit is the answer the board would give; a short or outside access
    // asks the board. jit_program_fuzz --overlay is its gate. kPomSpanMemo
    // false asks the board at every access (an A/B switch).
    static constexpr bool kPomSpanMemo = true;
    struct PomDirectSpanMemo { u32 page = 0, gen = 0, base = 0, len = 0; uint8_t* host = nullptr; };
    PomDirectSpanMemo pomDirectSpanMemo[2][16];
    // Set by pomDirectProbe(): the last refusal was the board's dataSpan()
    // alone, after a translation the probe proved (an ATC hit or no MMU);
    // pomDirectLastPhys is its physical address.
    bool pomDirectLastDevice = false;
    u32 pomDirectLastPhys = 0;

    // The 4 KB logical pages whose accesses the probe below accepted, per
    // direction: an access inside one (even above a byte) is accepted
    // again for as long as nothing the probe reads has moved, which is
    // pomNativeDataKey() — every condition of the probe is the page's (the
    // TT match on A31-A24, the ATC entry and its status, the device page)
    // except the operand's own alignment and span, and an entry is filled
    // only when the board's dataSpan() gave the whole page as one host
    // span. An entry holds the host address of the page's byte 0 minus its
    // logical address (pomProbeTlbPhys the physical address likewise), and
    // the count of the key's moves it was filled under: a moved key
    // empties the table by moving the count. A cache of a deduction, not
    // state: the memos below answer the same, in about a hundred
    // instructions an access where this takes twenty.
    // kPomProbeTlb false asks them at every access (an A/B switch).
    static constexpr bool kPomProbeTlb = true;
    struct PomProbeTlbEntry { u32 page = ~0u; u32 gen = 0; uintptr_t delta = 0; };
    static constexpr u32 kPomProbeTlbSize = 64;
    PomProbeTlbEntry pomProbeTlb[2][kPomProbeTlbSize];
    u32 pomProbeTlbPhys[2][kPomProbeTlbSize] = {};
    u32 pomProbeTlbGen = 1;
    PomNativeDataKey pomProbeTlbKey{};

    POM_SEAM_INLINE uint8_t* pomDirectProbe(u32 logical, u32 size, bool write) {
        u32 phys;
        return pomDirectProbe(logical, size, write, phys);
    }
    // ...and the physical address of `logical`, for the write guard
    POM_SEAM_INLINE uint8_t* pomDirectProbe(u32 logical, u32 size, bool write, u32& phys) {
        if constexpr (kPomProbeTlb) {
            const u32 page = logical >> 12, i = page & (kPomProbeTlbSize - 1);
            const PomProbeTlbEntry& e = pomProbeTlb[write][i];
            if (e.page == page && e.gen == pomProbeTlbGen && ((logical + size - 1) >> 12) == page &&
                !(size > 1 && (logical & 1)) && pomNativeDataKeyHolds(pomProbeTlbKey)) [[likely]] {
                phys = logical + pomProbeTlbPhys[write][i];
                return reinterpret_cast<uint8_t*>(e.delta + logical);
            }
        }
        return pomDirectProbeMiss(logical, size, write, phys);
    }
    // The memos' answer, and the page's entry when they accepted
    uint8_t* pomDirectProbeMiss(u32 logical, u32 size, bool write, u32& phys) {
        uint8_t* p = pomDirectProbeMemo(logical, size, write, phys);
        if (!p || !kPomProbeTlb || !kPomSpanMemo) return p;
        if (!pomNativeDataKeyHolds(pomProbeTlbKey)) {
            pomProbeTlbKey = pomNativeDataKey();
            if (++pomProbeTlbGen == 0) {   // the count wrapped: no entry may look current
                for (auto& dir : pomProbeTlb) for (auto& e : dir) e = {};
                pomProbeTlbGen = 1;
            }
        }
        // the span memo the probe just used or filled: the page as one span
        const u32 lo = phys & ~0xFFFu;
        const PomDirectSpanMemo& sm = pomDirectSpanMemo[write][(phys >> 12) & 15];
        if (sm.page == (phys >> 12) && sm.gen == pomJitMmuGen && sm.base == lo && sm.len >= 4096 &&
            sm.host + (phys - lo) == p) {
            const u32 page = logical >> 12, i = page & (kPomProbeTlbSize - 1);
            pomProbeTlb[write][i] = {page, pomProbeTlbGen, reinterpret_cast<uintptr_t>(sm.host) - (uintptr_t(page) << 12)};
            pomProbeTlbPhys[write][i] = lo - (page << 12);
        }
        return p;
    }
    uint8_t* pomDirectProbeMemo(u32 logical, u32 size, bool write, u32& phys) {
        pomDirectLastDevice = false;
        // An odd operand above a byte: refused, and only conservatively.
        // No 68040 configuration modelled here can tell the refusal from an
        // acceptance, so no gate fails without it and the table's test in
        // pomDirectProbe(): inside one page Moira's read()/write() for
        // Core::C68020 (MoiraDataflow_cpp.h) raise no address error
        // (misaligned() is false for that core), translate once, and make
        // the cycles of an even address — a word is read16()/write16() and
        // SYNC(2) after SYNC(2); a long at addr & 3 != 0 is
        // read2x16()/write2x16(), as an aligned one is under DSACK_16, the
        // answer of every 68040 board (Moira040Cpu::dsack) and of Moira's
        // default (MoiraInterface.h dsack(), which FuzzCpu keeps). The
        // boards' RAM, VRAM and ROM read16/write16 assemble bytes at any
        // address (Q605Memory, CentrisMemory, Q700Memory, Q630Memory,
        // MscMemory), as load()/storeN() do, and the write guard is told
        // the same bytes. jit_program_fuzz's 68040 sets pass with both odd
        // tests removed, after accepting many odd operands.
        // The refusal would matter with a DSACK_32 answer (the [F] of
        // Moira040Cpu::dsack), where an aligned long is one read32 cycle —
        // for every long at addr & 3 != 0 then, even ones too, which this
        // test alone does not cover — or with a board read16 that drops A0.
        // [F] Silicon's cost for a misaligned operand is not modelled:
        // Moira splits only a page-crossing one into aligned cycles
        // (readAcrossPages(), which cites MC68040UM 7.3) and charges an
        // even address's cycles otherwise; the probe agrees with Moira, the
        // oracle. Settled by: a timed misaligned MOVE.W/MOVE.L on a 68040.
        if (size > 1 && (logical & 1)) return nullptr;
        if (fcSource != 0 || dataCycle.completed) return nullptr;
        phys = logical;
        if (mmu.isEnabled()) {
            const auto& m = mmu.mmu040;
            const u32 pm = m.pageMask();
            if ((logical & pm) + size > pm + 1) return nullptr;
            const u32 page = logical & ~pm;
            const bool s = reg.sr.s;
            const PomDirectTtMemo& tt = pomDirectTtMemo[write];
            if (tt.valid && tt.hi == (logical >> 24) && tt.super == s && tt.depoch == m.depoch) return nullptr;
            PomDirectMemo& memo = pomDirectMemo[write][(logical >> 12) & 15];
            if (!(memo.e && memo.page == page && memo.super == s && memo.depoch == m.depoch)) {
                const moira::Atc040Entry* e;
                const u8 fc = s ? moira::FC::SUPERVISOR_DATA : moira::FC::USER_DATA;
                if (m.testTT(logical, fc, write)) {
                    pomDirectTtMemo[write] = {logical >> 24, m.dtt0, m.dtt1, m.tc, m.depoch, s, true};
                    return nullptr;
                }
                e = m.atcFind(logical, fc);
                if (!e) return nullptr;
                const u32 st = e->status;
                if (!(st & moira::MMUSR040_RESIDENT) ||
                    (write && (st & moira::MMUSR040_WRITE_PROTECTED)) ||
                    (!s && (st & moira::MMUSR040_SUPERVISOR_ONLY)) ||
                    (write && !(st & moira::MMUSR040_MODIFIED))) return nullptr;
                memo = {e, page, e->physical, st, m.dtt0, m.dtt1, m.tc, m.depoch, s};
            }
            phys = memo.phys | (logical & pm);
        }
        PomDirectIoMemo& io = pomDirectIoMemo[write];
        if (io.valid && io.page == (phys >> 12) && io.gen == pomJitMmuGen) {
            pomDirectLastDevice = true; pomDirectLastPhys = phys;
            return nullptr;
        }
        PomDirectSpanMemo& sm = pomDirectSpanMemo[write][(phys >> 12) & 15];
        if (kPomSpanMemo && sm.page == (phys >> 12) && sm.gen == pomJitMmuGen && phys >= sm.base &&
            phys - sm.base < sm.len && sm.len - (phys - sm.base) >= size)
            return sm.host + (phys - sm.base);
        u32 len = 0;
        uint8_t* p = pomDataSpanFn ? pomDataSpanFn(pomDataSpanSelf, phys, len, write) : nullptr;
        if (!p) {
            io = {phys >> 12, pomJitMmuGen, true};
            pomDirectLastDevice = true; pomDirectLastPhys = phys;
            return nullptr;
        }
        if (kPomSpanMemo) {
            // From the page's first byte when the board answers the same
            // span there, so that an access below this one hits as well (a
            // stack pushed downwards); else from this byte.
            const u32 lo = phys & ~0xFFFu, off = phys - lo;
            u32 lenLo = 0;
            uint8_t* q = off ? pomDataSpanFn(pomDataSpanSelf, lo, lenLo, write) : nullptr;
            if (q && q + off == p && lenLo == len + off)
                sm = {phys >> 12, pomJitMmuGen, lo, lenLo, q};
            else
                sm = {phys >> 12, pomJitMmuGen, phys, len, p};
        }
        return len >= size ? p : nullptr;
    }
    // What read()/write() do before the bus cycles on that path: the
    // function code pins, and the data ATC's replacement counter step of
    // MMU040::translate().
    POM_SEAM_INLINE void pomDirectDataCycle() {
        if constexpr (MOIRA_EMULATE_FC) fcl = moira::FC::USER_DATA;
        if (mmu.isEnabled())
            mmu.mmu040.atcAccess(reg.sr.s ? moira::FC::SUPERVISOR_DATA : moira::FC::USER_DATA);
    }
    void pomDirectPollIpl() { reg.ipl = ipl; }
    // CodeGuard::note() of a store, when the guard has something to guard
    POM_SEAM_INLINE void pomDirectNote(u32 phys, u32 n) {
        if (pomGuard && pomGuard->live) [[unlikely]] pomGuard->note(phys, n);
    }
    // Dirk's own data read, read<C68020, DATA, S>(), for an access
    // pomDirectProbe() refused (a device register, a transparent
    // translation, an ATC miss): every effect it has, its faults included.
    // Defined in MoiraDirectAccess040.cpp, which instantiates his templates.
    u32 pomDirectRead(u32 logical, int size);
    u32 pomDirectReadProg(u32 logical, int size);   // read<C68020, PROG, S>()
    // A device page the probe translated (pomDirectLastDevice): the bus
    // cycles of readBus<C68020, S>() after its translation (MoiraDirectAccess040.cpp)
    u32 pomDirectDeviceRead(u32 logical, u32 phys, int size);
    void pomDirectWrite(u32 logical, int size, u32 value);   // write<C68020, DATA, S>()
    // A change of flow whose target the window does not cover: Dirk's
    // fullPrefetchAt<C68020, poll ? POLL : 0>(), faults included.
    void pomDirectFullPrefetchAt(u32 newpc, bool poll);
    // Dirk's prefetch<C68020, poll ? POLL : 0>() and readExt<C68020>(), for
    // the instruction words read after an access through pomDirectRead(),
    // pomDirectDeviceRead() or pomDirectWrite(). Such an access may run a
    // device (the wrapper's sync(), the register's own side effect), and a
    // device may move the board's map, whose announcement closes the fetch
    // window (jitMapChanged(): an overlay switched, MscMemory's PMU wake).
    // His readInstr() tests the window at each word and reads the bus when
    // it is gone, as execute() would; the pomDirect* fetches above assume it.
    void pomDirectBusPrefetch(bool poll);
    void pomDirectBusReadExt();
    // An access through pomDirectRead() needs what read() needs at an
    // instruction boundary: no MOVES function code, no completed data cycle.
    bool pomDirectSlowOk() const { return fcSource == 0 && !dataCycle.completed; }
    // A direct instruction that may fault, with execute()'s contract: the
    // register snapshot when flags are set, processException(), advancePC0()
    // (pomDirectExecute without the handler).
    template <class Body> void pomDirectGuarded(Body&& body) {
        if (flags) {
            const moira::Registers snapshot = reg;
            try { body(); }
            catch (const std::exception& exc) { processException(exc, &snapshot); advancePC0(); }
        } else {
            try { body(); }
            catch (const std::exception& exc) { processException(exc); advancePC0(); }
        }
    }
    // prefetch<C68020>() without POLL
    void pomDirectPrefetch() {
        reg.pc += 2;
        queue.ird = queue.irc;
        queue.irc = pomDirectReadInstr(reg.pc, false);
        readBuffer = queue.irc;
    }
    void pomDirectSetWriteBuffer(u16 v) { writeBuffer = v; }

    // ── Code window ─────────────────────────────────────────────────────
    struct PomJitWindow {
        const u8* host = nullptr;   // host bytes for logical address `base`
        u32  base = 0;
        u32  phys = 0;              // physical address of `base`
        u32  len  = 0;              // >= 4 whenever armed
        u32  gen  = 0;              // pomJitMmuGen at validation time
        u32  epoch = 0;             // MMU040::epoch at validation time
        bool armed = false;
        bool super = false;         // sr.s the translation was proved for
    };
    PomJitWindow pomJitWindow;

    // Bumped by every event that can change a logical-to-physical mapping
    // or the host bytes behind a physical page.
    u32 pomJitMmuGen = 0;
    void pomJitMapMoved() { pomJitMmuGen++; pomJitDtlbFlush(); }

    void pomJitArm(const u8* host, u32 base, u32 phys, u32 len, bool super) {
        pomJitWindow.host  = host;
        pomJitWindow.base  = base;
        pomJitWindow.phys  = phys;
        pomJitWindow.len   = len;
        pomJitWindow.gen   = pomJitMmuGen;
        pomJitWindow.epoch = mmu.mmu040.epoch;
        pomJitWindow.super = super;
        pomJitWindow.armed = host != nullptr && len >= 4;
    }
    void pomJitDisarm() { pomJitWindow.armed = false; pomJitWindow.host = nullptr; }

    // Two words from `addr` lie inside the proved page, under the mapping
    // and the privilege it was proved for. The 68040's epoch (queue patch
    // 21) moves on any change to the instruction translation; on the other
    // models it stands still and the generation alone decides.
    bool pomJitCovers(u32 addr) const {
        const PomJitWindow& w = pomJitWindow;
        return w.armed && w.gen == pomJitMmuGen && w.epoch == mmu.mmu040.epoch &&
               w.super == bool(reg.sr.s) && u32(addr - w.base) <= w.len - 4;
    }
    // The caller must have established pomJitCovers(addr).
    u16 pomJitPeek(u32 addr) const {
        const u8* p = pomJitWindow.host + (addr - pomJitWindow.base);
        return u16(p[0] << 8 | p[1]);
    }

    // Where a CODE address translates to, with no side effect: his
    // MMU::peek() answers from a transparent translation register, then
    // from the ATC without touching its replacement state (the 68030's
    // history bits, the 68040's counters since his 6fe8598), then from a table
    // walk that reads descriptors with read16Dasm() and writes no U or M
    // bit back. That is the translation his next fetch of this address
    // would obtain, table search included.
    bool pomJitProbeCode(u32 logical, bool super, u32& phys, u32& pageBase,
                         u32& pageLen) const {
        const auto translated = mmu.peek(logical, super ? 6 : 2, false);
        if (!translated) return false;
        // The span one translation holds for. Identity (no MMU, MMU off, a
        // TT match) holds for far more than a page; a page is all the
        // engine asks for.
        u32 mask = 0xFFF;
        if (mmu.getModel() == moira::MMUModel::M68040 && mmu.mmu040.isEnabled())
            mask = mmu.mmu040.pageMask();
        else if (mmu.getModel() == moira::MMUModel::M68030 && mmu.mmu030.isEnabled())
            mask = mmu.mmu030.pageMask();
        phys = *translated;
        pageBase = logical & ~mask;
        pageLen = mask + 1;
        return true;
    }

    // ── Data side: declared, refused (ruling Q7) ────────────────────────
    // The tables keep the fork's shape because the engine's fill door and
    // the native code generators are written against it; in S1 nothing
    // reads them and nothing can fill them.
    struct PomJitDtlbEntry {
        u32 tag = 0xFFFFFFFF;
        u8* host = nullptr;
        u16 codeMask = 0;
        bool atc040 = false;
    };
    struct PomJitDtlb {
        static constexpr u32 kEntries = 256;
        static constexpr u32 kEmpty = 0xFFFFFFFF;
        static constexpr u32 kSliceShift = 8;   // jit::CodeGuard::kShift
        PomJitDtlbEntry e[kEntries];
        void clear() { for (auto& entry : e) entry = {}; }
    };
    PomJitDtlb pomJitDtlbR, pomJitDtlbW;
    uint8_t* (*pomJitDtlbFillFn)(void*, u32, int) = nullptr;
    void* pomJitDtlbFillCtx = nullptr;
    // pomJitDtlbEpoch: native040's data TLB (keyed on it) flushes with these
    u32 pomJitDtlbEpoch = 0;
    // (the two tables are the generated code's that asks pomJitDtlbFillFn to
    // fill them: without it they stay empty, and are 16 KB to clear)
    void pomJitDtlbFlush() {
        if (pomJitDtlbFilled) { pomJitDtlbR.clear(); pomJitDtlbW.clear(); pomJitDtlbFilled = false; }
        pomJitDtlbEpoch++;
    }
    bool pomJitDtlbFilled = false;
    // As pomReads030, the pages no read of is cached, their bytes all the same
    // plain (down here: away from the fields the runs address)
    PomPage030 pomBusReads030[kPomPages030];
    static u32 pomJitDataTag(u32 addr, bool super) {
        return (addr >> 12) | (super ? 0x80000000u : 0);
    }
    bool pomJitProbeData(u32, bool, bool, u32&, u32&, u32&) const { return false; }
    bool pomJitAtcBacked040(u32, bool, bool) const { return false; }

    // ── What his core does not have ─────────────────────────────────────
    // No architectural 68040 cache model, no post-PMOVE fetch pipe, no
    // per-instruction timing probe. The fork's interpreter-side window
    // (pomSetInterpWindow) is the core's own since stage S2b, armed by
    // Moira040Cpu for both engines, so the engine's call is a no-op. (The
    // 68000's bus-stall hook left with stage S2a: its fetches never leave
    // the bus, so the wrapper's read16 charges them.)
    bool pomJitCache040Consumer = false;
    bool pomCache040Active() const { return false; }
    bool pomCache040CodeMatches(u32, u32) const { return true; }
    bool pomCacheOwnsFetch() const { return false; }
    bool pomMmuPipeLive() const { return false; }
    using PomCodeSpanFn = const u8* (*)(void* ctx, u32 physPage, u32& len);
    void pomSetInterpWindow(bool, PomCodeSpanFn, void*) {}

    // The recorder's cycle split. Invalid: the block keeps the whole clock
    // delta of each instruction as its base cost, the conservative form the
    // IR already has (Engine::record, `timingExact`).
    struct PomJitTiming {
        i64 baseCycles = 0, icacheCycles = 0, postExceptionCycles = 0;
        i64 iplPolls = 0, dataAccesses = 0, fetchWords = 0;
        u32 iplPollPositions = 0, fetchWords040 = 0;
        bool valid = false;
    };
    void pomJitBeginTiming() {}
    PomJitTiming pomJitEndTiming() const { return {}; }
};

}  // namespace jit
