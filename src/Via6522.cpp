// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)

#include "Via6522.h"
#include <cstdio>
#include <cstdlib>

// DELIBERATE DIVERGENCE (docs/MAME_PARITY_AUDIT.md § 2.1, cosmetic):
// RES on a real 6522 clears every internal register EXCEPT T1, T2 and the SR
// (R6522 datasheet § 2.1), and MAME follows the silicon — device_reset()
// (6522via.cpp:329-346) touches the ports, PCR/ACR/IER/IFR and the two
// "active" flags, then merely DISARMS the timers (adjust(never)); m_t1ll/
// m_t1lh/m_t2ll/m_t2lh/m_sr keep their pre-reset contents (device_start()
// even seeds them $F3/$B5/$FF/$FF from a VIC-20 dump). POM68K zeroes them.
// KEPT, not aligned: the difference is unobservable — every shipped Mac ROM
// reprograms the latches, the SR and the ACR before arming anything, and
// t1armed_/t2armed_ are cleared here either way, so no stale underflow can
// flag — while a warm reset that PRESERVED counters would make the reset
// state of all 36 machines depend on when the reset landed. Zeroing is what
// the boot etalons and the save-state round-trips were built on; a
// cold-start difference cannot arise either (the members carry in-class
// initializers). Reopen only if a guest is ever caught reading T1/T2/SR
// between a reset and its own programming.
void Via6522::reset() {
    if (beforeCb2Out && (sr_ & 0x80)) beforeCb2Out();
    ora_ = orb_ = ddra_ = ddrb_ = 0;
    inA_ = inB_ = 0xFF;
    acr_ = pcr_ = sr_ = ifr_ = ier_ = 0;
    t1_ = t2_ = 0; t1latch_ = 0; t2ll_ = 0;
    t1armed_ = t2armed_ = false;
    t2hold_ = 0;
    t1Pb7_ = true;                              // MAME 6522via.cpp:347
    srHostWritten_ = false;
    shiftCount_ = 0;
    cb1_ = cb2_ = true;
}

// T1: sets IFR6 on underflow; free-run mode (ACR6) reloads from the latch
// and re-arms, one-shot keeps counting through $FFFF without re-flagging.
// T2 (timer mode): one-shot only, N+3 ticks from the T2CH write to IFR (the
// load ticks, see write()). T1's own write → IFR latency is still N+1 —
// no guest observable has asked for it yet (DEV.md § VIA).
bool Via6522::tick(int n) {
    bool hit = false;
    t1_ -= n;
    if (t1_ < 0) {
        if (acr_ & 0x40) {                       // free-run: reload, stay armed
            // MAME 6522via.cpp:536-558 t1_tick(): set_int(INT_T1) sits AFTER
            // the if/else, so in continuous mode it is unconditional —
            // m_t1_active is only cleared on the one-shot path. Gating it on
            // t1armed_ meant a T1 that had already expired one-shot before
            // the guest turned ACR6 on never flagged again: its periodic
            // interrupt was dead for good, and a completion flag its ISR was
            // meant to set never arrived (guest spins at IPL 0).
            setIfr(TIMER1); hit = true;
            t1armed_ = true;
            // DELIBERATE DIVERGENCE (audit § 2.1, cosmetic): the free-run
            // period is N+2 φ2 cycles — R6522 datasheet § 5.1 ("the time
            // between interrupts is N+2 cycles"), and the value every Mac
            // timing table is written against. MAME schedules N+IFR_DELAY
            // with IFR_DELAY = 3 (6522via.cpp:102, :542) and then SUBTRACTS
            // those 3 clocks back out when the guest reads the counter
            // (:117-119) — an interrupt-latency fudge bolted onto the
            // period, not a claim about the divider. KEPT: T1 is the
            // heartbeat of every platform tick and of the Time Manager, so
            // a blanket +1 φ2 (1.2766 µs at the Plus's 783.36 kHz) would
            // re-time all 36 boot etalons for a parity gain of zero.
            // Pinned by tests/via6522_parity_test.cpp (deliberate N+2).
            int period = int(t1latch_) + 2;
            // MAME 6522via.cpp:538-541 t1_tick(): continuous mode toggles
            // the T1 PB7 square wave on each underflow (skipped for a zero
            // latch). A tick(n) slice may span several periods, so flip by
            // underflow parity. Visible on port B only while ACR bit 7 set.
            if (t1latch_ > 0 && ((int(-(t1_ + 1)) / period + 1) & 1))
                t1Pb7_ = !t1Pb7_;
            t1_ = period - 1 + ((t1_ + 1) % period);
        } else {
            if (t1armed_) { setIfr(TIMER1); hit = true; }
            t1armed_ = false;
            t1Pb7_ = true;                       // MAME 6522via.cpp:546: one-shot leaves PB7 high
            t1_ &= 0xFFFF;                       // wraps and keeps counting
        }
    }
    if (!(acr_ & 0x20)) {                        // T2 timer mode (not PB6 pulses)
        int m = n;
        if (t2hold_) {                           // the load ticks (T2CH write, below)
            const int h = std::min(m, int(t2hold_));
            t2hold_ = uint8_t(t2hold_ - h);
            m -= h;
        }
        t2_ -= m;
        if (t2_ < 0) {
            if (t2armed_) { setIfr(TIMER2); hit = true; t2armed_ = false; }
            t2_ &= 0xFFFF;
        }
    }
    // Shift-out/in under φ2 or T2 (ACR bits 2–4): after a host SR write,
    // present IFR.SHIFT when the byte would have finished. Mac II Slot
    // Manager POST ($6DD8) arms VIA1 IER=$84 and waits on this path
    // ($7002 → $7100 → $6E16); without it the soft-flag never clears.
    if (shiftCount_ > 0) {
        shiftCount_ -= n;
        if (shiftCount_ <= 0) {
            shiftCount_ = 0;
            setIfr(SHIFT);
            hit = true;
        }
    }
    return hit;
}

