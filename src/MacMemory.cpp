// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)

#include "MacMemory.h"
#include "Cpu68k.h"
#include <cstdio>

static uint32_t romSizeFor(MacMemory::Model m) {
    switch (m) {
        case MacMemory::Model::Mac128:
        case MacMemory::Model::Mac512: return 0x10000;    // 64 KB
        case MacMemory::Model::SE:
        case MacMemory::Model::SEFDHD: return 0x40000;    // 256 KB
        case MacMemory::Model::Classic: return 0x80000;   // 512 KB
        default: return MacMemory::kRomSize;              // 128 KB (Plus)
    }
}

// RAM is soldered on the two machines below the Plus, so it is part of the
// profile rather than a configuration: 128 KB and 512 KB exactly (there is
// no 128K expansion — the 512K IS the expansion). Everything above keeps the
// Plus's 4 MB ceiling. The screen and sound buffers are quoted from the top
// of RAM, so this number decides where they land: a 128K paints its frame
// at $1A700, not at $3FA700.
static uint32_t ramSizeFor(MacMemory::Model m) {
    switch (m) {
        case MacMemory::Model::Mac128: return 0x20000;    // 128 KB
        case MacMemory::Model::Mac512:
        case MacMemory::Model::Mac512e: return 0x80000;    // 512 KB
        default: return MacMemory::kRamSize;              // 4 MB
    }
}

MacMemory::MacMemory(const pom68k::CoreConfig& coreConfig, Model model)
    : ram_(ramSizeFor(model), 0), rom_(romSizeFor(model), 0xFF), model_(model),
      romSize_(romSizeFor(model)), ramSize_(ramSizeFor(model)) {
    setRomDirect(true);
    lle_ = coreConfig.firmware.registry;
    seViaTrace_ = coreConfig.peripherals.seViaTrace;
    secondInternalFitted_ = coreConfig.storage.secondInternalFloppy;
    via_.configureTrace(coreConfig.peripherals.adbLleTrace);
    rtc_.configure(coreConfig.peripherals.appleTalkPram,
                   coreConfig.peripherals.rtcTrace);
    adbVia_.configure(coreConfig.firmware, coreConfig.peripherals);
    drive_.configureFluxJitter(coreConfig.storage.fluxJitterPercent);
    externalDrive_.configureFluxJitter(coreConfig.storage.fluxJitterPercent);
    secondInternalDrive_.configureFluxJitter(coreConfig.storage.fluxJitterPercent);
    scc_.configureTrace(coreConfig.peripherals.sccTrace);
    pom68k::configureScsiBus(scsi_, scsiDisks_, dayna_, coreConfig);
    swim_.configureSuperDrive(hasSuperDrive());
    if (isAdb()) adbVia_.attach(via_, adb_, kCpuHz);
}

void MacMemory::setModel(Model m) {
    if (m == model_) return;
    model_ = m;
    romSize_ = romSizeFor(m);
    rom_.assign(romSize_, 0xFF);
    setRomDirect(romDirect_ != 0);       // the window follows the ROM size
    // RAM is re-sized, so its BUFFER moved: any window a JIT guard handed
    // out points into a freed array (JitGuard.h § invalidate). main() calls
    // this before the CPU is wired, but a gate need not.
    ramSize_ = ramSizeFor(m);
    ram_.assign(ramSize_, 0);
    jitMapChanged();
    swim_.configureSuperDrive(hasSuperDrive());
    if (isAdb()) adbVia_.attach(via_, adb_, kCpuHz);
}

bool MacMemory::loadRom(const std::vector<uint8_t>& data) {
    if (data.empty() || data.size() > romSize_) return false;
    installRom(data.data(), data.size());
    return true;
}

void MacMemory::installRom(const uint8_t* data, size_t n) {
    rom_.assign(romSize_, 0xFF);
    for (size_t i = 0; i < romSize_; i++) rom_[i] = data[i % n];  // mirror
}

