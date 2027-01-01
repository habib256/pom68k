// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// 68HC05E1 interpreter — see M68hc05.h for the oracle map. Opcode layout
// (M6805 family, MAME 6805ops.hxx):
//   $00-$0F BRSET/BRCLR n,dir,rel      $10-$1F BSET/BCLR n,dir
//   $20-$2F Bcc rel                    $30-$3F RMW dir
//   $40-$4F RMW A ($42 = MUL)          $50-$5F RMW X
//   $60-$6F RMW ix1                    $70-$7F RMW ix
//   $80 RTI  $81 RTS  $83 SWI  $8E STOP  $8F WAIT
//   $97 TAX $98 CLC $99 SEC $9A CLI $9B SEI $9C RSP $9D NOP $9F TXA
//   $A0-$FF ALU ops × {imm,dir,ext,ix2,ix1,ix} ($AD = BSR)
// Cycle counts = MAME s_hc_cycles (m6805.cpp:327-345) verbatim.

#include "M68hc05.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <type_traits>

static constexpr int64_t kSecond = 2097152;          // cycles (CudaLle::kMcuHz)

// MAME m6805.cpp:327-345 s_hc_cycles — 0 marks an undefined opcode.
static constexpr uint8_t kCycles[256] = {
    /*0*/ 5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,
    /*1*/ 5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,5,
    /*2*/ 3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,
    /*3*/ 5,0,0,5,5,0,5,5,5,5,5,0,5,4,0,5,
    /*4*/ 3,0,11,3,3,0,3,3,3,3,3,0,3,3,0,3,
    /*5*/ 3,0,0,3,3,0,3,3,3,3,3,0,3,3,0,3,
    /*6*/ 6,0,0,6,6,0,6,6,6,6,6,0,6,5,0,6,
    /*7*/ 5,0,0,5,5,0,5,5,5,5,5,0,5,4,0,5,
    /*8*/ 9,6,0,10,0,0,0,0,0,0,0,0,0,0,2,2,
    /*9*/ 0,0,0,0,0,0,0,2,2,2,2,2,2,2,0,2,
    /*A*/ 2,2,2,2,2,2,2,0,2,2,2,2,0,6,2,0,
    /*B*/ 3,3,3,3,3,3,3,4,3,3,3,3,2,5,3,4,
    /*C*/ 4,4,4,4,4,4,4,5,4,4,4,4,3,6,4,5,
    /*D*/ 5,5,5,5,5,5,5,6,5,5,5,5,4,7,5,6,
    /*E*/ 4,4,4,4,4,4,4,5,4,4,4,4,3,6,4,5,
    /*F*/ 3,3,3,3,3,3,3,4,3,3,3,3,2,5,3,4,
};

bool M68hc05::loadRom(const std::vector<uint8_t>& data) {
    if (data.size() != sizeof(rom_)) return false;   // 0x1100 @ $0F00
    std::memcpy(rom_, data.data(), sizeof(rom_));
    romLoaded_ = true;
    for (unsigned i = 0; i < sizeof(rom_); i++)      // run-ahead verdicts
        aheadClass_[i] = uint8_t(classify(0x0F00 + i, &aheadXoff_[i]));
    for (unsigned i = 0; i + 8 < sizeof(rom_); i++) {
        unsigned j = i;
        Spin s;
        for (; j < i + 4 && rom_[j] == 0x9D; j++, s.ops++) s.lap = uint8_t(s.lap + kCycles[0x9D]);
        const uint8_t dec = rom_[j];
        if ((dec == 0x4A || dec == 0x5A) && rom_[j + 1] == 0x26 && j + 3 + int8_t(rom_[j + 2]) == i) {
            s.lap = uint8_t(s.lap + kCycles[dec] + kCycles[0x26]);
            s.ops = uint8_t(s.ops + 2);
            s.x = dec == 0x5A;
        } else {
            s = {};
        }
        spins_[i] = s;
    }
    return true;
}

void M68hc05::reset() {
    r_.a = r_.x = 0;
    r_.sp = 0xFF;
    r_.cc = CC_I;                                      // interrupts masked
    std::memset(ports_, 0, sizeof(ports_));          // all ports input
    std::memset(ddrs_, 0, sizeof(ddrs_));
    pllCtrl_ = 0; timerCtrl_ = 0; onesec_ = 0;
    pending_ = 0; waiting_ = false;
    illegal_ = false; illegalPc_ = 0; illegalOp_ = 0;
    cycles_ = 0; progTimerAcc_ = 0; onesecAcc_ = 0;
    progArmed_ = onesecArmed_ = false;
    r_.pc = read16(0x1FFE);                            // device_reset rm16
}

