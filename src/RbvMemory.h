// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Mac IIsi / IIci memory map + RBV (RAM-Based Video) ──
// RBV is the direct ancestor of the V8/VASP/Sonora line (MAME rbv.cpp:6-9)
// — it originated the pseudo-VIA and the video-out-of-system-RAM those
// chips inherited. The IIsi (MAME maciici.cpp "Erickson/Rafiki/Hobie Cat")
// is the IIci cost-reduced: 68030 @ 20 MHz, Egret ADB (344S0100) instead
// of the PIC ADB modem + discrete RTC, same RBV/MDU core. Map (maciici.cpp
// maciici_map, all windows mirror $00F00000): contiguous RAM at
// $00000000, the 512 KB ROM at $40000000 (mirrored; any read clears the
// boot overlay, rom_switch_r), VIA1 at +$00000 AND +$40000, SCC +$04000,
// SCSI 5380 +$10000 with pseudo-DMA at +$06000/+$12000, discrete ASC
// (version $00, the Mac II cell) +$14000, SWIM1 +$16000, RBV +$24000 =
// Bt478 DAC (MSB byte lane of each longword — the Ariel register model)
// and +$26000 = pseudo-VIA. There is NO machine-ID longword: the ROM
// reads VIA1 PA = $97 (via_in_a_iisi $96 | diag-disabled bit 0) and the
// monitor sense through the pseudo-VIA video-config hook (montype << 3).
// The framebuffer is the START of system RAM (rbv.cpp set_ram_info).
// Unmapped I/O reads back 0 (MAME parity — the LC III+ lesson).
//
// The **Mac IIci** (`iici=true`) is the same RBV map with a different ADB +
// clock front end (MAME `maciici.cpp maciici`): instead of the IIsi's Egret
// it carries the **ADB modem** — a PIC1654S transceiver (`AdbVia`, firmware
// `roms/adbmodem/342s0440-b.bin`) on VIA1 CB1/CB2 + PB4/PB5 — and a
// **discrete RTC** (343-0042) on VIA1 PB0-2/CA2, exactly the Centris/Mac II
// wiring. VIA1 PA reads `$C7` — MAME's `0xC6 | BIT(config,1)` with the
// diagnostic disabled, so PA0 = 1; reading back `$C6` puts the ROM in its
// VIA-T2 burn-in loop forever (RbvMemory.cpp:168). PB reads the RTC
// serial data (PB0) + /ADB-IRQ
// (PB3); there is no MCU reset-hold, so the 68030 runs from power-on. Its
// three NuBus slots read 0 (empty, MAME-unmapped parity). 68030 @ 25 MHz,
// ROM `$368CADFE`.
// Sources: MAME maciici.cpp + rbv.cpp + adbmodem.cpp (fetched 2026-07-25).
// Gates: tests/iisi_boot_etalon.cpp, tests/iici_boot_etalon.cpp.

#pragma once
#include "PollHold.h"
#include "DeviceSnapshot.h"
#include "EventBounds.h"
#include "CoreConfig.h"
#include "BusPort.h"
#include "DaynaPortBus.h"
#include "jit/JitGuard.h"
#include "Via6522.h"
#include "PseudoVia.h"
#include "Egret.h"
#include "CudaLle.h"
#include "AdbBus.h"
#include "AdbVia.h"
#include "Rtc.h"
#include "Ariel.h"
#include "Asc.h"
#include "Ncr5380.h"
#include "CdAudioPump.h"
#include "ScsiDisk.h"
#include "Swim1.h"
#include "SonyDrive.h"
#include "Scc8530.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class RbvCpu;

class RbvMemory {
public:
    // The registry this machine reports its LLE/HLE outcomes into.
    // Injected with CoreConfig so a session owns it instead of the
    // process (2026-08-27); save states and the Périphériques window
    // read it back from the machine rather than from a global.
    pom68k::lle::Registry& lleRegistry() const { return *lle_; }

