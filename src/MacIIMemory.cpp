// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)

#include "MacIIMemory.h"
#include "Cpu020.h"
#include "TobyDeclChoice.h"
#include <cstdio>
#include <cstring>

MacIIMemory::~MacIIMemory() { delete toby_; delete card824_; delete se30_; }

MacIIMemory::MacIIMemory(const pom68k::CoreConfig& coreConfig,
                         uint32_t ramSize, Model model)
    : ram_(ramSize, 0), rom_(kRomSize, 0xFF), ramSize_(ramSize), model_(model) {
    lle_ = coreConfig.firmware.registry;
    firmware_ = coreConfig.firmware;
    adbViaTrace_ = coreConfig.peripherals.adbPicTrace;
    via1_.configureTrace(coreConfig.peripherals.adbLleTrace);
    via2_.configureTrace(coreConfig.peripherals.adbLleTrace);
    rtc_.configure(coreConfig.peripherals.appleTalkPram,
                   coreConfig.peripherals.rtcTrace);
    adbVia_.configure(coreConfig.firmware, coreConfig.peripherals);
    drive_.configureFluxJitter(coreConfig.storage.fluxJitterPercent);
    externalDrive_.configureFluxJitter(coreConfig.storage.fluxJitterPercent);
    scc_.configureTrace(coreConfig.peripherals.sccTrace);
    pom68k::configureScsiBus(scsi_, scsiDisks_, dayna_, coreConfig);
    adbVia_.attach(via1_, adb_, kCpuHz);
    // MAME mac_asc_irq: VIA2 CB1 = !asc_irq (active-low into the 6522).
    asc_.onIrq = [this](bool s) {
        via2_.setCb1(!s);
        via2Irq_ = via2_.irqAsserted();
        updateIrq();
    };
    nubus_.setIrqCallback([this](int slot, bool active) { nubusSlotIrq(slot, active); });
}

bool MacIIMemory::loadRom(const std::vector<uint8_t>& data) {
    if (data.size() != kRomSize) return false;
    // The ROM runs UNMODIFIED. The old virgin-PRAM StartBoot traps
    // (forced wantType, retargeted drive matcher, $B0E mask bypass +
    // checksum repair) are gone: the RTC now answers the extended XPRAM
    // protocol with Basilisk factory defaults, so GetTimeout ($77 = 1)
    // and GetDefaultStartup ($78-$7B = 0) return sane values and the
    // ROM's own SCSI 6→0 scan boots the disk (CHANGELOG 2026-07-21).
    rom_ = data;
    return true;
}

bool MacIIMemory::installTobyVideo(const std::string& declRomPath) {
    if (toby_) return true;
    if (card824_) return false;              // slot 9 already holds the 8•24
    toby_ = new TobyVideo(nubus_, 9);
    // The real 342-0008-a when it loads, the truthful synthetic fallback
    // otherwise — chosen, reported and overridable like the MCU dumps
    // (TobyDeclChoice.h). An etalon's explicit path outranks the config.
    const std::vector<uint8_t> decl = pom68k::toby::selectDeclRom(
        firmware_, declRomPath, nubus_.slotBase(9), "MacII");
    nubus_.installCard(9, toby_, decl);
    return true;
}

bool MacIIMemory::installDisplayCard824(const std::string& declRomPath,
                                        uint8_t monitor) {
    if (card824_) return true;
    if (toby_ || model_ == Model::SE30) return false;
    std::vector<std::string> paths;
    if (!declRomPath.empty()) paths.push_back(declRomPath);
    for (const char* rel : DisplayCard824::kDeclRomCandidates) {
        paths.push_back(rel);
        paths.push_back(std::string("../") + rel);
    }
    std::vector<uint8_t> decl;
    for (const std::string& p : paths) {
        decl = DisplayCard824::loadDeclRom(p);
        if (!decl.empty()) break;
        if (!declRomPath.empty()) break;     // a named dump is the only one
    }
    if (decl.empty()) {
        std::fprintf(stderr, "MacIIMemory: no 341-0868 declaration ROM — "
                             "the Display Card 8•24 is not fitted\n");
        return false;
    }
    card824_ = new DisplayCard824(nubus_, 9, kCpuHz, monitor);
    nubus_.installCard(9, card824_, decl, NuBus::DeclWindow::TopOfSlot);
    return true;
}

bool MacIIMemory::installSe30Video(const std::string& vromPath) {
    if (se30_) return true;
    // se30vrom.uk6 is a plain linear 8 KB image with the Apple format block
    // (test pattern $5A932BC7, byteLanes $0F) in its last 16 bytes — MAME
    // maps it as-is at $FEFFE000, so no Toby-style lane descrambling.
    std::vector<uint8_t> vrom;
    std::vector<std::string> paths;
    if (!vromPath.empty()) paths.push_back(vromPath);
    paths.insert(paths.end(), { "roms/se30/se30vrom.uk6",
                                "../roms/se30/se30vrom.uk6" });
    for (const std::string& p : paths) {
        if (FILE* f = std::fopen(p.c_str(), "rb")) {
            std::fseek(f, 0, SEEK_END);
            long sz = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (sz > 0 && sz <= 0x10000) {
                vrom.resize(size_t(sz));
                if (std::fread(vrom.data(), 1, vrom.size(), f) != vrom.size())
                    vrom.clear();
            }
            std::fclose(f);
            if (!vrom.empty()) break;
        }
    }
    if (vrom.empty()) {
        std::fprintf(stderr,
                     "MacIIMemory: no se30vrom.uk6 — SE/30 has no video ROM\n");
        return false;
    }
    se30_ = new Se30Video();
    nubus_.installCard(14, se30_, vrom);     // pseudo-slot $E
    return true;
}