void M68hc05::setIrqLine(bool asserted) {
    if (asserted && !irqLine_) pending_ |= INT_IRQ;  // latch on assert edge
    irqLine_ = asserted;
    if (asserted) waiting_ = false;                  // WAIT/STOP wake even
}                                                    // with I set (HC05 UM)

// ── E1 on-chip bus (m68hc05e1.cpp:225-236 m68hc05e1_map) ───────────────
uint8_t M68hc05::read8(uint16_t addr) {
    addr &= 0x1FFF;
    // Instruction and extension-word fetches dominate the real Egret/Cuda
    // workload, and their PC normally lives in this fixed ROM window. Keep
    // the fallback map below for legal RAM execution, but do not make every
    // firmware byte cross the complete peripheral/RAM decoder first.
    if (addr >= 0x0F00) return rom_[addr - 0x0F00];
    if (addr <= 0x0002) {                            // ports (ports_r :107)
        settle();
        uint8_t in = readPort ? readPort(addr) : 0xFF;
        in &= uint8_t(~ddrs_[addr]);
        in |= ports_[addr] & ddrs_[addr];
        return in;
    }
    if (addr >= 0x0004 && addr <= 0x0006) return ddrs_[addr - 4];
    if (addr == 0x0007) return pllCtrl_;
    if (addr == 0x0008) return timerCtrl_;
    if (addr == 0x0009) return uint8_t((cycles_ / 4) & 0xFF);  // free-running
    if (addr == 0x0012) return onesec_;
    if (addr >= 0x0090 && addr <= 0x01FF) return ram_[addr];
    return 0;                                        // unmapped reads 0
}

void M68hc05::sendPort(int p, uint8_t data) {
    settle();
    if (writePort) writePort(p, data);
    portWrites++;
}

void M68hc05::write8(uint16_t addr, uint8_t v) {
    addr &= 0x1FFF;
    if (addr <= 0x0002) {                            // ports_w :117
        int p = addr;
        sendPort(p, uint8_t((v & ddrs_[p]) | (pullups_[p] & ~ddrs_[p])));
        ports_[p] = v;
        return;
    }
    if (addr >= 0x0004 && addr <= 0x0006) {          // ddrs_w :129
        int p = addr - 4;
        v &= uint8_t(~forcedIn_[p]);                 // cuda.cpp:146-152 tap
        sendPort(p, uint8_t((ports_[p] & v) | (pullups_[p] & ~v)));
        ddrs_[p] = v;
        ddrWrites++;
        return;
    }
    if (addr == 0x0007) {                            // pll_w :140 (rate-3 cheat)
        if ((v & 3) == 2) v |= 3;
        if (pllCtrl_ != v) { progArmed_ = true; progTimerAcc_ = 0; }
        pllCtrl_ = v;                                // :158 prog_timer adjust
        pllWrites++;
        return;
    }
    if (addr == 0x0008) {                            // timer_ctrl_w :171
        // Acking the flag WITHDRAWS a pending-but-untaken request (level
        // semantics: request = flag AND enable). m68hc05e1.cpp's
        // set_input_line(CLEAR_LINE) intends exactly this but the generic
        // m6805 base defeats it — its external-IRQ-pin latch (m6805.cpp
        // :541-546) never clears pending until taken. MAME's own detailed
        // HC05 model is the arbiter: m68hc05.cpp:313-318 clears
        // M68HC05_INT_TIMER from pending on flag ack. Keep this as-is
        // (MAME-parity audit #46, refuted 2026-08-06).
        if ((timerCtrl_ & 0x80) && !(v & 0x80)) { pending_ &= ~INT_TIMER; timerCtrl_ &= 0x7F; }
        else if ((timerCtrl_ & 0x40) && !(v & 0x40)) { pending_ &= ~INT_TIMER; timerCtrl_ &= 0xBF; }
        timerCtrl_ = uint8_t((timerCtrl_ & 0xC0) | (v & 0x3F));
        return;
    }
    if (addr == 0x0012) {                            // onesec_w :199
        // EVERY write re-arms the 1 Hz phase: the next seconds_tick lands
        // one second after this write (m68hc05e1.cpp:201, unconditional
        // m_timer->adjust(from_seconds(1), 0, from_seconds(1))). Arming
        // only once let the tick free-run from the first write instead
        // (MAME-parity audit #47).
        onesecArmed_ = true;
        onesecAcc_ = 0;
        if ((onesec_ & 0x40) && !(v & 0x40)) pending_ &= ~INT_CPI;
        onesec_ = v;
        return;
    }
    if (addr >= 0x0090 && addr <= 0x01FF) { ram_[addr] = v; return; }
    // ROM/unmapped writes drop.
}

