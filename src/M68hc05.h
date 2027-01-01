// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Motorola 68HC05E1 MCU core (Egret/Cuda firmware LLE, step 10 / #3) ──
// An 8-bit M68HC05 interpreter with the E1's on-chip peripherals, built to
// run the REAL Cuda firmware dumps under roms/cuda/ (341S0417 = Cuda 2.35,
// 341S0788 = 2.37, 341S0060 = 2.40 — 0x1100 bytes each, mapped at $0F00).
// Oracle: MAME src/devices/cpu/m6805/m6805.cpp (s_hc_cycles table,
// SP mask $FF floor $C0, 13-bit space) + m68hc05e1.cpp (memory map
// :225-236, port/DDR/pullup semantics :103-133, PLL :135-165, timer
// :167-227, vectors: reset $1FFE, IRQ $1FFA, TIMER $1FF8, CPI $1FF6,
// priority IRQ > TIMER > CPI per interrupt_vector :66-84) and
// mame/apple/cuda.cpp for the port wiring the integrator provides.
//
// Standalone by design (blueprint step 1, TODO): the machine wiring
// (VIA shim on PB, AdbLine on PA6, POM68K_CUDA_LLE flag) is step 2+.
// Gate: tests/m68hc05_test.cpp — executes the real reset vector.

#pragma once
#include "SaveState.h"
#include <cstdint>
#include <functional>
#include <vector>

class M68hc05 {
public:
    // Port callbacks (port 0 = A, 1 = B, 2 = C). read returns the INPUT
    // levels on the pins; the core applies DDR/pullup mixing like MAME
    // ports_r/ports_w. Unset callbacks read as all-ones (pulled up).
    std::function<uint8_t(int)> readPort;
    std::function<void(int, uint8_t)> writePort;
    // Fires inside run() after every instruction (and every WAIT idle
    // step) with the cycles just consumed. This is the event-driven-wire
    // hook (TODO step 6): the integrator slaves a wire time domain (the
    // ADB line) to the MCU's own cycle counter, so the firmware's
    // bit-banged receive loop sees line edges at exact instruction
    // boundaries instead of a wire frozen for the whole run() batch.
    std::function<void(int)> onCycles;
    // While the integrator keeps this set, onCycles() may be given the cycles
    // of several instructions at once, always before the next port access and
    // before run() returns: for a listener that only counts them (the ADB line
    // when no device is sending). The firmware's delay loops are then taken
    // several laps at a time. Not serialized.
    bool cyclesMayWait = false;
    void setPullups(int port, uint8_t mask) { pullups_[port & 3] = mask; }
    // Bits forced to stay INPUTS whatever the firmware writes to the DDR.
    // The real Cuda is a lightly customized E1: PFW (PA0) is always an
    // input — MAME installs a write tap for it (cuda.cpp:146-152); without
    // it the firmware drives PFW low, reads "power failing" back and parks
    // the machine in its shutdown path.
    void setForcedInputs(int port, uint8_t mask) { forcedIn_[port & 3] = mask; }

    bool loadRom(const std::vector<uint8_t>& data);  // 0x1100 bytes @ $0F00
    void reset();                                    // PC ← [$1FFE]

    // Execute up to `budget` MCU cycles (2 MCU clocks each on a real E1);
    // returns the cycles actually consumed. Runs the programmable timer
    // (overflow every 512 cycles — clock/1024 Hz at 2 clocks/cycle) and
    // the one-second timer alongside the instruction stream.
    int run(int budget);

    // Run-ahead of internal instructions (see run() and nextIsInternal()).
    // 0 = off: run() stops at the first instruction boundary at or past
    // the budget, as a standalone core does. With a cap, run() goes on
    // through instructions that touch neither a port nor an on-chip
    // register, until one that does or until it stands `cap` cycles past
    // the budget. Board wiring, not machine state: not serialized.
    void setRunAhead(int capCycles) { runAhead_ = capCycles; }

    // ── Foresight (CudaLle::speculate()) ──
    // Reading a port has no effect outside this core; writing one has. So
    // everything up to the next port or DDR write can be worked out at once,
    // provided the levels read hold until then, and taken back if they do not.
    // foresee() runs on until the next instruction that would write a port, or
    // `cap` cycles: the cycles it took, told to nobody (onCycles() is the
    // caller's to settle). mark() and rewind() keep and restore the machine
    // state, which is what visit() lists.
    struct Mark { uint8_t bytes[0x200 + 0x100]; };
    void mark(Mark& m);
    void rewind(const Mark& m);
    int foresee(int cap);
    bool nextWritesNoPort() const;