void MacIIMemory::reset() {
    overlay_ = true;
    events_.forgetAll();
    jitMapChanged();             // as Q605Memory::reset(): the overlay is a map move
    // MAME m_glue_ram_size starts 0; overlay-clear calls via2_out_a(0x3f)
    // which stores (0x3f & 0xc0) == 0 → bank B at 1 MiB.
    glueRamSize_ = 0x00;
    nubusIrqState_ = 0x3F;
    sccIrq_ = false;
    via2Irq_ = false;
    via2Pb7_ = true;
    hmmu24_ = false;                         // MAME: HMMU off until VIA2 PB3 cleared
    viaPhase_ = 0;
    tickAcc_ = 0;
    secAcc_ = 0;
    via1_.reset();
    via2_.reset();
    rtc_.reset();
    rtc_.factoryDefaults();
    adb_.reset();
    adbVia_.reset();
    asc_.reset();
    scsi_.reset();
    swim_.configureSuperDrive(hasSuperDrive());
    swim_.reset();
    swim_.iwm().setClockHz(15667200);         // ticked in machine cycles, 2x C7M
    swim_.attachDrive(&drive_, externalFloppyPort() ? &externalDrive_ : nullptr);
    drive_.reset();
    externalDrive_.reset();
    drive_.setSpinClockHz(15667200);         // machineTick unit (Mac II 68020)
    externalDrive_.setSpinClockHz(15667200);
    scc_.reset();
    // SCC async-baud LLE: 15.6672 MHz CPU; PCLK = C7M 7.8336 MHz (the
    // 85C30 family wiring MAME uses across the II-class boards).
    scc_.setClocks(15667200, 7833600);
    // Mac II POST probes RR0 &$70 (Sync/CTS/TxU); CTS high looks like a
    // serial debugger (same Q5 Quadra note) — pull it low like the LC 475.
    scc_.setCtsHigh(false);
    // No standing Rx: D7=$…0005 in the diagnostic console means the RAM
    // sizing probe failed first; fixing glue/mirrors exits that path.
    if (toby_) toby_->reset();
    if (card824_) card824_->reset();
    // Machine-ID pins (MAME macii.cpp): VIA1 PA = $81 (Mac II/IIx) or $C1
    // (IIcx and SE/30, PA6 set — iicx_via_in_a); VIA2 PB = $CF (Mac II/IIcx)
    // or $87 (IIx and SE/30 — the macse30 config wires iix_via2_in_b). The
    // ROM reads the combination to pick the board profile.
    via1_.setInA(model_ == Model::IIcx || model_ == Model::SE30 ? 0xC1 : 0x81);
    via1_.setInB(0xCF);
    via2_.setInB(model_ == Model::IIx || model_ == Model::SE30 ? 0x87 : 0xCF);
    se30VblEnable_ = false;
    se30VblPhase_ = false;
    via2_.setCb1(true);
    via2_.setCb2(true);
    refreshVia2PortA();
    updateCdis();                            // VIA reset: PB0 an input, negated
}

void MacIIMemory::updateCdis() {
    if (cpu_) cpu_->setCDIS(cdisAsserted());
}

void MacIIMemory::applyRamBank() {
    // GLUE PA6-7 select bank-B window (macii.cpp via2_out_a). Physical RAM
    // stays contiguous at $0; mirrors beyond ramSize_ are handled in ramAt().
}

// MAME via2_out_a for 8 MiB: asize=4 MiB mirrored at [memsize, memsize+asize).
uint8_t* MacIIMemory::ramAt(uint32_t addr) {
    if (addr < ramSize_) return &ram_[addr];
    if (ramSize_ == 0x800000 && addr < 0x00C00000u)
        return &ram_[addr - 0x800000];       // 8–12 MiB → bank A[0–4 MiB)
    return nullptr;
}

const uint8_t* MacIIMemory::ramAt(uint32_t addr) const {
    if (addr < ramSize_) return &ram_[addr];
    if (ramSize_ == 0x800000 && addr < 0x00C00000u)
        return &ram_[addr - 0x800000];
    return nullptr;
}

bool MacIIMemory::via2Ca1SlotTaskArmed(int bit) const {
    // ROM $40806284 CA1 dispatcher: ($D08) → long[6] of VIA2 PA *bit
    // numbers*; a clear PA bit dispatches ($62B0) via ($D04) indexed BY BIT
    // NUMBER to a QHdr whose +2 (qHead) task list must be non-empty, else
    // SysError(51) at $408062DC. Slot 9 (Toby) is PA bit 0 — the old check
    // looked for entry ==1 and indexed $D04 by loop position, so it never
    // armed and the runtime slot VBL (SlotVInstall queue → jCrsrTask, the
    // MTemp→RawMouse cursor coupling) never ran.
    const uint32_t d08 = peek32(0xD08);
    const uint32_t d04 = peek32(0xD04);
    if (!d04 || d04 >= ramSize_) return false;
    // System 7 replaces those tables on the Mac II with the rewritten slot
    // interrupt manager (mac-rom OS/SlotMgr/SlotInterrupts.a — "This will
    // be removed from the Mac II in system 7.0"; Internal/Asm/
    // SlotMgrEqu.a slotIntGlobals): ($D04) = SlotQDT is a system-heap
    // record of 15 slotVBLPtrs, a filler, 15 slotIntQHeads indexed by SLOT
    // NUMBER, a filler, then the slotVBLInfos whose queue headers the
    // slotVBLPtrs name — so slotVBLPtrs[0] = SlotQDT + $82, a signature the
    // ROM layout cannot show. SlotIntCommon dies with _SysError when the
    // interrupting slot's handler list is empty: that list is the guard.
    if (peek32(d04) == d04 + 0x82) {
        const uint32_t handler = peek32(d04 + 0x40 + uint32_t(9 + bit) * 4);
        return handler != 0 && handler < ramSize_;
    }
    if (!d08 || d08 >= ramSize_) return false;
    bool listed = false;
    for (int i = 0; i < 6 && !listed; i++)
        listed = peek32(d08 + uint32_t(i) * 4) == uint32_t(bit);
    if (!listed) return false;
    const uint32_t hdr = peek32(d04 + uint32_t(bit) * 4);
    if (!hdr || hdr >= ramSize_) return false;
    const uint32_t task = peek32(hdr + 2);
    return task != 0 && task < ramSize_;
}

