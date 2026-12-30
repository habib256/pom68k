// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030 — stage S6b of the JIT rebuild: runs for the 68030 ──
// Included by JitBackendDirect040.cpp after JitBackendNative040.inl, on its
// hosts (AArch64, x86-64): NativeBackend's guest policy for the 68030. There is no
// direct030: an instruction outside the runs is Moira's handler
// (CpuSeam::pomDirectExecute), under the engine's direct window loop.
// `auto`'s choice on AArch64 (kAutoFamilies, CHANGELOG 2026-12-28), where the 68030 then runs the
// engine by default; on x86-64 POM68K_JIT_BACKEND=native030 with
// POM68K_CPU_ENGINE=jit asks for it.
//
// A run holds register instructions, LEA, data reads and writes through the
// emulated data cache (MOVE, MOVEM, CLR, the ALU both ways, PEA, LINK.W,
// UNLK), the bit fields of a register, what JitBackendNativeAux.inl makes
// through C++ (writes to SR, bits and immediates in memory, CMPM, products,
// quotients, ADDX and SUBX, PC-relative and full-format operands, the
// A-line trap), and the branches: a Bcc not taken goes on, a BRA is followed, a taken
// Bcc or DBcc ends it or loops it; BSR, JSR, JMP and RTS end it, at any
// target. BFxxx Dn and DBcc's two exits charge before their last fetch: a run
// takes them only when no deadline falls there. Every word compiled lies in the 4 KB logical page of its first
// instruction (the two at a call's target are fetched, not compiled).
//
// The interpreter's instruction cache is state (data, tags, valid bits and
// latch: all of it is in the core's checksum) and it is not coherent with
// stores, so a run makes every fetch through it, as Moira::readInstr() does
// (JitBackendNative030A64.inl, JitBackendNative030X64.inl). What it assumes, and where that is checked:
//   * the words: each longword is compared with the one compiled where it is
//     fetched, in the cache on a hit, in host memory on a miss; a difference
//     leaves the run before the instruction. The queue's two words and the
//     latch are compared at entry (enterPage()). Stores, cache clears and
//     map moves therefore owe the code no invalidation.
//   * the cache on, not frozen, no MOVES or restarted cycle pending
//     (CpuSeam::pomNative030Ready()); the page's translation an ATC hit
//     that changes nothing, or none, not cache-inhibited; its host memory;
//     its port not inhibiting (CIIN), not bursting, and costing what the run
//     was compiled with (CpuSeam::pomNative030Page()). Without an ATC entry
//     the cache may still serve the whole run: it is entered with a page that
//     matches no longword (pomNative030NoPage()), so that a miss leaves it
//     before the instruction (RunRec::pageless). Nothing in a run
//     changes any of these: its data reads change nothing but the data
//     cache (below), and a device runs only from the deadline handler, after
//     which it returns, or goes on (leaveDue()) once they are asked
//     again. A store changes memory (a longword is compared where
//     it is fetched, so after it) and the data cache; one into the
//     instruction's own fetches is refused.
//   * a data read: the data cache as compiled, on or off (at entry). On, the
//     longword in it, or CpuSeam::pomNative030Read()'s proof that Moira's own
//     read of it would only insert it from host memory; off, host memory in a
//     page the ATC proves (pomNative030ReadBus()). In a page kept out of the
//     cache (the framebuffer), one longword it lacks there sends the whole
//     operand to host memory (pomNative030ReadUncached()). Else (a device, an
//     ATC entry to look for) the run ends before the instruction. A read costs nothing beyond its instruction's cycles,
//     hit or miss.
//   * a data write: the data cache off, or on, not frozen, CACR.WA as
//     compiled (at entry); in one 4 KB page whose ATC entry takes a write and changes
//     nothing (compared at each store: CpuSeam::PomPage030), host memory,
//     inhibited or not; the cache then reflects it as DCache::write() does.
//     Else the run ends before the instruction.
//   * a target: even, its two fetches provable as the run's own page is
//     (CpuSeam::pomNative030Target()), or held by the instruction cache, in
//     a line the instruction's own last fetch does not take; both before the
//     push or the pop.
//   * another run (kChain): entered from an exit of this one under
//     the same proof, its queue, latch, cost and data cache mode equal to
//     what this one leaves (Link; after a call, hop(), its page as last
//     proved), or through enterPage().
//   * an A-line trap: supervisor mode, the frame in one page a store takes,
//     the vector's longword a provable read that shares no cache entry with
//     the frame, no software trap nor catchpoint set (trapProof()).
//   * the supervisor bit: read at entry, part of every tag.
//   * the batched charge and no trace, as native040.
// Stored at the exit alone: the counters, the queue, the latch, readBuffer,
// the function code, budget.penalty, the IPL sample (pomNativeExit030()).
// Gate: jit_run030_test; then jit_program_fuzz --model 30 --batch --icache.