    static constexpr uint32_t kRomSize = 0x80000;    // 512 KB
    static constexpr int64_t  kCpuHz = 20000000;     // IIsi (maciici.cpp:654)
    static constexpr int64_t  kCpuHzCi = 25000000;   // IIci (maciici.cpp:528)
    static constexpr int64_t  kViaHz = 783360;       // C7M / 10

    // iici: the ADB-modem + discrete-RTC front end (no Egret, no reset hold);
    // otherwise the IIsi's Egret 344S0100.
    explicit RbvMemory(const pom68k::CoreConfig& coreConfig,
                       uint32_t totalRam = 0x800000,
                       int64_t cpuHz = kCpuHz, bool iici = false);
    int64_t cpuHz() const { return cpuHz_; }
    bool isIIci() const { return iici_; }

    bool loadRom(const std::vector<uint8_t>& data);  // 512 KB flat image
    void reset();

    uint8_t  read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    void     write8(uint32_t addr, uint8_t v);
    void     write16(uint32_t addr, uint16_t v);
    uint8_t  peek8(uint32_t addr) const;             // side-effect-free

    void setCpu(RbvCpu* cpu) { cpu_ = cpu; }

    // ── JIT hooks (src/jit/POM68K_JIT.md, 030 extension 2026-07-28) ────
    // Same contract as Q605Memory's: codeSpan/dataSpan hand the JIT host
    // pointers to PLAIN memory only — flat RAM below the bank top, ROM once
    // the overlay is down (reading the ROM window clears it, a side effect
    // a const probe cannot perform). I/O and the machine-ID longword are
    // refused; a store to ROM is refused.
    const uint8_t* codeSpan(uint32_t phys, uint32_t& len) const;
    uint8_t* dataSpan(uint32_t phys, uint32_t& len, bool write);
    // Every path that can deposit code in guest RAM on an RBV board passes
    // CodeGuard::note(): the only two `ram_` store sites are write8/write16
    // and both note() before storing; the 5380's pseudo-DMA port is
    // read/written by guest MOVEs (scsiDma_/scsiDmaW_ touch the device,
    // never RAM); SWIM1/SonyDrive and the SCC are polled; the Egret MCU
    // sits behind the VIA shift register; the ASC plays from its own FIFO;
    // and the RBV's own video reads the framebuffer out of system RAM
    // through a const pointer — it never writes. Generated-code stores
    // cross the DTLB codeMask into pomJitWrite → write8/16, and dataSpan()
    // hands the write window out only under that same engine-side codeMask.
    // No device on the IIsi/IIci masters the bus. `store_inventory_test`
    // pins each of these source properties; a board that grows a bus
    // master (a NuBus card with DMA) must flip this back and take the CACR
    // SMC flush with it (RbvCpu::didChangeCACR).
    static constexpr bool kJitStoreInventoryComplete = true;

    void setJitGuard(jit::CodeGuard* g) { jitGuard_ = g; }
    uint32_t ramBytes() const { return totalRam_; }
    void jitMapChanged();
    void updateIrq();
    int iplLevel() const;            // SCC=4 > RBV pseudo-VIA=2 > VIA1=1

    void tick(int cpuCycles);        // VIA timers, 60.15 Hz CA1, VBL, MCU…
    // Machine cycles until a device next does something by itself.
    int cyclesToNextEvent() const;