void MacIIMemory::nubusSlotIrq(int slot, bool active) {
    static const uint8_t masks[] = {0x1, 0x2, 0x4, 0x8, 0x10, 0x20};
    int idx = slot - 9;
    if (idx < 0 || idx > 5) return;
    if (active) nubusIrqState_ &= uint8_t(~masks[idx]);
    else nubusIrqState_ |= masks[idx];
    refreshVia2PortA();
    // MAME nubus_slot_interrupt → VIA2 CA1 edge; IPL follows IFR&IER.
    // Do NOT force IER.CA1: Slot Manager's $6DD8 soft-flag wait is driven by
    // VIA1 SHIFT ($7002 → $7100 → $6E16). Toby VBL can assert before the
    // Decl ROM's SIntInstall sticks in $D04 — raising CA1 then SysError(51)s
    // at $408062DC and livelocks the IPL2 dispatcher (Welcome stall).
    if ((nubusIrqState_ & 0x3F) != 0x3F && (via2_.ierRaw() & Via6522::CA1)
        && via2Ca1SlotTaskArmed(idx))
        via2_.raiseCa1();
    via2Irq_ = via2_.irqAsserted();
    updateIrq();
}

void MacIIMemory::refreshVia2PortA() {
    via2_.setInA(uint8_t(glueRamSize_ | nubusIrqState_));
}

void MacIIMemory::refreshVia1PortB() {
    // MAME macii via_in_b: PB0 = RTC data, PB3 = /ADB IRQ (active low).
    uint8_t in = rtc_.dataBit() & 1;
    in |= 0xC6;                                   // unused pulled up
    if (!adbVia_.irqPending()) in |= 0x08;
    via1_.setInB(in);
}

void MacIIMemory::busError() const {
    if (cpu_) cpu_->extBusError();
    throw moira::BusError(0u);
}

int MacIIMemory::iplLevel() const {
    if (sccIrq_) return 4;
    if (via2Irq_ || via2_.irqAsserted()) return 2;
    if (via1_.irqAsserted()) return 1;
    return 0;
}

void MacIIMemory::updateIrq() {
    if (cpu_) cpu_->updateIpl();
}

// Machine cycles (identical to the core clock here — Cpu020 carries no
// i-cache overlay — but the same idiom as every other machine).
void MacIIMemory::viaSync() {
    if (!cpu_) return;
    int64_t c = cpu_->machineClock();
    int64_t viaCycle = c / 20;
    int64_t target = (viaCycle * 2 + 3) * 10 + 1;
    if (target > c) cpu_->stall(int(target - c));
}

bool MacIIMemory::isIo(uint32_t addr, uint32_t& off) const {
    // MAME macii_map: I/O @$50000000 with .mirror(0x00F00000) — ROM uses
    // $50F0xxxx. Strip those mirror bits before decoding the 128 KB window.
    if ((addr & 0xFF000000u) != 0x50000000u) return false;
    off = (addr & ~0x00F00000u) - 0x50000000u;
    return true;
}

MacIIMemory::Rearm::~Rearm() {
    // An access may also have cleared what held VIA2's line
    m.via2Irq_ = m.via2_.irqAsserted();
    m.updateIrq();
    m.events_.forgetAll();
    if (m.cpu_) m.cpu_->schedulePeriphDeadline();
}

// MAME scsi_irq → VIA2 CB2 active-low (write_cb2(state ^ 1)). The 5380 moves
// its line on an access alone.
void MacIIMemory::scsiLine() {
    via2_.setCb2(!scsi_.irqAsserted());
    via2Irq_ = via2_.irqAsserted();
    updateIrq();
}