    void setIrqLine(bool asserted);                  // external /IRQ ($1FFA)

    // ── Debug / gate accessors ──
    uint16_t pc() const { return r_.pc; }
    uint8_t a() const { return r_.a; }
    uint8_t x() const { return r_.x; }
    uint8_t sp() const { return r_.sp; }
    uint8_t cc() const { return r_.cc | 0xE0; }
    bool waiting() const { return waiting_; }
    bool illegal() const { return illegal_; }        // hit an undefined opcode
    uint16_t illegalPc() const { return illegalPc_; }
    uint8_t illegalOp() const { return illegalOp_; }
    uint8_t ddr(int p) const { return ddrs_[p & 3]; }
    uint8_t portLatch(int p) const { return ports_[p & 3]; }
    uint8_t pll() const { return pllCtrl_; }
    int64_t cycleCount() const { return cycles_; }   // total cycles run
    uint8_t ramByte(int off) const { return ram_[off & 0x1FF]; }
    // Integrator poke (MAME cuda.cpp pc_w: PRAM is installed into the E1's
    // internal RAM once the firmware releases the host reset).
    void setRamByte(int off, uint8_t v) { ram_[off & 0x1FF] = v; }
    long portWrites = 0, ddrWrites = 0, pllWrites = 0;   // gate counters
    long instructions = 0;

    // ── Save states (SaveState.h) ───────────────────────────────────────
    // Two things here are load-bearing beyond the obvious registers.
    //
    // `ram_` holds the PRAM: MAME's cuda.cpp pc_w installs it into the E1's
    // internal RAM, so the guest's parameter RAM lives inside this MCU. Lose
    // it and a restored machine forgets its clock, its startup disk and its
    // monitor settings.
    //
    // `cycles_` and the two timer accumulators fix the MCU's PHASE against
    // the host VIA. That phase is not a free parameter: a ~2 % shift in MCU
    // instruction rate is enough to deadlock the Cuda↔VIA bit-bang transport
    // (the Mac TV regression, CHANGELOG 2026-07-27 / CudaLle.cpp:20-28). A
    // restore that re-based the MCU clock would reproduce that class of hang
    // at random, so the counters travel verbatim.
    //
    // Out of the chunk: `rom_`/`romLoaded_` (the firmware dump is identity,
    // reloaded by the machine) and `pullups_`/`forcedIn_` (board wiring the
    // integrator installs at construction).
    template <class Ar> void visit(Ar& ar) {
        ar(r_.pc, r_.a, r_.x, r_.sp, r_.cc, ram_,
           ports_, ddrs_, pllCtrl_, timerCtrl_, onesec_,
           cycles_, progArmed_, onesecArmed_, progTimerAcc_, onesecAcc_,
           pending_, irqLine_, waiting_, illegal_, illegalPc_, illegalOp_,
           portWrites, ddrWrites, pllWrites, instructions);
    }

private:
    // CCR bits (M6805: CC = 111HINZC).
    enum { CC_H = 0x10, CC_I = 0x08, CC_N = 0x04, CC_Z = 0x02, CC_C = 0x01 };
    enum { INT_IRQ = 0x01, INT_TIMER = 0x02, INT_CPI = 0x04 };

    struct Regs {
        uint16_t pc = 0;
        uint8_t a = 0, x = 0, sp = 0xFF, cc = CC_I;
        void setNZ(uint8_t v) { cc = uint8_t((cc & ~(CC_N | CC_Z)) | (v & 0x80 ? CC_N : 0) | (v ? 0 : CC_Z)); }
    };


    // The registers go by reference, apart from the rest: foresee() keeps them
    // in the host's.
    uint8_t read8(uint16_t addr);
    void write8(uint16_t addr, uint8_t v);
    uint8_t load(uint16_t addr) {
        addr &= 0x1FFF;
        if (addr >= 0x0F00) return rom_[addr - 0x0F00];
        if (addr >= 0x0090 && addr <= 0x01FF) return ram_[addr];
        return read8(addr);
    }
    void store(uint16_t addr, uint8_t v) {
        addr &= 0x1FFF;
        if (addr >= 0x0090 && addr <= 0x01FF) ram_[addr] = v;
        else write8(addr, v);
    }
    uint16_t read16(uint16_t addr) { return uint16_t(read8(addr) << 8) | read8(addr + 1); }