    Via6522& via1() { events_.forget(Events::Via); return via_; }   // the caller may arm a timer
    PseudoVia& pseudoVia() { return pvia_; }
    Egret& egret() { return egret_; }
    AdbBus& adb() { return adb_; }
    AdbVia& adbVia() { return adbVia_; }   // IIci PIC1654S ADB modem
    Rtc& rtc() { return rtc_; }            // IIci discrete 343-0042
    Ariel& dac() { return dac_; }    // Bt478 — the Ariel register model
    AscV8& asc() { events_.forget(Events::Asc); return asc_; }
    int ascAvailable() const { return asc_.available(); }
    int16_t ascPop() { return asc_.pop(); }
    Ncr5380& scsi() { return scsi_; }
    // A wait loop's register (PollHold.h)
    // (The ADB byte model counts by the tick() it is given: no two are made one.)
    int pollHold(uint32_t a) const {
        const uint32_t low = a >> 24 == 0x50 ? a & 0xFFFFF : 0;
        return low >= 0x14000 && iici_ && !adbVia_.lle() ? 0 : pom68k::pollHoldIo(low, scsi_, asc_, true);
    }
    void pollSkipped(uint32_t a, uint32_t reads) { pom68k::pollSkippedIo(a >> 24 == 0x50 ? a & 0xFFFFF : 0, scsi_, reads); }
    ScsiDisk& scsiDisk() { return scsiDisks_[0]; }
    // The DaynaPort SCSI/Link, if POM68K_DAYNAPORT put one on the bus
    // (DaynaPortBus.h); AtalkHub wires it to the in-process NAT.
    DaynaPort& daynaPort() { return dayna_; }
    bool attachScsi(const std::string& path, bool writeBack = false, int id = 0) {
        if (id < 0 || id > 6 || !scsiDisks_[id].open(path, writeBack)) return false;
        scsi_.attach(&scsiDisks_[id], id);
        return true;
    }
    // The reverse of attachScsi, for a FIXED disk the guest has let go of
    // (docs/SCSI_HOTPLUG.md § 7): the target leaves the bus between two
    // quanta and the image is dropped. The host decides WHEN — only once
    // the guest's VCB queue no longer holds a volume on that bay
    // (GuestScsiView); this call does not look. False and nothing changed
    // when no fixed disk sits there, or while the controller has a
    // session open on it (`scsi().sessionOn(id)`; MachineHost retries).
    // The CD bays keep their drive: that is ejectBayMedia.
    bool detachScsi(int id) {
        if (id < 1 || id > 6 || scsiDisks_[id].cdrom() || !scsiDisks_[id].present())
            return false;
        if (!scsi().detach(id)) return false;
        scsiDisks_[id].close();
        return true;
    }
    // Mount a CD image (.iso/.cdr/.toast) at a SCSI ID. MAME puts the
    // Mac's CD-ROM at ID 3 (maciivx.cpp:323); the target stays present
    // across an eject so the guest sees an empty drive, not a gap.
    bool attachCdrom(const std::string& path, int id = 3) {
        if (id < 0 || id > 6 || !scsiDisks_[id].openCdrom(path)) return false;
        scsi_.attach(&scsiDisks_[id], id);
        return true;
    }
    // An empty CD drive on the bus at boot: the ROM's probe sees it, the
    // driver polls it, and media hot-inserted later mounts without a
    // reboot (ScsiDisk raises UNIT ATTENTION / $28 on the change).
    bool attachCdromEmpty(int id) {
        if (id < 1 || id > 6) return false;
        scsiDisks_[id].attachCdromEmpty();
        scsi_.attach(&scsiDisks_[id], id);
        return true;
    }
    bool bayIsCdrom(int id) const {
        return id >= 1 && id <= 6 && scsiDisks_[id].cdrom()
            && scsiDisks_[id].present();
    }
    // Media in/out of an existing CD bay, mid-run (machine thread only).
    bool insertBayMedia(int id, const std::string& path) {
        return bayIsCdrom(id) && scsiDisks_[id].openCdrom(path);
    }
    void ejectBayMedia(int id) {
        if (bayIsCdrom(id)) scsiDisks_[id].eject();
    }
    Swim1& swim() { return swim_; }
    SonyDrive& internalDrive() { return drive_; }
    SonyDrive& externalDrive() { return externalDrive_; }
    // No external floppy port on this board: drive B stays unwired, as MAME's
    // second connector is `add_35_nc` here (CHANGELOG 2026-10-02 (late night)).
    // `storage_profile_test` holds this to the catalogue's externalFloppy.
    static constexpr bool externalFloppyPort() { return false; }
    // Floppy boost gate input (RbvCpu::pollBoostGate) — the Cpu030/V8
    // pattern, CHANGELOG 2026-08-05 (eighth).
    bool floppyStreaming() const {
        return drive_.motorOn() || externalDrive_.motorOn();
    }
    bool insertDisk(const std::string& path) { return drive_.insert(path); }
    void ejectDisk() { drive_.eject(); }
    bool insertExternalDisk(const std::string&) { return false; }   // no port
    void ejectExternalDisk() { externalDrive_.eject(); }
    void attachDriveSounds(FloppySoundSink* floppy, FloppySoundSink* hdd) {
        drive_.setSoundSink(floppy);
        externalDrive_.setSoundSink(floppy);
        for (ScsiDisk& d : scsiDisks_) d.setSoundSink(hdd);
    }
    // The CD-audio lead. A playing disc is decoded by the drive and
    // mixed as analog on a real machine, so its samples go to the host
    // beside the mechanisms, never through the sound chip
    // (CdAudioSink.h).
    void attachCdAudioSink(CdAudioSink* cd) {
        for (ScsiDisk& d : scsiDisks_) d.setCdAudioSink(cd);
    }
    // A firmware RESET_SYSTEM ($11) latched a warm restart (the Finder's
    // "Restart"). One-shot: the CPU wrapper consumes it at a run boundary
    // and resets itself there, never from inside the memory callback that
    // raised it. Binding: this class's constructor.
    bool consumeRestart() {
        bool r = restartPending_;
        restartPending_ = false;
        // The reset's own map — ROM overlaid at 0 for the SSP/PC fetch the
        // CPU wrapper does right after this returns true — is applied HERE,
        // at the reset, and nowhere earlier. It used to be armed in
        // onCpuReset too, when the firmware pulled /RESET; but the CPU runs
        // on to the end of its slice, and an exception taken in that window
        // read its vector out of the ROM header: the Quadra 605 jumped to
        // $067C4EFA (the ROM version word) and bus-errored there forever
        // (q605_cdinstall_etalon, 2026-09-27). Arming only here also covers
        // what the first fix handled (CHANGELOG 2026-09-08): ROM fetches in
        // that window dropped the overlay again before the vector fetch.
        if (r) { overlay_ = true; jitMapChanged(); }
        return r;
    }

