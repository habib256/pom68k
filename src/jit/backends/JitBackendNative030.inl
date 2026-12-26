// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030 — stage S6b of the JIT rebuild: runs for the 68030 ──
// Included by JitBackendDirect040.cpp after JitBackendNative040.inl, on
// AArch64 hosts: NativeBackend's guest policy for the 68030. There is no
// direct030: an instruction outside the runs is Moira's handler
// (CpuSeam::pomDirectExecute), under the engine's direct window loop.
// Never `auto`'s choice (kAutoFamilies): POM68K_JIT_BACKEND=native030 with
// POM68K_CPU_ENGINE=jit asks for it.
//
// A run holds register instructions, LEA, data reads into a register or
// tested (through the emulated data cache), and the branches: a Bcc not taken
// goes on, a BRA is followed, a taken Bcc or DBcc ends it or loops it. No
// store, no call; not BFxxx Dn, nor DBcc's two exits, which charge
// before their last fetch. Every word it can fetch lies in the 4 KB logical
// page of its first instruction.
//
// The interpreter's instruction cache is state (data, tags, valid bits and
// latch: all of it is in the core's checksum) and it is not coherent with
// stores, so a run makes every fetch through it, as Moira::readInstr() does
// (JitBackendNative030A64.inl). What it assumes, and where that is checked:
//   * the words: each longword is compared with the one compiled where it is
//     fetched, in the cache on a hit, in host memory on a miss; a difference
//     leaves the run before the instruction. The queue's two words and the
//     latch are compared at entry (enterPage()). Stores, cache clears and
//     map moves therefore owe the code no invalidation.
//   * the cache on, not frozen, no MOVES or restarted cycle pending
//     (CpuSeam::pomNative030Ready()); the page's translation an ATC hit
//     that changes nothing, or none, not cache-inhibited; its host memory;
//     its port not inhibiting (CIIN), not bursting, and costing what the run
//     was compiled with (CpuSeam::pomNative030Page()). Nothing in a run
//     changes any of these: its data reads change nothing but the data
//     cache (below), and a device runs only from the deadline handler, after
//     which it returns.
//   * a data read: the data cache on (at entry), the longword in it, or
//     CpuSeam::pomNative030Read()'s proof that Moira's own read of it would
//     only insert it from host memory; else (a device, an inhibited page, an
//     ATC entry to look for) the run ends before the instruction. A read
//     costs nothing beyond its instruction's cycles, hit or miss. With the
//     data cache off, a run that holds a read is not entered at all.
//   * the supervisor bit: read at entry, part of every tag.
//   * the batched charge and no trace, as native040.
// Stored at the exit alone: the counters, the queue, the latch, readBuffer,
// the function code, budget.penalty, the IPL sample (pomNativeExit030()).
// Gate: jit_run030_test; then jit_program_fuzz --model 30 --batch --icache.

#if POM68K_NATIVE030

struct Guest030 {
    static constexpr const char* kName = "native030";
    static constexpr const char* kDescription =
        "AArch64 — 68030, its register runs and loops compiled to host code";
    static constexpr uint32_t kFamilies = kGuest68030;
    static constexpr uint32_t kAutoFamilies = 0;
    static constexpr bool kDirectSteps = false;
    static constexpr bool kHasData = false;
    static constexpr bool kICache = true;
    // One instruction already pays its entry: about 15 ns against 13 to 18
    // saved (CHANGELOG 2026-12-25, native030's step)
    static constexpr size_t kMinItems = 1;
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
            case Op::ShiftD:
            // a data operand read into a register or tested, outside
            // program space
            case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp: case Op::LdAdd:
            case Op::LdSub: case Op::LdAnd: case Op::LdOr: case Op::CmpaM: case Op::CmpiM:
            case Op::BtstImM: case Op::BtstDnM:
                return true;
            default:
                return false;
        }
    }
    static constexpr bool terminator(Op o) { return nativeTerminator(o); }
    static constexpr bool call(Op) { return false; }
};

using Native030Backend = NativeBackend<Guest030>;

#endif  // POM68K_NATIVE030
