// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Mac IIvx / IIvi memory map + VASP gate array ──
// VASP is "V8 video on Sonora addressing" (MAME vasp.cpp:35 — like Sonora
// it puts contiguous RAM at $00000000): the 1 MB ROM at $40000000
// (mirrored ×16, any read clears the boot overlay), I/O at $50000000
// (VIA1, SCC, SCSI 5380 + pseudo-DMA, ASC-V8, SWIM1, Ariel DAC at
// +$24000, pseudo-VIA at +$26000 with the V8-style video-config /
// monitor-sense hooks), the machine ID longword at $5FFFFFFC ($A55A2015 =
// IIvx, $A55A2016 = IIvi) and 1 MB VRAM at $60000000 with a FIXED
// 2048-byte row pitch (vasp.cpp screen_update — the V8 uses 1024).
// The ADB MCU is the LC III's Egret 341S0851 (maciivx.cpp:406). CPU:
// 68030 @ 31.3344 MHz (IIvx, C32M) or 15.6672 MHz (IIvi, C15M); VIA at
// 783.36 kHz. The three NuBus slots are empty: their space reads 0 with
// no /BERR, MAME-unmapped parity (maciivx boots that way).
// Sources: MAME vasp.cpp/maciivx.cpp (fetched 2026-07-24).
// Gate: tests/iivx_boot_etalon.cpp.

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

class VaspCpu;

class VaspMemory {
public:
    // The registry this machine reports its LLE/HLE outcomes into.
    // Injected with CoreConfig so a session owns it instead of the
    // process (2026-08-27); save states and the Périphériques window
    // read it back from the machine rather than from a global.
    pom68k::lle::Registry& lleRegistry() const { return *lle_; }

    static constexpr uint32_t kRomSize = 0x100000;   // 1 MB
    static constexpr uint32_t kVramSize = 0x100000;  // 1 MB
    static constexpr int64_t  kCpuHzVx = 31334400;   // C32M (IIvx)
    static constexpr int64_t  kCpuHzVi = 15667200;   // C15M (IIvi)
    static constexpr int64_t  kViaHz = 783360;       // C7M / 10
    static constexpr uint32_t kIdIIvx = 0xA55A2015;  // maciivx.cpp:171
    static constexpr uint32_t kIdIIvi = 0xA55A2016;  // maciivx.cpp:177

    explicit VaspMemory(const pom68k::CoreConfig& coreConfig,
                        uint32_t totalRam = 0x800000,
                        int64_t cpuHz = kCpuHzVx,
                        uint32_t machineId = kIdIIvx);
    int64_t cpuHz() const { return cpuHz_; }

    bool loadRom(const std::vector<uint8_t>& data);  // 1 MB flat image
    void reset();

    uint8_t  read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    void     write8(uint32_t addr, uint8_t v);
    void     write16(uint32_t addr, uint16_t v);
    uint8_t  peek8(uint32_t addr) const;             // side-effect-free

    void setCpu(VaspCpu* cpu) { cpu_ = cpu; }

    // ── JIT hooks (src/jit/POM68K_JIT.md, 030 extension 2026-07-28) ────
    // Same contract as Q605Memory's: codeSpan/dataSpan hand the JIT host
    // pointers to PLAIN memory only — flat RAM below the bank top, ROM once
    // the overlay is down (reading the ROM window clears it, a side effect
    // a const probe cannot perform). I/O and the machine-ID longword are
    // refused; a store to ROM is refused.
    const uint8_t* codeSpan(uint32_t phys, uint32_t& len) const;
    uint8_t* dataSpan(uint32_t phys, uint32_t& len, bool write);
    // Every path that can deposit code in guest RAM on a VASP board passes
    // CodeGuard::note(): the only two `ram_` store sites are write8/write16
    // and both note() before storing; SCSI is a 5380 whose pseudo-DMA port
    // is READ/WRITTEN by guest MOVEs (scsiDma_/scsiDmaW_ touch the device,
    // never RAM — the RAM half of the transfer is an ordinary CPU store);
    // the SWIM1/SonyDrive pair is polled; the Egret MCU sits behind the VIA
    // shift register; the ASC plays from its own FIFO; the SCC is polled.
    // Generated-code stores cross the DTLB codeMask into pomJitWrite →
    // write8/16, and dataSpan() hands the write window out only under that
    // same engine-side codeMask. No device on the IIvx/IIvi masters the
    // bus. `store_inventory_test` pins each of these source properties; a
    // board that grows a bus master must flip this back and take the CACR
    // SMC flush with it (VaspCpu::didChangeCACR).
    static constexpr bool kJitStoreInventoryComplete = true;