uint16_t MacIIMemory::viaAccess(Via6522& via, uint32_t addr, bool write, uint16_t v,
                                bool isVia1) {
    const Rearm rearm{*this};
    viaSync();                               // to the access's own E edge...
    if (cpu_) cpu_->flushTicks();            // ...where the devices stand too
    // LLE ADB: run the PIC1654S up to this exact cycle before the ROM touches
    // VIA1 (SR/ACR/ORB carry the ADB byte handshake). This gives the PIC/ROM
    // bit-level interleaving instead of a whole sequence per periph batch.
    if (isVia1 && cpu_) adbVia_.syncTo(cpu_->machineClock());
    // MAME via_r: word_offset >> 8 ≡ byte_offset >> 9 ($200 register stride,
    // same as Mac Plus / V8). Using >> 8 on byte offsets mis-routed ORA_NH
    // ($1E00) into IER and left ROM overlay stuck on.
    int reg = (addr >> 9) & 0xF;
    if (isVia1 && adbViaTrace_
        && (reg == Via6522::ORB || reg == Via6522::SR || reg == Via6522::ACR
            || reg == Via6522::DDRB || reg == Via6522::IFR))
        std::fprintf(stderr, "via1: %s reg=%X v=%02X pc=%08X clk=%lld\n",
                     write ? "wr" : "rd", reg, v & 0xFF,
                     cpu_ ? unsigned(cpu_->getPC()) : 0u,
                     cpu_ ? (long long)cpu_->getClock() : 0);
    if (write) {
        if (reg == Via6522::ORA || reg == Via6522::ORA_NH || reg == Via6522::DDRA) {
            via.write(reg, uint8_t(v & 0xFF));
            if (isVia1) {
                // MAME/QEMU: Mac II still has VIA1 PA4 as the ROM overlay
                // bit. After StartBoot clears it, the System may rewrite PA
                // with bit4 set (other PA duties / sound path); treating
                // that as overlay-on maps low mem back to ROM/open-bus,
                // discards RAM writes, and the CPU dies at $640000 (FFFF).
                // Overlay is a one-way latch: once clear, stay clear.
                const bool wasOverlay = overlay_;
                if (reg == Via6522::ORA || reg == Via6522::ORA_NH) {
                    if (overlay_ && !(v & 0x10))
                        overlay_ = false;
                } else if (overlay_ && !(via.portA() & 0x10)) {
                    overlay_ = false;
                }
                // Low memory just stopped being the ROM: the whole map
                // moved, which is the one invalidation a write guard is
                // blind to (JitGuard.h § invalidate).
                if (wasOverlay && !overlay_) jitMapChanged();
                swim_.setSel((reg == Via6522::ORA || reg == Via6522::ORA_NH)
                            ? (v & 0x20) != 0
                            : (via.portA() & 0x20) != 0);
                // SE/30: PA6 selects the video page (MAME via_out_a
                // m_screen_buffer — from the written byte, PA6-as-input
                // carries the IIcx/SE30 machine-ID pull-up).
                if (se30_ && (reg == Via6522::ORA || reg == Via6522::ORA_NH))
                    se30_->setPage((v & 0x40) != 0);
                // MAME set_memory_overlay(0): via2_out_a(0x3f) → glue &= $C0 == 0.
                if (!overlay_) {
                    glueRamSize_ = 0x00;
                    refreshVia2PortA();
                }
            } else if (reg == Via6522::ORA || reg == Via6522::ORA_NH) {
                // MAME via2_out_a(data): glue from the written byte, not portA().
                glueRamSize_ = uint8_t(v & 0xC0);
                applyRamBank();
                refreshVia2PortA();
            } else {
                glueRamSize_ = uint8_t(via.portA() & 0xC0);
                applyRamBank();
                refreshVia2PortA();
            }
        } else {
            via.write(reg, uint8_t(v & 0xFF));
            if ((v >> 8) & 0xFF) via.write(reg, uint8_t(v >> 8));
        }
        if (isVia1) {
            if (reg == Via6522::ORB || reg == Via6522::DDRB || reg == Via6522::SR
                || reg == Via6522::ACR)
                adbVia_.sync();
            // Mac II Slot Manager $6DD8: after ORB selects a NuBus slot the
            // card clocks VIA1 SR (shift-in). Re-arm IFR.SHIFT only while
            // soft-flag bit5 @$15D(A3) is set — unbounded ORB→SHIFT livelocks
            // in $70xx after the wait completes.
            // LLE ADB: NEVER fire this — A3 here is ADBBase ($CF8) and $15D
            // is the ADB driver's own flag byte ($73E6 bset #0). The hack
            // raised a phantom SHIFT 320 cyc after every ST write ($73DC ORB
            // RMW), so the $7002 ISR flipped ACR $1C→$0C ($7092) before the
            // PIC produced a single CB1 clock and the byte handshake
            // collapsed. The real PIC's idle-timeout byte (firmware 0x044→
            // 0x065) provides the genuine SHIFT the $7100 POST wait needs.
            if (!adbVia_.lle()
                && reg == Via6522::ORB && (via.acr() & 0x1C) && (via.ierRaw() & Via6522::SHIFT)) {
                const uint32_t a3 = (uint32_t(peek8(0xCF8)) << 24) | (uint32_t(peek8(0xCF9)) << 16)
                                  | (uint32_t(peek8(0xCFA)) << 8) | peek8(0xCFB);
                if (a3 && (peek8(a3 + 0x15D) & 0x20))
                    via.armShiftComplete();
            }
            // /enable is ACTIVE LOW (PB2 = 0 selects the chip), same wiring
            // as the Plus (MacMemory). The old inverted polarity held the
            // shifter in reset during every transaction — the ROM never
            // completed a single RTC command, XPRAM read as $FF (virgin),
            // and the three StartBoot ROM patches existed to paper over it.
            rtc_.setLines(!(via.portB() & 0x04),
                          (via.portB() & 0x02) != 0,
                          (via.portB() & 0x01) != 0);
            // SE/30: VIA1 PB6=0 enables the slot-$E VBL (MAME
            // se30_via_out_b); disabling clears the pending slot interrupt —
            // that IS the video driver's ISR acknowledge.
            if (model_ == Model::SE30
                && (reg == Via6522::ORB || reg == Via6522::DDRB)) {
                const bool en = (via.portB() & 0x40) == 0;
                if (!en) nubus_.setSlotIrq(14, false);
                se30VblEnable_ = en;
            }
        } else if (reg == Via6522::ORB || reg == Via6522::DDRB) {
            // MAME via2_out_b: PB7 level chains into VIA1 CA1 (60.15 Hz).
            const bool pb7 = (via.portB() & 0x80) != 0;
            if (pb7 != via2Pb7_) {
                via2Pb7_ = pb7;
                if (!pb7) via1_.raiseCa1();
                updateIrq();
            }
            // MAME hmmu_via2_out_b: PB3=0 → HMMU_ENABLE_II, PB3=1 → disable.
            updateHmmuFromVia2();
            // PB0 → the CPU's /CDIS (cdisAsserted, MacIIMemory.h).
            updateCdis();
        }
        if (!isVia1 && reg == Via6522::IFR)
            via2Irq_ = via.irqAsserted();
        updateIrq();
        return 0;
    }
    if (isVia1 && reg == Via6522::ORB) refreshVia1PortB();
    if (!isVia1 && reg == Via6522::ORA) refreshVia2PortA();
    uint8_t lo = via.read(reg);
    if (isVia1 && adbViaTrace_ && (reg == Via6522::SR || reg == Via6522::IFR
                                    || reg == Via6522::ORB))
        std::fprintf(stderr, "via1: rd reg=%X -> %02X pc=%08X clk=%lld\n",
                     reg, lo, cpu_ ? unsigned(cpu_->getPC()) : 0u,
                     cpu_ ? (long long)cpu_->getClock() : 0);
    updateIrq();
    if (!isVia1 && reg == Via6522::IFR)
        via2Irq_ = via.irqAsserted();
    return uint16_t(lo) | (uint16_t(lo) << 8);
}

