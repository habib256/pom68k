// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Mac LC 475 / Quadra 605 memory map: MEMCjr + PrimeTime (Q5) ──
// The 68LC040 sees a 32-bit clean map (MAME macquadra605.cpp:123-137,
// djmemc.cpp, iosb.cpp — refs in ~/src/refs/mame-apple, pinned lines in
// the comments below):
//   $00000000-  RAM (flat; MEMCjr banking is not modelled — MAME ditto),
//               ROM mirror while the boot overlay is on
//   $40000000-  ROM 1 MB, mirrored across $4FFFFFFF; the first read
//               anywhere in the window clears the overlay
//               (djmemc.cpp rom_switch_r)
//   $50000000-  PrimeTime I/O (iosb_base::map):
//               +$00000 VIA1 (real 6522, reg every $200, 60.15 Hz CA1)
//               +$02000 VIA2 (Quadra pseudo-VIA: real-VIA layout,
//                        no timers/SR)
//               +$0C000 SCC (word access, high byte)
//               +$0E000 MEMCjr regs (DAFB 6-bit holding at +$7C)
//               +$10000 TurboSCSI 53C96 regs (reg = A4-A7) — Q6
//               +$10100 TurboSCSI DMA port — Q6
//               +$14000 ASC (EASC-like)
//               +$18000 IOSB regs (u16 every $100)
//               +$1E000 SWIM2 (register/FIFO + SuperDrive media)
//   $5FFFFFFC   machine ID $A55A2221 (LC 475)
//   $F9000000-  VRAM (1 MB modelled)
//   $F9800000-  DAFB II register cell (Dafb.h/.cpp; the MEMCjr 6+6-bit
//               holding split over the 12-bit window stays here)
// Anything else in I/O space bus-errors — the ROM's address-map probe
// relies on it (same discipline as the LC II V8).
// Cuda replaces Egret+RTC: VIA1 PB3=TREQ in, PB4=BYTEACK, PB5=TIP,
// CB1/CB2 = Cuda clock/data (macquadra605.cpp:214-224). The wire
// protocol is Egret-compatible; POM68K reuses the Egret HLE until the
// boot trace demands Cuda-specific commands.

#pragma once
#include "DeviceSnapshot.h"
#include "CoreConfig.h"
#include "jit/JitGuard.h"
#include "Via6522.h"
#include "ViaEClock.h"
#include "Egret.h"
#include "CudaLle.h"
#include "AdbBus.h"
#include "Scc8530.h"
#include "Ncr53c96.h"
#include "DaynaPortBus.h"
#include "CdAudioPump.h"
#include "ScsiDisk.h"
#include "Asc.h"
#include "PollHold.h"
#include "Swim2.h"
#include "Dafb.h"
#include "SonyDrive.h"
#include <cstdint>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

class Cpu040;

class Q605Memory {
public:
    // The registry this machine reports its LLE/HLE outcomes into.
    // Injected with CoreConfig so a session owns it instead of the
    // process (2026-08-27); save states and the Périphériques window
    // read it back from the machine rather than from a global.
    pom68k::lle::Registry& lleRegistry() const { return *lle_; }

    struct LockstepDebug {
        uint64_t via1 = 0, cuda = 0, cudaLle = 0, adb = 0;
        uint64_t scc = 0, asc = 0, swim = 0, scsi = 0, dafb = 0;
        uint64_t machine = 0;
        int nextEvent = 0;
        int ipl = 0;
        int64_t ascCycAcc = 0, swimLastCpu = 0, swimCycAcc = 0, tickAcc = 0;
        uint8_t pvIfr = 0, pvIer = 0;
        bool sccIrq = false, ascLine = false;
    };

    static constexpr uint32_t kRomSize = 0x100000;   // 1 MB
    static constexpr uint32_t kVramSize = 0x100000;  // 1 MB window
    static constexpr int64_t  kCpuHz = 25000000;     // 25 MHz 68LC040
    int64_t cpuHz() const { return kCpuHz; }         // 60 Hz quantum for the shell