void MacMemory::reset() {
    via_.reset();
    rtc_.reset();                    // shifter only; seconds/PRAM are battery-backed
    swim_.configureSuperDrive(hasSuperDrive());
    swim_.reset();
    // The board's clock on the chip, which is not the CPU's: MAME's macse
    // replaces the Plus's `IWM(config, m_iwm, C7M)` with `C7M*2`
    // (mac128.cpp:1182 vs :1317), and macsefd/macclasc inherit it. tick()
    // keeps being fed C7M CPU cycles on all four — see Iwm.h's note.
    if (hasSuperDrive()) {
        // The SWIM itself runs at C15M while this 68000 still advances in
        // C7M CPU cycles; tick() below supplies the exact 2:1 bridge.
        swim_.iwm().setClockHz(15667200);
    } else {
        swim_.iwm().setTickHz(7833600);
        swim_.iwm().setChipHz(isAdb() ? 15667200 : 7833600);
    }
    swim_.attachDrive(&drive_, &externalDrive_);
    swim_.wireInternalSelect(hasInternalSelectLine(),
                             hasSecondInternalDrive() ? &secondInternalDrive_ : nullptr);
    drive_.reset();
    externalDrive_.reset();
    secondInternalDrive_.reset();
    scc_.reset();
    // SCC async-baud LLE: CPU C7M 7.8336 MHz, PCLK 3.9168 MHz (DEV.md:74,
    // MAME); RTxC 3.6864 MHz is chip-internal to the model.
    scc_.setClocks(7833600, 3916800);
    scsi_.reset();
    for (int id = 0; id < 7; ++id)
        if (scsiDisks_[id].present()) scsi_.attach(&scsiDisks_[id], id);
    kbd_.reset();
    mouse_.reset();                  // dx/dy, button and the quadrature lines
    kbdPhase_ = KBD_IDLE;
    if (isAdb()) adbVia_.reset();
    viaPhase_ = 0;
    secAcc_ = 0;
    overlay_ = true;                 // hardware reset asserts the overlay
}

void MacMemory::updateIrq() {
    if (cpu_) cpu_->updateIpl();
}