// ── Interrupt entry (interrupt_vector :66-84, priority IRQ>TIMER>CPI) ──
void M68hc05::pushState(Regs& s) {
    push8(s, uint8_t(s.pc));                             // PCL
    push8(s, uint8_t(s.pc >> 8));                        // PCH
    push8(s, s.x);
    push8(s, s.a);
    // MAME-parity audit §2.10 (cosmetic, POM68K is MORE faithful — PIN,
    // 2026-08-06): the 6805 CCR is 5 bits wide and its top three bits read
    // as 1 on silicon (MC68HC05 family manual, CCR = 1 1 1 H I N Z C), so
    // the byte the interrupt sequence stacks has $E0 set. MAME pushes its
    // raw m_cc (m6805.cpp:554/561), whose bits 7-5 are whatever they were
    // initialised to — i.e. 0. Keep cc()'s `| 0xE0`. A future parity diff
    // must NOT "fix" this toward MAME: the stacked byte is what RTI pops
    // back and what a firmware that walks its own stack frame sees.
    push8(s, s.cc | 0xE0 /* 111HINZC */);
}

// Returns the cycles the interrupt sequence burned, 0 if none was taken.
// A real 6805 charges 11 cycles for the push + vector fetch (MAME
// m6805.cpp:541-573, `m_icount -= 11`) and then fetches the handler's first
// opcode in the same execute_run iteration. This cost used to be suppressed
// after it exposed a Cuda/VIA scheduling-phase bug on the Macintosh TV. The
// transport now advances from event deadlines instead of a coarse fixed
// peripheral batch, so the hardware cost is both affordable and stable.
int M68hc05::serviceInterrupts() {
    if (!pending_) return 0;
    if (r_.cc & CC_I) return 0;
    pushState(r_);
    r_.cc |= CC_I;
    if (pending_ & INT_IRQ)        { pending_ &= ~INT_IRQ;   r_.pc = read16(0x1FFA); }
    else if (pending_ & INT_TIMER) { pending_ &= ~INT_TIMER; r_.pc = read16(0x1FF8); }
    else                           { pending_ &= ~INT_CPI;   r_.pc = read16(0x1FF6); }
    waiting_ = false;
    return 11;                       // M6805 interrupt entry cost (m6805.cpp:570)
}

// ── RMW group ($30 dir / $40 A / $50 X / $60 ix1 / $70 ix) ─────────────
inline uint8_t M68hc05::aluRmw(Regs& s, int op, uint8_t v) {
    uint8_t r = v;
    switch (op) {
        case 0x0:                                    // NEG
            r = uint8_t(-v);
            s.cc = uint8_t((s.cc & ~CC_C) | (v ? CC_C : 0));
            s.setNZ(r);
            break;
        case 0x3: r = uint8_t(~v); s.cc |= CC_C; s.setNZ(r); break;      // COM
        case 0x4:                                    // LSR
            s.cc = uint8_t((s.cc & ~CC_C) | (v & 1));
            r = v >> 1; s.setNZ(r);
            break;
        case 0x6: {                                  // ROR
            uint8_t cin = uint8_t((s.cc & CC_C) << 7);
            s.cc = uint8_t((s.cc & ~CC_C) | (v & 1));
            r = uint8_t((v >> 1) | cin); s.setNZ(r);
            break;
        }
        case 0x7:                                    // ASR
            s.cc = uint8_t((s.cc & ~CC_C) | (v & 1));
            r = uint8_t((v >> 1) | (v & 0x80)); s.setNZ(r);
            break;
        case 0x8:                                    // LSL/ASL
            s.cc = uint8_t((s.cc & ~CC_C) | (v >> 7));
            r = uint8_t(v << 1); s.setNZ(r);
            break;
        case 0x9: {                                  // ROL
            uint8_t cin = s.cc & CC_C;
            s.cc = uint8_t((s.cc & ~CC_C) | (v >> 7));
            r = uint8_t((v << 1) | cin); s.setNZ(r);
            break;
        }
        case 0xA: r = uint8_t(v - 1); s.setNZ(r); break;                // DEC
        case 0xC: r = uint8_t(v + 1); s.setNZ(r); break;                // INC
        case 0xD: s.setNZ(v); break;                                    // TST
        case 0xF: r = 0; s.cc = uint8_t((s.cc & ~CC_N) | CC_Z); break;  // CLR
        default: break;                              // holes guarded by kCycles
    }
    return r;
}

