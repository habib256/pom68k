// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Mac LC III ("Vail") memory map + Sonora gate array ──
// Sonora is the evolved V8 for the 32-bit-clean era (MAME sonora.cpp +
// maclc3.cpp, master 2026-07-24): a memory controller with CONTIGUOUS
// RAM at $00000000 (no V8 config-register banking), the 1 MB ROM at
// $40000000 (mirrored ×16, any read there clears the boot overlay),
// I/O at $50000000 (VIA1, SCC, SCSI 5380 + pseudo-DMA, Sonora EASC,
// SWIM2, pseudo-VIA, Sonora video DAC/ctrl), the machine ID longword
// at $5FFFFFFC ($A55A0001 = LC III), and 1 MB VRAM at $60000000. The
// ADB MCU is an Egret (firmware 341S0851; the LC II rollout pattern),
// the video is the mv_sonora cell (5 modelines, CLUT, monitor sense in
// the video control registers — NOT the pseudo-VIA like the V8).
// CPU: 68030 @ 25 MHz (SonoraCpu), VIA at 783.36 kHz (C7M/10).
// Gate: tests/lc3_boot_etalon.cpp.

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
#include "Asc.h"
#include "Ncr5380.h"
#include "CdAudioPump.h"
#include "ScsiDisk.h"
#include "Swim2.h"
#include "SonyDrive.h"
#include "Scc8530.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class SonoraCpu;

class SonoraMemory {
public:
    // The registry this machine reports its LLE/HLE outcomes into.
    // Injected with CoreConfig so a session owns it instead of the
    // process (2026-08-27); save states and the Périphériques window
    // read it back from the machine rather than from a global.
    pom68k::lle::Registry& lleRegistry() const { return *lle_; }

    static constexpr uint32_t kRomSize = 0x100000;   // 1 MB
    static constexpr uint32_t kVramSize = 0x100000;  // 1 MB, fully populated
    static constexpr int64_t  kCpuHz = 25000000;     // 25 MHz XTAL (LC III)
    static constexpr int64_t  kCpuHzPlus = 33333333; // 33.33 MHz (LC III+)
    static constexpr int64_t  kViaHz = 783360;       // C7M / 10 (bus, both)
    static constexpr uint32_t kIdLc3 = 0xA55A0001;   // $5FFFFFFC (maclc3.cpp)
    static constexpr uint32_t kIdLc3Plus = 0xA55A0003;
    // The all-in-one Sonora siblings share the gate array + a separate
    // universal ROM ($EDE66CBD): LC 520 @ 25 MHz and LC 550 @ 33 MHz. The
    // MAME maclc3.cpp ids ARE in this ROM's machine table (two entries each,
    // video type picked by the monitor sense — $32/$4B for $0100, $4A/$4D
    // for $0101); they need cudaAdb=true (Cuda 341S0060 LLE), see
    // docs/LC520_BRINGUP.md.
    static constexpr uint32_t kIdLc520 = 0xA55A0100;
    static constexpr uint32_t kIdLc550 = 0xA55A0101;

    // Sonora video modelines (MAME mv_sonora.cpp:20-26): sense id,
    // dot clock, horizontal total/front/sync/back, vertical ditto, then
    // the two trailing flags of MAME's own table — 16 bpp support and
    // `monochrome` (the 15" Portrait is the one mono modeline; its CLUT
    // writes go through the blue gun, see dacWrite).
    struct Modeline {
        uint8_t id; int64_t dot;
        int htot, hfp, hs, hbp, vtot, vfp, vs, vbp;
        bool supports16bpp;
        bool monochrome;
        int hres() const { return htot - hfp - hs - hbp; }
        int vres() const { return vtot - vfp - vs - vbp; }
    };
    static const Modeline* modeline(uint8_t id);     // nullptr = none

    // cpuHz/machineId default to the LC III (25 MHz, $A55A0001); the LC III+
    // passes kCpuHzPlus + kIdLc3Plus. The VIA/bus stays at C7M either way.
    // cudaAdb: the LC 520/550 AIO family carries a Cuda (MAME maclc3.cpp:379
    // CUDA_V2XX 341s0060), not the LC III's Egret — its ROM's reset handshake
    // ($408D1AE6: ByteAck low, wait /TREQ deassert) only a Cuda answers.
    explicit SonoraMemory(const pom68k::CoreConfig& coreConfig,
                          uint32_t totalRam = 0x800000,
                          int64_t cpuHz = kCpuHz,
                          uint32_t machineId = kIdLc3,
                          bool cudaAdb = false);
    int64_t cpuHz() const { return cpuHz_; }