void MacMemory::tick(int cpuCycles) {
    // CD-DA transport: a play started with PLAY AUDIO moves on MACHINE time,
    // 75 sectors a second, and every sector the head passes goes out on the
    // drive's own audio lead (ScsiDisk::advanceAudioCycles, CdAudioSink.h).
    cdPump_.advance(scsiDisks_, cpuCycles, cpuHz());

    // The RTC 1 Hz heartbeat comes from the 343-0042's own 32.768 kHz crystal,
    // NOT from video: driving it off 60 video frames (60 x 130240 = 7 814 400
    // cycles) ran the emulated clock 1.0025x fast, ~3.5 min/day. Every other
    // machine in the tree uses a cycle accumulator like this one.
    secAcc_ += cpuCycles;
    while (secAcc_ >= kCpuHz) {
        secAcc_ -= kCpuHz;
        tickOneSecond();
    }
    viaPhase_ += cpuCycles;
    int t = viaPhase_ / 10;          // φ2 = 7.8336 MHz / 10 = 783.36 kHz
    viaPhase_ %= 10;
    if (t && via_.tick(t)) updateIrq();
    // The SCC Tx engine paces the wire (byte shifter + SDLC tail drain) —
    // without ticks a TBE poll would never see the buffer free again.
    if (scc_.tick(cpuCycles)) updateIrq();
    swim_.tick(hasSuperDrive() ? cpuCycles * 2 : cpuCycles);
    drive_.tick(cpuCycles);
    externalDrive_.tick(cpuCycles);
    if (hasSecondInternalDrive()) secondInternalDrive_.tick(cpuCycles);
    // The video counter fetches one sound/PWM word per scan line — 370 a
    // frame, 352 cycles apart, which is exactly kCyclesPerFrame. The ODD
    // byte is the 400K spindle duty, and the boot depends on it (MAME
    // mac128.cpp:548 pwm_push(mac_snd_buf_ptr[scanline] & 0xff)). The EVEN
    // byte is the audio sample, latched here with the VIA's volume/enable
    // bits AS THEY ARE at that line: the Sound Driver rewrites the buffer
    // while the beam reads it, and a frame-end read of the buffer and the
    // VIA got 13 % of the boot chime's samples and 500 lines' gain wrong
    // (sound_test, 2026-09-27). MacAudio renders from these latches.
    {
        pwmPhase_ += cpuCycles;
        while (pwmPhase_ >= 352) {
            pwmPhase_ -= 352;
            // VIA PA3 selects main/alt, both quoted from the top of RAM.
            const uint32_t base = (via_.portA() & 0x08) ? (ramSize_ - 0x0300)
                                                        : (ramSize_ - 0x5F00);
            const uint32_t word = base + uint32_t(pwmLine_) * 2;
            if (hasPwmSpindle()) {
                const uint8_t duty = ram_[(word + 1) & (ramSize_ - 1)];
                drive_.pwmPush(duty);
                externalDrive_.pwmPush(duty);
            }
            soundLine_[pwmLine_] = { ram_[word & (ramSize_ - 1)],
                                     uint8_t((via_.portA() & 0x07) |
                                             (via_.portB() & 0x80)) };
            if (++pwmLine_ >= 370) pwmLine_ = 0;
        }
    }

    if (isAdb()) {
        adbVia_.tick(cpuCycles);
        if (cpu_) adbVia_.syncTo(int64_t(cpu_->getClock()));
        refreshPortBInputs();
        updateIrq();
        return;
    }

    // M0110 transaction (DEV.md § Input): the command byte finishes
    // shifting out (SR interrupt #1); once the driver flips the ACR to
    // shift-in, the response byte lands (SR interrupt #2). ~3 ms per phase.
    // A key arriving during the Inquiry hold answers it at once.
    if (kbdPhase_ == KBD_SHIFT_IN && kbdInquiryHold_ && kbd_.pending()) {
        kbdResp_ = kbd_.respond(kbdCmd_);
        kbdInquiryHold_ = false;
        kbdTimer_ = 23500;
    }
    if (kbdPhase_ == KBD_SHIFT_OUT || kbdPhase_ == KBD_SHIFT_IN) {
        kbdTimer_ -= cpuCycles;
        if (kbdTimer_ <= 0) {
            if (kbdPhase_ == KBD_SHIFT_OUT) {
                // Inquiry ($10) answers only on a key transition, or with Null
                // after roughly 1/4 s — that hold is what paces the Mac's
                // keyboard poll loop. Answering it like Instant ($14) made the
                // driver re-issue immediately, ~166 transactions and ~333
                // level-1 SR interrupts per second where hardware idles at ~4,
                // stealing SCC/mouse servicing through the Plus IPL glue.
                kbdInquiryHold_ = (kbdCmd_ == 0x10) && !kbd_.pending();
                kbdResp_ = kbdInquiryHold_ ? 0x7B : kbd_.respond(kbdCmd_);
                kbdPhase_ = KBD_AWAIT_IN;
                via_.raiseShift();                       // command sent
                if (((via_.acr() >> 2) & 7) == 3) {      // already in shift-in
                    kbdPhase_ = KBD_SHIFT_IN;
                    kbdTimer_ = kbdInquiryHold_ ? kInquiryHoldCycles : 23500;
                }
            } else {
                kbdPhase_ = KBD_IDLE;
                kbdInquiryHold_ = false;
                via_.loadSR(kbdResp_);                   // response arrived
            }
            updateIrq();
        }
    }

    int stepped = mouse_.tick(cpuCycles);     // quadrature steps
    if (stepped) {
        if (stepped & 1) scc_.setDcd(1, mouse_.x1);   // channel A = X
        if (stepped & 2) scc_.setDcd(0, mouse_.y1);   // channel B = Y
        updateIrq();
    }
}