    uint8_t fetch8(Regs& r) { uint8_t v = load(r.pc); r.pc = (r.pc + 1) & 0x1FFF; return v; }
    uint16_t fetch16(Regs& r) { uint16_t v = fetch8(r); return uint16_t((v << 8) | fetch8(r)); }

    void push8(Regs& r, uint8_t v) { ram_[0x00C0 | (r.sp & 0x3F)] = v; r.sp--; }
    uint8_t pop8(Regs& r) { r.sp++; return ram_[0x00C0 | (r.sp & 0x3F)]; }
    void pushState(Regs& r);                         // PCL,PCH,X,A,CC
    int  serviceInterrupts();                        // → cycles burned (11 / 0)

    static uint8_t aluRmw(Regs& r, int op, uint8_t v);          // NEG..CLR group
    void aluOp(Regs& r, int op, uint16_t ea, bool imm);         // SUB..STX group
    int execOne(Regs& r);                            // one instruction → cycles
    int step();                                      // interrupt, instruction, timers
    void clock(int cyc);                             // the timers' part
    bool canSpin() const {
        return cyclesMayWait && r_.pc >= 0x0F00 && spins_[r_.pc - 0x0F00].lap && !waiting_ && (!pending_ || (r_.cc & CC_I));
    }
    enum Class : uint8_t {
        External,                                    // or refused
        Internal,                                    // registers, RAM and ROM
        OnChip,                                      // internal too: a timer, the PLL
        StoresAtX,                                   // internal iff (X + xoff) is above $0006
        LoadsPort,
        LoadsAtX,                                    // as StoresAtX; below, it reads a port
    };
    template <bool Reads> bool nextAllows() const;
    bool nextIsInternal() const { return nextAllows<false>(); }   // run-ahead admission
    int classify(unsigned pc, uint16_t* xoff) const; // their per-ROM-byte half

    void sendPort(int p, uint8_t data);              // DDR/pullup mix out

    // Registers.
    Regs r_;

    // Memory: E1 map — RAM $0090-$01FF (stack $C0-$FF), ROM $0F00-$1FFF.
    uint8_t ram_[0x200] = {};
    uint8_t rom_[0x1100] = {};
    bool romLoaded_ = false;

    // On-chip peripherals (m68hc05e1.cpp).
    uint8_t ports_[4] = {}, ddrs_[4] = {}, pullups_[4] = {}, forcedIn_[4] = {};
    uint8_t pllCtrl_ = 0;
    uint8_t timerCtrl_ = 0;
    uint8_t onesec_ = 0;
    int64_t cycles_ = 0;                             // total cycles (timer ctr)
    // MAME arms the programmable timer only in pll_w (m68hc05e1.cpp:158)
    // and the one-second timer only in onesec_w (:201, which re-arms the
    // 1 Hz phase on EVERY write) — neither free-runs from reset. Letting
    // them free-run skewed the firmware's timekeeping into a catch-up
    // freeze ~4.7 s into the Q605 boot.
    bool progArmed_ = false, onesecArmed_ = false;
    int64_t progTimerAcc_ = 0;                       // → overflow per 512 cyc
    int64_t onesecAcc_ = 0;

    // Interrupts / execution state.
    uint8_t pending_ = 0;
    bool irqLine_ = false;
    bool waiting_ = false;                           // WAIT/STOP until int
    bool illegal_ = false;
    uint16_t illegalPc_ = 0;
    uint8_t illegalOp_ = 0;

    int owed_ = 0;                                   // cycles onCycles() waits for
    void settle() { if (owed_) { const int c = owed_; owed_ = 0; onCycles(c); } }
    // A delay loop whose first instruction is here (NOPs, DECA or DECX, BNE
    // back): its lap in cycles (0: none), its instructions, on X
    struct Spin { uint8_t lap = 0, ops = 0; bool x = false; };
    Spin spins_[0x1100];
    int spin(int room);                              // laps taken at once → cycles

    int runAhead_ = 0;                               // setRunAhead
    uint8_t aheadClass_[0x1100] = {};                // classify(), by ROM offset
    uint16_t aheadXoff_[0x1100] = {};

    template <uint8_t op> int exec(Regs& s);
};