uint8_t MacIIMemory::scsiDma(bool /*berIfNoDrq*/) {
    // 68020 has no Moira extBusError path (assert M68030 only). A thrown
    // MmuBusError stacks an 030 frame and double-faults once the SCSI
    // Manager probes PDMA without DRQ. Soft-fail: the blind longword
    // loops terminate on byte count; BSR.DRQ is still polled in software.
    if (!scsi_.drqActive()) return 0xFF;
    const uint8_t d = scsi_.dmaRead();
    scsiLine();
    return d;
}

void MacIIMemory::scsiDmaW(uint8_t v, bool /*berIfNoDrq*/) {
    if (!scsi_.drqActive()) return;
    scsi_.dmaWrite(v);
    scsiLine();
}

void MacIIMemory::updateHmmuFromVia2() {
    // MAME macii.cpp hmmu_via2_out_b: (data & 0x8) ? DISABLE : ENABLE_II.
    const bool was = hmmu24_;
    hmmu24_ = (via2_.portB() & 0x08) == 0;
    // 24-bit ↔ 32-bit is a different address map for the same program
    // counter (physAddr above), and nothing in a cached window or block
    // could notice — the System flips this once, during startup.
    if (was != hmmu24_) jitMapChanged();
}

uint32_t MacIIMemory::physAddr(uint32_t addr) const {
    // On the 68030 IIx/IIcx, once the ROM/System turns the 030's own PMMU on
    // (TC bit 31), Moira has already translated logical→physical here — the
    // GLUE 24-bit remap must NOT run on top or it double-translates and the
    // boot wedges mid-System (SCSI freezes ~351 cmds). The 020's HMMU has no
    // such register, so the GLUE remap is always its 24-bit path. (Same split
    // as V8Memory: LC 020 = SW HMMU mask, LC II 030 = Moira PMMU.)
    if (is030() && cpu_ && (cpu_->getTC() & 0x80000000u)) return addr;
    // MAME m68kmmu.h hmmu_translate_addr — Mac II style (ENABLE_II).
    if (!hmmu24_) return addr;
    uint32_t out = addr & 0x00FFFFFFu;
    if (out >= 0x800000u && out <= 0x8FFFFFu)
        out |= 0x40000000u;                  // ROM
    else if (out >= 0x900000u && out <= 0xEFFFFFu) {
        out = 0xF0000000u;                   // NuBus slot
        out |= (addr & 0x00F00000u) << 4;
        out |= addr & 0x000FFFFFu;
    } else if (out >= 0xF00000u)
        out |= 0x50000000u;                  // I/O
    return out;
}

// ── JIT memory hooks (src/jit/POM68K_JIT.md § 4) ────────────────────────
// The RAM half of both spans, factored out because codeSpan and dataSpan
// answer it identically: an index into ram_ plus how far the GLUE window
// stays linear from there. Mirrors ramAt() case for case — the two must
// never disagree, or the window would serve bytes read8Decoded does not.
const uint8_t* MacIIMemory::ramSpan(uint32_t addr, uint32_t& len) const {
    if (addr < ramSize_) {
        len = ramSize_ - addr;
        return &ram_[addr];
    }
    // MAME via2_out_a for 8 MiB: bank A mirrored at [8 MiB, 12 MiB).
    if (ramSize_ == 0x800000 && addr < 0x00C00000u) {
        len = 0x00C00000u - addr;
        return &ram_[addr - 0x800000];
    }
    len = 0;
    return nullptr;
}

const uint8_t* MacIIMemory::codeSpan(uint32_t phys, uint32_t& len) const {
    len = 0;
    const uint32_t a = physAddr(phys);
    if (a < 0x40000000u) {
        // Overlay up: low memory IS the ROM, but only until the next VIA1
        // PA4 write moves the whole map. Refused rather than tracked — the
        // overlay lives for a few hundred milliseconds of a boot, and one
        // less transient alias is worth more than the window over it.
        if (overlay_) return nullptr;
        // RAM only through a name the WRITE GUARD also uses. The guard is
        // keyed on what the probe reported (JitEngine::markPages takes the
        // address handed to this function), while write8Decoded notes the
        // physAddr'd one — so a RAM address the GLUE remaps must not be
        // served, or a store through the canonical name would never trip a
        // block recorded through the mirrored one. In 32-bit mode physAddr
        // is identity; in 24-bit mode it is identity for everything below
        // $800000, which is all the RAM there is down there. What this
        // refuses is exactly the high-byte aliases ($01000400 for $400).
        if (a != phys) return nullptr;
        return ramSpan(a, len);
    }
    if (a < 0x50000000u) {                       // ROM, mirrored every 256 KB
        const uint32_t o = (a - 0x40000000u) & (kRomSize - 1);
        len = kRomSize - o;
        return rom_.data() + o;
    }
    return nullptr;                              // I/O, NuBus, open bus
}