    bool cpuHeld() const {
        // The IIci's ADB modem does not gate the CPU — it runs from power-on
        // (MAME machine_reset only holds when an Egret is present).
        if (iici_) return false;
        return egretLleOn_ ? egretLle_.cpuHeld() : egret_.cpuHeld();
    }
    bool egretLleActive() const { return !iici_ && egretLleOn_; }
    bool adbLleActive() const { return iici_ && adbVia_.lle(); }
    CudaLle& egretLle() { return egretLle_; }
    uint8_t pramByte(int i) const {
        if (iici_) return rtc_.xpram(uint8_t(i));
        return egretLleOn_ ? egretLle_.pram(i) : egret_.pram(i);
    }
    void setPramByte(int i, uint8_t v) {
        if (iici_)            rtc_.setXpram(uint8_t(i), v);
        else if (egretLleOn_) egretLle_.setPram(i, v);
        else                  egret_.setPram(i, v);
    }
    // Host wall clock. MUST branch on the LLE flag like loadPram/keyEvent do:
    // seeding only the HLE object left the firmware MCU's own seconds counter
    // untouched, so every default (firmware-LLE) boot started at the 1904
    // epoch and wrote that back to the battery file.
    void setRtcSeconds(uint32_t s) {
        egret_.setSeconds(s);
        egretLle_.setSeconds(s);
    }
    bool loadPram(const std::string& path);
    void savePram(const std::string& path);
    void keyEvent(uint8_t code, bool down) {
        if (iici_)            adbVia_.keyEvent(code, down);
        else if (egretLleOn_) egretLle_.adbLine().keyEvent(code, down);
        else                  adb_.keyEvent(code, down);
    }
    void mouseMove(int dx, int dy) {
        if (iici_)            adbVia_.mouseMove(dx, dy);
        else if (egretLleOn_) egretLle_.adbLine().mouseMove(dx, dy);
        else                  adb_.mouseMove(dx, dy);
    }
    void mouseButton(bool down, int button = 0) {
        if (iici_)            adbVia_.mouseButton(down, button);
        else if (egretLleOn_) egretLle_.adbLine().mouseButton(down, button);
        else if (button == 0) adb_.mouseButton(down);
    }
    bool overlay() const { return overlay_; }
    Scc8530& scc() { events_.forget(Events::Scc); return scc_; }   // the caller may arm a countdown
    void sccIrqLine(bool s) { sccIrq_ = s; updateIrq(); }
    void ascIrq(bool s)  { pvia_.ascIrq(s);  updateIrq(); }
    void scsiIrq(bool s) { pvia_.scsiIrq(s); updateIrq(); }
    void scsiDrq(bool s) { pvia_.scsiDrq(s); updateIrq(); }