// ── ALU group ($A0-$FF): op = low nibble ───────────────────────────────
inline void M68hc05::aluOp(Regs& s, int op, uint16_t ea, bool imm) {
    // STA/STX/JMP/JSR write or jump; everything else reads the operand.
    switch (op) {
        case 0x7:                                    // STA
            store(ea, s.a); s.setNZ(s.a); return;
        case 0xF:                                    // STX
            store(ea, s.x); s.setNZ(s.x); return;
        case 0xC: s.pc = ea & 0x1FFF; return;         // JMP
        case 0xD:                                    // JSR
            push8(s, uint8_t(s.pc));
            push8(s, uint8_t(s.pc >> 8));
            s.pc = ea & 0x1FFF;
            return;
        default: break;
    }
    uint8_t m = imm ? uint8_t(ea) : load(ea);
    switch (op) {
        case 0x0: {                                  // SUB
            int r = s.a - m;
            s.cc = uint8_t((s.cc & ~CC_C) | (r & 0x100 ? CC_C : 0));
            s.a = uint8_t(r); s.setNZ(s.a);
            break;
        }
        case 0x1: {                                  // CMP
            int r = s.a - m;
            s.cc = uint8_t((s.cc & ~CC_C) | (r & 0x100 ? CC_C : 0));
            s.setNZ(uint8_t(r));
            break;
        }
        case 0x2: {                                  // SBC
            int r = s.a - m - (s.cc & CC_C);
            s.cc = uint8_t((s.cc & ~CC_C) | (r & 0x100 ? CC_C : 0));
            s.a = uint8_t(r); s.setNZ(s.a);
            break;
        }
        case 0x3: {                                  // CPX
            int r = s.x - m;
            s.cc = uint8_t((s.cc & ~CC_C) | (r & 0x100 ? CC_C : 0));
            s.setNZ(uint8_t(r));
            break;
        }
        case 0x4: s.a &= m; s.setNZ(s.a); break;         // AND
        case 0x5: s.setNZ(uint8_t(s.a & m)); break;     // BIT
        case 0x6: s.a = m; s.setNZ(s.a); break;          // LDA
        case 0x8: s.a ^= m; s.setNZ(s.a); break;         // EOR
        case 0x9: {                                  // ADC
            int c = s.cc & CC_C;
            int r = s.a + m + c;
            s.cc = uint8_t((s.cc & ~(CC_H | CC_C))
                          | (((s.a & 0xF) + (m & 0xF) + c) > 0xF ? CC_H : 0)
                          | (r > 0xFF ? CC_C : 0));
            s.a = uint8_t(r); s.setNZ(s.a);
            break;
        }
        case 0xA: s.a |= m; s.setNZ(s.a); break;         // ORA
        case 0xB: {                                  // ADD
            int r = s.a + m;
            s.cc = uint8_t((s.cc & ~(CC_H | CC_C))
                          | (((s.a & 0xF) + (m & 0xF)) > 0xF ? CC_H : 0)
                          | (r > 0xFF ? CC_C : 0));
            s.a = uint8_t(r); s.setNZ(s.a);
            break;
        }
        case 0xE: s.x = m; s.setNZ(s.x); break;          // LDX
        default: break;
    }
}