    bool loadRom(const std::vector<uint8_t>& data);  // 1 MB flat image
    void reset();

    uint8_t  read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    void     write8(uint32_t addr, uint8_t v);
    void     write16(uint32_t addr, uint16_t v);
    uint8_t  peek8(uint32_t addr) const;             // side-effect-free

    void setCpu(SonoraCpu* cpu) { cpu_ = cpu; }

    // ── JIT hooks (src/jit/POM68K_JIT.md, 030 extension 2026-07-28) ────
    // Same contract as Q605Memory's: codeSpan/dataSpan hand the JIT host
    // pointers to PLAIN memory only — flat RAM below the bank top, ROM once
    // the overlay is down (reading the ROM window clears it, a side effect
    // a const probe cannot perform). I/O and the machine-ID longword are
    // refused; a store to ROM is refused.
    const uint8_t* codeSpan(uint32_t phys, uint32_t& len) const;
    uint8_t* dataSpan(uint32_t phys, uint32_t& len, bool write);
    // Every path that can deposit code in guest RAM on a Sonora board
    // passes CodeGuard::note(): the only two `ram_` store sites are
    // write8/write16 and both note() before storing; the 5380's pseudo-DMA
    // port is read/written by guest MOVEs (scsiDma_/scsiDmaW_ touch the
    // device, never RAM); the INTEGRATED SWIM2 has no DMA client to feed
    // on any swim2 board (Swim2.h's DAT1BYTE note — an IOP or DMA engine
    // is what would need one) and SonyDrive works on its host image; the
    // SCC is polled (WR14 bit 2 turns /DTR into a DMA request pin that
    // drives no controller here); the Egret — and the AIO family's Cuda,
    // LC 520/550/Color Classic II — is an MCU behind the VIA shift
    // register owning only PRAM and its own MCU RAM; the ASC plays from
    // its own FIFO; and Sonora video scans the DEDICATED 1 MB `vram_` at
    // $60000000 through a const accessor (SonoraVideo.h) for all five
    // profiles, never system RAM — codeSpan() also refuses that select, so
    // no generated code can live there. Generated-code stores cross the
    // DTLB codeMask into pomJitWrite → write8/16, and dataSpan() hands the
    // write window out only under that same engine-side codeMask. No
    // device on the LC III/III+/520/550/CC II masters the bus.
    // `store_inventory_test` pins each of these source properties; a board
    // that grows a bus master (a PDS card with DMA) must flip this back
    // and take the CACR SMC flush with it (SonoraCpu::didChangeCACR).
    static constexpr bool kJitStoreInventoryComplete = true;

    void setJitGuard(jit::CodeGuard* g) { jitGuard_ = g; }
    uint32_t ramBytes() const { return totalRam_; }
    void jitMapChanged();
    void updateIrq();
    int iplLevel() const;            // SCC=4 > pseudo-VIA=2 > VIA1=1

    void tick(int cpuCycles);        // VIA timers, 60.15 Hz CA1, VBL, MCU…
    // Conservative machine-cycle bound on the next observable transition
    // (the V8Memory pattern): the firmware MCU is the tightest clock; the
    // wrapper caps the result at its historical batch, so anything not
    // bounded here keeps exactly its former cadence.
    // Machine cycles until a device next does something by itself.
    int cyclesToNextEvent() const;

    Via6522& via1() { events_.forget(Events::Via); return via_; }   // the caller may arm a timer
    PseudoVia& pseudoVia() { return pvia_; }
    Egret& egret() { return egret_; }
    AdbBus& adb() { return adb_; }
    AscSonora& asc() { events_.forget(Events::Asc); return asc_; }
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
    Swim2& swim() { return swim_; }
    SonyDrive& internalDrive() { return drive_; }
    SonyDrive& externalDrive() { return externalDrive_; }
    // No external floppy port on this board: drive B stays unwired, as MAME's
    // second connector is `add_35_nc` here (CHANGELOG 2026-10-02 (late night)).
    // `storage_profile_test` holds this to the catalogue's externalFloppy.
    static constexpr bool externalFloppyPort() { return false; }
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
    uint8_t ramConfig() const { return 0; }          // no V8 config register
    Scc8530& scc() { events_.forget(Events::Scc); return scc_; }   // the caller may arm a countdown
    void sccIrqLine(bool s) { sccIrq_ = s; updateIrq(); }
    void ascIrq(bool s)  { pvia_.ascIrq(s);  updateIrq(); }
    void scsiIrq(bool s) { pvia_.scsiIrq(s); updateIrq(); }
    void scsiDrq(bool s) { pvia_.scsiDrq(s); updateIrq(); }