// ── The board's event bound (Cpu68k::catchUp) ──────────────────────────
// tick() used to run at every bus access. Everything it does is either a
// threshold crossing — an accumulator reaching a line, a second, a timer
// underflow — or arithmetic that sums the same however the cycles are
// split. So the wrapper may hold the cycles back until the nearest
// threshold: tick() then fires each event at the first bus access at or
// past its cycle, exactly as before. Each term below is one such
// threshold; a term that is too small only costs time.
//   * ADB compacts: AdbVia is re-synced to the CPU clock inside tick()
//     itself. Not batched (1).
//   * a floppy stream in flight: the IWM read engine keeps one framed byte
//     and is not slicing-independent (Iwm::batchable). Not batched.
//   * the mouse: its 4 000-cycle phase restarts at the tick that crosses
//     it, queue empty or not, so the phase is a threshold of its own.
// Device registers are not covered here: the wrapper flushes before every
// access outside RAM and ROM and re-arms after it.
// Gate: tests/compact_deadline_etalon.cpp; compact boot and sound etalons.
int MacMemory::cyclesToNextEvent() const {
    if (isAdb() || !swim_.batchable()) return 1;
    int best = 352 - pwmPhase_;                       // sound/PWM line fetch
    best = int(std::min<int64_t>(best, kCpuHz - secAcc_));   // RTC second
    const int viaTicks = via_.cyclesToNextEvent();    // φ2 ticks, CPU / 10
    if (viaTicks < 0x7fffffff / 16)
        best = std::min(best, viaTicks * 10 - viaPhase_);
    best = std::min(best, scc_.cyclesToNextEvent());
    best = std::min(best, cdPump_.cyclesToNextEvent(cpuHz()));
    best = std::min(best, mouse_.cyclesToPhaseWrap());
    if (kbdPhase_ == KBD_SHIFT_OUT || kbdPhase_ == KBD_SHIFT_IN)
        best = std::min(best, kbdTimer_);
    return std::max(best, 1);
}

void MacMemory::tickOneSecond() {
    rtc_.tickSecond();
    via_.raiseCa2();
    updateIrq();
}

// Port B inputs (DEV.md § VIA): PB0 = RTC data, PB3 = mouse button
// (0 = down), PB4/PB5 = mouse quadrature X2/Y2, PB6 = H4 horizontal
// blanking (1 = in hblank). Derived fresh before every ORB read.
void MacMemory::refreshPortBInputs() {
    uint8_t in = 0xFF & uint8_t(~0x01);
    in |= rtc_.dataBit() & 1;
    if (isAdb()) {
        // mac128.cpp mac_via_in_b_se: RTC data on PB0, /ADB IRQ on PB3, the
        // rest pulled up — no mouse quadrature (the mouse is an ADB device).
        in |= 0xF6;
        if (adbVia_.irqPending()) in &= uint8_t(~0x08);
        via_.setInB(in);
        return;
    }
    if (mouse_.button()) in &= uint8_t(~0x08);     // PB3: 0 = pressed
    if (!mouse_.x2) in &= uint8_t(~0x10);          // PB4 = X2
    if (!mouse_.y2) in &= uint8_t(~0x20);          // PB5 = Y2
    if (cpu_) {
        long f = long(cpu_->getClock() % 130240);
        if (f % 352 < 256) in &= uint8_t(~0x40);   // beam in display portion
    }
    via_.setInB(in);
}

// Raster beam position — the SAME clock-derived position PB6 reports above,
// exposed for the video decoder (VideoBeam.h). No second accumulator.
int64_t MacMemory::framePos() const {
    return cpu_ ? int64_t(cpu_->getClock() % 130240) : 0;
}
uint64_t MacMemory::frameCount() const {
    return cpu_ ? uint64_t(cpu_->getClock() / 130240) : 0;
}