template <uint8_t op> inline int M68hc05::exec(Regs& s) {
    constexpr int cyc = kCycles[op];
    if constexpr (cyc == 0) {                                // undefined opcode
        // MAME-parity audit §2.10 (cosmetic, DOCUMENT-SKIP 2026-08-06):
        // MAME's `illegal` handler (m6805.cpp:587-590, dispatched from the
        // s_hmos/s_cmos tables) only logerrors and falls through to the next
        // opcode. POM68K latches instead: run() short-circuits while
        // illegal_ is set, freezing the MCU at the offending PC/opcode. That
        // is a debugging aid and it is load-bearing — a 6805 that fetches an
        // undefined opcode has lost its PC, and "continue quietly" turns a
        // one-line diagnostic into an MCU wandering through PRAM with the
        // host handshake half-open. It is also unreachable on the shipped
        // firmware: m68hc05_test asserts !illegal() over the whole Cuda
        // 2.37 boot, and egret_lle_test/cuda_lle_test do the same.
        // Additionally covered by the ABSOLUTE rule on this file — halting
        // vs continuing changes the MCU's instruction rate, and a 2 % shift
        // deadlocks the Mac TV (`pom68k-mactv-gate-broken`).
        // Reopening condition: a firmware dump that legitimately executes an
        // undefined opcode (some 6805 masks alias them onto real ones).
        illegal_ = true;
        illegalPc_ = uint16_t((s.pc - 1) & 0x1FFF);
        illegalOp_ = op;
        return 2;
    }
    constexpr int hi = op >> 4, lo = op & 0xF;

    switch (hi) {
        case 0x0: {                                  // BRSET/BRCLR n,dir,rel
            int bit = lo >> 1;
            uint8_t m = load(fetch8(s));
            int8_t rel = int8_t(fetch8(s));
            bool set = (m >> bit) & 1;
            s.cc = uint8_t((s.cc & ~CC_C) | (set ? CC_C : 0));  // C ← bit
            bool take = (lo & 1) ? !set : set;
            if (take) s.pc = uint16_t((s.pc + rel) & 0x1FFF);
            break;
        }
        case 0x1: {                                  // BSET/BCLR n,dir
            int bit = lo >> 1;
            uint16_t ea = fetch8(s);
            uint8_t m = load(ea);
            if (lo & 1) m &= uint8_t(~(1u << bit));
            else        m |= uint8_t(1u << bit);
            store(ea, m);
            break;
        }
        case 0x2: {                                  // Bcc rel
            int8_t rel = int8_t(fetch8(s));
            const bool C = s.cc & CC_C, Z = s.cc & CC_Z, N = s.cc & CC_N;
            const bool H = s.cc & CC_H, I = s.cc & CC_I;
            bool take = false;
            switch (lo) {
                case 0x0: take = true; break;                   // BRA
                case 0x1: take = false; break;                  // BRN
                case 0x2: take = !(C || Z); break;              // BHI
                case 0x3: take = C || Z; break;                 // BLS
                case 0x4: take = !C; break;                     // BCC
                case 0x5: take = C; break;                      // BCS
                case 0x6: take = !Z; break;                     // BNE
                case 0x7: take = Z; break;                      // BEQ
                case 0x8: take = !H; break;                     // BHCC
                case 0x9: take = H; break;                      // BHCS
                case 0xA: take = !N; break;                     // BPL
                case 0xB: take = N; break;                      // BMI
                case 0xC: take = !I; break;                     // BMC
                case 0xD: take = I; break;                      // BMS
                case 0xE: take = irqLine_; break;               // BIL (/IRQ low)
                case 0xF: take = !irqLine_; break;              // BIH
            }
            if (take) s.pc = uint16_t((s.pc + rel) & 0x1FFF);
            break;
        }
        case 0x3: {                                  // RMW dir
            uint16_t ea = fetch8(s);
            uint8_t r = aluRmw(s, lo, load(ea));
            if (lo != 0xD) store(ea, r);            // TST doesn't write back
            break;
        }
        case 0x4:                                    // RMW A / MUL
            if (op == 0x42) {                        // MUL: X:A = X × A
                uint16_t r = uint16_t(s.x) * s.a;
                s.x = uint8_t(r >> 8);
                s.a = uint8_t(r);
                s.cc &= uint8_t(~(CC_H | CC_C));
            } else {
                s.a = aluRmw(s, lo, s.a);
            }
            break;
        case 0x5: s.x = aluRmw(s, lo, s.x); break;        // RMW X
        case 0x6: {                                  // RMW ix1
            uint16_t ea = uint16_t((s.x + fetch8(s)) & 0x1FFF);
            uint8_t r = aluRmw(s, lo, load(ea));
            if (lo != 0xD) store(ea, r);
            break;
        }
        case 0x7: {                                  // RMW ix
            uint16_t ea = s.x;
            uint8_t r = aluRmw(s, lo, load(ea));
            if (lo != 0xD) store(ea, r);
            break;
        }
        case 0x8:
            switch (op) {
                case 0x80:                           // RTI
                    s.cc = pop8(s);
                    s.a = pop8(s);
                    s.x = pop8(s);
                    s.pc = uint16_t(pop8(s) << 8);
                    s.pc = uint16_t((s.pc | pop8(s)) & 0x1FFF);
                    break;
                case 0x81:                           // RTS
                    s.pc = uint16_t(pop8(s) << 8);
                    s.pc = uint16_t((s.pc | pop8(s)) & 0x1FFF);
                    break;
                case 0x83:                           // SWI
                    pushState(s);
                    s.cc |= CC_I;
                    s.pc = read16(0x1FFC);
                    break;
                // MAME-parity audit §2.10 (POM68K is MORE than MAME — PIN,
                // 2026-08-06): MAME's `stop`/`wait` handlers are
                // `fatalerror("unimplemented")` (6805ops.hxx:527-539), so
                // there is nothing to be in parity WITH. POM68K implements
                // both as the WAIT state: I cleared, core idle, on-chip
                // timers still running. STOP would additionally gate the
                // oscillator (timers frozen); approximating it as WAIT is
                // the conservative direction — a firmware that STOPs still
                // gets woken by its timer instead of hanging forever.
                case 0x8E:                           // STOP (clears I, sleeps)
                case 0x8F:                           // WAIT
                    s.cc &= uint8_t(~CC_I);
                    waiting_ = true;
                    break;
                default: break;
            }
            break;
        case 0x9:
            switch (op) {
                case 0x97: s.x = s.a; break;                      // TAX
                case 0x98: s.cc &= uint8_t(~CC_C); break;        // CLC
                case 0x99: s.cc |= CC_C; break;                  // SEC
                case 0x9A: s.cc &= uint8_t(~CC_I); break;        // CLI
                case 0x9B: s.cc |= CC_I; break;                  // SEI
                case 0x9C: s.sp = 0xFF; break;                   // RSP
                case 0x9D: break;                               // NOP
                case 0x9F: s.a = s.x; break;                      // TXA
                default: break;                                 // holes
            }
            break;
        case 0xA:                                    // ALU imm / BSR
            if (op == 0xAD) {                        // BSR rel
                int8_t rel = int8_t(fetch8(s));
                push8(s, uint8_t(s.pc));
                push8(s, uint8_t(s.pc >> 8));
                s.pc = uint16_t((s.pc + rel) & 0x1FFF);
            } else {
                aluOp(s, lo, fetch8(s), true);
            }
            break;
        case 0xB: aluOp(s, lo, fetch8(s), false); break;             // dir
        case 0xC: aluOp(s, lo, fetch16(s), false); break;            // ext
        case 0xD: aluOp(s, lo, uint16_t(s.x + fetch16(s)), false); break;  // ix2
        case 0xE: aluOp(s, lo, uint16_t(s.x + fetch8(s)), false); break;   // ix1
        case 0xF: aluOp(s, lo, s.x, false); break;                   // ix
    }
    return cyc;
}