    explicit Q605Memory(
        const pom68k::CoreConfig& coreConfig, uint32_t totalRam = 36u << 20);

    bool loadRom(const std::vector<uint8_t>& data);  // 1 MB flat image
    void reset();

    uint8_t  read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    void     write8(uint32_t addr, uint8_t v);
    void     write16(uint32_t addr, uint16_t v);
    uint8_t  peek8(uint32_t addr) const;             // side-effect free

    // ── JIT hooks (src/jit/POM68K_JIT.md) ──────────────────────────────
    // codeSpan() hands the JIT a raw host pointer to PLAIN memory only.
    // Everything with a read side effect is refused, and that includes the
    // whole map while the boot overlay is still up: clearing the overlay is
    // itself a side effect of a read in the $4xxxxxxx window (see read8),
    // and a const probe cannot perform it.
    const uint8_t* codeSpan(uint32_t phys, uint32_t& len) const;
    // dataSpan() is codeSpan's write-aware twin, for the JIT data TLB: a
    // host pointer to bytes a generated load or store may touch directly.
    // Same refusals, plus everything a STORE cannot simply land in — the
    // ROM window, and any map with a diagnostic write-watch armed.
    uint8_t* dataSpan(uint32_t phys, uint32_t& len, bool write);
    // Attaches the JIT's write guard; nullptr detaches it. When null, every
    // write path costs one always-predicted branch.
    void setJitGuard(jit::CodeGuard* g) { jitGuard_ = g; }
    uint32_t ramBytes() const { return totalRam_; }

    void setCpu(Cpu040* cpu) { cpu_ = cpu; }
    void updateIrq();
    int iplLevel() const;    // SCC=4 > VIA2=2 > VIA1=1 (iosb field_interrupts)

    // Called from Cpu040::sync with elapsed CPU cycles: VIA1 timers
    // (783.36 kHz) + the 60.15 Hz CA1 tick + the DAFB VBL.
    void tick(int cpuCycles);
    int cyclesToNextEvent() const;
    LockstepDebug lockstepDebug() const;

    Via6522& via1() { return via1_; }
    Egret& cuda() { return cuda_; }
    AdbBus& adb() { return adb_; }
    // External wire injection is an access at the current machine time, so
    // it observes the SCC only after its serialized event debt is applied.
    Scc8530& scc() { flushScc(); sccNextCache_ = -1; return scc_; }
    int64_t deferredSccCycles() const { return sccDebt_; } // scheduler gate
    AscIosb& asc() { return asc_; }
    // A wait loop's register (PollHold.h)
    int pollHold(uint32_t a) const {
        return a - 0x50000000 < 0x10000000 && !onIoAccess && a - 0x50000000 < 0x0FFF0000
            ? pom68k::pollHoldSound(a & 0x0F0FFFFF, asc_) : 0;
    }
    void pollSkipped(uint32_t, uint32_t) {}
    Swim2& swim() { return swim_; }
    SonyDrive& internalDrive() { return drive0_; }
    SonyDrive& externalDrive() { return drive1_; }
    // No external floppy port on this board: drive B stays unwired, as MAME's
    // second connector is `add_35_nc` here (CHANGELOG 2026-10-02 (late night)).
    // `storage_profile_test` holds this to the catalogue's externalFloppy.
    static constexpr bool externalFloppyPort() { return false; }
    bool insertDisk(const std::string& path) { return drive0_.insert(path); }
    void ejectDisk() { drive0_.eject(); }
    Ncr53c96& scsi() { flushScsi(); return scsi_; }
    int64_t deferredScsiCycles() const { return scsiDebt_; } // scheduler gate
    // The DaynaPort SCSI/Link, if POM68K_DAYNAPORT put one on the bus.
    // AtalkHub::attach detects this accessor and wires the card to the
    // in-process NAT through an EtherLink.
    DaynaPort& daynaPort() { return dayna_; }
    ScsiDisk& scsiDisk() { return scsiDisks_[0]; }
    ScsiDisk& scsiDiskAt(int id) { return scsiDisks_[id & 7]; }  // boot drive (tests poke it)