    // ── RBV video state (decoder in RbvVideo.h) ──
    // The framebuffer is system RAM from offset 0 (rbv.cpp screen_update
    // reads m_ram_ptr); rows are packed at hres × bpp / 8.
    const uint8_t* framebuffer() const { return ram_.data(); }
    uint8_t videoConfig() const { return videoConfig_; }    // bit 6 = off
    uint8_t videoDepth() const { return uint8_t(videoConfig_ & 7); }
    // ── Raster geometry (VideoBeam.h) ───────────────────────────────────
    // The SAME accumulator that generates the VBL — the beam is a pure
    // function of it, never a second clock.
    int64_t framePos() const { return framePos_; }
    int64_t frameCycles() const { return frameCycles_; }
    int64_t frameActiveCycles() const { return vblStart_; }
    int     frameTotalLines() const { return frameTotalLines_; }
    uint64_t frameCount() const { return frameCount_; }

    uint8_t monitorSense() const { return montype_; }
    // Plug a different monitor (1 = 640×870 portrait mono, 2 = 512×384
    // 12" RGB, 6 = 640×480 13" RGB — rbv.cpp MONTYPE); read back through
    // the pseudo-VIA video hook as montype << 3.
    void setMonitorSense(uint8_t m) { montype_ = m; recalcFrame(); }

    // A Mac ROM's first longword IS its checksum (V8Memory pattern).
    uint32_t romChecksum() const {
        if (rom_.size() < 4) return 0;
        return uint32_t(rom_[0]) << 24 | uint32_t(rom_[1]) << 16
             | uint32_t(rom_[2]) << 8  | uint32_t(rom_[3]);
    }

    // ── Save states: the machine chunk (V8Memory pattern) ───────────────
    // No VRAM chunk: on RBV the framebuffer IS system RAM. Both ADB front
    // ends travel (Egret HLE+LLE and the IIci's AdbVia/PIC + discrete RTC)
    // — the unused set is idle and costs bytes, not correctness. Out:
    // rom_, cpuHz_/iici_/egretLleOn_ (construction), cpu_/jitGuard_.
    // ── Debugger (DeviceSnapshot.h): this board's devices, read from their
    // members — VIA, SCC, floppy, SCSI, ADB and video, never a bus access.
    void debugDevices(std::vector<pom68k::dev::Snapshot>& out) const {
        using pom68k::dev::add;
        add(out, "VIA", "VIA1", via_);
        add(out, "VIA", "VIA2 (RBV)", pvia_);
        add(out, "SCC", "Z8530", scc_);
        add(out, "Floppy", "SWIM", swim_);
        add(out, "SCSI", "5380", scsi_);
        if (iici_) {
            add(out, "ADB", "ADB transceiver (PIC)", adbVia_);
            add(out, "ADB", "ADB bus", adb_);
        } else {
            if (egretLleOn_) add(out, "ADB", "Egret (firmware LLE)", egretLle_);
            else add(out, "ADB", "Egret (HLE)", egret_);
            add(out, "ADB", "ADB bus", adb_);
        }
        {
            pom68k::dev::Snapshot v;
            v.kind = "Video";
            v.name = "RBV";
            POM_DEVICE_FIELDS(v.fields, videoConfig_, montype_, framePos_, frameCount_, vblState_);
            out.push_back(std::move(v));
        }
    }
    template <class Ar> void visit(Ar& ar) {
        ar.blob(ram_);
        ar(via_, pvia_, egret_, egretLle_, adbVia_, rtc_, adb_, dac_,
           asc_, scsi_, swim_, drive_, externalDrive_, scc_, dayna_);
        for (auto& d : scsiDisks_) ar(d);
        ar(totalRam_, overlay_, sccIrq_, videoConfig_, montype_);
        ar(viaAcc_, tickAcc_, c15Acc_, secAcc_, framePos_, frameCycles_,
           vblStart_, vblState_, frameTotalLines_, frameCount_,
           restartPending_);
        events_.forgetAll();                 // derived
        if constexpr (Ar::loading) {
            jitMapChanged();
        }
    }

private:
    pom68k::lle::Registry* lle_ = &pom68k::lle::processRegistry();