int M68hc05::execOne(Regs& s) {
    const uint8_t op = fetch8(s);
#define POM_4(n)  case n: return exec<n>(s); case n + 1: return exec<n + 1>(s); \
                  case n + 2: return exec<n + 2>(s); case n + 3: return exec<n + 3>(s);
#define POM_16(n) POM_4(n) POM_4(n + 4) POM_4(n + 8) POM_4(n + 12)
#define POM_64(n) POM_16(n) POM_16(n + 16) POM_16(n + 32) POM_16(n + 48)
    switch (op) { POM_64(0) POM_64(64) POM_64(128) POM_64(192) }
#undef POM_64
#undef POM_16
#undef POM_4
    return 2;
}

// ── Run-ahead admission ────────────────────────────────────────────────
// Everything this MCU exchanges with the outside goes through its ports
// and their DDRs ($0000-$0006: readPort/sendPort) or the /IRQ pin. The PLL
// and the two timers ($0007-$0012) are clocked by the instruction stream
// itself, so they are as internal as RAM. An instruction whose only memory
// operand lies above $0006, and which does not sample /IRQ (BIL/BIH),
// computes from MCU state alone: executing it early changes nothing any
// other device can see, and the next port access still happens on the same
// MCU cycle. The effective address is formed exactly as execOne() forms
// it. An interrupt about to be taken is judged on the first instruction of
// its handler, which run() executes in the same step (entry leaves X
// untouched). Conservative refusals: an instruction outside the ROM
// window and an undefined opcode.
// Contract: the integrator does not drive /IRQ while run-ahead is on (no
// Egret or Cuda board wires it).
// Gate: tests/m68hc05_runahead_test.cpp.
// The verdict for the instruction at `pc` as far as the ROM alone decides it.
int M68hc05::classify(unsigned pc, uint16_t* xoff) const {
    *xoff = 0;
    if (pc < 0x0F00 || pc > 0x1FFD) return External;
    const uint8_t* p = &rom_[pc - 0x0F00];
    const uint8_t op = p[0], hi = op >> 4, lo = op & 0xF;
    if (kCycles[op] == 0) return External;
    // The operand is only read: a bit test, TST, and of $B0-$FF all but the
    // stores and the jumps (refused below $0007, where no code lies)
    const bool loads = hi == 0x0 || (lo == 0xD && hi >= 0x3 && hi <= 0x7) ||
                       (hi >= 0xB && lo != 0x7 && lo != 0xF && lo != 0xC && lo != 0xD);
    auto fixed = [loads](unsigned ea) {
        ea &= 0x1FFF;
        return ea >= 0x0090 ? Internal : ea > 0x0006 ? OnChip : loads ? LoadsPort : External;
    };
    const int atX = loads ? LoadsAtX : StoresAtX;
    switch (hi) {
        case 0x0: case 0x1: case 0x3: case 0xB:      // dir
            return fixed(p[1]);
        case 0x2: return lo < 0xE ? Internal : External;   // BIL/BIH sample /IRQ
        case 0x6: case 0xE: *xoff = p[1]; return atX;      // ix1
        case 0x7: case 0xF: return atX;                    // ix
        case 0xC: return fixed(unsigned(p[1]) << 8 | p[2]);          // ext
        case 0xD:                                    // ix2
            *xoff = uint16_t(unsigned(p[1]) << 8 | p[2]); return atX;
        default: return Internal;                    // inherent, imm, stack
    }
}