    // ── Sonora video state (decoder in SonoraVideo.h) ──
    const uint8_t* vram() const { return vram_.data(); }
    uint32_t pen(int i) const { return pens_[i & 0xFF]; }
    uint8_t videoMode() const { return vidMode_; }   // $9F = blanked/off
    uint8_t videoDepth() const { return vidDepth_; } // 0..4 = 1..16 bpp
    const Modeline* currentModeline() const { return mode_; }

    // ── Raster geometry (VideoBeam.h) ───────────────────────────────────
    // The SAME accumulator that generates the modeline-driven VBL — the
    // beam is a pure function of it, never a second clock.
    int64_t framePos() const { return framePos_; }
    int64_t frameCycles() const { return frameCycles_; }
    int64_t frameActiveCycles() const { return vblStart_; }
    int     frameTotalLines() const { return frameTotalLines_; }
    uint64_t frameCount() const { return frameCount_; }

    uint8_t monitorSense() const { return montype_; }
    // Plug a different monitor (2 = 512×384 12", 6 = 640×480 13"); read
    // by the ROM through video control register 2 at boot.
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
    // mode_ is DERIVED (modeline(vidMode_) is an invariant of vctrlWrite),
    // so it is re-resolved on load rather than serialized.
    // ── Debugger (DeviceSnapshot.h): this board's devices, read from their
    // members — VIA, SCC, floppy, SCSI, ADB and video, never a bus access.
    void debugDevices(std::vector<pom68k::dev::Snapshot>& out) const {
        using pom68k::dev::add;
        add(out, "VIA", "VIA1", via_);
        add(out, "VIA", "VIA2 (Sonora)", pvia_);
        add(out, "SCC", "Z8530", scc_);
        add(out, "Floppy", "SWIM2", swim_);
        add(out, "SCSI", "5380", scsi_);
        if (egretLleOn_) add(out, "ADB", "Egret (firmware LLE)", egretLle_);
        else add(out, "ADB", "Egret (HLE)", egret_);
        add(out, "ADB", "ADB bus", adb_);
        {
            pom68k::dev::Snapshot v;
            v.kind = "Video";
            v.name = "Sonora";
            POM_DEVICE_FIELDS(v.fields, montype_, palAddr_, palIdx_, palControl_, framePos_, frameCount_, vblState_);
            out.push_back(std::move(v));
        }
    }
    template <class Ar> void visit(Ar& ar) {
        ar.blob(ram_);
        ar.blob(vram_);
        ar(via_, pvia_, egret_, egretLle_, adb_, asc_, scsi_,
           swim_, drive_, externalDrive_, scc_, dayna_);
        for (auto& d : scsiDisks_) ar(d);
        ar(totalRam_, overlay_, sccIrq_);
        ar(pens_, palAddr_, palIdx_, palControl_, palColkey_, palRgb_,
           vidMode_, vidDepth_, vidMonId_, vidVtest_, montype_);
        ar(viaAcc_, tickAcc_, swimAcc_, framePos_, frameCycles_,
           vblStart_, vblState_, frameTotalLines_, frameCount_,
           restartPending_);
        events_.forgetAll();                 // derived
        if constexpr (Ar::loading) {
            mode_ = modeline(vidMode_);
            jitMapChanged();
        }
    }

private:
    pom68k::lle::Registry* lle_ = &pom68k::lle::processRegistry();

    using Events = pom68k::EventBounds;
    // An access that may move a device's next event: it is asked again, and
    // the CPU's deadline placed again, once the access is over.
    struct Rearm {
        SonoraMemory& m;
        Events::Source source;
        ~Rearm();
    };
    uint8_t viaAccess8(uint32_t addr, bool write, uint8_t v);
    void viaSync();                  // E-clock stall (sonora.cpp:347-368)
    uint8_t vctrlRead(int reg);
    void vctrlWrite(int reg, uint8_t v);
    uint8_t dacRead(int reg) const;
    void dacWrite(int reg, uint8_t v);
    uint8_t scsiDma_();
    void scsiDmaW_(uint8_t v);
    [[noreturn]] void busError() const;