uint8_t* MacIIMemory::dataSpan(uint32_t phys, uint32_t& len, bool write) {
    len = 0;
    const uint32_t a = physAddr(phys);
    if (a < 0x40000000u) {
        if (overlay_) return nullptr;
        if (a != phys) return nullptr;           // see codeSpan
        return const_cast<uint8_t*>(ramSpan(a, len));
    }
    if (!write && a < 0x50000000u) {
        const uint32_t o = (a - 0x40000000u) & (kRomSize - 1);
        len = kRomSize - o;
        return rom_.data() + o;
    }
    return nullptr;
}

void MacIIMemory::jitMapChanged() {
    if (jitGuard_) jitGuard_->invalidate();
    if (cpu_) { cpu_->pomJitDtlbFlush(); cpu_->closeFetchWindow(); }
}

uint8_t MacIIMemory::read8Mapped(uint32_t addr) {
    return read8Decoded(physAddr(addr));
}

uint8_t MacIIMemory::read8Decoded(uint32_t addr) {
    if (addr < 0x40000000u) {
        if (overlay_) {
            if (addr < kRomSize) return rom_[addr];
            return 0xFF;
        }
        if (const uint8_t* p = ramAt(addr)) return *p;
        return 0xFF;
    }
    if (addr >= 0x40000000u && addr < 0x50000000u)
        return rom_[(addr - 0x40000000u) & (kRomSize - 1)];

    uint32_t ioOff = 0;
    if (isIo(addr, ioOff)) {
        if (ioOff < 0x2000 || (ioOff >= 0x40000 && ioOff < 0x42000)) {
            uint32_t voff = ioOff & 0x1FFF;
            uint16_t w = viaAccess(via1_, voff, false, 0, true);
            return uint8_t(w >> 8);
        }
        if (ioOff < 0x4000) {
            uint16_t w = viaAccess(via2_, ioOff - 0x2000, false, 0, false);
            return uint8_t(w >> 8);
        }
        if (ioOff < 0x6000) {
            const Rearm rearm{*this};
            if (cpu_) cpu_->flushTicks();
            int ch = (ioOff >> 1) & 1;
            uint8_t d = ((ioOff >> 2) & 1) ? scc_.readData(ch) : scc_.readCtl(ch);
            sccIrq_ = scc_.irqAsserted();
            updateIrq();
            return d;
        }
        // $6000 page = DRQ+/BERR ($C08); $12000 window = no-/BERR ($C04).
        if (ioOff >= 0x6000 && ioOff < 0x8000)
            return scsiDma(true);
        if (ioOff >= 0x12000 && ioOff < 0x14000)
            return scsiDma(false);
        if (ioOff >= 0x10000 && ioOff < 0x12000) {
            // MAME scsi_r: reg = (word_offset >> 3) & 0xf ≡ byte_off >> 4.
            const uint32_t rel = ioOff - 0x10000;
            int reg = (rel >> 4) & 7;
            // pseudo-DMA read: word offset $130 → byte $260 into the window
            if (reg == 6 && (rel & ~3u) == 0x260) return scsiDma();
            const uint8_t d = scsi_.read(reg);
            if (reg == Ncr5380::R_RPI) scsiLine();
            return d;
        }
        if (ioOff >= 0x14000 && ioOff < 0x16000) {
            const Rearm rearm{*this};
            if (cpu_) cpu_->flushTicks();
            return asc_.read(ioOff - 0x14000);
        }
        if (ioOff >= 0x16000 && ioOff < 0x18000) {
            const Rearm rearm{*this};
            if (cpu_) { cpu_->stall(5); cpu_->flushTicks(); }
            return swim_.read((ioOff >> 9) & 0xF);
        }
        return 0xFF;                             // open bus (map probe)
    }

    if (addr >= 0x90000000u && addr < 0xFF000000u)
        return nubus_.read8(addr);
    // 24-bit NuBus slot window $s00000 (s=$9..$E)
    if (addr >= 0x00900000u && addr < 0x00F00000u)
        return nubus_.read8(addr);
    return 0xFF;                                 // unmapped: open bus
}

uint16_t MacIIMemory::read16Mapped(uint32_t addr) {
    addr = physAddr(addr);
    if (addr >= 0x50000000u && addr < 0x60000000u) {
        uint32_t ioOff = 0;
        if (isIo(addr, ioOff)) {
            if (ioOff < 0x2000 || (ioOff >= 0x40000 && ioOff < 0x42000))
                return viaAccess(via1_, ioOff & 0x1FFF, false, 0, true);
            if (ioOff < 0x4000)
                return viaAccess(via2_, ioOff - 0x2000, false, 0, false);
            // MAME macii.cpp iwm_r: one device read reflected on both
            // lanes. Two byte reads pop two ISM FIFO/parameter entries.
            if (ioOff < 0x6000 || (ioOff >= 0x16000 && ioOff < 0x18000)) {
                uint8_t d = read8Decoded(addr);
                return uint16_t(d) | (uint16_t(d) << 8);
            }
        }
    }
    return uint16_t(read8Decoded(addr) << 8) | read8Decoded(addr + 1);
}

void MacIIMemory::write8Mapped(uint32_t addr, uint8_t v) {
    write8Decoded(physAddr(addr), v);
}