// With Reads, a port read is allowed too: nothing but the levels must hold.
template <bool Reads> bool M68hc05::nextAllows() const {
    unsigned pc = r_.pc & 0x1FFF;
    if (pending_ || waiting_) [[unlikely]] {
        const bool taken = pending_ && !(r_.cc & CC_I);
        if (waiting_ && !taken) return true;         // idle step
        if (taken) {                                 // serviceInterrupts()
            const unsigned vec = (pending_ & INT_IRQ) ? 0x1FFA
                               : (pending_ & INT_TIMER) ? 0x1FF8 : 0x1FF6;
            pc = (unsigned(rom_[vec - 0x0F00]) << 8 | rom_[vec + 1 - 0x0F00]) & 0x1FFF;
        }
    }
    if (pc < 0x0F00) return false;
    const unsigned i = pc - 0x0F00;
    const uint8_t c = aheadClass_[i];
    if (c < StoresAtX) return c != External;
    if (Reads && c >= LoadsPort) return true;
    return c != LoadsPort && ((unsigned(r_.x) + aheadXoff_[i]) & 0x1FFF) > 0x0006;
}

bool M68hc05::nextWritesNoPort() const { return romLoaded_ && !illegal_ && nextAllows<true>(); }

// The laps of a delay loop that branch back, as many as leave run() where one
// instruction at a time would have it: `room` cycles at most, no timer's flag
// among them. The registers, flags and counters are those of the lap's end.
int M68hc05::spin(int room) {
    const Spin s = spins_[r_.pc - 0x0F00];
    uint8_t& count = s.x ? r_.x : r_.a;
    int64_t laps = std::min<int64_t>((count ? count : 256) - 1, room / s.lap);
    if (progArmed_) laps = std::min(laps, (511 - progTimerAcc_) / s.lap);
    if (onesecArmed_) laps = std::min(laps, (kSecond - 1 - onesecAcc_) / s.lap);
    if (laps <= 0) return 0;
    const int cyc = int(laps) * s.lap;
    count = uint8_t(count - laps);
    r_.setNZ(count);
    instructions += long(laps) * s.ops;
    cycles_ += cyc;
    if (progArmed_) progTimerAcc_ += cyc;
    if (onesecArmed_) onesecAcc_ += cyc;
    if (onCycles) owed_ += cyc;
    return cyc;
}

// Shaped like MAME's execute_run (m6805.cpp:167-183): the interrupt sequence
// PRECEDES an instruction, it never replaces one — taking a vector and then
// falling straight through to the next opcode fetch in the same iteration.
// (Letting it consume the iteration instead costs the MCU one instruction per
// interrupt.) An undefined opcode leaves the clocks where they were.
inline int M68hc05::step() {
    int cyc = serviceInterrupts();
    if (waiting_) {
        cyc += 4;                                    // idle in WAIT/STOP
    } else {
        cyc += execOne(r_);
        if (illegal_) return cyc;
        instructions++;
    }
    clock(cyc);
    return cyc;
}

