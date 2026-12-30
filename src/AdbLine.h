// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Bit-serial ADB bus + devices (LLE) ──
// The device side of the Apple Desktop Bus: a wired-AND open-collector line
// with a keyboard (addr 2) and a mouse (addr 3) that decode command bits and
// reply with data bits in real time. Driven by the PIC1654S transceiver
// (Pic1654s / AdbVia) exactly as on hardware — no command-level shortcut.
//
// Ported from MAME src/mame/apple/macadb.cpp (R. Belmont, BSD-3-Clause,
// GPLv3-compatible; header preserved). Timing rebased from MAME's 2 MHz
// attotime ticks onto Mac II CPU cycles (1 ADB tick ≈ 7.8336 cycles).
//
// Line convention: level 1 = released (pulled high), 0 = asserted (low).
// combined line = hostDrive AND deviceDrive (open collector).

#pragma once
#include "DeviceSnapshot.h"
#include "SaveState.h"
#include <cstdint>
#include <deque>

class AdbLine {
public:
    void configure(uint8_t keyboardHandlerId, bool trace) {
        configuredKeyboardHandlerId_ =
            keyboardHandlerId >= 1 && keyboardHandlerId <= 3
                ? keyboardHandlerId : 1;
        trace_ = trace;
    }
    void reset();

    // Host input events (UI thread → machine, MacInput conventions).
    void keyEvent(uint8_t adbCode, bool down);
    void mouseMove(int dx, int dy);
    // button 0 = primary, 1 = secondary. The secondary is only ever visible
    // to a guest that switched the mouse to the Extended Mouse Protocol
    // (Listen R3 handler 4); under handler 1/2 bit 7 of the second report
    // byte is a constant 1, as on a one-button Apple mouse.
    void mouseButton(bool down, int button = 0);

    // Wired-AND line interface with the transceiver (PIC RA2 out / RA3 in).
    void setHostDrive(bool high);                 // PIC's contribution to the line
    bool line() const { return hostDrive_ && deviceDrive_; }  // combined level

    // Advance the device timers by `cyc` CPU cycles (runs the send machine).
    void tick(int cyc);

    // While no device drives its timed bits, tick() only moves the clock on
    bool sending() const { return sendTimer_ >= 0; }
    // A transaction is in flight (decode state machine out of idle, or the
    // device send timer armed) — the MCU is bit-sampling and needs fine
    // clock interleaving (CudaLle::tick); an idle wire can batch.
    bool busy() const { return linestate_ != LST_IDLE || sendTimer_ >= 0; }

    // Debug accessors.
    uint8_t mouseAddr() const { return mouseAddr_; }
    uint8_t keyboardAddr() const { return kbdAddr_; }
    uint8_t mouseHandlerId() const { return mouseHandlerId_; }
    uint8_t keyboardHandlerId() const { return kbdHandlerId_; }
    // Keyboard LEDs as the guest set them (Listen R2 byte 1, bits 2-0,
    // ACTIVE LOW: 0 = lit). Num Lock = bit 0, Caps Lock = bit 1,
    // Scroll Lock = bit 2. A host front end can light real indicators.
    uint8_t keyboardLeds() const { return kbdLeds_; }
    uint8_t dbgCommand() const { return command_; }
    int     dbgDatasize() const { return datasize_; }
    int     dbgLinestate() const { return linestate_; }
    uint8_t dbgBuffer(int i) const { return buffer_[i & 7]; }
    bool    dbgTransmitting() const { return linestate_ >= LST_TSTOPSTART; }

    // ── Save states (SaveState.h) ───────────────────────────────────────
    // All of it, including mid-transaction state: `linestate_`, the decode
    // buffer and `sendTimer_` can be captured with a command half-clocked on
    // the wire, and the MCU on the other end will resume expecting exactly
    // the bit it was on. Device handlers and addresses travel because the
    // guest reassigns them (Listen r3) during ADB enumeration.
    // ── Debugger (DeviceSnapshot.h): members only, never a register read.
    void debugFields(std::vector<pom68k::dev::Field>& out) const {
        POM_DEVICE_FIELDS(out, hostDrive_, deviceDrive_, linestate_, command_, direction_, datasize_, srqFlag_, listenAddr_, listenReg_, kbdAddr_, mouseAddr_, kbdHandlerId_, mouseHandlerId_, modifiers_, mbtn_);
    }
    template <class Ar> void visit(Ar& ar) {
        ar(hostDrive_, deviceDrive_, linestate_, now_, lastEdge_, sendTimer_,
           command_, waitingCmd_, direction_, buffer_, datasize_, streamPtr_,
           srqFlag_, srqSwitch_, listenAddr_, listenReg_,
           kbdAddr_, kbdHandler_, mouseAddr_, mouseHandler_,
           keyBuf_, mdx_, mdy_, mbtn_, mbtnSent_, modifiers_,
           kbdHandlerId_, mouseHandlerId_, kbdLeds_, mbtn2_, mbtn2Sent_);
    }

private:
    // ADB line states (MAME macadb ordering: receive then send).
    enum {
        LST_IDLE = 0, LST_ATTENTION,
        LST_BIT0, LST_BIT1, LST_BIT2, LST_BIT3, LST_BIT4, LST_BIT5, LST_BIT6, LST_BIT7,
        LST_TSTOP, LST_WAITT1T, LST_RCVSTARTBIT, LST_SRQNODATA,
        LST_TSTOPSTART, LST_TSTOPSTARTa, LST_STARTBIT,
        LST_SENDBIT0, LST_SENDBIT0a, LST_SENDBIT1, LST_SENDBIT1a,
        LST_SENDBIT2, LST_SENDBIT2a, LST_SENDBIT3, LST_SENDBIT3a,
        LST_SENDBIT4, LST_SENDBIT4a, LST_SENDBIT5, LST_SENDBIT5a,
        LST_SENDBIT6, LST_SENDBIT6a, LST_SENDBIT7, LST_SENDBIT7a,
        LST_SENDSTOP, LST_SENDSTOPa,
    };