    using Events = pom68k::EventBounds;
    // An access that may move a device's next event: it is asked again, and
    // the CPU's deadline placed again, once the access is over.
    struct Rearm {
        RbvMemory& m;
        Events::Source source;
        ~Rearm();
    };
    uint8_t viaAccess8(uint32_t addr, bool write, uint8_t v);
    void viaSync();                  // E-clock stall (maciici.cpp via_sync)
    void recalcFrame();              // VBL geometry from the monitor type
    void refreshVia1PortB();         // IIci: RTC data (PB0) + /ADB IRQ (PB3)
    uint8_t scsiDma_();
    void scsiDmaW_(uint8_t v);
    [[noreturn]] void busError() const;

    std::vector<uint8_t> ram_, rom_;
    Via6522 via_;
    // rbv.cpp:66 wires APPLE_PSEUDOVIA — the base device: the ASC IRQ is
    // edge-latched and the guest's IFR ack sticks.
    // The MDU's pseudo-VIA — the original one, ancestor of the V8/Sonora/
    // VASP variants (pseudovia.cpp:14-21).
    //
    // ── A documented hardware quirk BOTH emulators decline to model ────
    // MAME's own header states it (pseudovia.cpp:17-20, from Doug Brown's
    // tests on a real IIci): on the MDU ASIC — i.e. the IIci and IIsi, this
    // machine and no other — "bit 7 of 0x13 (IER) reads back as '1'
    // instead of the expected '0'"; V8 and everything after it read 0.
    // MAME then hardwires bit 7 = 0 for every flavour (pseudovia.cpp:241,
    // :432, :544) — the quirk is described and not implemented.
    //
    // POM68K keeps MAME parity here, deliberately, on three grounds:
    //   1. Modelling it would make POM68K the ONLY implementation with a
    //      bit set that no ROM was ever observed to require, on a register
    //      the oracle has no reading for — a divergence with no arbiter.
    //   2. The write side treats bit 7 as the set/clear selector, so a
    //      guest doing read-modify-write on the IER would have its "clear
    //      these sources" turned into "enable these sources" the moment
    //      bit 7 came back 1. That is a live regression risk on the IIci
    //      and IIsi boot paths, in exchange for zero observable gain.
    //   3. The gating would have to live in PseudoVia's Base flavour,
    //      which is shared with the V8-era chips where bit 7 genuinely
    //      reads 0 — and whose Base flavour already carries an open
    //      medium finding (the IER `$FF` → `$1F` store, audit table #19).
    // Reopening condition: a IIci/IIsi ROM path or a hardware trace that
    // actually depends on bit 7 reading 1. Then it becomes a new
    // PseudoVia::Flavour::Mdu, not a tweak to Base.
    PseudoVia pvia_{PseudoVia::Flavour::Base};
    Egret egret_;
    CudaLle egretLle_;               // Egret firmware LLE (344S0100) — IIsi
    bool egretLleOn_ = false;
    const bool iici_;                // IIci: ADB modem + discrete RTC front end
    uint8_t xcvrSession_() const {
        return egretLleOn_ ? egretLle_.xcvrSession() : egret_.xcvrSession();
    }
    AdbBus adb_;
    AdbVia adbVia_;                  // IIci PIC1654S ADB modem (firmware LLE)
    Rtc rtc_;                        // IIci discrete 343-0042 (VIA1 PB0-2/CA2)
    Ariel dac_;                      // Bt478 CLUT (same register model)
    AscV8 asc_{0x00};                // discrete ASC, version $00 (Mac II cell)
    Ncr5380 scsi_;
    ScsiDisk scsiDisks_[7];
    CdAudioPump cdPump_;      // see CdAudioPump.h: 1 ms grain
    DaynaPort dayna_;              // opt-in Ethernet target (DaynaPortBus.h)
    Swim1 swim_;
    SonyDrive drive_;
    SonyDrive externalDrive_;
    Scc8530 scc_;
    RbvCpu* cpu_ = nullptr;