    // Attach a SCSI target from a backing image (boot drive = ID 0).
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
    // Mechanical drive sounds (GUI only; headless leaves sinks null).
    void attachDriveSounds(FloppySoundSink* floppy, FloppySoundSink* hdd) {
        drive0_.setSoundSink(floppy);
        drive1_.setSoundSink(floppy);
        for (ScsiDisk& d : scsiDisks_) d.setSoundSink(hdd);
    }
    // The CD-audio lead. A playing disc is decoded by the drive and
    // mixed as analog on a real machine, so the samples go to the
    // host beside the mechanisms, never through the ASC
    // (CdAudioSink.h). Only the bays can play: a hard disk that
    // never gets PLAY AUDIO hands over nothing.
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
        return cudaLleOn_ ? cudaLle_.cpuHeld() : cuda_.cpuHeld();
    }
    // Cuda firmware LLE (POM68K_CUDA_LLE=1 + roms/cuda dump — step 2 of
    // the blueprint; Egret HLE stays the default until etalons pass).
    bool cudaLleActive() const { return cudaLleOn_; }
    CudaLle& cudaLle() { return cudaLle_; }

    // Battery-backed PRAM persistence — the file format and factory
    // fallback stay Egret's; under the firmware LLE the live copy is the
    // MCU's internal RAM, so load re-mirrors into the staging and save
    // harvests the live bytes back first.
    // Host wall clock. MUST branch on the LLE flag like loadPram/keyEvent do:
    // seeding only the HLE object left the firmware MCU's own seconds counter
    // untouched, so every default (firmware-LLE) boot started at the 1904
    // epoch and wrote that back to the battery file.
    void setRtcSeconds(uint32_t s) {
        cuda_.setSeconds(s);
        cudaLle_.setSeconds(s);
    }
    bool loadPram(const std::string& path) {
        bool ok = cuda_.loadPram(path);
        if (cudaLleOn_)
            for (int i = 0; i < 256; i++) cudaLle_.setPram(i, cuda_.pram(i));
        return ok;
    }
    void savePram(const std::string& path) {
        if (cudaLleOn_)
            for (int i = 0; i < 256; i++) cuda_.setPram(i, cudaLle_.pram(i));
        cuda_.savePram(path);
    }

    // Host input events (UI thread → machine) — routed to the firmware's
    // bit-serial AdbLine when the Cuda LLE is active, else to the
    // command-level AdbBus behind the Egret HLE (blueprint step 4).
    void keyEvent(uint8_t code, bool down) {
        if (cudaLleOn_) cudaLle_.adbLine().keyEvent(code, down);
        else            adb_.keyEvent(code, down);
    }
    void mouseMove(int dx, int dy) {
        if (cudaLleOn_) cudaLle_.adbLine().mouseMove(dx, dy);
        else            adb_.mouseMove(dx, dy);
    }
    void mouseButton(bool down, int button = 0) {
        if (cudaLleOn_) cudaLle_.adbLine().mouseButton(down, button);
        else if (button == 0) adb_.mouseButton(down);
    }
    bool overlay() const { return overlay_; }
    const uint8_t* vram() const { return vram_.data(); }
    // DAFB cell accessors (forwarders; see Dafb.h).
    Dafb& dafb() { return dafbCell_; }
    const uint32_t* dafbRegs() const { return dafbCell_.regs(); }
    const uint8_t (*clut() const)[3] { return dafbCell_.clut(); }
    uint32_t dafbStride() const { return dafbCell_.stride(); }

    // ── Raster geometry (VideoBeam.h) ───────────────────────────────────
    // Forwarded from the DAFB cell's own frame accumulator — the one that
    // drives its Swatch VBL. One clock, never two.
    int64_t framePos() const { return dafbCell_.framePos(); }
    int64_t frameCycles() const { return dafbCell_.frameCycles(); }
    int64_t frameActiveCycles() const { return dafbCell_.frameActiveCycles(); }
    int     frameTotalLines() const { return dafbCell_.frameTotalLines(); }
    uint64_t frameCount() const { return dafbCell_.frameCount(); }

    uint32_t dafbBase() const { return dafbCell_.base(); }
    uint8_t dafbMode() const { return dafbCell_.mode(); }
    uint8_t dafbDepth() const { return dafbCell_.depth(); }
    uint32_t dafbHres() const { return dafbCell_.hres(); }
    uint32_t dafbVres() const { return dafbCell_.vres(); }
    uint32_t dafbPixelClock() const { return dafbCell_.pixelClock(); }
    bool dafbBlanked() const { return dafbCell_.blanked(); }
    void setDafbMonitor(uint8_t code) { dafbCell_.setMonitor(code); }

    // VIA2 IFR device lines (Quadra pseudo-VIA: CA1=slot/VBL summary,
    // bit encodings identical to a real VIA's IFR)
    void vblIrq(bool s);
    void scsiIrq(bool s);
    void ascIrq(bool s);                         // EASC half-empty → IFR bit 4
    void sccIrqLine(bool s) { sccIrq_ = s; updateIrq(); }

    // Debug hooks (q605_trace)
    std::function<void(uint32_t, bool, uint32_t)> onIoAccess;   // addr, isWrite, value
    std::function<void(uint32_t, bool)> onBusError;             // addr, isWrite
    // RAM write-watch: fires `fn(addr,size,value)` when a write's byte
    // range covers `addr` (0 = disabled). Diagnostic only. While armed,
    // dataSpan() refuses RAM stores; the JIT remembers its answers under the
    // map generation, so arming or disarming is a map move (jitMapChanged).
    void setRamWatch(uint32_t addr, std::function<void(uint32_t, int, uint32_t)> fn) {
        ramWatch_ = addr;
        onRamWrite = std::move(fn);
        jitMapChanged();
    }

    // Quadra pseudo-VIA (VIA2) state — MAME devices/machine/pseudovia.cpp
    // quadra flavor: reg 0 = port B, 1/15 = port A (nubus IRQs, active
    // low, bit 6 = VBL), 13 = IFR, 14 = IER; IFR/IER mask $1B =
    // DRQ(0) | slots(1) | SCSI(3) | ASC(4).
    bool via2IrqAsserted() const { return (pvIfr_ & pvIer_ & 0x1B) != 0; }
    uint8_t via2Ifr() const { return pvIfr_; }   // Q6.5b diag
    uint8_t via2Ier() const { return pvIer_; }

    // A Mac ROM's first longword IS its checksum (V8Memory pattern).
    uint32_t romChecksum() const {
        if (rom_.size() < 4) return 0;
        return uint32_t(rom_[0]) << 24 | uint32_t(rom_[1]) << 16
             | uint32_t(rom_[2]) << 8  | uint32_t(rom_[3]);
    }

    // ── Save states: the machine chunk (V8Memory pattern) ───────────────
    // Out: rom_, machineId_/cudaLleOn_ (profile identity and MCU wiring),
    // cpu_/jitGuard_ (pointers the machine owns).
    // ── Debugger (DeviceSnapshot.h): this board's devices, read from their
    // members — VIA, SCC, floppy, SCSI, ADB and video, never a bus access.
    void debugDevices(std::vector<pom68k::dev::Snapshot>& out) const {
        using pom68k::dev::add;
        add(out, "VIA", "VIA1", via1_);
        {
            pom68k::dev::Snapshot v;
            v.kind = "VIA";
            v.name = "VIA2 (pseudo)";
            POM_DEVICE_FIELDS(v.fields, pvIfr_, pvIer_, pvPortB_);
            out.push_back(std::move(v));
        }
        add(out, "SCC", "Z85C30", scc_);
        add(out, "Floppy", "SWIM2", swim_);
        add(out, "SCSI", "53C96", scsi_);
        if (cudaLleOn_) add(out, "ADB", "Cuda (firmware LLE)", cudaLle_);
        else add(out, "ADB", "Cuda (HLE)", cuda_);
        add(out, "ADB", "ADB bus", adb_);
        add(out, "Video", "DAFB", dafbCell_);
    }
    template <class Ar> void visit(Ar& ar) {
        sccNextCache_ = -1;                  // a load replaces scc_
        ar.blob(ram_);
        ar.blob(vram_);
        ar(via1_, cuda_, cudaLle_, adb_, scc_, asc_, swim_,
           drive0_, drive1_, scsi_, dafbCell_, dayna_);
        for (auto& d : scsiDisks_) ar(d);
        ar(totalRam_, overlay_, sccIrq_,
           pvIfr_, pvIer_, pvPortB_, nubusIrqs_, ascLine_,
           memcjr_, dafbHolding_, iosbRegs_,
           scsiReadCycles_, scsiWriteCycles_,
           scsiDmaReadCycles_, scsiDmaWriteCycles_,
           ascCycAcc_, swimLastCpu_, swimCycAcc_, viaEClock_, tickAcc_,
           sccDebt_, scsiDebt_, restartPending_);
        if constexpr (Ar::loading) jitMapChanged();   // overlay_, ram_ and totalRam_ replaced
    }

