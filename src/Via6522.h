// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── VIA 6522 ──
// Rockwell/Synertek 6522 as wired in the Mac Plus: port A drives overlay
// (PA4), screen buffer select (PA6), sound volume; port B drives RTC lines,
// sound enable; CA1 = vblank (60.15 Hz), CA2 = one-second RTC tick.
// M3 scope: register file + IFR/IER logic + port latches. Timers T1/T2 and
// the shift register land with the real-ROM boot milestone (M4).
// Source of truth: Guide to the Macintosh Family Hardware; MAME mac.cpp.
// Gate: tests/cpu_smoke.cpp (overlay switch via ORA write).

#pragma once
#include "DeviceSnapshot.h"
#include "SaveState.h"
#include <algorithm>
#include <cstdint>
#include <functional>

class Via6522 {
public:
    void configureTrace(bool trace) { trace_ = trace; }
    // 6522 register indices (addr bits 12..9 on the Mac)
    enum Reg { ORB = 0, ORA = 1, DDRB = 2, DDRA = 3,
               T1CL = 4, T1CH = 5, T1LL = 6, T1LH = 7,
               T2CL = 8, T2CH = 9, SR = 10, ACR = 11, PCR = 12,
               IFR = 13, IER = 14, ORA_NH = 15 };

    // IFR/IER bits
    enum Irq { CA2 = 0x01, CA1 = 0x02, SHIFT = 0x04, CB2 = 0x08,
               CB1 = 0x10, TIMER2 = 0x20, TIMER1 = 0x40, ANY = 0x80 };

    void reset();
    uint8_t read(int reg);
    void write(int reg, uint8_t v);

    // Effective pin levels: outputs from OR latch, inputs from inA_/inB_
    // (updated by MacMemory before reads; default high — pull-ups).
    uint8_t portA() const { return uint8_t((ora_ & ddra_) | (inA_ & ~ddra_)); }
    // MAME 6522via.cpp:607-620 (input_pb/read_pb): with ACR bit 7 set, PB7
    // is the T1 square-wave output, overriding ORB/DDRB/input on that pin.
    uint8_t portB() const {
        uint8_t pb = uint8_t((orb_ & ddrb_) | (inB_ & ~ddrb_));
        if (acr_ & 0x80) pb = uint8_t((pb & 0x7F) | (t1Pb7_ ? 0x80 : 0));
        return pb;
    }
    void setInA(uint8_t v) { inA_ = v; }
    // MAME 6522via.cpp:1146-1165 (set_pb_line/write_pb): a PB6 falling edge
    // decrements T2 in pulse-count mode (ACR bit 5).
    void setInB(uint8_t v) {
        if ((acr_ & 0x20) && (inB_ & 0x40) && !(v & 0x40)) countPb6Pulse();
        inB_ = v;
    }
    uint8_t ddrb() const { return ddrb_; }

    // Advance T1/T2 by n VIA cycles (φ2 = CPU clock / 10 = 783.36 kHz).
    // Returns true when a timer underflow newly set an IFR bit.
    bool tick(int n);