    uint32_t totalRam_;
    int64_t  cpuHz_;
    jit::CodeGuard* jitGuard_ = nullptr;   // JIT code invalidation
    bool overlay_ = true;
    bool restartPending_ = false;   // firmware $11 → CPU reset at a boundary
    bool sccIrq_ = false;
    uint8_t videoConfig_ = 0;
    uint8_t montype_ = 6;            // 640×480 13" RGB

    // Clock dividers: VIA φ2, 60.15 Hz CA1, ASC drain + SWIM1 C15M cells,
    // montype-driven VBL.
    int64_t viaAcc_ = 0;
    int64_t tickAcc_ = 0;
    int64_t c15Acc_ = 0;
    int64_t secAcc_ = 0;             // IIci RTC 1 Hz accumulator
    int64_t framePos_ = 0;
    int64_t frameCycles_ = 0, vblStart_ = 0;
    int     frameTotalLines_ = 0;    // vtot of the sensed monitor
    uint64_t frameCount_ = 0;        // completed frames (raster beam seq)
    bool vblState_ = false;
    Events events_;

public:
    // ── CIIN, the 68030's cache inhibit input (boardCiin, MoiraCpu.h) ──
    // Negated on every read cycle: no logic on these boards drives it, so only
    // the MMU's CI bit keeps device registers out of the caches
    // (docs/CACHE_BUS_030.md § 2; the mapping each ROM sets up is measured
    // by the *_cimap_etalon gates, tests/CacheInhibitProbe.h).
    // [B] IIci: SCH mac_iici.pdf, PDF pp. 5 and 17 — CPU pin 122 on the
    //     030PU net, pulled up by 1K (R59).
    // [F] IIsi: schematic not read. Settled by: the IIsi schematic.
    static constexpr bool ciin(uint32_t) noexcept { return false; }

    // ── Bus port: width and termination (boardBusPort, MoiraCpu.h) ──
    // Per-region table: tests/bus_port_board.tsv (bus_port_board_test).
    // [B] RAM $00000000-$3FFFFFFF (the IIci's video is RAM bank A): 32-bit,
    //     the MDU asserts STERM and CBACK, so a line bursts (IIci: SCH
    //     mac_iici.pdf PDF p. 7, MDU STERM pin 89, CBACK pin 95; GMFH PDF
    //     p. 234. IIsi: DCD3 PDF pp. 69, 358, 385).
    // [B] IIci I/O $50000000-$5FFFFFFF: the MDU's /DSACK0 alone, an 8-bit
    //     port (GMFH PDF p. 181).
    // [F] ROM $40000000-$4FFFFFFF, the IIsi's I/O, NuBus/PDS
    //     $60000000-$FFFFFFFF. Settled by: the IIsi schematic, a bus capture.
    // bus-port-pending: modelled 16-bit DSACK at every address (Moira's
    //     default width); hardware RAM 32-bit STERM | CBACK, IIci I/O 8-bit.
    static constexpr pom68k::BusPort busPort(uint32_t) noexcept { return pom68k::bus::kPort16; }
};
