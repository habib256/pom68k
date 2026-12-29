// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── direct040 — stage S4a of the JIT rebuild on Dirk Hoffmann's core ──
// The first backend that does not run every instruction through his
// execute(). A recorded 68040 block runs a short list of one-word
// register-to-register instructions here, with the boundary contract his
// core applies to them (jit::CpuSeam § Stage S4a): the same registers and
// flags, the same prefetch through the core's own fetch window (queue patch
// 20), the same replacement-counter step of the instruction ATC, the same
// narrow-port penalty, the same cycle charge through syncCyclePenalty() —
// so the wrapper's sync(), the peripheral catch-up and its deadline run
// exactly where the interpreter runs them. Every other instruction, and any
// of these when the next word is not in the window, is his execute(), as
// in `threaded`. Portable C++: this is the reference the native
// generators of stage S4b reproduce, and it runs on every host.
//
// Gates: the locksteps with POM68K_JIT_BACKEND=direct040
// (jit_lockstep_test, the 68040 board locksteps), which compare the whole
// CPU state with the interpreter's at every instruction boundary.

#include "JitBackendDirect040.h"

#include "../JitCpuSeam.h"
#include "../JitGuard.h"

// Stage S5: native runs of direct040's instructions (AArch64 and x86-64
// targets, cmake/Pom68kJitStage.cmake)
#if defined(POM68K_JIT_NATIVE040) && (defined(__aarch64__) || defined(__x86_64__))
#define POM68K_NATIVE040 1
#include "../JitCodeBuffer.h"
#if defined(__aarch64__)
#include "A64Asm.h"
#else
#include "X64Asm.h"
#endif
#include <vector>
#include <array>
#include <cstddef>
#include <deque>
#include <memory>
#include <unordered_map>
#include <cstring>
#else
#define POM68K_NATIVE040 0
#endif
// Stage S6b: the same runs for the 68030 (JitBackendNative030.inl)
#if POM68K_NATIVE040
#define POM68K_NATIVE030 1
#else
#define POM68K_NATIVE030 0
#endif

#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#define POM_DIRECT_INLINE __forceinline
#else
#define POM_DIRECT_INLINE inline __attribute__((always_inline))
#endif