// VIA registers are selected by address bits 12..9 ($EFE1FE + reg*$200).
// Any access may change IFR/IER (reads clear flags), so the level-sensitive
// IPL line is recomputed after every one.
uint8_t MacMemory::viaAccess(uint32_t addr, bool write, uint8_t v) {
    int reg = (addr >> 9) & 0xF;
    if (isAdb() && seViaTrace_) {
        static const char* rn[16] = { "ORB","ORA","DDRB","DDRA","T1CL","T1CH","T1LL",
                                      "T1LH","T2CL","T2CH","SR","ACR","PCR","IFR","IER","ORA_NH" };
        std::fprintf(stderr, "via %s %-4s %02X  pb=%02X ddrb=%02X st=%d acr=%02X ifr=%02X pc=%06X\n",
                     write ? "W" : "R", rn[reg], write ? v : 0,
                     via_.portB(), via_.ddrb(), (via_.portB() >> 4) & 3,
                     via_.acr(), via_.ifrRaw(),
                     cpu_ ? unsigned(cpu_->getPC()) : 0u);
    }
    if (!write) {
        if (reg == Via6522::ORB) refreshPortBInputs();
        uint8_t r = via_.read(reg);
        updateIrq();
        return r;
    }
    via_.write(reg, v);
    if (isAdb() && (reg == Via6522::ORB || reg == Via6522::DDRB
                    || reg == Via6522::SR || reg == Via6522::ACR)) {
        adbVia_.sync();                          // PB4/PB5 = ADB ST lines
        refreshPortBInputs();
    }
    if (reg == Via6522::ORA || reg == Via6522::ORA_NH || reg == Via6522::DDRA) {
        if (!isAdb()) {
            const bool was = overlay_;
            overlay_ = (via_.portA() & 0x10) != 0;             // PA4 = overlay
            // Low memory just changed between ROM and RAM: the map moved,
            // and only this write knows it (JitGuard.h § invalidate).
            if (was != overlay_) jitMapChanged();
        }
        swim_.setSel((via_.portA() & 0x20) != 0); // PA5 = drive SEL line
        if (hasInternalSelectLine())              // PA4 = internal connector
            swim_.setInternalSelect((via_.portA() & 0x10) != 0);
    }
    if (!isAdb() && reg == Via6522::SR && ((via_.acr() >> 2) & 7) == 7) {
        // shift-out under external clock = keyboard command byte
        kbdCmd_ = v;
        kbdPhase_ = KBD_SHIFT_OUT;
        kbdTimer_ = 23500;                       // ~3 ms at 7.8336 MHz
    }
    if (!isAdb() && reg == Via6522::ACR && kbdPhase_ == KBD_AWAIT_IN && ((v >> 2) & 7) == 3) {
        kbdPhase_ = KBD_SHIFT_IN;                // driver ready for the response
        kbdTimer_ = 23500;
    }
    if (reg == Via6522::ORB || reg == Via6522::DDRB) {
        uint8_t pb = via_.portB();               // drive the RTC serial lines
        rtc_.setLines(!(pb & 0x04), (pb & 0x02) != 0, (pb & 0x01) != 0);
    }
    updateIrq();
    return 0;
}

// ── JIT memory hooks (src/jit/POM68K_JIT.md § 4) ────────────────────────
// Mirrors read8()'s decode for the two plain-memory quarters only. The
// address arrives already inside the 24-bit bus (pomJitProbeCode refuses
// anything above $FFFFFF on this core), so there is no mask to reconcile
// and the guard shares this exact address space.
const uint8_t* MacMemory::codeSpan(uint32_t phys, uint32_t& len) const {
    len = 0;
    if (phys > 0x00FFFFFFu) return nullptr;
    if (phys < 0x400000) {
        // Overlay up: low memory reads ROM, mirrored every romSize_.
        if (overlay_) {
            // …but on the ADB compacts the overlay drops on the first WRITE
            // to low RAM (mac128.cpp ram_w_se), and a write is exactly what
            // the window cannot be told about in time — the guard fires on
            // the byte, not on the map. The Plus drops it from an explicit
            // VIA PA4 write, which jitMapChanged() does catch, so only the
            // Plus gets a window over its overlay.
            if (isAdb()) return nullptr;
            const uint32_t o = phys & (romSize_ - 1);
            len = romSize_ - o;
            return rom_.data() + o;
        }
        // RAM mirrors every ramSize_ bytes through $3FFFFF, so the span ends
        // at the MIRROR boundary, not at $400000: handing out 0x400000-phys
        // on a 128 KB machine would let the window read past the array.
        const uint32_t o = phys & (ramSize_ - 1);
        len = ramSize_ - o;
        return ram_.data() + o;
    }
    if (phys >= 0x400000 && phys < romWindowEnd()) {   // ROM window
        const uint32_t o = phys & (romSize_ - 1);
        len = romSize_ - o;
        return rom_.data() + o;
    }
    // $580000 SCSI, the $600000 overlay RAM alias, and every I/O quarter.
    return nullptr;
}

uint8_t* MacMemory::dataSpan(uint32_t phys, uint32_t& len, bool write) {
    len = 0;
    if (phys > 0x00FFFFFFu) return nullptr;
    if (phys < 0x400000) {
        if (overlay_) {
            if (write || isAdb()) return nullptr;
            const uint32_t o = phys & (romSize_ - 1);
            len = romSize_ - o;
            return rom_.data() + o;
        }
        const uint32_t o = phys & (ramSize_ - 1);   // mirror, as in codeSpan
        len = ramSize_ - o;
        return ram_.data() + o;
    }
    if (!write && phys >= 0x400000 && phys < romWindowEnd()) {
        const uint32_t o = phys & (romSize_ - 1);
        len = romSize_ - o;
        return rom_.data() + o;
    }
    return nullptr;
}