#if POM68K_NATIVE030

struct Guest030 {
    static constexpr const char* kName = "native030";
    static constexpr const char* kDescription =
#if defined(__aarch64__)
        "AArch64 — 68030, its runs and loops compiled to host code";
#else
        "x86-64 — 68030, its runs and loops compiled to host code";
#endif
    static constexpr uint32_t kFamilies = kGuest68030;
    // Measured faster than the interpreter on nine boards, on the M4 only
    // (CHANGELOG 2026-12-28): on x86-64, on request until a real host has
    // measured it
#if defined(__aarch64__)
    static constexpr uint32_t kAutoFamilies = kGuest68030;
#else
    static constexpr uint32_t kAutoFamilies = 0;
#endif
    static constexpr bool kDirectSteps = false;
    static constexpr bool kHasData = false;
    static constexpr bool kICache = true;
    // One instruction already pays its entry: about 15 ns against 13 to 18
    // saved (CHANGELOG 2026-12-25, native030's step)
    static constexpr size_t kMinItems = 1;
    static constexpr bool kCallStarts = true;
    // The words a compilation reads: the page's, in host memory
    struct Words {
        const uint8_t* page;
        uint32_t base;
        bool covers(uint32_t addr, uint32_t words) const {
            return !(addr & 1) && addr - base < 0x1000u && addr + 2 * (words - 1) - base < 0x1000u;
        }
        uint16_t peek(uint32_t addr) const { return uint16_t(page[addr - base] << 8 | page[addr - base + 1]); }
        const uint8_t* hostAt(uint32_t addr) const { return page + (addr - base); }
    };
    static constexpr bool compilable(Op o) {
        switch (o) {
            case Op::Moveq: case Op::MoveDD: case Op::MoveaR: case Op::AddqD: case Op::SubqD:
            case Op::AddqA: case Op::SubqA: case Op::TstD: case Op::AddR: case Op::SubR:
            case Op::CmpR: case Op::AndR: case Op::OrR: case Op::EorR: case Op::AddaR:
            case Op::SubaR: case Op::CmpaR: case Op::ExtW: case Op::ExtL: case Op::SwapD:
            case Op::ClrD: case Op::NegD: case Op::NotD: case Op::ExgDD: case Op::ExgAA:
            case Op::ExgDA: case Op::LeaAi: case Op::LeaDi: case Op::LeaG: case Op::Nop:
            case Op::ImmD: case Op::MoveImm: case Op::SccD: case Op::BitImD: case Op::BitDD:
            case Op::ShiftD: case Op::BitFieldD:
            // a data operand read into a register or tested, outside
            // program space
            case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp: case Op::LdAdd:
            case Op::LdSub: case Op::LdAnd: case Op::LdOr: case Op::CmpaM: case Op::CmpiM:
            case Op::BtstImM: case Op::BtstDnM:
            // ... or written, from registers, memory or both
            case Op::StMove: case Op::ClrM: case Op::Rmw: case Op::MoveMM: case Op::MovemLoad:
            case Op::MovemStore: case Op::Pea: case Op::LinkW: case Op::Unlk: case Op::MoveSrD:
                return true;
            default:
                return false;
        }
    }
    static constexpr bool terminator(Op o) { return nativeTerminator(o); }
    static constexpr bool call(Op o) { return nativeCall(o) && o != Op::Rtd; }
};

using Native030Backend = NativeBackend<Guest030>;

#endif  // POM68K_NATIVE030