void MacIIMemory::write8Decoded(uint32_t addr, uint8_t v) {
    if (addr < 0x40000000u) {
        if (overlay_) return;
        if (uint8_t* p = ramAt(addr)) {
            // The guard is keyed on the address the window probe reported,
            // which codeSpan pins to this same space. On an 8 MiB board one
            // RAM byte carries TWO bus addresses (bank A is mirrored at
            // [8 MiB, 12 MiB)), so note BOTH: a write through either view
            // has to kill a block recorded through the other.
            if (jitGuard_) {
                jitGuard_->note(addr, 1);
                if (ramSize_ == 0x800000) {
                    if (addr < 0x400000)      jitGuard_->note(addr + 0x800000, 1);
                    else if (addr >= 0x800000) jitGuard_->note(addr - 0x800000, 1);
                }
            }
            *p = v;
        }
        return;
    }
    if (addr >= 0x40000000u && addr < 0x50000000u) return;

    uint32_t ioOff = 0;
    if (isIo(addr, ioOff)) {
        if (ioOff < 0x2000 || (ioOff >= 0x40000 && ioOff < 0x42000)) {
            viaAccess(via1_, ioOff & 0x1FFF, true, v, true);
            return;
        }
        if (ioOff < 0x4000) {
            viaAccess(via2_, ioOff - 0x2000, true, v, false);
            return;
        }
        if (ioOff < 0x6000) {
            const Rearm rearm{*this};
            if (cpu_) cpu_->flushTicks();
            int ch = (ioOff >> 1) & 1;
            if ((ioOff >> 2) & 1) scc_.writeData(ch, v);
            else scc_.writeCtl(ch, v);
            sccIrq_ = scc_.irqAsserted();
            updateIrq();
            return;
        }
        if (ioOff >= 0x6000 && ioOff < 0x8000) {
            scsiDmaW(v, true); return;
        }
        if (ioOff >= 0x12000 && ioOff < 0x14000) {
            scsiDmaW(v, false); return;
        }
        if (ioOff >= 0x10000 && ioOff < 0x12000) {
            const uint32_t rel = ioOff - 0x10000;
            int reg = (rel >> 4) & 7;
            // pseudo-DMA write: word offset $100 → byte $200 into the window
            if (reg == 0 && rel == 0x200) { scsiDmaW(v); return; }
            scsi_.write(reg, v);
            scsiLine();
            return;
        }
        if (ioOff >= 0x14000 && ioOff < 0x16000) {
            const Rearm rearm{*this};
            if (cpu_) cpu_->flushTicks();
            asc_.write(ioOff - 0x14000, v); return;
        }
        if (ioOff >= 0x16000 && ioOff < 0x18000) {
            const Rearm rearm{*this};
            if (cpu_) { cpu_->stall(5); cpu_->flushTicks(); }
            swim_.write((ioOff >> 9) & 0xF, v);
            return;
        }
        return;                                    // open bus
    }

    if (addr >= 0x90000000u && addr < 0xFF000000u) {
        nubus_.write8(addr, v);
        return;
    }
    if (addr >= 0x00900000u && addr < 0x00F00000u) {
        nubus_.write8(addr, v);
        return;
    }
}

void MacIIMemory::write16Mapped(uint32_t addr, uint16_t v) {
    addr = physAddr(addr);
    if (addr >= 0x50000000u && addr < 0x60000000u) {
        uint32_t ioOff = 0;
        if (isIo(addr, ioOff)) {
            if (ioOff < 0x2000 || (ioOff >= 0x40000 && ioOff < 0x42000)) {
                viaAccess(via1_, ioOff & 0x1FFF, true, v, true);
                return;
            }
            if (ioOff < 0x4000) {
                viaAccess(via2_, ioOff - 0x2000, true, v, false);
                return;
            }
            // iwm_w gives the low lane priority on a full word transfer.
            if (ioOff >= 0x16000 && ioOff < 0x18000) {
                write8Decoded(addr + 1, uint8_t(v));
                return;
            }
        }
    }
    write8Decoded(addr, uint8_t(v >> 8));
    write8Decoded(addr + 1, uint8_t(v));
}

uint8_t MacIIMemory::peek8(uint32_t addr) const {
    addr = physAddr(addr);
    if (!overlay_) {
        if (const uint8_t* p = ramAt(addr)) return *p;
    }
    if (addr >= 0x40000000u && addr < 0x50000000u)
        return rom_[(addr - 0x40000000u) & (kRomSize - 1)];
    if (addr < 0x40000000u && overlay_ && addr < kRomSize)
        return rom_[addr];
    return 0xFF;
}

// The nearest of the devices' own events. Not here: the 5380 and the Sony
// drives, which move on an access alone, and the CD transport.
int MacIIMemory::cyclesToNextEvent() const {
    using Events = pom68k::EventBounds;
    // The ADB transceiver's PIC1654S. The HLE byte model keeps its former
    // batch: its own bound is 1 whenever no transaction timer is armed.
    int best = adbVia_.lle() ? adbVia_.cyclesToNextEvent() : 64;
    // Both 6522s on φ2 = C15M / 20, an exact ratio here
    events_.take(Events::Via, best, [&] {
        const int n = std::min(via1_.cyclesToNextEvent(), via2_.cyclesToNextEvent());
        return n == Events::kNone ? Events::kNever : int64_t(n) * 20 - viaPhase_;
    });
    events_.take(Events::Ca1, best, [&] { return int64_t(kCpuHz / 60 - tickAcc_); });
    events_.take(Events::Second, best, [&] { return int64_t(kCpuHz - secAcc_); });
    events_.take(Events::Asc, best, [&] { return int64_t(asc_.cyclesToNextEvent()); });
    events_.take(Events::Scc, best, [&] {
        const int n = scc_.cyclesToNextEvent();
        return n == Events::kNone ? Events::kNever : int64_t(n);
    });
    // The quadrature mouse (its phase starts over at each step's time)
    best = std::min({best, mouse_.cyclesToPhaseWrap(), swim_.cyclesToNextEvent()});
    // A card's edge. (A register write that brings it nearer is seen at the
    // deadline already set, a sound sample away at most.)
    best = int(std::min<int64_t>(best, nubus_.cyclesToNextEvent()));
    // tick() raises CB1 again under a sound interrupt left asserted
    if (asc_.irqAsserted() && (via2_.ierRaw() & Via6522::CB1) && !(via2_.ifrRaw() & Via6522::CB1))
        best = std::min(best, 64);
    return std::max(best, 1);
}