// T2 pulse-count mode (ACR bit 5): one decrement per PB6 falling edge, from
// setInB(). MAME 6522via.cpp:129-150 counter2_decrement(): borrow through
// T2CH; the 0x0000 → 0xFFFF underflow flags TIMER2 once per T2CH write.
// tick() already skips the φ2 decrement in this mode.
void Via6522::countPb6Pulse() {
    if ((t2_ & 0xFFFF) == 0) {
        t2_ = 0xFFFF;
        if (t2armed_) { t2armed_ = false; setIfr(TIMER2); }
    } else {
        t2_ = (t2_ - 1) & 0xFFFF;
    }
}

void Via6522::extShiftCB1(bool level, bool cb2FromPic) {
    // PIC1654S ADB shift routines (firmware 0x065 send / 0x077 receive) drive
    // CB1 low→high and use the RISING edge. On shift-in (mode 011, PIC→VIA)
    // the PIC has set CB2 before raising CB1, so the VIA samples CB2 on the
    // rising edge. On shift-out (mode 111, VIA→PIC) the PIC reads CB2 *after*
    // raising CB1, so bit7 must stay presented across the rising edge — the SR
    // advances on the FALLING edge to line up the next bit for the next read.
    const bool rose = !extCb1_ && level;
    const bool fell = extCb1_ && !level;
    extCb1_ = level;
    const uint8_t m = uint8_t((acr_ >> 2) & 7);
    // MSC quirk (mscvia_device::write_cb1_noint, msc.h:34-48): the Duo's
    // VIA1 treats SR mode 000 — "disabled" on a stock 6522 — as external
    // shift-IN, and the System's PMU driver receives reply bytes in that
    // mode. Fits the leaked System 7.1 source per MAME's comment. Gated by
    // the integrator so the Mac II PIC path keeps stock decode.
    if (m == 3 || (mscShiftQuirk_ && m == 0)) {  // shift in, sample on rising
        if (!rose) return;
        sr_ = uint8_t((sr_ << 1) | (cb2FromPic ? 1 : 0));
    } else if (m == 7) {                         // shift out (VIA→PIC)
        // Bit7 is presented on CB2 from the moment the host loads the SR; the
        // PIC reads it after its FIRST rising edge. The SR therefore advances
        // only on the falling edges of the SECOND and later cells, and the
        // bit counter tracks rising edges (bits actually consumed). Advancing
        // on every fall dropped bit7 before the first read — the PIC decoded
        // every ROM byte as byte<<1 (Talk R0 $2C arrived as Listen $58) and
        // ADBReInit relocated the devices into phantom addresses.
        if (fell) {
            // MAME 6522via.cpp:437-443 shift_out(): the outgoing MSB
            // recirculates into bit 0 (m_sr = (m_sr << 1) | m_out_cb2).
            // The bits presented on CB2 are unchanged (a recirculated bit
            // needs 8 shifts to reach bit 7; at most 7 happen per byte) —
            // only the SR residue after the byte matches hardware now.
            if (extBits_ > 0) sr_ = uint8_t((sr_ << 1) | ((sr_ >> 7) & 1));
            return;
        }
        if (!rose) return;
    } else {
        return;
    }
    if (++extBits_ >= 8) {
        extBits_ = 0;
        if (trace_) std::fprintf(stderr, "via: SR byte %02X (SHIFT)\n", sr_);
        extByteDone_ = true;
        setIfr(SHIFT);
    }
}

void Via6522::setCb1(bool level) {
    if (level == cb1_) return;
    const bool fell = cb1_ && !level;
    cb1_ = level;
    if (fell) setIfr(CB1);
}

void Via6522::setCb2(bool level) {
    if (level == cb2_) return;
    const bool fell = cb2_ && !level;
    cb2_ = level;
    if (fell) setIfr(CB2);
}