    void receiveEdge(bool level, int64_t dtime);  // host-driven line change
    void timerTick();                             // device send machine step
    void adbTalk();                               // decode m_command, fill buffer
    void writeData(bool level);                   // device drives the line
    void armTimer(int64_t cyc) { sendTimer_ = cyc; }
    void resetDevices();                          // SendReset / line reset pulse

    bool  mousePending() const;
    bool  keyPending() const { return !keyBuf_.empty(); }

    // Line + timing.
    bool     hostDrive_ = true;
    bool     deviceDrive_ = true;
    int      linestate_ = LST_IDLE;
    int64_t  now_ = 0;                             // running CPU-cycle clock
    int64_t  lastEdge_ = 0;                        // cycle of last line change
    int64_t  sendTimer_ = -1;                      // <0 = disabled

    // Transaction state.
    uint8_t  command_ = 0;
    bool     waitingCmd_ = false;
    int      direction_ = 0;                       // 1 = Listen (host→device)
    uint8_t  buffer_[8] = {};
    int      datasize_ = 0;
    int      streamPtr_ = 0;
    bool     srqFlag_ = false;
    bool     srqSwitch_ = false;
    uint8_t  listenAddr_ = 0, listenReg_ = 0;      // pending Listen target

    // Devices.
    // `*Handler_` is the register-3 FLAGS byte (address + SRQ-enable bit 5 +
    // exceptional-event bit 6), `*HandlerId_` the DEVICE HANDLER ID that R3
    // returns as its second byte. MAME conflates neither but hardcodes the
    // ID to 1 (`macadb.cpp:628,705`); the two are genuinely separate
    // registers and the ID is what a Listen R3 selects a protocol with.
    uint8_t  kbdAddr_ = 2, kbdHandler_ = 0x22;
    // Keyboard register 2: the modifier bitmap, ACTIVE LOW (a 0 bit means
    // held). MAME keeps the same byte (macadb.cpp:694-700) and resets it to
    // $FF; ours was a hardcoded $FF forever, so a guest reading R2 never saw
    // Command/Shift/Option/Control (found 2026-07-31 — Cmd-N repainted on
    // the LC II but not on the Quadra).
    uint8_t  modifiers_ = 0xFF;
    // Keyboard handler ID. 1 = Apple Standard Keyboard (the reset value, and
    // what POM68K reported unconditionally before), 2 = Apple Extended
    // Keyboard II, 3 = the extended protocol in which the right-hand
    // modifiers report their own key codes ($7B/$7C/$7D) instead of
    // collapsing onto the left ones. The guest selects one with Listen R3;
    // `POM68K_ADB_KBD_ID` overrides the reset value for a host that wants an
    // extended keyboard from cold. The GUI emits distinct right modifiers;
    // handler 3 preserves them while handlers 1/2 fold them onto the left.
    uint8_t  kbdHandlerId_ = 1;
    // Register 2 low byte, LED bits 2-0, ACTIVE LOW (1 = dark). The upper
    // bits are the Num/Scroll-Lock keys and reserved ones, all released, so
    // an untouched R2 second byte still reads $FF exactly as before.
    uint8_t  kbdLeds_ = 0x07;
    uint8_t  mouseAddr_ = 3, mouseHandler_ = 0x23;
    // Mouse handler ID. 1 = 100 cpi Apple mouse (reset), 2 = 200 cpi, and 4 =
    // the Extended Mouse Protocol, which adds register 1 (the device
    // identifier block) and puts the SECOND button in bit 7 of the second
    // report byte. A guest only ever sees button 2 after switching to 4.
    uint8_t  mouseHandlerId_ = 1;
    std::deque<uint8_t> keyBuf_;                   // ADB key transition bytes
    int      mdx_ = 0, mdy_ = 0;
    bool     mbtn_ = false, mbtnSent_ = false;
    bool     mbtn2_ = false, mbtn2Sent_ = false;
    uint8_t  configuredKeyboardHandlerId_ = 1;
    bool     trace_ = false;
};