    void raiseCa1() { setIfr(CA1); }        // vblank, per video frame
    void raiseCa2() { setIfr(CA2); }        // RTC one-second tick
    void raiseCb1() { setIfr(CB1); }        // level-sensitive sources (ASC)
    // Mac II: ASC IRQ → VIA2 CB1 (active low), SCSI IRQ → VIA2 CB2.
    // Edge into IFR on the active (falling) transition — MAME write_cb1/2.
    void setCb1(bool level);
    void setCb2(bool level);
    bool cb1() const { return cb1_; }
    bool cb2() const { return cb2_; }
    // Keyboard transaction hooks (M0110 over the shift register)
    void loadSR(uint8_t v) { sr_ = v; setIfr(SHIFT); srHostWritten_ = false; shiftCount_ = 0; }
    void raiseShift() { setIfr(SHIFT); shiftCount_ = 0; }    // command byte finished shifting out
    void armShiftComplete(int clocks = 16) { shiftCount_ = clocks; }
    // Mac II ADB LLE: the PIC1654S supplies the SR shift clock on CB1 and the
    // data on CB2. Shift one bit per CB1 falling edge in the external-clock
    // modes (ACR 011 = shift in, 111 = shift out); after 8 bits raise SHIFT.
    // extShiftCB2Out() is the SR MSB presented to the PIC during shift-out.
    void extShiftCB1(bool level, bool cb2FromPic);
    // Duo MSC (msc.h write_cb1_noint + 6522via.cpp:1199): with an external
    // shift clock, SR mode 000 ("disabled") shifts IN — stock MAME 6522
    // behaviour, not an MSC invention; the Mac II PIC path predates the
    // finding and keeps the narrow decode, so this stays opt-in.
    void setMscShiftQuirk(bool on) { mscShiftQuirk_ = on; }
    // The CB1 INTERRUPT half of stock write_cb1 (6522via.cpp:1177-1191),
    // which extShiftCB1 deliberately omits for the Mac II PIC wire. The
    // Duo's PMU driver runs on exactly this: every SPI clock edge of the
    // PCR-selected polarity raises IFR.CB1, and its ISR is what clears the
    // ADBBase+$15D busy flag the ROM spins on.
    // True once per completed external-clock byte (consumed on read).
    bool takeShiftDone() { bool d = extByteDone_; extByteDone_ = false; return d; }
    // Duo MSC /PMU_INT: a LEVEL into the customized CB1 (msc.h pmu_int
    // asserts AND clears INT_CB1). While the PMU holds the line low,
    // IFR.CB1 reads set and survives the guest's clears — the PMU driver
    // masks IER.CB1 and acks stale flags around every PmgrOp, and a cause
    // posted inside that window must still interrupt when IER comes back
    // (measured: the System-era deadlock where the CPI second-tick cause
    // lands during the ADB SendReset's masked send, the ack eats the
    // edge-latched flag, and no edge ever comes again). Deassert clears
    // the flag like MAME's clear_int. Only the PG&E drives this.
    void pmuIntLevel(bool asserted) {
        pmuIntAsserted_ = asserted;
        if (asserted) setIfr(CB1);
        else ifr_ &= uint8_t(~CB1);
    }
    void extCb1Int(bool level) {
        const bool rise = !extIntCb1_ && level, fall = extIntCb1_ && !level;
        extIntCb1_ = level;
        if ((rise && (pcr_ & 0x10)) || (fall && !(pcr_ & 0x10))) setIfr(CB1);
    }
    bool extShiftCB2Out() const { return (sr_ >> 7) & 1; }
    // Called before the host changes the level above, by writing SR or by a
    // reset (CudaLle has foreseen on it). Wiring, not state.
    std::function<void()> beforeCb2Out;
    void loadSRDevice(uint8_t v) { sr_ = v; }   // device presents a byte, no IFR
    // ── Peripheral event deadline (TODO § Fidélité) ─────────────────────
    // φ2 (E-clock) ticks until this VIA can next change observable state ON
    // ITS OWN — 0x7fffffff when it cannot. Only three things in tick() flip
    // a line or an IFR bit without a bus access: a T1 underflow (always in
    // free-run, only while armed one-shot), a T2 underflow in timer mode
    // while armed, and a shift-register byte completing. Everything else a
    // guest can observe (counter reads, PB7 under ACR7, port levels) needs
    // a bus access, and an access forces a flush before it is served.
    //
    // This is DELIBERATELY not "the next E tick". A bound of one E tick is
    // always safe but says nothing: it would wake the whole device fan-out
    // 783 360 times a second whatever the VIA is doing. A T1 counting a few
    // thousand E ticks — the Time Manager's normal state — genuinely has
    // nothing to say until it underflows, and saying so is what lets the
    // deadline beat a fixed batch instead of losing to it.
    //
    // Waking EARLY only costs time; waking late changes emulated time. When
    // in doubt this must round down.
    int cyclesToNextEvent() const {
        int best = 0x7fffffff;
        // t1_/t2_ hold "ticks remaining minus one": tick(n) underflows when
        // the counter goes negative, i.e. at n = counter + 1.
        if ((acr_ & 0x40) || t1armed_) best = std::min(best, int(t1_) + 1);
        if (!(acr_ & 0x20) && t2armed_) best = std::min(best, int(t2_) + 1 + t2hold_);
        if (shiftCount_ > 0) best = std::min(best, shiftCount_);
        return std::max(best, 1);
    }