void MacMemory::jitMapChanged() {
    if (jitGuard_) jitGuard_->invalidate();
    if (cpu_) cpu_->pomJitDtlbFlush();
}

// Mirrors read8()'s decode for the plain-memory quarters and refuses the
// rest. read8() cannot be used for inspection on this map: it clears VIA
// interrupt flags, advances the IWM state machine and hands the SCC a
// status latch.
uint8_t MacMemory::peek8(uint32_t addr) const {
    addr &= 0xFFFFFF;
    switch (addr >> 20) {
    case 0x0: case 0x1: case 0x2: case 0x3:
        if (overlay_) return rom_[addr & (romSize_ - 1)];
        return ram_[addr & (ramSize_ - 1)];
    case 0x4: case 0x5:
        // The ROM window only; $580000 is the 5380 and reading it latches.
        if (addr < romWindowEnd()) return rom_[addr & (romSize_ - 1)];
        return 0xFF;
    case 0x6: case 0x7:
        if (overlay_ || (!hasScsi() && addr < 0x700000))
            return ram_[addr & (ramSize_ - 1)];
        return 0xFF;                     // open bus once the overlay is down
    default:
        return 0xFF;                     // SCC, IWM, VIA, SCSI — all latch
    }
}

uint8_t MacMemory::read8Decoded(uint32_t addr) {
    addr &= 0xFFFFFF;
    switch (addr >> 20) {
        case 0x0: case 0x1: case 0x2: case 0x3:              // RAM (or ROM w/ overlay)
            if (overlay_) return rom_[addr & (romSize_ - 1)];
            return ram_[addr & (ramSize_ - 1)];
        case 0x4: case 0x5:
            // hasScsi(): the 128K/512K decode nothing here (mac128.cpp's
            // mac128_map has no 5380), so the quarter falls through to the
            // address-dependent open bus below, exactly like $420000.
            if (hasScsi() && addr >= 0x580000) {             // SCSI NCR 5380
                int reg = (addr >> 4) & 7;
                if ((addr & 0x200) && scsi_.drqActive()) return scsi_.dmaRead();
                return scsi_.read(reg);
            }
            if (addr < romWindowEnd()) {                // ROM window
                // The overlay clear lives on the low-RAM WRITE path
                // (mac128.cpp ram_w_se), not here: mac128.cpp's ram_r keeps
                // returning ROM at low addresses until that first write.
                return rom_[addr & (romSize_ - 1)];
            }
            // Above the ROM: open bus, address-dependent. The ROM probes
            // $420000 vs $440000 to detect SCSI hardware (E_SoftReset): they
            // must DIFFER or CheckSCSI ($407D40) skips the SCSI scan.
            return uint8_t(addr >> 16);
        case 0x6: case 0x7:                                  // RAM alias
            // On the Plus and the ADB compacts, ONLY while the overlay is on:
            // mac128.cpp's macplus_map/macse_map install nothing here.
            // Answering RAM unconditionally made an overlay-state probe read
            // back "still overlaid", and let a stray write at $600000 corrupt
            // physical $200000 in the live image.
            //
            // The 128K/512K are the exception, and it is not cosmetic:
            // mac512ke_map maps $600000-$6FFFFF to ram_600000_r/w with NO
            // overlay test (mac128.cpp:1105, :386-394), and the 64 KB ROM
            // depends on it — it paints the screen through A2 = $67A700
            // (`$400068`), which the RAM mirror folds onto $1A700 on a 128K,
            // and it keeps writing there long after clearing the overlay.
            // Gated on the overlay, the desktop never appears and the POST
            // falls into the chimes-of-death loop at $40016C.
            if (overlay_ || (!hasScsi() && addr < 0x700000))
                return ram_[addr & (ramSize_ - 1)];
            return uint8_t(addr >> 16);                      // open bus
        case 0x8: case 0x9:                                  // SCC read, even bytes
            // A1 = channel (0 = B, 1 = A), A2 = ctl/data
            if (addr & 4) return scc_.readData((addr >> 1) & 1);
            return scc_.readCtl((addr >> 1) & 1);
        case 0xA: case 0xB:                                  // SCC write side (reads: 0)
            return 0x00;
        case 0xC: case 0xD:                                  // IWM, odd bytes, reg = A9-A12
            return swim_.read((addr >> 9) & 0xF);
        case 0xE:                                            // VIA ($E80000-$EFFFFF)
            if (addr >= 0xE80000) return viaAccess(addr, false, 0);
            return 0xFF;
        case 0xF:
            // Phase-read / autovector space — NOT the VIA. Decoding it here
            // made the VIA answer over 8x its real window, so a stray access
            // in $F00000-$FFFFFF selected a register by A9-A12 and could
            // re-assert the boot overlay through ORA (mac128.cpp maps the VIA
            // only at $E80000-$EFFFFF).
            return 0xFF;
    }
    return 0xFF;                                             // open bus
}