    void setJitGuard(jit::CodeGuard* g) { jitGuard_ = g; }
    uint32_t ramBytes() const { return totalRam_; }
    void jitMapChanged();
    void updateIrq();
    int iplLevel() const;            // SCC=4 > pseudo-VIA=2 > VIA1=1

    void tick(int cpuCycles);        // VIA timers, 60.15 Hz CA1, VBL, MCU…
    // Machine cycles until a device next does something by itself.
    int cyclesToNextEvent() const;

    Via6522& via1() { events_.forget(Events::Via); return via_; }   // the caller may arm a timer
    PseudoVia& pseudoVia() { return pvia_; }
    Egret& egret() { return egret_; }
    AdbBus& adb() { return adb_; }
    Ariel& ariel() { return ariel_; }
    AscV8& asc() { events_.forget(Events::Asc); return asc_; }
    int ascAvailable() const { return asc_.available(); }
    int16_t ascPop() { return asc_.pop(); }
    Ncr5380& scsi() { return scsi_; }
    // A wait loop's register (PollHold.h)
    int pollHold(uint32_t a) const { return pom68k::pollHoldIo(a >> 24 == 0x50 ? a & 0xFFFFF : 0, scsi_, asc_, true); }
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
    // Floppy boost gate input (VaspCpu::pollBoostGate) — the Cpu030/V8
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
        return egretLleOn_ ? egretLle_.cpuHeld() : egret_.cpuHeld();
    }
    bool egretLleActive() const { return egretLleOn_; }
    CudaLle& egretLle() { return egretLle_; }
    uint8_t pramByte(int i) const {
        return egretLleOn_ ? egretLle_.pram(i) : egret_.pram(i);
    }
    void setPramByte(int i, uint8_t v) {
        if (egretLleOn_) egretLle_.setPram(i, v);
        else             egret_.setPram(i, v);
    }
    // Host wall clock. MUST branch on the LLE flag like loadPram/keyEvent do:
    // seeding only the HLE object left the firmware MCU's own seconds counter
    // untouched, so every default (firmware-LLE) boot started at the 1904
    // epoch and wrote that back to the battery file.
    void setRtcSeconds(uint32_t s) {
        egret_.setSeconds(s);
        egretLle_.setSeconds(s);
    }
    bool loadPram(const std::string& path) {
        bool ok = egret_.loadPram(path);
        if (egretLleOn_)
            for (int i = 0; i < 256; i++) egretLle_.setPram(i, egret_.pram(i));
        return ok;
    }
    void savePram(const std::string& path) {
        if (egretLleOn_)
            for (int i = 0; i < 256; i++) egret_.setPram(i, egretLle_.pram(i));
        egret_.savePram(path);
    }
    void keyEvent(uint8_t code, bool down) {
        if (egretLleOn_) egretLle_.adbLine().keyEvent(code, down);
        else             adb_.keyEvent(code, down);
    }
    void mouseMove(int dx, int dy) {
        if (egretLleOn_) egretLle_.adbLine().mouseMove(dx, dy);
        else             adb_.mouseMove(dx, dy);
    }
    void mouseButton(bool down, int button = 0) {
        if (egretLleOn_) egretLle_.adbLine().mouseButton(down, button);
        else if (button == 0) adb_.mouseButton(down);
    }
    bool overlay() const { return overlay_; }
    Scc8530& scc() { events_.forget(Events::Scc); return scc_; }   // the caller may arm a countdown
    void sccIrqLine(bool s) { sccIrq_ = s; updateIrq(); }
    void ascIrq(bool s)  { pvia_.ascIrq(s);  updateIrq(); }
    void scsiIrq(bool s) { pvia_.scsiIrq(s); updateIrq(); }
    void scsiDrq(bool s) { pvia_.scsiDrq(s); updateIrq(); }

    // ── VASP video state (decoder in VaspVideo.h) ──
    const uint8_t* vram() const { return vram_.data(); }
    uint8_t videoConfig() const { return videoConfig_; }
    uint8_t videoDepth() const { return uint8_t(videoConfig_ & 7); }
    // ── Raster geometry (VideoBeam.h) ───────────────────────────────────
    // The SAME accumulator that generates the VBL below — the beam is a
    // pure function of it, never a second clock. The VASP screen is a
    // fixed 800×525 @ 25.175 MHz with 480 active lines (vasp.cpp), which
    // reduces to a flat 60 Hz here.
    int64_t framePos() const { return framePos_; }
    int64_t frameCycles() const { return cpuHz_ / 60; }
    int64_t frameActiveCycles() const { return cpuHz_ / 60 * 480 / 525; }
    int     frameTotalLines() const { return 525; }
    uint64_t frameCount() const { return frameCount_; }

    uint8_t monitorSense() const { return montype_; }
    // Plug a different monitor (1 = 640×870 portrait, 2 = 512×384 12",
    // 6 = 640×480 13"); read back through the pseudo-VIA video-config
    // hook (vasp.cpp via2_video_config_r = montype << 3).
    void setMonitorSense(uint8_t m) { montype_ = m; }

    // A Mac ROM's first longword IS its checksum (V8Memory pattern).
    uint32_t romChecksum() const {
        if (rom_.size() < 4) return 0;
        return uint32_t(rom_[0]) << 24 | uint32_t(rom_[1]) << 16
             | uint32_t(rom_[2]) << 8  | uint32_t(rom_[3]);
    }

    // ── Save states: the machine chunk (V8Memory pattern) ───────────────
    // Out: rom_, cpuHz_/machineId_/egretLleOn_ (profile identity and MCU
    // wiring the machine's construction owns), cpu_/jitGuard_ (pointers).
    // ── Debugger (DeviceSnapshot.h): this board's devices, read from their
    // members — VIA, SCC, floppy, SCSI, ADB and video, never a bus access.
    void debugDevices(std::vector<pom68k::dev::Snapshot>& out) const {
        using pom68k::dev::add;
        add(out, "VIA", "VIA1", via_);
        add(out, "VIA", "VIA2 (VASP)", pvia_);
        add(out, "SCC", "Z8530", scc_);
        add(out, "Floppy", "SWIM", swim_);
        add(out, "SCSI", "5380", scsi_);
        if (egretLleOn_) add(out, "ADB", "Egret (firmware LLE)", egretLle_);
        else add(out, "ADB", "Egret (HLE)", egret_);
        add(out, "ADB", "ADB bus", adb_);
        {
            pom68k::dev::Snapshot v;
            v.kind = "Video";
            v.name = "VASP";
            POM_DEVICE_FIELDS(v.fields, videoConfig_, montype_, framePos_, frameCount_, vblState_);
            out.push_back(std::move(v));
        }
    }
    template <class Ar> void visit(Ar& ar) {
        ar.blob(ram_);
        ar.blob(vram_);
        ar(via_, pvia_, egret_, egretLle_, adb_, ariel_, asc_, scsi_,
           swim_, drive_, externalDrive_, scc_, dayna_);
        for (auto& d : scsiDisks_) ar(d);
        ar(totalRam_, overlay_, sccIrq_, videoConfig_, montype_);
        ar(viaAcc_, tickAcc_, c15Acc_, framePos_, vblState_, frameCount_,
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
        VaspMemory& m;
        Events::Source source;
        ~Rearm();
    };
    uint8_t viaAccess8(uint32_t addr, bool write, uint8_t v);
    void viaSync();                  // E-clock stall (vasp.cpp via_sync)
    uint8_t scsiDma_();
    void scsiDmaW_(uint8_t v);
    [[noreturn]] void busError() const;

    std::vector<uint8_t> ram_, rom_, vram_;
    Via6522 via_;
    // vasp.cpp:90 wires APPLE_PSEUDOVIA — the base device, not the V8 one,
    // even though VASP takes the rest of its peripherals from the V8 side.
    // Its AscV8 IRQ line is level-sticky, so the level flavour on top of it
    // would make an enabled ASC interrupt unacknowledgeable.
    PseudoVia pvia_{PseudoVia::Flavour::Base};
    Egret egret_;
    CudaLle egretLle_;               // Egret firmware LLE (341S0851)
    bool egretLleOn_ = false;
    uint8_t xcvrSession_() const {
        return egretLleOn_ ? egretLle_.xcvrSession() : egret_.xcvrSession();
    }
    AdbBus adb_;
    Ariel ariel_;
    AscV8 asc_;
    Ncr5380 scsi_;
    ScsiDisk scsiDisks_[7];
    CdAudioPump cdPump_;      // see CdAudioPump.h: 1 ms grain
    DaynaPort dayna_;              // opt-in Ethernet target (DaynaPortBus.h)
    Swim1 swim_;
    SonyDrive drive_;
    SonyDrive externalDrive_;
    Scc8530 scc_;
    VaspCpu* cpu_ = nullptr;

    uint32_t totalRam_;
    int64_t  cpuHz_;
    uint32_t machineId_;
    jit::CodeGuard* jitGuard_ = nullptr;   // JIT code invalidation
    bool overlay_ = true;
    bool restartPending_ = false;   // firmware $11 → CPU reset at a boundary
    bool sccIrq_ = false;
    uint8_t videoConfig_ = 0;
    uint8_t montype_ = 6;            // 640×480 13" RGB

    // Clock dividers: VIA φ2, 60.15 Hz CA1, ASC drain + SWIM1 C15M/C7M
    // cells (both fed 15.6672 MHz cycles), fixed-60 Hz VBL.
    int64_t viaAcc_ = 0;
    int64_t tickAcc_ = 0;
    int64_t c15Acc_ = 0;
    int64_t framePos_ = 0;
    uint64_t frameCount_ = 0;        // completed frames (raster beam seq)
    bool vblState_ = false;
    Events events_;

public:
    // ── CIIN, the 68030's cache inhibit input (boardCiin, MoiraCpu.h) ──
    // Negated on every read cycle: no logic on these boards drives it, so only
    // the MMU's CI bit keeps device registers out of the caches
    // (docs/CACHE_BUS_030.md § 2; the mapping each ROM sets up is measured
    // by the *_cimap_etalon gates, tests/CacheInhibitProbe.h).
    // [F] IIvx, IIvi: schematics not read; negated by the same reading as the
    //     V8 boards. Settled by: their schematics.
    static constexpr bool ciin(uint32_t) noexcept { return false; }

    // ── Bus port: width and termination (boardBusPort, MoiraCpu.h) ──
    // Per-region table: tests/bus_port_board.tsv (bus_port_board_test).
    // [F] IIvx, IIvi: RAM, ROM $40000000, I/O $50000000, VRAM $60000000 and
    //     the NuBus slots not read. Settled by: their schematics.
    // bus-port-pending: hardware unread; modelled 16-bit DSACK at every
    //     address (Moira's default width).
    static constexpr pom68k::BusPort busPort(uint32_t) noexcept { return pom68k::bus::kPort16; }
};