private:
    pom68k::lle::Registry* lle_ = &pom68k::lle::processRegistry();

    uint8_t viaAccess8(uint32_t addr, bool write, uint8_t v);
    uint8_t via2Access8(uint32_t addr, bool write, uint8_t v);
    void via2Recalc();
    void viaSync();
    [[noreturn]] void busError(uint32_t addr, bool write) const;
    uint8_t ioRead8(uint32_t addr);
    void ioWrite8(uint32_t addr, uint8_t v);
    uint8_t scsiDmaRead_();                  // DRQ-gated pseudo-DMA byte in
    void    scsiDmaWrite_(uint8_t v);        // DRQ-gated pseudo-DMA byte out
    void    scsiPoll_();                      // feed 53C96 irq()/drq() to VIA2
    void    tightenScsiDeadline();            // its bound into the CPU deadline
    void    scsiDrq(bool s);                  // IFR bit 0 + IRQ recalc
    uint8_t dafbRead8(uint32_t addr);
    void dafbWrite8(uint32_t addr, uint8_t v);

    std::vector<uint8_t> ram_, rom_, vram_;
    Via6522 via1_;
    // Cuda flavor: TIP/BYTEACK active low; 25 MHz machine clock for the
    // µs per-byte pacing and the RTC seconds heartbeat
    Egret cuda_{via1_, true, 25000000};
    CudaLle cudaLle_{via1_, kCpuHz};     // real-firmware path (default with dump)
    bool cudaLleOn_ = false;
    AdbBus adb_;
    Scc8530 scc_;
    // Event scheduler debt, in 25 MHz machine cycles. Unlike a derived host
    // cache this is observable device time: save/load must preserve it.
    int64_t sccDebt_ = 0;
    // scc_.cyclesToNextEvent() is constant between two advances of the
    // SCC (flushScc, an MMIO access, the scc() accessor's caller) — cached
    // across the slices in between, −1 = re-ask. Never serialized.
    mutable int sccNextCache_ = -1;
    int sccNext() const {
        if (sccNextCache_ < 0) sccNextCache_ = scc_.cyclesToNextEvent();
        return sccNextCache_;
    }
    bool sccEventDriven_ = true; // host tuning, fixed at construction
    void flushScc();
    // PrimeTime's IOSB audio cell at $50014000: $BB version, stereo FIFO A/B,
    // 22.257 kHz at C15M (15.6672 MHz), level IRQ on pseudo-VIA2 bit 4.
    // This is the IOSB ASC verified by ASCTester on an LC 475, not the $B0
    // discrete EASC despite MAME iosb.cpp's historical ASC_EASC wiring.
    AscIosb asc_;
    int64_t ascCycAcc_ = 0;        // 25 MHz CPU → 15.6672 MHz ASC clock bridge
    Swim2 swim_;                   // PrimeTime SWIM2 at $5001E000
    SonyDrive drive0_;             // internal SuperDrive (SWIM2 soft-select A)
    SonyDrive drive1_;             // external SuperDrive (soft-select B)
    // MAME swim2_device::read/write call sync() on every access so the
    // FIFO drains between a write-ACTION and the handshake poll. Batching
    // only from Cpu040::catchUp left the ROM spinning on bit 7 forever.
    void syncSwimFromCpu();
    int64_t swimLastCpu_ = -1;     // <0: latch on first sync
    int64_t swimCycAcc_ = 0;       // CPU→C15M fractional bridge (shared timeline)
    Ncr53c96 scsi_;                // TurboSCSI 53C96 (Q6)
    int64_t scsiDebt_ = 0;         // deferred 25 MHz machine cycles
    bool scsiEventDriven_ = true;  // host tuning, fixed at construction
    void flushScsi();
    ScsiDisk scsiDisks_[7];        // by SCSI ID; [0] = boot drive
    CdAudioPump cdPump_;      // see CdAudioPump.h: 1 ms grain
    DaynaPort dayna_;              // opt-in Ethernet target (POM68K_DAYNAPORT)
    Cpu040* cpu_ = nullptr;

    void jitMapChanged();
    jit::CodeGuard* jitGuard_ = nullptr;   // JIT code invalidation
    uint32_t ramWatch_ = 0;                           // setRamWatch()
    std::function<void(uint32_t, int, uint32_t)> onRamWrite;

    uint32_t totalRam_;
    // $5FFFFFFC board ID (MAME macquadra605.cpp): LC 475 $A55A2221,
    // Quadra 605 $A55A2225, LC 575 $A55A222E. POM68K_Q605_ID overrides
    // (hex) for machine-identity experiments.
    uint32_t machineId_ = 0xA55A2221u;
    bool overlay_ = true;
    bool restartPending_ = false;   // firmware $11 → CPU reset at a boundary
    bool sccIrq_ = false;

    // Quadra pseudo-VIA registers
    uint8_t pvIfr_ = 0, pvIer_ = 0, pvPortB_ = 0;
    uint8_t nubusIrqs_ = 0xFF;     // active low; bit 6 = VBL (MEMCjr video)
    bool ascLine_ = false;          // live level, re-sampled after IFR ack

    // MEMCjr state
    uint32_t memcjr_[0x20] = {};   // $5000E000, u32 every 4 (only $7C used)
    uint16_t dafbHolding_ = 0;     // MEMCjr 6-bit DAFB bus holding register
    uint16_t iosbRegs_[0x20] = {}; // $50018000, u16 every $100

    // TurboSCSI wait-state cell (LLE step 9 — MAME iosb.cpp:144-148 defaults,
    // :482-495 register stalls, :498-552 waitstated DMA alias, :606-618
    // programming). Register accesses always cost 3 CPU cycles; the DMA
    // window's waitstated alias (byte-address bit 19, the `.select(0xfc0000)`
    // bit MAME tests via BIT(offset<<1,18)) costs the guest-programmed
    // scsiDma*Cycles_ — IOSB reg 2 bits 8-9 (read) / 11-12 (write) through
    // times[4] = {5,5,4,3}.
    int scsiReadCycles_ = 3, scsiWriteCycles_ = 3;
    int scsiDmaReadCycles_ = 3, scsiDmaWriteCycles_ = 3;

    // DAFB cell ($F9800000 window) + MEMCjr 6+6-bit holding wrappers.
    // MEMCjr = dafb_memcjr_device: the "Gazelle" clock chip (dafb.cpp:1322)
    Dafb dafbCell_{kCpuHz, Dafb::Clockgen::Gazelle};
    uint32_t dafbRegRead(uint32_t off);          // holding split (read)
    void     dafbRegWrite(uint32_t off, uint32_t v);   // holding merge (write)

    // 60.15 Hz CA1 tick, derived from CPU cycles
    via_eclock::Ticker viaEClock_;   // exact 783.36 kHz (ViaEClock.h)
    int64_t tickAcc_ = 0;
};