    uint8_t acr() const { return acr_; }
    uint8_t srValue() const { return sr_; }
    // Q6: true when the HOST (guest CPU) has written the SR since the last
    // device loadSR — i.e. the SR holds a fresh host-supplied byte, not a
    // stale device value. The Cuda HLE uses this to reject a ghost command
    // session where the ROM toggles the handshake without loading a byte.
    bool srHostWritten() const { return srHostWritten_; }
    // SR byte loaded but not yet read (Egret paces its clocking on this)
    bool shiftPending() const { return (ifr_ & SHIFT) != 0; }
    bool irqAsserted() const { return (ifr_ & ier_ & 0x7F) != 0; }
    // Side-effect-free peeks (read(IFR/IER) ORs ANY / forces IER bit7).
    uint8_t ifrRaw() const { return ifr_; }
    uint8_t ierRaw() const { return ier_; }

    // ── Save states (SaveState.h) ───────────────────────────────────────
    // The whole register file plus the latched pin levels and both timers.
    // inA_/inB_ are inputs the machine refreshes before every read, but they
    // are latched here between refreshes, so they travel too: a VIA restored
    // with idle-high inputs would misread the RTC/ADB lines for one access.
    // ── Debugger (DeviceSnapshot.h): members only, never a register read.
    void debugFields(std::vector<pom68k::dev::Field>& out) const {
        POM_DEVICE_FIELDS(out, ora_, orb_, ddra_, ddrb_, inA_, inB_, acr_, pcr_, sr_, ifr_, ier_, t1_, t2_, t1latch_, t2ll_, t1armed_, t2armed_, shiftCount_, cb1_, cb2_, t1Pb7_);
    }
    template <class Ar> void visit(Ar& ar) {
        ar(ora_, orb_, ddra_, ddrb_, inA_, inB_,
           acr_, pcr_, sr_, ifr_, ier_,
           srHostWritten_, shiftCount_, extBits_, extCb1_, cb1_, cb2_,
           t1_, t2_, t1latch_, t2ll_, t1armed_, t2armed_, ca1Cleared,
           pmuIntAsserted_, t1Pb7_, t2hold_);
    }

private:
    void setIfr(uint8_t bits) { ifr_ |= bits; }
    void countPb6Pulse();                       // T2 pulse-count mode (ACR5)
    // An ORA/ORB access clears CA1/CB1 always, but CA2/CB2 only when NOT in
    // the "independent interrupt" PCR mode (001/011) — R6522 §3.2.3. The Mac
    // ROM runs CA2 in independent mode (PCR=$22) so the RTC 1-second flag
    // must survive a port access that races it.
    void clearCaFlags() {
        if (ifr_ & CA1) ++ca1Cleared;
        ifr_ &= uint8_t(~CA1);
        if ((pcr_ & 0x0A) != 0x02) ifr_ &= uint8_t(~CA2);
    }
    void clearCbFlags() {
        ifr_ &= uint8_t(~CB1);
        if (pmuIntAsserted_) ifr_ |= CB1;   // MSC /PMU_INT level holds it
        if ((pcr_ & 0xA0) != 0x20) ifr_ &= uint8_t(~CB2);
    }
    uint8_t ora_ = 0, orb_ = 0, ddra_ = 0, ddrb_ = 0;
    uint8_t inA_ = 0xFF, inB_ = 0xFF;
    uint8_t acr_ = 0, pcr_ = 0, sr_ = 0, ifr_ = 0, ier_ = 0;
    bool srHostWritten_ = false;                // Q6: host wrote SR (see .h)
    int shiftCount_ = 0;                        // φ2 clocks until IFR.SHIFT
    int extBits_ = 0;                           // Mac II ADB: external-clock shift count
    bool mscShiftQuirk_ = false;                // Duo MSC: ACR mode 0 = ext shift-in
    bool extIntCb1_ = true;                     // extCb1Int edge detector
    bool extByteDone_ = false;                  // ext-clock byte completed
    bool pmuIntAsserted_ = false;               // MSC /PMU_INT level (Duo)
    bool extCb1_ = true;                        // last CB1 level from the PIC
    bool cb1_ = true, cb2_ = true;              // input pin levels (idle high)
    int32_t t1_ = 0, t2_ = 0;
    bool t1Pb7_ = true;                         // T1-driven PB7 level (ACR7)
    uint16_t t1latch_ = 0;
    uint8_t t2ll_ = 0;                          // T2 low-latch (staged by T2CL)
    bool t1armed_ = false, t2armed_ = false;   // one-shot IFR arming
    uint8_t t2hold_ = 0;                        // T2 load ticks still to elapse
    static constexpr uint8_t kT2LoadTicks = 2;
    bool trace_ = false;
public:
    long ca1Cleared = 0;                        // diagnostic
};