inline void M68hc05::clock(int cyc) {
    cycles_ += cyc;

    // Programmable timer: overflow flag every 512 cycles (clock/1024 Hz
    // at 2 clocks per cycle — m68hc05e1.cpp pll_w/timer_tick). TOF sets
    // bit 7; interrupt when enabled (bit 5). Armed by the first pll_w
    // like MAME's m_prog_timer->adjust — it does NOT free-run.
    if (progArmed_) {
        progTimerAcc_ += cyc;
        while (progTimerAcc_ >= 512) {
            progTimerAcc_ -= 512;
            timerCtrl_ |= 0x80;
            if (timerCtrl_ & 0x20) { pending_ |= INT_TIMER; waiting_ = false; }
        }
    }
    // One-second timer (seconds_tick): flag bit 6, CPI int if bit 4.
    // Armed by the first onesec_w; cyclesPerSecond = pllClock/2.
    if (onesecArmed_) {
        // The integrator clocks this core at a FIXED 2.097152 MHz
        // (CudaLle::kMcuHz) and the programmable timer above
        // assumes the same, so deriving the one-second period from the PLL
        // selector was the only place with a different clock model: with
        // rate 0/1 the CPI heartbeat fired 8x/4x per second and the guest
        // RTC ran that much fast. MAME arms this timer from wall time and
        // scales only the prog timer.
        onesecAcc_ += cyc;
        if (onesecAcc_ >= kSecond) {
            onesecAcc_ -= kSecond;
            onesec_ |= 0x40;
            if (onesec_ & 0x10) { pending_ |= INT_CPI; waiting_ = false; }
        }
    }
}

int M68hc05::run(int budget) {
    if (!romLoaded_ || illegal_) return budget > 0 ? budget : 0;
    int used = 0;
    // Past the budget, only internal instructions, and only while the core
    // stands less than runAhead_ cycles ahead: the state reached at a given
    // budget total is then the same however the caller sliced it, provided
    // the caller also calls with a budget its debt already covers.
    while (used < budget ||
           (used - budget < runAhead_ && nextIsInternal())) {
        if (canSpin())
            if (const int cyc = spin(budget + runAhead_ - 1 - used)) { used += cyc; continue; }
        const int cyc = step();
        used += cyc;
        if (illegal_) break;
        if (onCycles) {                  // slaved wire advances per instr
            owed_ += cyc;
            if (!cyclesMayWait) settle();
        }
    }
    settle();
    return used;
}

// Nine tenths of what the microcontroller runs goes through here: the firmware
// waiting for the host. With no interrupt pending, the next timer event known
// and no on-chip register touched, an instruction is its registers, RAM and
// the levels of a port; the clocks follow for the lot.
int M68hc05::foresee(int cap) {
    if (!romLoaded_ || illegal_) return 0;
    int used = 0;
    while (used < cap) {
        int64_t room = pending_ || waiting_ ? 0 : cap - used;
        if (progArmed_) room = std::min(room, 512 - progTimerAcc_);
        if (onesecArmed_) room = std::min(room, kSecond - onesecAcc_);
        Regs r = r_;
        int cyc = 0;
        long done = 0;
        while (cyc < room && r.pc >= 0x0F00) {
            const unsigned i = r.pc - 0x0F00;
            const uint8_t c = aheadClass_[i];
            if (c != Internal && c != LoadsPort &&
                !(c >= StoresAtX && ((unsigned(r.x) + aheadXoff_[i]) & 0x1FFF) >= 0x0090)) break;
            if (spins_[i].lap && room - cyc > spins_[i].lap) break;
            cyc += execOne(r);
            done++;
            if (waiting_) break;
        }
        if (cyc) {
            r_ = r;
            instructions += done;
            used += cyc;
            clock(cyc);
            continue;
        }
        if (!nextWritesNoPort()) break;
        if (canSpin()) cyc = spin(cap - used);
        owed_ = 0;
        used += cyc ? cyc : step();
    }
    return used;
}

namespace {
// visit() over plain memory
template <bool Out> struct Plain {
    static constexpr bool loading = !Out;
    std::conditional_t<Out, uint8_t, const uint8_t>* p;
    template <class... T> void operator()(T&... v) { (one(v), ...); }
    template <class T> void one(T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        if constexpr (Out) std::memcpy(p, &v, sizeof v);
        else std::memcpy(&v, p, sizeof v);
        p += sizeof v;
    }
};
}

void M68hc05::mark(Mark& m) {
    Plain<true> ar{m.bytes};
    visit(ar);
    assert(size_t(ar.p - m.bytes) <= sizeof m.bytes);
}
void M68hc05::rewind(const Mark& m) { Plain<false> ar{m.bytes}; visit(ar); }