void MacIIMemory::tick(int cpuCycles) {
    events_.advance(cpuCycles);
    // CD-DA transport: a play started with PLAY AUDIO moves on MACHINE time,
    // 75 sectors a second, and every sector the head passes goes out on the
    // drive's own audio lead (ScsiDisk::advanceAudioCycles, CdAudioSink.h).
    cdPump_.advance(scsiDisks_, cpuCycles, cpuHz());

    tickCalls_++;
    viaPhase_ += cpuCycles;
    int t = viaPhase_ / 20;
    viaPhase_ %= 20;
    if (t) {
        if (via1_.tick(t)) updateIrq();
        via2_.tick(t);
        // Only IER-enabled IFR bits raise IPL (MAME via6522). A sticky
        // via2Irq_=true on any T1 underflow with IER empty pinned IPL at 2
        // and starved the VIA1 VBL path the $6DD8 wait needs.
        via2Irq_ = via2_.irqAsserted();
        if (via2Irq_) updateIrq();
    }
    adbVia_.tick(cpuCycles);
    if (cpu_) adbVia_.syncTo(cpu_->machineClock());  // LLE: advance the PIC (no-op in HLE)
    asc_.tick(cpuCycles);
    // Classic ASC half-empty is edge + empty-cycle (see Asc.cpp); VIA2 CB1
    // is edge-only. Re-latch IFR.CB1 while the line stays asserted so a
    // level ASC IRQ is not lost after the first IFR clear.
    if (asc_.irqAsserted() && (via2_.ierRaw() & Via6522::CB1)
        && !(via2_.ifrRaw() & Via6522::CB1))
        via2_.raiseCb1();
    // MAME scsi_irq → VIA2 CB2 active-low (write_cb2(state ^ 1)).
    via2_.setCb2(!scsi_.irqAsserted());
    via2Irq_ = via2_.irqAsserted();
    updateIrq();
    swim_.tick(cpuCycles);
    drive_.tick(cpuCycles);
    externalDrive_.tick(cpuCycles);
    // SCC time base: SDLC Tx underrun (frame end) + LLAP Rx pacing. The
    // DCD mouse path recomputes sccIrq_ at access time; frame events land
    // between accesses, so recompute here too (same as Q605Memory).
    if (scc_.tick(cpuCycles) || sccIrq_ != scc_.irqAsserted()) {
        sccIrq_ = scc_.irqAsserted();
        updateIrq();
    }
    int stepped = mouse_.tick(cpuCycles);
    if (stepped) {
        if (stepped & 1) scc_.setDcd(1, mouse_.x1);
        if (stepped & 2) scc_.setDcd(0, mouse_.y1);
        sccIrq_ = scc_.irqAsserted();
        updateIrq();
    }
    nubus_.tick(cpuCycles);

    tickAcc_ += cpuCycles;
    if (tickAcc_ >= kCpuHz / 60) {
        tickAcc_ -= kCpuHz / 60;
        frameCount_++;               // raster beam sequence (VideoBeam)
        // SE/30 internal-video VBL → slot $E (MAME vblank_irq): the phase
        // toggle asserts every other frame; the driver acknowledges by
        // flipping VIA1 PB6. MAME parity — do not "fix" to 60 Hz here.
        if (model_ == Model::SE30 && se30VblEnable_) {
            se30VblPhase_ = !se30VblPhase_;
            if (!se30VblPhase_) nubus_.setSlotIrq(14, true);
        }
        // The 8•24 holds its slot line until its driver acknowledges, as
        // the hardware and MAME do; Toby pulses it every frame. When the
        // first VBL lands before the slot handler is installed,
        // nubusSlotIrq() withholds the CA1 edge — and a held line never
        // makes another, so the slot VBL queue (jCrsrTask: the cursor)
        // would never run. Deliver the withheld edge once a handler
        // exists. Everything read here is saved state; Toby never enters.
        if (card824_ && card824_->irqLevel() &&
            !(via2_.ifrRaw() & Via6522::CA1) &&
            (via2_.ierRaw() & Via6522::CA1) && via2Ca1SlotTaskArmed(0)) {
            via2_.raiseCa1();
            via2Irq_ = via2_.irqAsserted();
            updateIrq();
        }
        // Prefer VIA2 PB7→VIA1 CA1 when the ROM has armed that path; otherwise
        // pulse CA1 directly so VBL still arrives (MAME scanline / via2_out_b).
        via1_.raiseCa1();
        vblPulses_++;
        if (!via1_.irqAsserted()) ++vblPulseNoIrq_;
        updateIrq();
    }
    secAcc_ += cpuCycles;
    if (secAcc_ >= kCpuHz) {
        secAcc_ -= kCpuHz;
        rtc_.tickSecond();
        via1_.raiseCa2();
        updateIrq();
    }
}