namespace jit {

namespace {

enum class Op : uint8_t {
    Replay, Moveq, MoveDD, AddqD, SubqD, TstD, ExgDD, ExgAA, ExgDA, ExtW, ExtL, BccB, BccW, Dbcc,
    AddR, SubR, AndR, OrR, EorR, CmpR, AddaR, SubaR, CmpaR, MoveaR, AddqA, SubqA, NegD, NotD,
    ImmD, BitImD, BitDD, SccD, SwapD, ClrD, LeaAi, LeaDi,
    // Stage S4b: a data operand at (An), (An)+, -(An) or (d16,An)
    LdMove, LdMovea, LdTst, LdCmp, LdAdd, LdSub, LdAnd, LdOr, StMove,
    Rts, BsrB, BsrW, LinkW, Unlk,
    // Absolute and PC-relative operands, memory to memory, read-modify-write
    MoveMM, Rmw, ClrM, CmpaM, LeaG, Jsr, Pea, MovemLoad, MovemStore, BtstImM,
    BtstDnM, CmpiM, Jmp, Nop, MoveSrD, MoveImm,
    // ASL/ASR/LSL/LSR/ROXL/ROXR/ROL/ROR on Dn, by an immediate count or Dx's
    ShiftD,
    // RTD #d; BSR with a 32-bit displacement
    Rtd, BsrL,
    // BFTST/BFEXTU/BFCHG/BFEXTS/BFCLR/BFFFO/BFSET/BFINS on Dn; MOVE16 (Ax)+,(Ay)+
    BitFieldD, Move16,
    // MOVE #imm,-(An) and MOVE #imm,(d16,An) (not a run's)
    StImm,
    // What a native run makes through C++ (JitBackendNativeAux.inl; decode()
    // never returns it)
    Aux,
    // MULU.W/MULS.W on Dn or #imm (not a run's: native040 does not claim it)
    MulW
};

struct DirectInstr;
// What runs an instruction, chosen once when it is decoded: false when it
// changed nothing and goes to execute()
using DirectRun = bool (*)(CpuSeam&, const DirectInstr&);
bool refuse(CpuSeam&, const DirectInstr&) { return false; }

struct DirectInstr {
    DirectRun run = &refuse;
    Op op = Op::Replay;
    uint8_t words = 1;    // instruction length: words - 1 extension words, then the prefetch
    uint8_t sub = 0;      // ImmD: 0 OR 1 AND 2 SUB 3 ADD 5 EOR 6 CMP; bit ops: 0 TST 1 CHG 2 CLR 3 SET
    uint8_t mode = 0;     // memory operand, an ea code (eaCode): 2 (An), 3 (An)+, 4 -(An), 5 (d16,An), 7 abs.W, 8 abs.L, 9 (d16,PC)
    uint8_t an = 0;       // its address register
    uint8_t dm = 0;       // MoveMM: the destination's ea code
    uint8_t dr = 0;       // and its address register
    uint8_t size = 4;     // operand bytes
    uint8_t rx = 0;       // bits 11-9
    uint8_t ry = 0;       // bits 2-0
    uint8_t cycles = 0;   // the 68020 column of the handler's table
    int32_t imm = 0;
};

// Size field of MOVE (bits 13-12): 01 byte, 11 word, 10 long.
int moveSize(uint16_t op) {
    switch ((op >> 12) & 3) { case 1: return 1; case 3: return 2; case 2: return 4; }
    return 0;
}
// Size field of ADDQ/SUBQ/TST (bits 7-6): 00 byte, 01 word, 10 long.
int stdSize(uint16_t op) {
    switch ((op >> 6) & 3) { case 0: return 1; case 1: return 2; case 2: return 4; }
    return 0;
}

// Effective-address codes: the mode field, with mode 7 split by its register
// field. 6 and 10 (indexed) and 11 (immediate) stay with Moira.
uint8_t eaCode(unsigned mode, unsigned reg) {
    if (mode <= 6) return uint8_t(mode);
    if (mode == 7 && reg <= 3) return uint8_t(reg == 3 ? 10 : 7 + reg);
    return 0xFF;
}
// Extension words computeEA reads for a code (6 and 10: the brief format;
// the 68020 full format's extra words are counted when the instruction
// runs, idxWords)
int eaExt(uint8_t c) { return c == 8 ? 2 : (c == 5 || c == 6 || c == 7 || c == 9 || c == 10) ? 1 : 0; }
// A data operand in data space (not PC-relative, which reads program space)
bool eaMem(uint8_t c) { return (c >= 2 && c <= 8); }
// A control operand of LEA, PEA, JSR
bool eaCtl(uint8_t c) { return c == 2 || (c >= 5 && c <= 10); }
// The 68020 column of the handlers' tables by source row: (An), (An)+,
// abs.W, abs.L as (An); -(An) and (d16,An) one more; (d8,An,Xn) three more
int eaSlow(uint8_t c) { return (c == 4 || c == 5 || c == 9) ? 1 : (c == 6 || c == 10) ? 3 : 0; }

// Stage S4b: an instruction with one data operand in memory, or two (MOVE)
DirectInstr decodeMemory(uint16_t op) {
    DirectInstr d;
    const unsigned smode = (op >> 3) & 7, sreg = op & 7;
    const unsigned dmode = (op >> 6) & 7, dreg = (op >> 9) & 7;
    const uint8_t sc = eaCode(smode, sreg);
    const int slow = eaSlow(sc);
    if (const int sz = (op & 0xC000) == 0 ? moveSize(op) : 0) {
        const uint8_t dc = eaCode(dmode, dreg);
        // MOVE/MOVEA #imm,Rx — execMove0, execMovea, readI: 4, .l 6
        if (smode == 7 && sreg == 4 && (dmode == 0 || (dmode == 1 && sz != 1))) {
            d.op = Op::MoveImm; d.size = uint8_t(sz); d.rx = uint8_t(dreg); d.sub = uint8_t(dmode);
            d.cycles = uint8_t(sz == 4 ? 6 : 4); d.words = uint8_t(sz == 4 ? 3 : 2);
            return d;
        }
        // MOVE #imm,-(An) and #imm,(d16,An) — execMove4, execMove5 (execMoveDisp):
        // CYCLES_IM 7, .l 9; the immediate's words, then the destination's
        if (smode == 7 && sreg == 4 && (dc == 4 || dc == 5)) {
            d.op = Op::StImm; d.size = uint8_t(sz); d.mode = dc; d.an = uint8_t(dreg);
            d.cycles = uint8_t(sz == 4 ? 9 : 7); d.words = uint8_t(1 + (sz == 4 ? 2 : 1) + eaExt(dc));
            return d;
        }
        // MOVE/MOVEA <mem>,Rx — execMove0, execMovea: 6, +1 (and (d16,PC), read in program space)
        if ((eaMem(sc) || sc == 9) && (dmode == 0 || (dmode == 1 && sz != 1))) {
            d.op = dmode == 0 ? Op::LdMove : Op::LdMovea;
            d.size = uint8_t(sz); d.mode = sc; d.an = uint8_t(sreg); d.rx = uint8_t(dreg);
            d.cycles = uint8_t(6 + slow); d.words = uint8_t(1 + eaExt(sc));
            return d;
        }
        // MOVE Ry,<mem> — execMove2..8 (register source): (An) 4, (An)+ 4,
        // -(An) 5, (d16,An) 5, (d8,An,Xn) 7, abs.W 4, abs.L 6
        if (smode <= 1 && eaMem(dc) && !(smode == 1 && sz == 1)) {
            d.op = Op::StMove;
            d.size = uint8_t(sz); d.mode = dc; d.an = uint8_t(dreg); d.ry = uint8_t(op & 15);
            d.cycles = uint8_t(dc == 8 ? 6 : dc == 6 ? 7 : (dc == 4 || dc == 5) ? 5 : 4); d.words = uint8_t(1 + eaExt(dc));
            return d;
        }
        // MOVE <mem>,<mem> — execMove2..8 (memory source): to (An), (An)+,
        // abs.W 8; to -(An), (d16,An) 9; to abs.L 10; to (d8,An,Xn) 11; +1
        // from -(An) or (d16,An), +3 from (d8,An,Xn)
        if (eaMem(sc) && eaMem(dc)) {
            d.op = Op::MoveMM;
            d.size = uint8_t(sz); d.mode = sc; d.an = uint8_t(sreg); d.dm = dc; d.dr = uint8_t(dreg);
            d.cycles = uint8_t((dc == 8 ? 10 : dc == 6 ? 11 : (dc == 4 || dc == 5) ? 9 : 8) + slow);
            d.words = uint8_t(1 + eaExt(sc) + eaExt(dc));
            return d;
        }
        return d;
    }
    // JSR <ea> — execJsr: (An) 4, (d16,An) 5, (d8,An,Xn) 7, abs.W 4, abs.L 4,
    // (d16,PC) 5, (d8,PC,Xn) 7 (an index in the full format: the same, plus
    // its penalty, idxWords; execJsr's fullIndex branch is the 68030's)
    if ((op & 0xFFC0) == 0x4E80 && eaCtl(sc)) {
        d.op = Op::Jsr; d.mode = sc; d.an = uint8_t(sreg); d.words = uint8_t(1 + eaExt(sc));
        d.cycles = uint8_t((sc == 5 || sc == 9) ? 5 : (sc == 6 || sc == 10) ? 7 : 4);
        return d;
    }
    // PEA <ea> — execPea: (An) 9, (d16,An) 10, (d8,An,Xn) 12, abs.W 9, abs.L 9,
    // (d16,PC) 10, (d8,PC,Xn) 12
    if ((op & 0xFFC0) == 0x4840 && eaCtl(sc) && sc != 6 && sc != 10) {
        d.op = Op::Pea; d.mode = sc; d.an = uint8_t(sreg); d.words = uint8_t(1 + eaExt(sc));
        d.cycles = uint8_t((sc == 5 || sc == 9) ? 10 : (sc == 6 || sc == 10) ? 12 : 9);
        return d;
    }
    // JMP (An), (d16,An), abs.L, (d16,PC) — execJmp: 4, 5, 4, 5. abs.W stays
    // with Moira (no gate jumps through it), and so do the indexed forms:
    // the shared IR classifies indexed JMP Unsafe, and no backend may
    // advertise it (jit_backend_test).
    if ((op & 0xFFC0) == 0x4EC0 && (sc == 2 || sc == 5 || sc == 8 || sc == 9)) {
        d.op = Op::Jmp; d.mode = sc; d.an = uint8_t(sreg); d.words = uint8_t(1 + eaExt(sc));
        d.cycles = uint8_t((sc == 5 || sc == 9) ? 5 : 4);
        return d;
    }
    // LEA (d8,An,Xn), abs.W, abs.L, (d16,PC), (d8,PC,Xn) — execLea: 9, 6, 6, 7, 9
    // ((An) and (d16,An) are LeaAi, LeaDi)
    if ((op & 0xF1C0) == 0x41C0 && sc >= 6 && sc <= 10) {
        d.op = Op::LeaG; d.mode = sc; d.an = uint8_t(sreg); d.rx = uint8_t(dreg); d.words = uint8_t(1 + eaExt(sc));
        d.cycles = uint8_t((sc == 6 || sc == 10) ? 9 : sc == 9 ? 7 : 6);
        return d;
    }
    // MOVEM <ea>,list — execMovemEaRg: (An) 12, (An)+ 8, (d16,An) 13,
    // (d8,An,Xn) 15, abs.W 12, abs.L 12, each +4 per register (the 68020
    // column); MOVEM list,<ea> — execMovemRgEa: (An) 8, -(An) 4, (d16,An) 9,
    // (d8,An,Xn) 11, abs.W 8, abs.L 8, +4 per register. The mask is the
    // first extension word.
    if ((op & 0xFB80) == 0x4880 && eaMem(sc)) {
        const bool load = op & 0x0400;
        if (load ? sc == 4 : sc == 3) return d;
        d.op = load ? Op::MovemLoad : Op::MovemStore;
        d.size = uint8_t((op & 0x40) ? 4 : 2); d.mode = sc; d.an = uint8_t(sreg);
        d.words = uint8_t(2 + eaExt(sc));
        d.cycles = load ? uint8_t(sc == 3 ? 8 : 12 + slow) : uint8_t(sc == 4 ? 4 : 8 + slow);
        return d;
    }
    if (!eaMem(sc)) return d;
    // BTST Dn,<mem> — execBitDxEa (BTST, byte): the bit number from Dn, readOp;
    // the same costs as the static form
    if ((op & 0xF1C0) == 0x0100) {
        d.op = Op::BtstDnM; d.size = 1; d.mode = sc; d.an = uint8_t(sreg); d.rx = uint8_t(dreg);
        d.words = uint8_t(1 + eaExt(sc)); d.cycles = uint8_t(8 + slow);
        return d;
    }
    // CMPI #,<mem> — execCmpiEa: readI, readOp, cmp, prefetch<POLL>: 6, +1, +3
    if ((op & 0xFF00) == 0x0C00 && stdSize(op)) {
        d.op = Op::CmpiM; d.size = uint8_t(stdSize(op)); d.mode = sc; d.an = uint8_t(sreg);
        d.words = uint8_t(1 + (d.size == 4 ? 2 : 1) + eaExt(sc)); d.cycles = uint8_t(6 + slow);
        return d;
    }
    // BTST #n,<mem> — execBitImEa (BTST, byte): readI (the bit number), then
    // readOp; (An) 8, (An)+ 8, -(An) 9, (d16,An) 9, (d8,An,Xn) 11, abs 8
    if ((op & 0xFFC0) == 0x0800) {
        d.op = Op::BtstImM; d.size = 1; d.mode = sc; d.an = uint8_t(sreg);
        d.words = uint8_t(2 + eaExt(sc)); d.cycles = uint8_t(8 + slow);
        return d;
    }
    d.mode = sc; d.an = uint8_t(sreg); d.words = uint8_t(1 + eaExt(sc));
    // CLR <mem> — execClr (68020 path): 8, +1
    if ((op & 0xFF00) == 0x4200 && stdSize(op)) {
        d.op = Op::ClrM; d.size = uint8_t(stdSize(op)); d.cycles = uint8_t(8 + slow);
        return d;
    }
    // TST <mem> — execTst: 6, +1
    if ((op & 0xFF00) == 0x4A00 && stdSize(op)) {
        d.op = Op::LdTst; d.size = uint8_t(stdSize(op)); d.cycles = uint8_t(6 + slow);
        return d;
    }
    const unsigned line = op >> 12, opmode = (op >> 6) & 7;
    // CMPA <mem>,Ax — execCmpa: 8, +1
    if (line == 0xB && (opmode == 3 || opmode == 7)) {
        d.op = Op::CmpaM; d.size = uint8_t(opmode == 3 ? 2 : 4); d.rx = uint8_t(dreg); d.cycles = uint8_t(8 + slow);
        return d;
    }
    // ADD/SUB/AND/OR/EOR Dx,<mem> — execAddRgEa, execAndRgEa: 8, +1
    if (opmode >= 4 && opmode <= 6) {
        if (line == 0xD) d.sub = 0;
        else if (line == 0x9) d.sub = 1;
        else if (line == 0xC) d.sub = 2;
        else if (line == 0x8) d.sub = 3;
        else if (line == 0xB) d.sub = 4;
        else return DirectInstr{};
        d.op = Op::Rmw; d.size = uint8_t(opmode == 4 ? 1 : opmode == 5 ? 2 : 4); d.rx = uint8_t(dreg);
        d.cycles = uint8_t(8 + slow);
        return d;
    }
    // ADD/SUB/AND/OR/CMP <mem>,Dx — execAddEaRg, execAndEaRg, execCmp: 6, +1
    if (opmode > 2) return DirectInstr{};
    if (line == 0xD) d.op = Op::LdAdd;
    else if (line == 0x9) d.op = Op::LdSub;
    else if (line == 0xC) d.op = Op::LdAnd;
    else if (line == 0x8) d.op = Op::LdOr;
    else if (line == 0xB) d.op = Op::LdCmp;
    else return DirectInstr{};
    d.size = uint8_t(opmode == 0 ? 1 : opmode == 1 ? 2 : 4);
    d.rx = uint8_t(dreg);
    d.cycles = uint8_t(6 + slow);
    return d;
}

DirectInstr decode(uint16_t op) {
    if (DirectInstr m = decodeMemory(op); m.op != Op::Replay) return m;
    DirectInstr d;
    // RTS — execRts, CYCLES_IP .l 20: 10
    if (op == 0x4E75) { d.op = Op::Rts; d.cycles = 10; return d; }
    // NOP — execNop: prefetch<POLL>, CYCLES_IP .l 20: 2
    if (op == 0x4E71) { d.op = Op::Nop; d.cycles = 2; return d; }
    // MOVE SR,Dn — execMoveSrRg: supervisor only (else Moira's privilege
    // exception), prefetch<POLL>, Dn.w = SR; CYCLES_DN .w 20: 8
    if ((op & 0xFFF8) == 0x40C0) { d.op = Op::MoveSrD; d.ry = uint8_t(op & 7); d.cycles = 8; return d; }
    // BSR with an 8-, 16- or 32-bit displacement — execBsr, 7
    if ((op & 0xFF00) == 0x6100) {
        if ((op & 0xFF) == 0xFF) { d.op = Op::BsrL; d.words = 3; d.cycles = 7; return d; }
        d.op = (op & 0xFF) ? Op::BsrB : Op::BsrW; d.words = (op & 0xFF) ? 1 : 2; d.cycles = 7; return d;
    }
    // BFxxx Dy{offset:width} — execBitFieldDn: readI (the extension word),
    // the operation, prefetch<POLL>; bitfieldD() has the cycles
    if ((op & 0xF8F8) == 0xE8C0) { d.op = Op::BitFieldD; d.words = 2; return d; }
    // MOVE16 (Ax)+,(Ay)+ — execMove16PiPi: readExt, the line read then
    // written (four longs each), Ax and Ay += 16 (once when the same),
    // prefetch<POLL>; CYCLES_68020 18. Not claimed: the shared IR has no
    // MOVE16 (as RTD below); runMove16 and native040's stay ready for it.
    if (false && (op & 0xFFF8) == 0xF620) { d.op = Op::Move16; d.ry = uint8_t(op & 7); d.words = 2; d.cycles = 18; return d; }
    // RTD #d — execRtd: readM<IP, Long>(sp), sp += 4 + d (irc, no read),
    // fullPrefetch<POLL> at the address read; CYCLES_IP .l 20: 10. Not
    // claimed: the shared IR (describeInstruction) has no RTD, and a
    // claimed opcode must have its semantics there (jit_backend_test); the
    // handler below and native040's stay ready for it.
    if (false && op == 0x4E74) { d.op = Op::Rtd; d.words = 2; d.cycles = 10; return d; }
    // LINK.W An,#d — execLink, CYCLES_IP .w 20: 5; UNLK An — execUnlk, 6
    if ((op & 0xFFF8) == 0x4E50) { d.op = Op::LinkW; d.ry = uint8_t(op & 7); d.words = 2; d.cycles = 5; return d; }
    if ((op & 0xFFF8) == 0x4E58) { d.op = Op::Unlk; d.ry = uint8_t(op & 7); d.cycles = 6; return d; }
    d.rx = uint8_t((op >> 9) & 7);
    d.ry = uint8_t(op & 7);
    // ASL/ASR/LSL/LSR/ROXL/ROXR/ROL/ROR on Dn — execShiftIm, execShiftRg:
    // the cycles are shiftD()'s (a count in Dx makes them dynamic)
    if ((op & 0xF000) == 0xE000 && ((op >> 6) & 3) != 3) { d.op = Op::ShiftD; return d; }
    // MULU.W/MULS.W Dy or #imm,Dx — execMulu, execMuls, execMulWord: readOp
    // (readI for #imm), the product, prefetch<POLL>, Dx written; SYNC is
    // the 68000's; CYCLES_DN 20: 27, CYCLES_IM 29 (sub: bit 0 MULS, bit 1 #imm)
    if ((op & 0xF0C0) == 0xC0C0 && ((op & 0x38) == 0 || (op & 0x3F) == 0x3C)) {
        const bool imm = (op & 0x38) != 0;
        d.op = Op::MulW; d.sub = uint8_t(((op >> 8) & 1) | (imm ? 2 : 0));
        d.words = imm ? 2 : 1; d.cycles = imm ? 29 : 27; return d;
    }
    // MOVEQ #i,Dn — execMoveq, CYCLES_IM .l 20: 2
    if ((op & 0xF100) == 0x7000) { d.op = Op::Moveq; d.imm = int8_t(op & 0xFF); d.cycles = 2; return d; }
    // MOVE.{B,W,L} Dy,Dx and MOVE.{W,L} Ay,Dx — execMove0, CYCLES_DN/AN 20: 2
    // (d.ry indexes r[], D0-D7 then A0-A7)
    if ((op & 0xC1F0) == 0x0000 && moveSize(op) && !((op & 0x0008) && moveSize(op) == 1)) {
        d.op = Op::MoveDD; d.size = uint8_t(moveSize(op)); d.ry = uint8_t(op & 15); d.cycles = 2; return d;
    }
    // MOVEA.{W,L} Ry,Ax — execMovea, CYCLES_DN/AN 20: 2
    if ((op & 0xC1F0) == 0x0040 && (moveSize(op) == 2 || moveSize(op) == 4)) {
        d.op = Op::MoveaR; d.size = uint8_t(moveSize(op)); d.ry = uint8_t(op & 15); d.cycles = 2; return d;
    }
    // ADD/SUB/AND/OR/CMP <Ry>,Dx (direction ea to register; An sources for
    // .w/.l of ADD, SUB, CMP only) — execAddEaRg, execAndEaRg, execCmp:
    // CYCLES_DN/AN 20: 2. EOR Dx,Dy — 2.
    {
        const unsigned line = op >> 12, opmode = (op >> 6) & 7, mode = (op >> 3) & 7;
        const bool an = mode == 1;
        if (opmode <= 2 && (mode == 0 || an)) {
            const int sz = opmode == 0 ? 1 : opmode == 1 ? 2 : 4;
            Op o = Op::Replay;
            if (line == 0xD) o = Op::AddR;
            else if (line == 0x9) o = Op::SubR;
            else if (line == 0xB) o = Op::CmpR;
            else if (line == 0xC && !an) o = Op::AndR;
            else if (line == 0x8 && !an) o = Op::OrR;
            if (o != Op::Replay && !(an && sz == 1)) {
                d.op = o; d.size = uint8_t(sz); d.ry = uint8_t(op & 15); d.cycles = 2; return d;
            }
        }
        if (line == 0xB && opmode >= 4 && opmode <= 6 && mode == 0) {
            d.op = Op::EorR; d.size = uint8_t(opmode == 4 ? 1 : opmode == 5 ? 2 : 4); d.cycles = 2; return d;
        }
        // ADDA/SUBA/CMPA <Ry>,Ax — execAdda (2), execCmpa (4); with an
        // immediate source (d.sub 1), readI first: ADDA/SUBA .w 4 .l 6,
        // CMPA .w 6 .l 8 (CYCLES_IM, 68020 column)
        if ((opmode == 3 || opmode == 7) && (line == 0xD || line == 0x9 || line == 0xB) &&
            (mode <= 1 || (mode == 7 && (op & 7) == 4))) {
            d.size = opmode == 3 ? 2 : 4;
            d.ry = uint8_t(op & 15);
            d.op = line == 0xD ? Op::AddaR : line == 0x9 ? Op::SubaR : Op::CmpaR;
            d.cycles = line == 0xB ? 4 : 2;
            if (mode == 7) {
                d.sub = 1;
                d.words = d.size == 4 ? 3 : 2;
                d.cycles = uint8_t((line == 0xB ? 6 : 4) + (d.size == 4 ? 2 : 0));
            }
            return d;
        }
    }
    // ORI/ANDI/SUBI/ADDI/EORI/CMPI #,Dn — execAndiRg, execAddiRg, execCmpiRg:
    // readI (one extension word, two for .l), then prefetch; CYCLES_DN 20: 2
    if ((op & 0xF138) == 0x0000 && stdSize(op) && ((op >> 9) & 7) != 4 && ((op >> 9) & 7) != 7) {
        d.op = Op::ImmD; d.sub = uint8_t((op >> 9) & 7); d.size = uint8_t(stdSize(op));
        d.words = d.size == 4 ? 3 : 2; d.cycles = 2; return d;
    }
    // BTST/BCHG/BCLR/BSET #n,Dn — execBitImDy, CYCLES_DN .b 20: 4
    if ((op & 0xFF38) == 0x0800) { d.op = Op::BitImD; d.sub = uint8_t((op >> 6) & 3); d.words = 2; d.cycles = 4; return d; }
    // BTST/BCHG/BCLR/BSET Dx,Dy — execBitDxDy, 4
    if ((op & 0xF138) == 0x0100) { d.op = Op::BitDD; d.sub = uint8_t((op >> 6) & 3); d.cycles = 4; return d; }
    // Scc Dn — execSccRg, CYCLES_DN .b 20: 4
    if ((op & 0xF0F8) == 0x50C0) { d.op = Op::SccD; d.imm = (op >> 8) & 15; d.cycles = 4; return d; }
    // SWAP Dn — execSwap, CYCLES_DN .w 20: 4
    if ((op & 0xFFF8) == 0x4840) { d.op = Op::SwapD; d.cycles = 4; return d; }
    // CLR Dn — execClr (68020 path), CYCLES_DN 20: 2
    if ((op & 0xFF38) == 0x4200 && stdSize(op)) { d.op = Op::ClrD; d.size = uint8_t(stdSize(op)); d.cycles = 2; return d; }
    // LEA (Ay),Ax and LEA (d16,Ay),Ax — execLea: CYCLES_AI .l 20: 6, CYCLES_DI 7
    if ((op & 0xF1F8) == 0x41D0) { d.op = Op::LeaAi; d.cycles = 6; return d; }
    if ((op & 0xF1F8) == 0x41E8) { d.op = Op::LeaDi; d.words = 2; d.cycles = 7; return d; }
    // ADDQ/SUBQ #q,An (.w, .l) — execAddqAn, CYCLES_AN 20: 2
    if ((op & 0xF038) == 0x5008 && (stdSize(op) == 2 || stdSize(op) == 4)) {
        d.op = (op & 0x0100) ? Op::SubqA : Op::AddqA;
        d.imm = d.rx ? d.rx : 8;
        d.cycles = 2;
        return d;
    }
    // NEG/NOT Dn — execNegRg, CYCLES_DN 20: 2
    if ((op & 0xFF38) == 0x4400 && stdSize(op)) { d.op = Op::NegD; d.size = uint8_t(stdSize(op)); d.cycles = 2; return d; }
    if ((op & 0xFF38) == 0x4600 && stdSize(op)) { d.op = Op::NotD; d.size = uint8_t(stdSize(op)); d.cycles = 2; return d; }
    // ADDQ/SUBQ #q,Dn — execAddqDn, CYCLES_DN 20: 2
    if ((op & 0xF038) == 0x5000 && stdSize(op)) {
        d.op = (op & 0x0100) ? Op::SubqD : Op::AddqD;
        d.size = uint8_t(stdSize(op));
        d.imm = d.rx ? d.rx : 8;
        d.cycles = 2;
        return d;
    }
    // TST.{B,W,L} Dn — execTst, CYCLES_DN 20: 2
    if ((op & 0xFF38) == 0x4A00 && stdSize(op)) { d.op = Op::TstD; d.size = uint8_t(stdSize(op)); d.cycles = 2; return d; }
    // EXG — execExgDxDy / AxAy / AxDy, CYCLES_IP .l 20: 2
    if ((op & 0xF1F8) == 0xC140) { d.op = Op::ExgDD; d.cycles = 2; return d; }
    if ((op & 0xF1F8) == 0xC148) { d.op = Op::ExgAA; d.cycles = 2; return d; }
    if ((op & 0xF1F8) == 0xC188) { d.op = Op::ExgDA; d.cycles = 2; return d; }
    // EXT.W / EXT.L Dn — execExt, CYCLES_DN 20: 4
    if ((op & 0xFFF8) == 0x4880) { d.op = Op::ExtW; d.cycles = 4; return d; }
    if ((op & 0xFFF8) == 0x48C0) { d.op = Op::ExtL; d.cycles = 4; return d; }
    // Bcc / BRA with an 8- or 16-bit displacement — execBcc and execBra
    // (BSR, and the 32-bit form of the 68020, stay with Moira). BRA:
    // CYCLES_IP 20: 10; Bcc taken: 6; not taken: .b 4, .w 6.
    if ((op & 0xF000) == 0x6000 && (op & 0x0F00) != 0x0100 && (op & 0xFF) != 0xFF) {
        d.op = (op & 0xFF) ? Op::BccB : Op::BccW;
        d.words = (op & 0xFF) ? 1 : 2;
        d.imm = (op >> 8) & 15;     // condition
        return d;
    }
    // DBcc Dn,<disp16> — execDbcc, only the path that branches back
    // (condition false, counter not zero): CYCLES_68020(6)
    if ((op & 0xF0F8) == 0x50C8) { d.op = Op::Dbcc; d.words = 2; d.imm = (op >> 8) & 15; d.ry = uint8_t(op & 7); return d; }
    return d;
}

// evalCond<Cond>() of MoiraALU_cpp.h
bool cond(const moira::Registers& r, int cc) {
    const auto& s = r.sr;
    switch (cc) {
        case 0:  return true;
        case 1:  return false;
        case 2:  return !s.c && !s.z;
        case 3:  return s.c || s.z;
        case 4:  return !s.c;
        case 5:  return s.c;
        case 6:  return !s.z;
        case 7:  return s.z;
        case 8:  return !s.v;
        case 9:  return s.v;
        case 10: return !s.n;
        case 11: return s.n;
        case 12: return s.n == s.v;
        case 13: return s.n != s.v;
        case 14: return !s.z && s.n == s.v;
        default: return s.z || s.n != s.v;
    }
}

uint32_t mask(int size) { return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
uint32_t msb(int size) { return size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u; }

// writeD<S>: the bytes of the operand size, the rest of the register kept.
void writeD(moira::Registers& r, int n, int size, uint32_t v) {
    const uint32_t m = mask(size);
    r.d[n] = (r.d[n] & ~m) | (v & m);
}
// setMoveFlags<S>
void moveFlags(moira::Registers& r, int size, uint32_t v) {
    r.sr.n = (v & msb(size)) != 0;
    r.sr.z = (v & mask(size)) == 0;
    r.sr.v = false;
    r.sr.c = false;
}
// execShiftIm / execShiftRg on the 68020 core (the 68040's): shift<C, I, S>()
// bit for bit (its loop on a 64-bit value: a count of 32 or more on a long
// shifts the operand out, X kept for a count of zero), Dn written, and the
// cycles of the 68020 path: an immediate count LSL/LSR 4, ASR 6, ASL/ROL/
// ROR 8, ROXL/ROXR 12; a count in Dx (mod 64) ASR/LSL/LSR 6, ASL/ROL/ROR
// 8, ROXL/ROXR 12, plus the count. The count is read before the operand
// (LSL.L D0,D0).
int shiftD(moira::Registers& r, uint16_t op) {
    const int size = 1 << ((op >> 6) & 3);
    const unsigned type = (op >> 3) & 3;   // 0 AS, 1 LS, 2 ROX, 3 RO
    const bool left = op & 0x100, byReg = op & 0x20;
    const int cnt = byReg ? int(r.d[(op >> 9) & 7] & 0x3F) : (((op >> 9) & 7) ? int((op >> 9) & 7) : 8);
    const unsigned dn = op & 7;
    const uint64_t nb = msb(size);
    auto nbit = [&](uint64_t v) { return (v & nb) != 0; };
    uint64_t data = r.d[dn] & mask(size);
    bool carry = false;
    switch (type * 2 + (left ? 1 : 0)) {
        case 0: {   // ASR
            uint32_t changed = 0;
            const uint64_t sx = (data & nb) ? ~uint64_t(mask(size)) : 0;
            data |= sx;
            for (int i = 0; i < cnt; i++) {
                carry = data & 1;
                const uint64_t shifted = uint64_t(int64_t(data) >> 1);
                changed |= uint32_t(data ^ shifted);
                data = shifted;
            }
            if (cnt) r.sr.x = carry;
            r.sr.c = carry;
            r.sr.v = (changed & nb) != 0;
            break;
        }
        case 1: {   // ASL
            uint32_t changed = 0;
            for (int i = 0; i < cnt; i++) {
                carry = nbit(data);
                const uint64_t shifted = (data & 0xFFFFFFFF) << 1;
                changed |= uint32_t(data ^ shifted);
                data = shifted;
            }
            if (cnt) r.sr.x = carry;
            r.sr.c = carry;
            r.sr.v = (changed & nb) != 0;
            break;
        }
        case 2:     // LSR
            for (int i = 0; i < cnt; i++) { carry = data & 1; data >>= 1; }
            if (cnt) r.sr.x = carry;
            r.sr.c = carry; r.sr.v = false;
            break;
        case 3:     // LSL
            for (int i = 0; i < cnt; i++) { carry = nbit(data); data <<= 1; }
            if (cnt) r.sr.x = carry;
            r.sr.c = carry; r.sr.v = false;
            break;
        case 4: {   // ROXR
            carry = r.sr.x;
            for (int i = 0; i < cnt; i++) {
                const bool extend = carry;
                carry = data & 1;
                data >>= 1;
                if (extend) data |= nb;
            }
            r.sr.x = carry; r.sr.c = carry; r.sr.v = false;
            break;
        }
        case 5: {   // ROXL
            carry = r.sr.x;
            for (int i = 0; i < cnt; i++) {
                const bool extend = carry;
                carry = nbit(data);
                data = data << 1 | (extend ? 1 : 0);
            }
            r.sr.x = carry; r.sr.c = carry; r.sr.v = false;
            break;
        }
        case 6:     // ROR
            for (int i = 0; i < cnt; i++) { carry = data & 1; data >>= 1; if (carry) data |= nb; }
            r.sr.c = carry; r.sr.v = false;
            break;
        default:    // ROL
            for (int i = 0; i < cnt; i++) { carry = nbit(data); data = data << 1 | (carry ? 1 : 0); }
            r.sr.c = carry; r.sr.v = false;
            break;
    }
    r.sr.n = nbit(data);
    r.sr.z = (data & mask(size)) == 0;
    writeD(r, int(dn), size, uint32_t(data));
    const bool rol = (type == 3) || (type == 0 && left);
    if (!byReg) return type == 1 ? 4 : rol ? 8 : type == 2 ? 12 : 6;
    return (rol ? 8 : type == 2 ? 12 : 6) + cnt;
}
// execBitFieldDn on the 68020 core with bitfield<I>() bit for bit, the
// extension word given: offset and width from it or from Dn (the raw
// offset, uncropped, is BFFFO's base), the mask rotated, the operation,
// the flags; returns the cycles of the 68020 path (BFTST 6, BFEXTU and
// BFEXTS 8, BFINS 10, BFCHG/BFCLR/BFSET 12, BFFFO 18).
int bitfieldD(moira::Registers& r, uint16_t op, uint16_t ext) {
    const unsigned kind = (op >> 8) & 7;   // 0 TST 1 EXTU 2 CHG 3 EXTS 4 CLR 5 FFO 6 SET 7 INS
    const unsigned dy = op & 7, dn = (ext >> 12) & 7, of = (ext >> 6) & 31, wi = ext & 31;
    const uint32_t rawOffset = (ext & 0x800) ? r.d[of & 7] : of;
    const uint32_t rawWidth = (ext & 0x20) ? r.d[wi & 7] : wi;
    const unsigned offset = rawOffset & 31;
    const unsigned width = ((rawWidth - 1) & 31) + 1;
    const uint32_t mask = std::rotr(uint32_t(0xFFFFFFFF00000000ull >> width), int(offset));
    uint32_t data = r.d[dy];
    r.sr.v = false; r.sr.c = false;
    switch (kind) {
        case 0:   // BFTST
            r.sr.n = ((data << offset) & 0x80000000u) != 0; r.sr.z = (data & mask) == 0;
            return 6;
        case 2: case 4: case 6: {   // BFCHG, BFCLR, BFSET
            r.sr.n = ((data << offset) & 0x80000000u) != 0; r.sr.z = (data & mask) == 0;
            r.d[dy] = kind == 2 ? data ^ mask : kind == 4 ? data & ~mask : data | mask;
            return 12;
        }
        case 1: case 3: {   // BFEXTU, BFEXTS
            data = std::rotl(data, int(offset));
            const uint32_t res = kind == 3 ? uint32_t(int32_t(data) >> (32 - width)) : data >> (32 - width);
            r.sr.n = (data & 0x80000000u) != 0; r.sr.z = res == 0;
            r.d[dn] = res;
            return 8;
        }
        case 5: {   // BFFFO
            data = std::rotl(data, int(offset));
            r.sr.n = (data & 0x80000000u) != 0;
            data >>= 32 - width;
            r.sr.z = data == 0;
            uint32_t res = rawOffset;
            for (uint32_t bit = 1u << (width - 1); bit && !(data & bit); bit >>= 1) res++;
            r.d[dn] = res;
            return 18;
        }
        default: {  // BFINS
            uint32_t ins = uint32_t(r.d[dn] << (32 - width));
            r.sr.n = (ins & 0x80000000u) != 0; r.sr.z = ins == 0;
            ins = std::rotr(ins, int(offset));
            r.d[dy] = (data & ~mask) | ins;
            return 10;
        }
    }
}
// addsub<C, ADDQ|SUBQ, S>(src, dst): Moira's u64 arithmetic on the clipped
// operands, the carry at bit 8 * size.
uint32_t addsub(moira::Registers& r, bool sub, int size, uint32_t src, uint32_t dst) {
    const uint64_t m = mask(size);
    const uint64_t op1 = src & m, op2 = dst & m;
    const uint64_t res = sub ? op2 - op1 : op1 + op2;
    const uint64_t carryBit = m + 1;
    r.sr.x = r.sr.c = (res & carryBit) != 0;
    const uint32_t s = msb(size);
    r.sr.v = sub ? (((op1 ^ op2) & (op2 ^ res)) & s) != 0
                 : (((op1 ^ res) & (op2 ^ res)) & s) != 0;
    r.sr.z = (res & m) == 0;
    r.sr.n = (res & s) != 0;
    return uint32_t(res);
}

uint32_t load(const uint8_t* p, int size) {
    if (size == 1) return p[0];
    if (size == 2) return uint32_t(p[0] << 8 | p[1]);
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// cmp<C, S>(src, dst): every flag but X, the borrow at bit 8 * size
void cmpFlags(moira::Registers& r, int size, uint32_t src, uint32_t dst) {
    const uint64_t m = mask(size);
    const uint64_t op1 = src & m, op2 = dst & m;
    const uint64_t res = op2 - op1;
    const uint32_t s = msb(size);
    r.sr.c = (res & (m + 1)) != 0;
    r.sr.v = (((op2 ^ op1) & (op2 ^ res)) & s) != 0;
    r.sr.z = (res & m) == 0;
    r.sr.n = (res & s) != 0;
}

class Direct040Compiled : public Compiled {
public:
    std::vector<DirectInstr> ops;
};

class Direct040Backend : public Backend {
public:
    Direct040Backend() {
        static const std::vector<DirectInstr> table = decodeAll();
        decoded_ = table.data();
    }
    const char* name() const override { return "direct040"; }
    const char* description() const override {
        return "portable — 68040 instructions direct where it can, the rest through Moira's handlers";
    }
    bool usable() const override { return true; }

    BackendCaps caps() const override {
        BackendCaps c;
        c.nativeCode = false;
        c.aluReg = c.aluMem = c.moves = c.addrModes = true;
        c.branches = false;
        c.maxBlockInstrs = 64;
        // Written against the 68040's boundary (no instruction cache, the
        // window of queue patch 19). `auto`'s choice on the 68040 since
        // 2026-12-10: 7.3 % faster than the interpreter on the Quadra 605
        // bench, same process, fingerprints equal (CHANGELOG 2026-12-10
        // (fifth)), every admitted 68040 JIT gate green under it.
        c.guestFamilies = kGuest68040;
        c.autoFamilies = kGuest68040;
        return c;
    }

    bool canEmit(uint16_t opcode) const override { return decode(opcode).op != Op::Replay; }

    CompileResult compile(const BlockIr& ir, const Context&) override {
        auto* c = new Direct040Compiled();
        c->ops.reserve(ir.instrs.size());
        for (const Instr& in : ir.instrs) {
            DirectInstr d = decodeRun(in.opcode);
            if (in.words != d.words) d = DirectInstr{};
            c->ops.push_back(d);
        }
        return {c, CompileReject::None};
    }
    void release(Compiled* c) override { delete c; }
    void flushAll() override {}

    DirectStep directStep() const override { return &step; }

protected:
    // The opcode at the head of the queue, decoded once for all 65 536 with
    // its handler when the backend is built: one indirect call per
    // instruction, no switch on the operation, no guard of a local static.
    static inline const DirectInstr* decoded_ = nullptr;
    static std::vector<DirectInstr> decodeAll() {
        std::vector<DirectInstr> t(65536);
        for (uint32_t o = 0; o < 65536; o++) t[o] = decodeRun(uint16_t(o));
        return t;
    }
    static DirectInstr decodeRun(uint16_t op) {
        DirectInstr d = decode(op);
        d.run = handler(d.op);
        return d;
    }
    static int step(CpuSeam& cpu) {
        const DirectInstr& d = decoded_[cpu.getIRD()];
        return d.run(cpu, d) ? 1 : 0;
    }

public:

    RunResult run(Compiled* c, Context& ctx) override {
        CpuSeam& cpu = *ctx.cpu;
        const BlockIr& ir = *c->ir;
        const auto& ops = static_cast<Direct040Compiled*>(c)->ops;
        RunResult r;

        // A block whose last instruction branches back to its own entry is
        // run again here rather than handed back to the engine, which would
        // look the same block up and enter it again. Every instruction of
        // every pass meets the four guards below, as at a first entry; a
        // direct instruction reads its opcode and extension words from the
        // live prefetch queue, so a rewritten block can only send them to
        // execute().
        for (size_t i = 0; i < ir.instrs.size(); i++) {
            const Instr& in = ir.instrs[i];

            // threaded's four guards (POM68K_JIT.md invariant 2)
            if (cpu.getClock() >= ctx.clockTarget) { r.exit = Exit::ClockBudget; return r; }
            if (!cpu.pomJitIdle()) { r.exit = Exit::CpuFlags; return r; }
            if (cpu.getPC() != in.pc) { r.exit = Exit::WindowLost; return r; }
            if (!cpu.pomJitCovers(in.pc)) { r.exit = Exit::WindowLost; return r; }

            const DirectInstr& d = ops[i];
            // The opcode about to run is the head of his prefetch queue; a
            // block whose code changed under it is caught by the pc guard
            // or by the window, and this compare is the last word.
            if (cpu.getIRD() == in.opcode && d.run(cpu, d)) {
                r.instrs++;
                if (i + 1 == ir.instrs.size() && cpu.getPC() == ir.entryPc && r.instrs < (1u << 30)) i = size_t(-1);
                continue;
            }
            cpu.pomDirectExecute();
            r.instrs++;
            r.slowInstrs++;
            if (i + 1 == ir.instrs.size() && cpu.getPC() == ir.entryPc && r.instrs < (1u << 30)) i = size_t(-1);
        }
        r.exit = Exit::BlockEnd;
        return r;
    }

private:
    static uint32_t sext16(uint16_t w) { return uint32_t(int32_t(int16_t(w))); }
    // (An)+ and -(An) step by the operand size, by 2 for a byte on A7
    static uint32_t stepOf(uint8_t an, int size) { return (an == 7 && size == 1) ? 2 : uint32_t(size); }
    // Extension word i of the instruction (0 is irc), read from the window
    // without side effect; the caller has established wordsCovered().
    static uint16_t extWord(CpuSeam& cpu, unsigned i) {
        return i == 0 ? cpu.getIRC() : cpu.pomDirectPeek(cpu.pomReg().pc + 2 * i);
    }
    // The address computeEA<C68020> forms for an ea code whose extension
    // words start at word k, with `an` the value of its address register
    // at that point. No side effect.
    static uint32_t planEa(CpuSeam& cpu, uint8_t code, uint8_t reg, int size, unsigned k, uint32_t an) {
        switch (code) {
            case 4: return an - stepOf(reg, size);
            case 5: return an + sext16(extWord(cpu, k));
            case 7: return sext16(extWord(cpu, k));
            case 8: return uint32_t(extWord(cpu, k)) << 16 | extWord(cpu, k + 1);
            case 9: return cpu.pomReg().pc + 2 * k + sext16(extWord(cpu, k));
            case 6:
            case 10: {
                // computeEAbrief: base + d8 + Xn (.W sign-extended) << scale
                const uint16_t ext = extWord(cpu, k);
                const uint32_t x = cpu.pomReg().r[ext >> 12];
                const uint32_t xn = ((ext & 0x800) ? x : sext16(uint16_t(x))) << ((ext >> 9) & 3);
                const uint32_t base = code == 6 ? an : cpu.pomReg().pc + 2 * k;
                if (!(ext & 0x100)) return base + uint32_t(int32_t(int8_t(ext & 0xFF))) + xn;
                // computeEAfull (idxWords' forms): the base (0 when BS
                // suppresses it, the PC included), the base displacement
                // (null, word sign-extended, long), the index (0 when IS
                // suppresses it); with I/IS 001, the pointer's address
                // (runControl reads the pointer)
                const int bw = bdWords(ext);
                const uint32_t bd = bw == 2 ? uint32_t(extWord(cpu, k + 1)) << 16 | extWord(cpu, k + 2)
                                  : bw == 1 ? sext16(extWord(cpu, k + 1)) : 0;
                return ((ext & 0x80) ? 0 : base) + bd + ((ext & 0x40) ? 0 : xn);
            }
            default: return an;
        }
    }
    // baseDispWords(ext): BD SIZE 10 one word, 11 two, 01 (null) none
    static int bdWords(uint16_t ext) {
        const unsigned s = (ext >> 4) & 3;
        return s >= 2 ? int(s) - 1 : 0;
    }
    // The words an indexed operand whose extension word is word k adds to
    // the brief format's one: 0 in the brief format; in the 68020's full
    // format (bit 8) without memory indirection (I/IS 000, bit 3 clear) its
    // base displacement's 0, 1 or 2; with `indirect` (JSR, runControl) also
    // the memory-indirect pre-indexed form with a null outer displacement
    // (I/IS 001) on an address register, ([bd,An,Xn]) and ([bd,An]); -1 for
    // the full format's other forms (the other memory-indirect ones, BD
    // SIZE 00), which stay with Moira. The caller has established that word
    // k is in the window.
    static int idxWords(CpuSeam& cpu, uint8_t code, unsigned k, bool indirect = false) {
        if (code != 6 && code != 10) return 0;
        const uint16_t ext = extWord(cpu, k);
        if (!(ext & 0x100)) return 0;
        if (indirect && code == 6 && (ext & 0x3F) != 0x01 && (ext & 0x0F) == 0x01) return bdWords(ext);
        if ((ext & 0x0F) != 0 || (ext & 0x30) == 0) return -1;
        return bdWords(ext);
    }
    // wordsCovered() of an instruction whose operand `code` has its
    // extension word at word k: the words its full format adds, once they
    // are in the window too; -1 refused, before any change.
    static int extraWords(CpuSeam& cpu, const DirectInstr& d, uint8_t code, unsigned k, bool indirect = false) {
        if (!wordsCovered(cpu, d)) return -1;
        const int x = idxWords(cpu, code, k, indirect);
        if (x > 0 && !wordsCovered(cpu, d, unsigned(x))) return -1;
        return x;
    }
    // The index register of an indexed operand, or -1
    static int indexReg(CpuSeam& cpu, uint8_t code, unsigned k) {
        return (code == 6 || code == 10) ? int(extWord(cpu, k) >> 12) : -1;
    }
    // computeEA's reads, in its order: (d16,An) and (d16,PC) readExt; abs.W
    // readBuffer = irc, then readExtLast; abs.L readExt, readBuffer = irc,
    // readExtLast. With SKIP_LAST_RD (JSR) the last word is consumed and
    // not refilled.
    // The instruction words a body reads: through the window (Plain), or
    // after an access through Moira's read() or write() (Bus), which may have
    // run a device that closed the window (CpuSeam::pomDirectBusPrefetch).
    // A body is instantiated once for each; the Plain one makes no access
    // that can reach a device before its last word, so it keeps the window.
    using Plain = std::false_type;
    using Bus = std::true_type;
    static POM_DIRECT_INLINE void readExt(CpuSeam& cpu, Plain) { cpu.pomDirectReadExt(); }
    static POM_DIRECT_INLINE void readExt(CpuSeam& cpu, Bus) { cpu.pomDirectBusReadExt(); }
    static POM_DIRECT_INLINE void prefetch(CpuSeam& cpu, Plain) { cpu.pomDirectPrefetch(); }
    static POM_DIRECT_INLINE void prefetch(CpuSeam& cpu, Bus) { cpu.pomDirectBusPrefetch(false); }
    static POM_DIRECT_INLINE void prefetchPoll(CpuSeam& cpu, Plain) { cpu.pomDirectPrefetchPoll(); }
    static POM_DIRECT_INLINE void prefetchPoll(CpuSeam& cpu, Bus) { cpu.pomDirectBusPrefetch(true); }

    // computeEAfull's reads (idxWords' forms): readExt (the format word),
    // then the base displacement by readI<Word|Long> (readExt per word,
    // readBuffer = irc); SKIP_LAST_RD does not apply. I/IS 001: the
    // pointer's readM<C, IX, Long> (a data cycle; the caller proved and
    // read it). Then budget.penalty += penaltyCycles(ext): delay[ext & 0x3F]
    // is 0, 2, 6 for a null, word, long base displacement with I/IS 000,
    // 5, 7, 11 with I/IS 001.
    template <class Via>
    static void applyFull(CpuSeam& cpu, Via via) {
        const bool indirect = cpu.getIRC() & 7;
        const int bw = bdWords(cpu.getIRC());
        readExt(cpu, via);
        for (int i = 0; i < bw; i++) readExt(cpu, via);
        if (bw) cpu.pomDirectSetReadBuffer();
        if (indirect) {
            cpu.pomDirectDataCycle();
            cpu.pomDirectPenalty(bw == 2 ? 11 : bw == 1 ? 7 : 5);
            cpu.pomDirectFullExt++;
            cpu.pomDirectFullIndirect++;
            return;
        }
        cpu.pomDirectPenalty(bw == 2 ? 6 : bw == 1 ? 2 : 0);
        cpu.pomDirectFullExt++;
    }
    template <class Via = Plain>
    static void applyEa(CpuSeam& cpu, uint8_t code, bool skipLast = false, Via via = {}) {
        auto last = [&] { if (skipLast) cpu.pomDirectSkipExt(); else readExt(cpu, via); };
        switch (code) {
            case 5: case 9: last(); break;
            case 6: case 10: if (cpu.getIRC() & 0x100) applyFull(cpu, via); else last(); break;
            case 7: cpu.pomDirectSetReadBuffer(); last(); break;
            case 8: readExt(cpu, via); cpu.pomDirectSetReadBuffer(); last(); break;
            default: break;
        }
    }
    // Every word the instruction reads after its opcode: its extension
    // words, then the prefetch, pc + 2 to pc + 2 * words (with `extra`
    // words of a full-format index, extraWords)
    static bool wordsCovered(CpuSeam& cpu, const DirectInstr& d, unsigned extra = 0) {
        return cpu.pomDirectCoversSpan(cpu.pomReg().pc + 2, d.words + extra);
    }
    // writeM's bytes and the write guard, as the board's write16 notes them
    static void storeN(CpuSeam& cpu, uint8_t* p, uint32_t phys, int size, uint32_t v) {
        cpu.pomDirectDataCycle();
        for (int i = 0; i < size; i++) p[i] = uint8_t(v >> (8 * (size - 1 - i)));
        for (int o = 0; o < size; o += 2) cpu.pomDirectNote(phys + uint32_t(o), size == 1 ? 1 : 2);
    }
    // writeOp's writeBuffer: the high word of a long, else the operand
    static uint16_t wbOf(int size, uint32_t v) { return uint16_t(size == 4 ? v >> 16 : v); }

    // readOp<C68020, M, S>(), then the instruction: computeEA, -(An) before
    // the read, the read, (An)+ after it, the operation, one prefetch with
    // the IPL sampled.
    static bool runLoad(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        // Extension words before the address's: BTST #n's bit number, CMPI's immediate
        const unsigned k = d.op == Op::BtstImM ? 1 : d.op == Op::CmpiM ? (d.size == 4 ? 2 : 1) : 0;
        if (extraWords(cpu, d, d.mode, k) < 0) return false;
        const uint32_t ea = planEa(cpu, d.mode, d.an, d.size, k, r.a[d.an]);
        // (d16,PC) is read in program space: Moira's read<PROG>, never the probe
        const bool prog = d.mode == 9;
        const uint8_t* p = prog ? nullptr : cpu.pomDirectProbe(ea, d.size, false);
        // A device page behind a translation the probe proved: the bus cycles alone
        const bool device = !p && !prog && d.size <= 2 && cpu.pomDirectLastDevice;
        const uint32_t devPhys = cpu.pomDirectLastPhys;
        // An access the probe refuses (a device register, a transparent
        // translation, an ATC miss) is Moira's read(), faults included.
        if (!p && !cpu.pomDirectSlowOk()) return false;
        const uint32_t step = stepOf(d.an, d.size);
        auto body = [&](auto via) {
            cpu.pomDirectBegin();
            unsigned bitNo = d.op == Op::BtstDnM ? (r.d[d.rx] & 7) : 0;
            uint32_t imm = 0;
            if (d.op == Op::BtstImM) {
                // readI<Byte>: the low byte of irc, readExtLast, readBuffer = irc
                bitNo = cpu.getIRC() & 7;
                cpu.pomDirectReadExt();
                cpu.pomDirectSetReadBuffer();
            } else if (d.op == Op::CmpiM) {
                // readI<S>: irc (two words for .l), the queue refilled after each, readBuffer = irc
                imm = cpu.getIRC();
                if (d.size == 4) { cpu.pomDirectReadExt(); imm = imm << 16 | cpu.getIRC(); }
                cpu.pomDirectReadExt();
                cpu.pomDirectSetReadBuffer();
                imm &= mask(d.size);
            }
            applyEa(cpu, d.mode);
            if (d.mode == 4) r.a[d.an] -= step;
            uint32_t v;
            if (p) { cpu.pomDirectDataCycle(); v = load(p, d.size); }
            else if (device) { cpu.pomDirectDataCycle(); v = cpu.pomDirectDeviceRead(ea, devPhys, d.size); }
            else v = prog ? cpu.pomDirectReadProg(ea, d.size) : cpu.pomDirectRead(ea, d.size);
            if (d.mode == 3) r.a[d.an] += step;
            switch (d.op) {
                case Op::LdMove: moveFlags(r, d.size, v); writeD(r, d.rx, d.size, v); break;
                case Op::LdMovea: r.a[d.rx] = d.size == 2 ? sext16(uint16_t(v)) : v; break;
                case Op::LdTst: moveFlags(r, d.size, v); break;
                case Op::LdCmp: cmpFlags(r, d.size, v, r.d[d.rx]); break;
                case Op::LdAdd: writeD(r, d.rx, d.size, addsub(r, false, d.size, v, r.d[d.rx])); break;
                case Op::LdSub: writeD(r, d.rx, d.size, addsub(r, true, d.size, v, r.d[d.rx])); break;
                case Op::LdAnd: { const uint32_t x = v & r.d[d.rx]; moveFlags(r, d.size, x); writeD(r, d.rx, d.size, x); break; }
                case Op::LdOr: { const uint32_t x = v | r.d[d.rx]; moveFlags(r, d.size, x); writeD(r, d.rx, d.size, x); break; }
                case Op::CmpaM: {
                    // execCmpa: cmp<Long> of the sign-extended operand, POLL_IPL, prefetch
                    cmpFlags(r, 4, d.size == 2 ? sext16(uint16_t(v)) : v, r.a[d.rx]);
                    cpu.pomDirectPollIpl();
                    prefetch(cpu, via);
                    cpu.pomDirectEnd(d.cycles);
                    return;
                }
                case Op::CmpiM: cmpFlags(r, d.size, imm, v); break;
                case Op::BtstImM:
                case Op::BtstDnM:
                    // bit<BTST>: Z only, after the prefetch (fetchIrc<POLL>)
                    prefetchPoll(cpu, via);
                    r.sr.z = !((v >> bitNo) & 1);
                    cpu.pomDirectEnd(d.cycles);
                    return;
                default: break;
            }
            prefetchPoll(cpu, via);
            cpu.pomDirectEnd(d.cycles);
        };
        if (p) body(Plain{}); else cpu.pomDirectGuarded([&] { body(Bus{}); });
        return true;
    }

    // MOVE Ry,<mem> (execMove2..5, 7, 8 with a register source), in their
    // order: (An) and (An)+ write first and prefetch after; -(An) prefetches
    // first; (d16,An), abs.W and abs.L read their extension words, write,
    // then prefetch. The board's write16 notes every word stored in RAM to
    // the write guard. MOVE #imm,-(An) and #imm,(d16,An) (StImm): readOp<IM>
    // first, readI<S> (irc, readExtLast per word, readBuffer = irc), then the
    // same order (an immediate is not a memory source, isMemMode).
    static bool runStore(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        const bool imm = d.op == Op::StImm;
        const unsigned k = imm ? (d.size == 4 ? 2 : 1) : 0;
        if (extraWords(cpu, d, d.mode, k) < 0) return false;
        const uint32_t ea = planEa(cpu, d.mode, d.an, d.size, k, r.a[d.an]);
        uint32_t phys;   // of the store, for the guard
        uint8_t* p = cpu.pomDirectProbe(ea, d.size, true, phys);
        // A store the probe refuses is Moira's write(), faults included
        if (!p && !cpu.pomDirectSlowOk()) return false;
        const uint32_t step = stepOf(d.an, d.size);
        const uint32_t v = (imm ? (d.size == 4 ? uint32_t(extWord(cpu, 0)) << 16 | extWord(cpu, 1) : extWord(cpu, 0))
                                : r.r[d.ry]) & mask(d.size);
        auto put = [&](uint32_t x) { if (p) storeN(cpu, p, phys, d.size, x); else cpu.pomDirectWrite(ea, d.size, x); };
        auto body = [&](auto via) {
        cpu.pomDirectBegin();
        if (imm) readImm(cpu, d.size);
        switch (d.mode) {
            case 2:
            case 3:
                cpu.pomDirectPollIpl();
                cpu.pomDirectSetWriteBuffer(wbOf(d.size, v));
                if (d.mode == 3) r.a[d.an] += step;
                put(v);
                moveFlags(r, d.size, v);
                prefetch(cpu, via);
                break;
            case 4:
                moveFlags(r, d.size, v);
                cpu.pomDirectPrefetchPoll();
                cpu.pomDirectSetWriteBuffer(uint16_t(v));
                r.a[d.an] -= step;
                put(v);
                break;
            case 5:
            case 6:   // execMoveDisp, (d16,An) or (d8,An,Xn)
                cpu.pomDirectSetWriteBuffer(wbOf(d.size, v));
                applyEa(cpu, d.mode);
                if (d.size == 4) cpu.pomDirectPollIpl();
                put(v);
                moveFlags(r, d.size, v);
                if (d.size == 4) prefetch(cpu, via); else prefetchPoll(cpu, via);
                break;
            default:
                // execMove7, execMove8: writeOp<AW/AL> (writeBuffer, computeEA,
                // the write), the flags, prefetch<POLL>
                cpu.pomDirectSetWriteBuffer(wbOf(d.size, v));
                applyEa(cpu, d.mode);
                put(v);
                moveFlags(r, d.size, v);
                prefetchPoll(cpu, via);
                break;
        }
        cpu.pomDirectEnd(d.cycles);
        };
        if (p) body(Plain{}); else cpu.pomDirectGuarded([&] { body(Bus{}); });
        return true;
    }

    // MOVE <mem>,<mem>: readOp of the source, then the destination as the
    // handler of its mode writes it after a memory source (68020 paths of
    // execMove2..5, 7, 8). The destination's address is formed after the
    // source's (An)+ or -(An), from the extension words that follow the
    // source's.
    static bool runMoveMM(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        // The destination's extension words follow the source's, whose
        // full format moves them (extraWords)
        const int xs = extraWords(cpu, d, d.mode, 0);
        if (xs < 0) return false;
        const unsigned dk = unsigned(eaExt(d.mode) + xs);
        const int xd = idxWords(cpu, d.dm, dk);
        if (xd < 0 || (xd > 0 && !wordsCovered(cpu, d, unsigned(xs + xd)))) return false;
        // An index register the source's (An)+ or -(An) moves: planned
        // from the old value, so left to Moira.
        if ((d.mode == 3 || d.mode == 4) && indexReg(cpu, d.dm, dk) == 8 + d.an) return false;
        const uint32_t sstep = stepOf(d.an, d.size), dstep = stepOf(d.dr, d.size);
        const uint32_t sea = planEa(cpu, d.mode, d.an, d.size, 0, r.a[d.an]);
        uint32_t an = r.a[d.dr];
        if (d.dr == d.an && d.mode == 3) an += sstep;
        if (d.dr == d.an && d.mode == 4) an -= sstep;
        const uint32_t dea = planEa(cpu, d.dm, d.dr, d.size, dk, an);
        const uint8_t* ps = cpu.pomDirectProbe(sea, d.size, false);
        uint32_t phys;
        uint8_t* pd = cpu.pomDirectProbe(dea, d.size, true, phys);
        // An access the probe refuses is Moira's read() or write()
        const bool slow = !ps || !pd;
        if (slow && !cpu.pomDirectSlowOk()) return false;
        auto put = [&](uint32_t x) { if (pd) storeN(cpu, pd, phys, d.size, x); else cpu.pomDirectWrite(dea, d.size, x); };
        auto body = [&](auto via) {
        cpu.pomDirectBegin();
        applyEa(cpu, d.mode);
        if (d.mode == 4) r.a[d.an] -= sstep;
        uint32_t v;
        if (ps) { cpu.pomDirectDataCycle(); v = load(ps, d.size); }
        else v = cpu.pomDirectRead(sea, d.size);
        // The destination was proved before the source's access through
        // Moira, which may have moved the board's map, or missed the data ATC
        // and inserted the source's page over the destination's entry (same
        // set, the replacement counter's way): Moira's write() would then
        // miss and insert again. Proved again, it is the probe's answer
        // after the source, as execMove reads before it translates the
        // destination. Gate: jit_lockstep_board_duo280_direct040_test (the
        // Duo 280's MOVE.L (A0)+,(A1)+ copy, ROM $C990).
        if constexpr (decltype(via)::value)
            if (pd) pd = cpu.pomDirectProbe(dea, d.size, true, phys);
        if (d.mode == 3) r.a[d.an] += sstep;
        switch (d.dm) {
            case 2:   // execMove2: flags, writeOp, flags, prefetch<POLL>
                cpu.pomDirectSetWriteBuffer(wbOf(d.size, v));
                put(v);
                moveFlags(r, d.size, v);
                prefetchPoll(cpu, via);
                break;
            case 3:   // execMove3: writeOp<PI, POLL> (the register advanced first), prefetch, flags
                cpu.pomDirectSetWriteBuffer(wbOf(d.size, v));
                r.a[d.dr] += dstep;
                cpu.pomDirectPollIpl();
                put(v);
                prefetch(cpu, via);
                moveFlags(r, d.size, v);
                break;
            case 4:   // execMove4: flags, fetchIrc<POLL>, computeEA, writeBuffer (low word), An, write
                moveFlags(r, d.size, v);
                prefetchPoll(cpu, via);
                cpu.pomDirectSetWriteBuffer(uint16_t(v));
                r.a[d.dr] -= dstep;
                put(v);
                break;
            case 8:   // execMove8 (memory source): readExt, the write, flags, readExt, prefetch<POLL>
                readExt(cpu, via);
                put(v);
                moveFlags(r, d.size, v);
                readExt(cpu, via);
                prefetchPoll(cpu, via);
                break;
            default:  // 5, 6, 7 — execMoveDisp, execMove7: writeOp, flags, prefetch<POLL>
                cpu.pomDirectSetWriteBuffer(wbOf(d.size, v));
                applyEa(cpu, d.dm, false, via);
                put(v);
                moveFlags(r, d.size, v);
                prefetchPoll(cpu, via);
                break;
        }
        cpu.pomDirectEnd(d.cycles);
        };
        if (!slow) body(Plain{}); else cpu.pomDirectGuarded([&] { body(Bus{}); });
        return true;
    }

    // ADD/SUB/AND/OR/EOR Dx,<mem> (execAddRgEa, execAndRgEa): readOp, the
    // operation, fetchIrc<POLL>, the write to the same address — writeM for
    // ADD and SUB, writeOp (with writeBuffer) for the logical ones.
    // CLR <mem> (execClr, 68020 path): computeEA, An, flags, fetchIrc<POLL>,
    // writeOp of zero; no read.
    static bool runRmw(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        if (extraWords(cpu, d, d.mode, 0) < 0) return false;
        const uint32_t ea = planEa(cpu, d.mode, d.an, d.size, 0, r.a[d.an]);
        uint32_t phys;
        uint8_t* p = cpu.pomDirectProbe(ea, d.size, true, phys);
        if (!p) return false;
        const uint32_t step = stepOf(d.an, d.size);
        cpu.pomDirectBegin();
        applyEa(cpu, d.mode);
        if (d.mode == 4) r.a[d.an] -= step;
        if (d.op == Op::ClrM) {
            if (d.mode == 3) r.a[d.an] += step;
            moveFlags(r, d.size, 0);
            cpu.pomDirectPrefetchPoll();
            cpu.pomDirectSetWriteBuffer(0);
            storeN(cpu, p, phys, d.size, 0);
            cpu.pomDirectEnd(d.cycles);
            return true;
        }
        cpu.pomDirectDataCycle();
        const uint32_t v = load(p, d.size);
        if (d.mode == 3) r.a[d.an] += step;
        const uint32_t s = r.d[d.rx] & mask(d.size);
        uint32_t x;
        switch (d.sub) {
            case 0: x = addsub(r, false, d.size, s, v); break;
            case 1: x = addsub(r, true, d.size, s, v); break;
            case 2: x = s & v; moveFlags(r, d.size, x); break;
            case 3: x = s | v; moveFlags(r, d.size, x); break;
            default: x = s ^ v; moveFlags(r, d.size, x); break;
        }
        x &= mask(d.size);
        cpu.pomDirectPrefetchPoll();
        if (d.sub >= 2) cpu.pomDirectSetWriteBuffer(wbOf(d.size, x));
        storeN(cpu, p, phys, d.size, x);
        cpu.pomDirectEnd(d.cycles);
        return true;
    }

    static void storeLong(CpuSeam& cpu, uint8_t* p, uint32_t phys, uint32_t v) {
        cpu.pomDirectDataCycle();
        p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
        cpu.pomDirectNote(phys, 2);
        cpu.pomDirectNote(phys + 2, 2);
    }
    // fullPrefetch<C68020, poll ? POLL : 0>() at `newpc` (fetchFirstAt, then
    // prefetch): through the window when it covers both words, else Dirk's
    // own path, which reopens the window and may fault (the caller runs
    // guarded, near() false).
    static bool near(CpuSeam& cpu, uint32_t newpc) {
        return cpu.pomDirectCoversSpan(newpc, 2);
    }
    static POM_DIRECT_INLINE void fullPrefetchAt(CpuSeam& cpu, uint32_t newpc, bool poll, bool isNear) {
        if (isNear) {
            cpu.pomDirectFetchFirstAt(newpc);
            if (poll) cpu.pomDirectPrefetchPoll(); else cpu.pomDirectPrefetch();
        } else {
            cpu.pomDirectFullPrefetchAt(newpc, poll);
        }
    }
    // `body(isNear)`: inside the window, run as is; off it, under the
    // exception contract (Dirk's fetch may fault).
    template <class Body> static POM_DIRECT_INLINE void run(CpuSeam& cpu, uint32_t newpc, Body&& body) {
        if (near(cpu, newpc)) body(true); else cpu.pomDirectGuarded([&] { body(false); });
    }

    // RTS, BSR, LINK.W, UNLK: one long word on the stack, in their order.
    static bool runStack(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        switch (d.op) {
            case Op::Rts:
            case Op::Rtd: {
                // readM<IP, Long>(sp), sp += 4 (RTD: + d, the queue's irc),
                // fullPrefetchAt<POLL>(newpc), changeOfFlow
                const uint8_t* p = cpu.pomDirectProbe(r.sp, 4, false);
                if (!p) return false;
                const uint32_t newpc = load(p, 4);
                if (newpc & 1) return false;
                const uint32_t pop = 4 + (d.op == Op::Rtd ? uint32_t(int32_t(int16_t(cpu.getIRC()))) : 0);
                run(cpu, newpc, [&](bool isNear) {
                    cpu.pomDirectBegin();
                    cpu.pomDirectDataCycle();
                    r.sp += pop;
                    fullPrefetchAt(cpu, newpc, true, isNear);
                    cpu.pomDirectChangeOfFlow();
                    cpu.pomDirectEnd(d.cycles);
                });
                return true;
            }
            case Op::BsrB:
            case Op::BsrW:
            case Op::BsrL: {
                // .L: readExt (the low word), then as .W; push<Long, POLL>(retpc),
                // then fullPrefetch<C>() at the target, changeOfFlow
                const uint32_t oldpc = r.pc;
                if (d.op == Op::BsrL && !cpu.pomDirectCoversSpan(oldpc + 2, 2)) return false;
                const uint32_t disp = d.op == Op::BsrB ? uint32_t(int32_t(int8_t(cpu.getIRD() & 0xFF)))
                                    : d.op == Op::BsrW ? uint32_t(int32_t(int16_t(cpu.getIRC())))
                                    : uint32_t(cpu.getIRC()) << 16 | cpu.pomDirectPeek(oldpc + 2);
                const uint32_t newpc = oldpc + disp;
                const uint32_t retpc = r.pc + (d.op == Op::BsrW ? 2 : d.op == Op::BsrL ? 4 : 0);
                if (newpc & 1) return false;
                if (d.op == Op::BsrW && !cpu.pomDirectCovers(oldpc + 2)) return false;
                uint32_t phys;
                uint8_t* p = cpu.pomDirectProbe(r.sp - 4, 4, true, phys);
                if (!p) return false;
                run(cpu, newpc, [&](bool isNear) {
                    cpu.pomDirectBegin();
                    if (d.op == Op::BsrL) cpu.pomDirectReadExt();
                    // execBsr, 68020 path: push<Long, POLL>(retpc), then
                    // fullPrefetch<C>() without POLL: the IPL is sampled at the
                    // push, before the first fetch at the target (which, off the
                    // window, may run the board's catch-up). Until 2026-12-18 it
                    // was sampled by the prefetch, after that catch-up.
                    r.sp -= 4;
                    storeLong(cpu, p, phys, retpc);
                    cpu.pomDirectPollIpl();
                    fullPrefetchAt(cpu, newpc, false, isNear);
                    cpu.pomDirectChangeOfFlow();
                    cpu.pomDirectEnd(d.cycles);
                });
                return true;
            }
            case Op::LinkW: {
                // readI<Word>, POLL_IPL, push(An, or A7 - 4 on the 68040), An = sp, sp += d, prefetch
                if (!cpu.pomDirectCoversSpan(r.pc + 2, 2)) return false;
                const uint32_t sp = r.sp - 4;
                uint32_t phys;
                uint8_t* p = cpu.pomDirectProbe(sp, 4, true, phys);
                if (!p) return false;
                cpu.pomDirectBegin();
                const uint32_t disp = uint32_t(int32_t(int16_t(cpu.getIRC())));
                cpu.pomDirectReadExt();
                cpu.pomDirectSetReadBuffer();
                cpu.pomDirectPollIpl();
                const uint32_t v = r.a[d.ry] - (d.ry == 7 ? 4 : 0);
                r.sp -= 4;
                storeLong(cpu, p, phys, v);
                r.a[d.ry] = sp;
                r.sp += disp;
                cpu.pomDirectPrefetch();
                break;
            }
            case Op::Unlk: {
                // sp = An, readOp<AI, Long, POLL>(A7), An = data, sp += 4 unless An is A7, prefetch
                if (!cpu.pomDirectCovers(r.pc + 2)) return false;
                const uint8_t* p = cpu.pomDirectProbe(r.a[d.ry], 4, false);
                if (!p) return false;
                cpu.pomDirectBegin();
                r.sp = r.a[d.ry];
                cpu.pomDirectDataCycle();
                const uint32_t v = load(p, 4);
                cpu.pomDirectPollIpl();
                r.a[d.ry] = v;
                if (d.ry != 7) r.sp += 4;
                cpu.pomDirectPrefetch();
                break;
            }
            default:
                return false;
        }
        cpu.pomDirectEnd(d.cycles);
        return true;
    }

    // MOVEM <ea>,list (execMovemEaRg, 68020 path): readI (the mask, then
    // readBuffer = irc), computeEA, for .L a read-ahead word read at the
    // address, one read per register (.W sign-extended), (An)+ written
    // after the loop, for .W one word read past the last, prefetch<POLL>.
    // MOVEM list,<ea> (execMovemRgEa): -(An) writes from A7 down to D0
    // (An in the list stores its initial value minus the size), then An;
    // the other modes write D0 up to A7 at ascending addresses; no
    // writeBuffer; prefetch<POLL>. Every access of the instruction is
    // proved first, inside one page of plain memory; each one is a data
    // cycle (function code, ATC counter step).
    static bool runMovem(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        if (extraWords(cpu, d, d.mode, 1) < 0) return false;
        const uint16_t mask = cpu.getIRC();
        const uint32_t n = uint32_t(std::popcount(mask)), size = d.size;
        const bool isLoad = d.op == Op::MovemLoad;
        uint32_t ea = d.mode == 4 ? r.a[d.an] - n * size : planEa(cpu, d.mode, d.an, int(size), 1, r.a[d.an]);
        const uint32_t span = n * size + (isLoad && size == 2 ? 2 : 0);
        uint32_t phys = 0;
        uint8_t* p = nullptr;
        if (span) {
            p = cpu.pomDirectProbe(ea, span < 2 ? 2 : span, !isLoad, phys);
            if (!p) return false;
        } else if (isLoad) {
            return false;   // .L with an empty list: only the read-ahead; left to Moira
        }
        cpu.pomDirectBegin();
        cpu.pomDirectReadExt();
        cpu.pomDirectSetReadBuffer();
        if (d.mode != 4) applyEa(cpu, d.mode);
        if (isLoad) {
            if (size == 4) cpu.pomDirectDataCycle();   // the read-ahead
            uint32_t off = 0;
            for (int i = 0; i < 16; i++) {
                if (!(mask & (1u << i))) continue;
                cpu.pomDirectDataCycle();
                const uint32_t v = load(p + off, int(size));
                r.r[i] = size == 2 ? sext16(uint16_t(v)) : v;
                off += size;
            }
            if (d.mode == 3) r.a[d.an] = ea + off;
            if (size == 2) cpu.pomDirectDataCycle();   // one word too many
        } else if (d.mode == 4) {
            const uint32_t an0 = r.a[d.an];
            uint32_t at = an0;
            for (int i = 15; i >= 0; i--) {
                if (!(mask & (0x8000u >> i))) continue;
                at -= size;
                uint32_t v = r.r[i];
                if (i == 8 + d.an) v -= size;
                storeN(cpu, p + (at - ea), phys + (at - ea), int(size), v);
            }
            r.a[d.an] = at;
        } else {
            uint32_t off = 0;
            for (int i = 0; i < 16; i++) {
                if (!(mask & (1u << i))) continue;
                storeN(cpu, p + off, phys + off, int(size), r.r[i]);
                off += size;
            }
        }
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectEnd(int(d.cycles) + 4 * int(n));
        return true;
    }

    // JSR, PEA, LEA with an absolute or PC-relative operand (execJsr,
    // execPea, execLea; 68020 paths).
    static bool runControl(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        if (extraWords(cpu, d, d.mode, 0, d.op == Op::Jsr) < 0) return false;
        uint32_t ea = planEa(cpu, d.mode, d.an, 4, 0, r.a[d.an]);
        // JSR ([bd,An,Xn]) (idxWords): planEa's address is the pointer's,
        // read in plain memory or left to Moira; the target is the pointer
        if (d.mode == 6 && (cpu.getIRC() & 0x107) == 0x101) {
            const uint8_t* q = cpu.pomDirectProbe(ea, 4, false);
            if (!q) return false;
            ea = load(q, 4);
        }
        if (d.op == Op::LeaG) {
            // computeEA, An, prefetch<POLL>
            cpu.pomDirectBegin();
            applyEa(cpu, d.mode);
            r.a[d.rx] = ea;
            cpu.pomDirectPrefetchPoll();
            cpu.pomDirectEnd(d.cycles);
            return true;
        }
        if (d.op == Op::Jmp) {
            // computeEA<SKIP_LAST_RD>, an odd target is Moira's (address error),
            // fullPrefetchAt<POLL>, changeOfFlow
            if (ea & 1) return false;
            run(cpu, ea, [&](bool isNear) {
                cpu.pomDirectBegin();
                applyEa(cpu, d.mode, true);
                fullPrefetchAt(cpu, ea, true, isNear);
                cpu.pomDirectChangeOfFlow();
                cpu.pomDirectEnd(d.cycles);
            });
            return true;
        }
        uint32_t phys;
        uint8_t* p = cpu.pomDirectProbe(r.sp - 4, 4, true, phys);
        if (!p) return false;
        if (d.op == Op::Jsr) {
            // computeEA<SKIP_LAST_RD>, an odd target is Moira's (address
            // error), push<Long, POLL>(pc), fullPrefetch at the target, changeOfFlow
            if (ea & 1) return false;
            run(cpu, ea, [&](bool isNear) {
                cpu.pomDirectBegin();
                applyEa(cpu, d.mode, true);
                const uint32_t ret = r.pc;
                r.sp -= 4;
                storeLong(cpu, p, phys, ret);
                cpu.pomDirectPollIpl();
                fullPrefetchAt(cpu, ea, false, isNear);
                cpu.pomDirectChangeOfFlow();
                cpu.pomDirectEnd(d.cycles);
            });
            return true;
        }
        // PEA: absolute modes POLL_IPL, push, prefetch; the others fetchIrc<POLL>, push
        cpu.pomDirectBegin();
        applyEa(cpu, d.mode);
        if (d.mode == 7 || d.mode == 8) {   // isAbsMode; the indexed modes poll, prefetch, push
            cpu.pomDirectPollIpl();
            r.sp -= 4;
            storeLong(cpu, p, phys, ea);
            cpu.pomDirectPrefetch();
        } else {
            cpu.pomDirectPrefetchPoll();
            r.sp -= 4;
            storeLong(cpu, p, phys, ea);
        }
        cpu.pomDirectEnd(d.cycles);
        return true;
    }

    // Every handler returns false when nothing was changed: the instruction
    // goes to execute(). Every refusal is decided before the first state change.
    static DirectRun handler(Op op) {
        switch (op) {
            case Op::Replay: case Op::Aux: return &refuse;
            case Op::BccB: return &runBranch<Op::BccB>;
            case Op::BccW: return &runBranch<Op::BccW>;
            case Op::Dbcc: return &runDbcc;
            case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp:
            case Op::LdAdd: case Op::LdSub: case Op::LdAnd: case Op::LdOr:
            case Op::CmpaM: case Op::BtstImM: case Op::BtstDnM: case Op::CmpiM:
                return &runLoad;
            case Op::StMove: case Op::StImm: return &runStore;
            case Op::MoveMM: return &runMoveMM;
            case Op::Rmw: case Op::ClrM: return &runRmw;
            case Op::LeaG: case Op::Jsr: case Op::Pea: case Op::Jmp: return &runControl;
            case Op::MovemLoad: case Op::MovemStore: return &runMovem;
            case Op::Rts: case Op::BsrB: case Op::BsrW: case Op::LinkW: case Op::Unlk: return &runStack;
            case Op::Rtd: case Op::BsrL: return &runStack;
            case Op::Moveq: return &runReg<Op::Moveq>;
            case Op::MoveDD: return &runReg<Op::MoveDD>;
            case Op::AddqD: return &runReg<Op::AddqD>;
            case Op::SubqD: return &runReg<Op::SubqD>;
            case Op::TstD: return &runReg<Op::TstD>;
            case Op::ExgDD: return &runReg<Op::ExgDD>;
            case Op::ExgAA: return &runReg<Op::ExgAA>;
            case Op::ExgDA: return &runReg<Op::ExgDA>;
            case Op::ExtW: return &runReg<Op::ExtW>;
            case Op::ExtL: return &runReg<Op::ExtL>;
            case Op::AddR: return &runReg<Op::AddR>;
            case Op::SubR: return &runReg<Op::SubR>;
            case Op::AndR: return &runReg<Op::AndR>;
            case Op::OrR: return &runReg<Op::OrR>;
            case Op::EorR: return &runReg<Op::EorR>;
            case Op::CmpR: return &runReg<Op::CmpR>;
            case Op::AddaR: return &runReg<Op::AddaR>;
            case Op::SubaR: return &runReg<Op::SubaR>;
            case Op::CmpaR: return &runReg<Op::CmpaR>;
            case Op::MoveaR: return &runReg<Op::MoveaR>;
            case Op::AddqA: return &runReg<Op::AddqA>;
            case Op::SubqA: return &runReg<Op::SubqA>;
            case Op::NegD: return &runReg<Op::NegD>;
            case Op::NotD: return &runReg<Op::NotD>;
            case Op::ImmD: return &runReg<Op::ImmD>;
            case Op::BitImD: return &runReg<Op::BitImD>;
            case Op::BitDD: return &runReg<Op::BitDD>;
            case Op::SccD: return &runReg<Op::SccD>;
            case Op::SwapD: return &runReg<Op::SwapD>;
            case Op::ClrD: return &runReg<Op::ClrD>;
            case Op::LeaAi: return &runReg<Op::LeaAi>;
            case Op::LeaDi: return &runReg<Op::LeaDi>;
            case Op::Nop: return &runReg<Op::Nop>;
            case Op::MoveSrD: return &runReg<Op::MoveSrD>;
            case Op::MoveImm: return &runReg<Op::MoveImm>;
            case Op::ShiftD: return &runShift;
            case Op::BitFieldD: return &runBitField;
            case Op::Move16: return &runMove16;
            case Op::MulW: return &runReg<Op::MulW>;
        }
        return &refuse;
    }

    // Bcc and BRA, .B (O = BccB) or .W
    template <Op O> static bool runBranch(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        const uint32_t oldpc = r.pc;
        if (cond(r, d.imm)) {
            const uint32_t disp = O == Op::BccB ? uint32_t(int32_t(int8_t(cpu.getIRD() & 0xFF)))
                                                : uint32_t(int32_t(int16_t(cpu.getIRC())));
            const uint32_t newpc = oldpc + disp;
            if (newpc & 1) return false;
            if (O == Op::BccW && !cpu.pomDirectCovers(oldpc + 2)) return false;
            run(cpu, newpc, [&](bool isNear) {
                cpu.pomDirectBegin();
                fullPrefetchAt(cpu, newpc, true, isNear);
                cpu.pomDirectChangeOfFlow();
                // BRA is execBra, CYCLES_IP 20: 10; a taken Bcc is execBcc, 6
                cpu.pomDirectEnd(d.imm == 0 ? 10 : 6);
            });
            return true;
        }
        if (O == Op::BccB) {
            if (!cpu.pomDirectCovers(oldpc + 2)) return false;
            cpu.pomDirectBegin();
            cpu.pomDirectPrefetchPoll();
            cpu.pomDirectEnd(4);
            return true;
        }
        if (!cpu.pomDirectCoversSpan(oldpc + 2, 2)) return false;
        cpu.pomDirectBegin();
        cpu.pomDirectReadExt();
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectEnd(6);
        return true;
    }

    static bool runDbcc(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        if (cond(r, d.imm)) return false;
        if ((r.d[d.ry] & 0xFFFF) == 0) return false;
        const uint32_t newpc = r.pc + uint32_t(int32_t(int16_t(cpu.getIRC())));
        if (!cpu.pomDirectCoversSpan(newpc, 2)) return false;
        cpu.pomDirectBegin();
        cpu.pomDirectFetchFirstAt(newpc);
        r.d[d.ry] = (r.d[d.ry] & 0xFFFF0000u) | ((r.d[d.ry] - 1) & 0xFFFFu);
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectChangeOfFlow();
        cpu.pomDirectEnd(6);
        return true;
    }

    // readI<C, S>(): the operand from irc (two words for .l), the queue
    // refilled after each, readBuffer the last word read
    static uint32_t readImm(CpuSeam& cpu, int size) {
        uint32_t imm = cpu.getIRC();
        if (size == 4) { cpu.pomDirectReadExt(); imm = imm << 16 | cpu.getIRC(); }
        cpu.pomDirectReadExt();
        cpu.pomDirectSetReadBuffer();
        return imm;
    }
    // BFxxx on Dn: readI<Word> (the extension word), bitfieldD(), then, as
    // execBitFieldDn does, the charge inside its switch and prefetch<POLL>
    // after it: the deadline handler runs before the IPL is sampled, and the
    // prefetch's narrow-port penalty is not charged (the next instruction
    // clears budget.penalty)
    static bool runBitField(CpuSeam& cpu, const DirectInstr& d) {
        if (!wordsCovered(cpu, d)) return false;
        cpu.pomDirectBegin();
        const uint16_t ext = uint16_t(readImm(cpu, 2));
        const int cycles = bitfieldD(cpu.pomReg(), cpu.getIRD(), ext);
        cpu.pomDirectChargeOnly(cycles);
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectEndCharged();
        return true;
    }
    // MOVE16 (Ax)+,(Ay)+ (execMove16PiPi): both lines proved first (16
    // aligned bytes, one page each), readExt, four data reads then four
    // data writes (the guard noted per word), the registers, prefetch<POLL>
    static bool runMove16(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        if (!wordsCovered(cpu, d)) return false;
        const unsigned ax = d.ry, ay = (cpu.getIRC() >> 12) & 7;
        const uint32_t src = r.a[ax] & ~15u, dst = r.a[ay] & ~15u;
        const uint8_t* ps = cpu.pomDirectProbe(src, 16, false);
        if (!ps) return false;
        uint32_t phys;
        uint8_t* pd = cpu.pomDirectProbe(dst, 16, true, phys);
        if (!pd) return false;
        cpu.pomDirectBegin();
        cpu.pomDirectReadExt();
        uint8_t line[16];
        for (int i = 0; i < 4; i++) cpu.pomDirectDataCycle();
        std::memcpy(line, ps, 16);
        for (int i = 0; i < 4; i++) cpu.pomDirectDataCycle();
        std::memcpy(pd, line, 16);
        for (uint32_t o = 0; o < 16; o += 2) cpu.pomDirectNote(phys + o, 2);
        if (ax != ay) r.a[ax] += 16;
        r.a[ay] += 16;
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectEnd(d.cycles);
        return true;
    }
    // A shift or rotate on Dn: readD, prefetchLate<POLL> (prefetch on the
    // 68020 core), writeD of shift<C, I, S>(), CYCLES of the 68020 path
    static bool runShift(CpuSeam& cpu, const DirectInstr& d) {
        if (!wordsCovered(cpu, d)) return false;
        cpu.pomDirectBegin();
        const int cycles = shiftD(cpu.pomReg(), cpu.getIRD());
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectEnd(cycles);
        return true;
    }

    // The one-word register instructions and the immediate forms, one
    // instance per operation
    template <Op O> static bool runReg(CpuSeam& cpu, const DirectInstr& d) {
        moira::Registers& r = cpu.pomReg();
        // MOVE SR,Dn in user mode is Moira's privilege exception
        if (O == Op::MoveSrD && !r.sr.s) return false;
        // Every word the instruction reads: its extension words, then the prefetch
        if (!wordsCovered(cpu, d)) return false;
        cpu.pomDirectBegin();
        switch (O) {
            case Op::Moveq:
                r.d[d.rx] = uint32_t(d.imm);
                moveFlags(r, 1, uint32_t(d.imm));
                break;
            case Op::MoveDD: {
                const uint32_t v = r.r[d.ry];
                moveFlags(r, d.size, v);
                writeD(r, d.rx, d.size, v);
                break;
            }
            case Op::AddqD:
            case Op::SubqD:
                writeD(r, d.ry, d.size, addsub(r, O == Op::SubqD, d.size, uint32_t(d.imm), r.d[d.ry]));
                break;
            case Op::TstD:
                moveFlags(r, d.size, r.d[d.ry]);
                break;
            case Op::ExgDD: std::swap(r.d[d.ry], r.d[d.rx]); break;
            case Op::ExgAA: std::swap(r.a[d.ry], r.a[d.rx]); break;
            case Op::ExgDA: std::swap(r.a[d.ry], r.d[d.rx]); break;
            case Op::ExtW: {
                const uint32_t v = uint32_t(int32_t(int8_t(r.d[d.ry])));
                writeD(r, d.ry, 2, v);
                moveFlags(r, 2, v);
                break;
            }
            case Op::ExtL: {
                const uint32_t v = uint32_t(int32_t(int16_t(r.d[d.ry])));
                writeD(r, d.ry, 4, v);
                moveFlags(r, 4, v);
                break;
            }
            case Op::MoveaR: {
                const uint32_t v = r.r[d.ry];
                r.a[d.rx] = d.size == 2 ? uint32_t(int32_t(int16_t(v))) : v;
                break;
            }
            case Op::AddR:
            case Op::SubR:
                writeD(r, d.rx, d.size, addsub(r, O == Op::SubR, d.size, r.r[d.ry], r.d[d.rx]));
                break;
            case Op::CmpR:
                cmpFlags(r, d.size, r.r[d.ry], r.d[d.rx]);
                break;
            case Op::AndR:
            case Op::OrR: {
                const uint32_t v = O == Op::AndR ? (r.d[d.ry] & r.d[d.rx]) : (r.d[d.ry] | r.d[d.rx]);
                moveFlags(r, d.size, v);
                writeD(r, d.rx, d.size, v);
                break;
            }
            case Op::EorR: {
                const uint32_t v = r.d[d.rx] ^ r.d[d.ry];
                moveFlags(r, d.size, v);
                writeD(r, d.ry, d.size, v);
                break;
            }
            case Op::AddaR:
            case Op::SubaR: {
                const uint32_t x = d.sub ? readImm(cpu, d.size) : r.r[d.ry];
                const uint32_t v = d.size == 2 ? uint32_t(int32_t(int16_t(x))) : x;
                r.a[d.rx] = O == Op::AddaR ? r.a[d.rx] + v : r.a[d.rx] - v;
                break;
            }
            case Op::CmpaR: {
                const uint32_t x = d.sub ? readImm(cpu, d.size) : r.r[d.ry];
                const uint32_t v = d.size == 2 ? uint32_t(int32_t(int16_t(x))) : x;
                cmpFlags(r, 4, v, r.a[d.rx]);
                break;
            }
            case Op::ImmD: {
                // readI<C, S>(): the operand from irc (two words for .l), the
                // queue refilled after each, readBuffer the last word read
                uint32_t imm = cpu.getIRC();
                if (d.size == 4) { cpu.pomDirectReadExt(); imm = imm << 16 | cpu.getIRC(); }
                cpu.pomDirectReadExt();
                cpu.pomDirectSetReadBuffer();
                const uint32_t dst = r.d[d.ry];
                switch (d.sub) {
                    case 0: { const uint32_t v = imm | dst; moveFlags(r, d.size, v); writeD(r, d.ry, d.size, v); break; }
                    case 1: { const uint32_t v = imm & dst; moveFlags(r, d.size, v); writeD(r, d.ry, d.size, v); break; }
                    case 2: writeD(r, d.ry, d.size, addsub(r, true, d.size, imm, dst)); break;
                    case 3: writeD(r, d.ry, d.size, addsub(r, false, d.size, imm, dst)); break;
                    case 5: { const uint32_t v = imm ^ dst; moveFlags(r, d.size, v); writeD(r, d.ry, d.size, v); break; }
                    default: cmpFlags(r, d.size, imm, dst); break;
                }
                break;
            }
            case Op::BitImD:
            case Op::BitDD: {
                unsigned bit;
                if (O == Op::BitImD) {
                    bit = cpu.getIRC() & 0xFF;
                    cpu.pomDirectReadExt();
                    cpu.pomDirectSetReadBuffer();
                } else {
                    bit = r.d[d.rx];
                }
                bit &= 31;
                uint32_t v = r.d[d.ry];
                r.sr.z = ((v >> bit) & 1) == 0;
                if (d.sub == 1) v ^= 1u << bit;
                if (d.sub == 2) v &= ~(1u << bit);
                if (d.sub == 3) v |= 1u << bit;
                if (d.sub) r.d[d.ry] = v;
                break;
            }
            case Op::SccD: writeD(r, d.ry, 1, cond(r, d.imm) ? 0xFF : 0); break;
            case Op::SwapD: {
                const uint32_t v = r.d[d.ry] << 16 | r.d[d.ry] >> 16;
                r.d[d.ry] = v;
                moveFlags(r, 4, v);
                break;
            }
            case Op::ClrD: moveFlags(r, d.size, 0); writeD(r, d.ry, d.size, 0); break;
            case Op::LeaAi: r.a[d.rx] = r.a[d.ry]; break;
            case Op::LeaDi: {
                const uint32_t ea = r.a[d.ry] + uint32_t(int32_t(int16_t(cpu.getIRC())));
                cpu.pomDirectReadExt();
                r.a[d.rx] = ea;
                break;
            }
            case Op::AddqA: r.a[d.ry] += uint32_t(d.imm); break;
            case Op::SubqA: r.a[d.ry] -= uint32_t(d.imm); break;
            case Op::NegD:
                writeD(r, d.ry, d.size, addsub(r, true, d.size, r.d[d.ry], 0));
                break;
            case Op::NotD: {
                const uint32_t v = ~r.d[d.ry];
                moveFlags(r, d.size, v);
                writeD(r, d.ry, d.size, v);
                break;
            }
            case Op::MoveSrD: writeD(r, d.ry, 2, cpu.getSR()); break;
            case Op::MulW: {
                // readOp<Word>: Dy's low word, or readI (irc, readBuffer)
                uint32_t src = r.d[d.ry] & 0xFFFF;
                if (d.sub & 2) { src = cpu.getIRC(); cpu.pomDirectReadExt(); cpu.pomDirectSetReadBuffer(); }
                const uint32_t f = r.d[d.rx] & 0xFFFF;
                const uint32_t v = (d.sub & 1) ? uint32_t(int32_t(int16_t(src)) * int32_t(int16_t(f))) : src * f;
                r.sr.n = (v >> 31) != 0; r.sr.z = v == 0; r.sr.v = false; r.sr.c = false;
                r.d[d.rx] = v;
                break;
            }
            case Op::MoveImm: {
                // readI<S>: irc (two words for .l), readBuffer = irc; MOVE sets
                // N and Z, MOVEA sign-extends a word and leaves the flags
                uint32_t v = cpu.getIRC();
                if (d.size == 4) { cpu.pomDirectReadExt(); v = v << 16 | cpu.getIRC(); }
                cpu.pomDirectReadExt();
                cpu.pomDirectSetReadBuffer();
                v &= mask(d.size);
                if (d.sub == 1) r.a[d.rx] = d.size == 2 ? sext16(uint16_t(v)) : v;
                else { moveFlags(r, d.size, v); writeD(r, d.rx, d.size, v); }
                break;
            }
            default: break;
        }
        cpu.pomDirectPrefetchPoll();
        cpu.pomDirectEnd(d.cycles);
        return true;
    }
};

#include "JitBackendNative040.inl"
#include "JitBackendNative030.inl"

}  // namespace

Backend* direct040Backend() {
    static Direct040Backend backend;
    return &backend;
}

#if POM68K_NATIVE040
Backend* native040Backend() {
    static Native040Backend backend;
    return &backend;
}
#endif

#if POM68K_NATIVE030
Backend* native030Backend() {
    static Native030Backend backend;
    return &backend;
}
#endif

}  // namespace jit