uint8_t Via6522::read(int reg) {
    switch (reg) {
        case ORB:    clearCbFlags(); return portB();
        case ORA:    clearCaFlags(); return portA();
        case ORA_NH: return portA();
        case DDRB:   return ddrb_;
        case DDRA:   return ddra_;
        case T1CL:   ifr_ &= uint8_t(~TIMER1); return uint8_t(t1_ & 0xFF);
        case T1CH:   return uint8_t((t1_ >> 8) & 0xFF);
        case T1LL:   return uint8_t(t1latch_);
        case T1LH:   return uint8_t(t1latch_ >> 8);
        case T2CL:   ifr_ &= uint8_t(~TIMER2); return uint8_t(t2_ & 0xFF);
        case T2CH:   return uint8_t((t2_ >> 8) & 0xFF);
        case SR:     ifr_ &= uint8_t(~SHIFT); extBits_ = 0; return sr_;
        case ACR:    return acr_;
        case PCR:    return pcr_;
        case IFR:    return uint8_t((ifr_ & 0x7F) | (irqAsserted() ? ANY : 0));
        case IER:    return uint8_t(ier_ | 0x80);
    }
    return 0xFF;
}

void Via6522::write(int reg, uint8_t v) {
    switch (reg) {
        case ORB:    orb_ = v; clearCbFlags(); break;
        case ORA:    ora_ = v; clearCaFlags(); break;
        case ORA_NH: ora_ = v; break;
        case DDRB:   ddrb_ = v; break;
        case DDRA:   ddra_ = v; break;
        case T1CL: case T1LL: t1latch_ = uint16_t((t1latch_ & 0xFF00) | v); break;
        case T1LH:   t1latch_ = uint16_t((t1latch_ & 0x00FF) | (v << 8));
                     // R6522 register 7 / MAME 6522via.cpp:921-925: writing
                     // T1L-H resets the T1 interrupt flag. Reprogramming a
                     // free-run period through the latches alone otherwise
                     // left a stale IFR6 to fire the ISR a period early.
                     ifr_ &= uint8_t(~TIMER1);
                     break;
        case T1CH:   t1latch_ = uint16_t((t1latch_ & 0x00FF) | (v << 8));
                     t1_ = t1latch_; t1armed_ = true;
                     t1Pb7_ = false;             // MAME 6522via.cpp:934: PB7 drops on T1CH write
                     ifr_ &= uint8_t(~TIMER1); break;
        case T2CL:   t2ll_ = v; break;          // stage the low latch (R6522 §5.6)
        case T2CH:   t2_ = int32_t((uint32_t(v) << 8) | t2ll_);   // latch → counter
                     t2armed_ = true;
                     // Apple's SetUpTimeK (mac-rom OS/StartMgr/StartInit.a)
                     // loads T2 with NTicks-3 so that the write → IRQ span
                     // is exactly NTicks: "1 clock for the timer to load,
                     // and 2 extra clocks because it has to count through
                     // -1". MAME agrees (6522via.cpp IFR_DELAY 3, :962).
                     // The counter reads N for the two load ticks, then
                     // underflows N+1 ticks later: N+3 in all. With the
                     // compacts' /VPA alignment this reproduces MAME's SE
                     // and Classic TimeDBRA/TimeSCCDB exactly, where N+1
                     // left every ROM calibration 0.26 % low
                     // (compact_timing_etalon, via6522_parity_test).
                     t2hold_ = (acr_ & 0x20) ? 0 : kT2LoadTicks;
                     ifr_ &= uint8_t(~TIMER2); break;
        case SR:     if (beforeCb2Out && ((sr_ ^ v) & 0x80)) beforeCb2Out();
                     sr_ = v; ifr_ &= uint8_t(~SHIFT); srHostWritten_ = true; extBits_ = 0;
                     // Internally-clocked shift modes (T2/φ2: ACR2-4 =
                     // 001/010/100/101/110) complete on their own, ~16 φ2
                     // clocks/byte (R6522 §2.4). External-clock modes
                     // (011/111) shift only on the peripheral's CB1 edges —
                     // the Plus M0110 keyboard (mode 111) is timed by
                     // MacMemory (~3 ms/byte); auto-completing here fired
                     // SHIFT #1 early and desynced the transaction
                     // (input_etalon). Mac II Slot Manager's card-clocked
                     // shift-in keeps its explicit soft-flag-gated
                     // armShiftComplete() in MacIIMemory.
                     { const uint8_t m = uint8_t((acr_ >> 2) & 7);
                       shiftCount_ = (m && m != 3 && m != 7) ? 16 : 0; }
                     break;
        case ACR:    acr_ = v;
                     // Switching the shifter to disabled (000) or an
                     // external-clock mode (011/111) halts the internal
                     // shift engine — cancel a pending φ2/T2 completion.
                     // The Plus keyboard driver does an ACR $18→$00→$1C
                     // dance before each M0110 command; a completion armed
                     // by the throwaway $18 (mode 110) write must not fire
                     // into the external-clock transaction (input_etalon).
                     { const uint8_t m = uint8_t((v >> 2) & 7);
                       if (!m || m == 3 || m == 7) shiftCount_ = 0; }
                     break;
        case PCR:    pcr_ = v; break;
        case IFR:    if (v & CA1) ++ca1Cleared;
                     ifr_ &= uint8_t(~(v & 0x7F));          // write-1-to-clear
                     if (pmuIntAsserted_) ifr_ |= CB1;      // MSC level holds
                     break;
        case IER:    if (v & 0x80) ier_ |= (v & 0x7F); else ier_ &= uint8_t(~(v & 0x7F)); break;
    }
}