    std::vector<uint8_t> ram_, rom_, vram_;
    Via6522 via_;
    // Sonora flavour: full $00-$1F read decode (pseudovia.cpp:413) — the
    // Level flavour keeps the V8's narrow base read (:222).
    PseudoVia pvia_{PseudoVia::Flavour::Sonora};
    Egret egret_;
    CudaLle egretLle_;               // Egret firmware LLE (341S0851)
    bool egretLleOn_ = false;
    uint8_t xcvrSession_() const {
        return egretLleOn_ ? egretLle_.xcvrSession() : egret_.xcvrSession();
    }
    AdbBus adb_;
    AscSonora asc_{kCpuHz};
    Ncr5380 scsi_;
    ScsiDisk scsiDisks_[7];
    CdAudioPump cdPump_;      // see CdAudioPump.h: 1 ms grain
    DaynaPort dayna_;              // opt-in Ethernet target (DaynaPortBus.h)
    Swim2 swim_;
    SonyDrive drive_;
    SonyDrive externalDrive_;
    Scc8530 scc_;
    SonoraCpu* cpu_ = nullptr;

    uint32_t totalRam_;
    int64_t  cpuHz_ = kCpuHz;         // 25 MHz LC III / 33.33 MHz LC III+
    uint32_t machineId_ = kIdLc3;     // $5FFFFFFC model longword
    jit::CodeGuard* jitGuard_ = nullptr;   // JIT code invalidation
    bool overlay_ = true;
    bool restartPending_ = false;   // firmware $11 → CPU reset at a boundary
    bool sccIrq_ = false;

    // Sonora video registers (mv_sonora.cpp): CLUT + mode/depth/sense.
    uint32_t pens_[256] = {};
    uint8_t palAddr_ = 0, palIdx_ = 0, palControl_ = 0, palColkey_ = 0;
    uint8_t palRgb_[3] = {};
    uint8_t vidMode_ = 0x9F, vidDepth_ = 0, vidMonId_ = 8, vidVtest_ = 0;
    const Modeline* mode_ = nullptr;
    uint8_t montype_ = 6;            // 640×480 13" RGB (16bpp-capable)

    // Clock dividers (25 MHz CPU): VIA φ2, 60.15 Hz CA1, SWIM2 C15M cell
    // clock, and the modeline-driven VBL.
    int64_t viaAcc_ = 0;
    int64_t tickAcc_ = 0;
    int64_t swimAcc_ = 0;
    int64_t framePos_ = 0;           // CPU cycles into the current frame
    int64_t frameCycles_ = 0, vblStart_ = 0;   // from the active modeline
    int     frameTotalLines_ = 0;    // modeline vtot (blanking included)
    uint64_t frameCount_ = 0;        // completed frames (raster beam seq)
    bool vblState_ = false;
    Events events_;

public:
    // ── CIIN, the 68030's cache inhibit input (boardCiin, MoiraCpu.h) ──
    // Negated on every read cycle: no logic on these boards drives it, so only
    // the MMU's CI bit keeps device registers out of the caches
    // (docs/CACHE_BUS_030.md § 2; the mapping each ROM sets up is measured
    // by the *_cimap_etalon gates, tests/CacheInhibitProbe.h).
    // [F] LC III, LC III+, LC 520, LC 550, Color Classic II: schematics not
    //     read; negated by the same reading as the V8 boards. Settled by:
    //     their schematics (or a Developer Note naming the pin).
    static constexpr bool ciin(uint32_t) noexcept { return false; }

    // ── Bus port: width and termination (boardBusPort, MoiraCpu.h) ──
    // Per-region table: tests/bus_port_board.tsv (bus_port_board_test).
    // [F] LC III, LC III+, LC 520, LC 550, Color Classic II: RAM, ROM
    //     $40000000, I/O $50000000 and VRAM $60000000 not read. Settled by:
    //     their schematics or Developer Notes.
    // bus-port-pending: hardware unread; modelled 16-bit DSACK at every
    //     address (Moira's default width).
    static constexpr pom68k::BusPort busPort(uint32_t) noexcept { return pom68k::bus::kPort16; }
};