void MacMemory::write8Decoded(uint32_t addr, uint8_t v) {
    addr &= 0xFFFFFF;
    switch (addr >> 20) {
        case 0x0: case 0x1: case 0x2: case 0x3:
            // mac128.cpp ram_w_se: on the ADB compacts the first write to low
            // RAM clears the overlay AND stores the byte. The Plus keeps the
            // explicit VIA PA4 clear and drops writes while overlaid.
            // The overlay drop moves the whole map, which no write guard
            // can express — say it before the byte lands.
            if (isAdb() && overlay_) { overlay_ = false; jitMapChanged(); }
            if (!overlay_) {
                if (jitGuard_) jitGuard_->note(addr, 1);
                ram_[addr & (ramSize_ - 1)] = v;  // ROM under overlay: ignored
            }
            return;
        case 0x4: case 0x5:                                  // SCSI NCR 5380
            if (hasScsi() && addr >= 0x580000) {
                int reg = (addr >> 4) & 7;
                if ((addr & 0x200) && scsi_.drqActive()) scsi_.dmaWrite(v);
                else scsi_.write(reg, v);
            }
            return;
        case 0x6: case 0x7:
            // Overlay only — except on the 128K/512K, where the alias is
            // always RAM and is the path the ROM draws the screen through
            // (see read8's note and mac128.cpp:1105).
            if (overlay_ || (!hasScsi() && addr < 0x700000)) {
                // A SECOND name for a byte the window can reach at
                // $000000 once the overlay is down. It cannot be windowed
                // right now (low memory reads ROM while overlaid) and the
                // drop invalidates everything anyway — noted so the rule
                // "every RAM write is noted" holds without a caveat.
                if (jitGuard_) jitGuard_->note(addr & (ramSize_ - 1), 1);
                ram_[addr & (ramSize_ - 1)] = v;
            }
            return;
        case 0xA: case 0xB: {                                // SCC write, odd bytes
            bool wasIrq = scc_.irqAsserted();
            if (addr & 4) scc_.writeData((addr >> 1) & 1, v);
            else scc_.writeCtl((addr >> 1) & 1, v);
            if (wasIrq != scc_.irqAsserted()) updateIrq();
            return;
        }
        case 0xC: case 0xD:                                  // IWM
            swim_.write((addr >> 9) & 0xF, v);
            return;
        case 0xE:                                            // VIA ($E80000-$EFFFFF)
            if (addr >= 0xE80000) viaAccess(addr, true, v);
            return;
        case 0xF:                                            // phase read: not the VIA
            return;
        default:                                             // SCC/IWM/SCSI stubs
            return;
    }
}

uint16_t MacMemory::read16Decoded(uint32_t addr) {
    // Sequenced: read8 has side effects on device space (VIA interrupt
    // flags clear on read, IWM state advances) and `|` operands carry
    // no evaluation-order guarantee in C++.
    const uint16_t hi = read8Decoded(addr);                  // 68000 big-endian
    return uint16_t(hi << 8) | read8Decoded(addr + 1);
}

void MacMemory::write16Decoded(uint32_t addr, uint16_t v) {
    write8Decoded(addr, uint8_t(v >> 8));
    write8Decoded(addr + 1, uint8_t(v));
}
