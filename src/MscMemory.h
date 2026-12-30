// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── MSC PowerBook memory map + gate array (platform #12) ──
// MSC ("Main System Controller") is the Duo 210/230/250/270c/280/280c
// system ASIC, also used by the PowerBook 150. Map from MAME
// macpwrbkmsc.cpp:588-627 + msc.cpp:30-38 (R. Belmont, BSD-3-Clause),
// blueprint in docs/DUO_BRINGUP.md:
//   $00000000  RAM (ROM mirror while the boot overlay is up)
//   $40000000  1 MB ROM ×16 mirror; any read clears the overlay
//   $50F00000  VIA1 (MSC-internal; $200 stride, data on D15-D8)
//   $50F04000  SCC 8530 (dc_ab decode, byte on D15-D8)
//   $50F06000  SCSI pseudo-DMA           $50F12000  mirror
//   $50F10000  NCR 5380 ($10 stride)     $50F14000  ASC (MSC flavour)
//   $50F20000  GSC LCD controller regs   $50F26000  pseudo-VIA2
//   $50FA0000  power_cycle_w             $5FFFFFFC  box ID
//   $60000000  GSC VRAM 128 KB (mirrored across $6xxxxxxx)
// Box IDs (macpwrbkmsc.cpp:604-634): Duo 210 $A55A1004, 230 $A55A1005,
// 250 $A55A1006, 270c $A55A1002, 280 $A55A1000.
// Duos have no internal floppy; JeDI adds SWIM and ATA. No Egret/Cuda: power,
// clock, PRAM, keyboard (matrix), trackball and 1-Wire battery ID all
// live behind the PG&E power manager (68HC05 + hardware SPI), reached
// through the VIA1 shifter with /PMU_ACK//PMU_REQ on pseudo-VIA2 port B
// bits 1/2 (macpwrbkmsc.cpp:23-26).
//
// The PG&E power manager holds the 68030 until its own firmware has
// booted (on hardware it holds /HALT, msc.cpp:151): this class owns a
// PgePmu and reports the hold through cpuHeld(), which the runner spins
// on. Needs roms/pge/pge_boot.bin — without it there is no power manager
// and the ROM stalls at the first PMU exchange, which was milestone 1's
// checkpoint back when that stall was the expected outcome (2026-07-31).
// Gates: tests/duo230_boot_etalon.cpp (Finder on System 7.5.5),
// tests/msc_parity_test.cpp. Blueprint: docs/DUO_BRINGUP.md.

#pragma once
#include "EventBounds.h"
#include "PollHold.h"
#include "DeviceSnapshot.h"
#include "CoreConfig.h"
#include "BusPort.h"
#include "DaynaPortBus.h"
#include "jit/JitGuard.h"
#include "Via6522.h"
#include "PseudoVia.h"
#include "PgePmu.h"
#include "Asc.h"
#include "Ncr5380.h"
#include "CdAudioPump.h"
#include "ScsiDisk.h"
#include "Scc8530.h"
#include "CscVideo.h"
#include "MscPb150Devices.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class MscCpu;

class MscMemory {
public:
    // The registry this machine reports its LLE/HLE outcomes into.
    // Injected with CoreConfig so a session owns it instead of the
    // process (2026-08-27); save states and the Périphériques window
    // read it back from the machine rather than from a global.
    pom68k::lle::Registry& lleRegistry() const { return *lle_; }

    static constexpr uint32_t kRomSize = 0x100000;   // 1 MB
    static constexpr uint32_t kVramSize = 0x20000;   // 128 KB GSC
    static constexpr int64_t  kCpuHz210 = 25000000;  // Duo 210 (25_MHz_XTAL)
    static constexpr int64_t  kCpuHz230 = 33000000;  // Duo 230/250 (33_MHz_XTAL)
    static constexpr int64_t  kViaHz = 783360;       // C7M / 10
    static constexpr int64_t  kC15M = 15667200;      // ASC/SCC domain
    static constexpr uint32_t kIdDuo210 = 0xA55A1004;
    static constexpr uint32_t kIdDuo230 = 0xA55A1005;
    static constexpr uint32_t kIdDuo250 = 0xA55A1006;
    static constexpr uint32_t kIdDuo270c = 0xA55A1002;
    static constexpr uint32_t kIdDuo280 = 0xA55A1000;
    static constexpr uint32_t kIdPb150 = 0xA55A1001; // FDA22562 ProductInfo +$44

    explicit MscMemory(const pom68k::CoreConfig& coreConfig,
                       uint32_t totalRam = 0x800000,
                       int64_t cpuHz = kCpuHz230,
                       uint32_t machineId = kIdDuo230, int cscPanel = 0);
    int64_t cpuHz() const { return cpuHz_; }

    bool loadRom(const std::vector<uint8_t>& data);  // 1 MB flat image
    void reset();

    uint8_t  read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    void     write8(uint32_t addr, uint8_t v);
    void     write16(uint32_t addr, uint16_t v);
    uint8_t  peek8(uint32_t addr) const;             // side-effect-free

    void setCpu(MscCpu* cpu) { cpu_ = cpu; }

    // ── JIT hooks (VaspMemory contract) ────────────────────────────────
    const uint8_t* codeSpan(uint32_t phys, uint32_t& len) const;
    uint8_t* dataSpan(uint32_t phys, uint32_t& len, bool write);
    // Every path that can deposit code in guest RAM on the MSC passes
    // CodeGuard::note(): the only two `ram_` store sites are write8/write16
    // and both note() before storing; the 5380's pseudo-DMA port is
    // read/written by guest MOVEs (scsiDma_/scsiDmaW_ touch the device,
    // never RAM); the PG&E power manager is an MCU polled through the
    // VIA/PseudoVia interface and owns no bus access at all; the SCC is
    // polled; the ASC plays from its own FIFO; and the LCD scans vram_,
    // a separate array reachable read-only through a const accessor.
    // Generated-code stores cross the DTLB codeMask into pomJitWrite →
    // write8/16, and dataSpan() hands the write window out only under the
    // engine-side codeMask. No modeled Duo device masters the bus — a
    // dock DMA engine, when one is modeled, must flip this back and take
    // the CACR SMC flush with it (MscCpu::didChangeCACR).
    // `store_inventory_test` pins each of these source properties.
    static constexpr bool kJitStoreInventoryComplete = true;

    void setJitGuard(jit::CodeGuard* g) { jitGuard_ = g; }
    uint32_t ramBytes() const { return totalRam_; }
    void jitMapChanged();
    void updateIrq();
    // msc.cpp field_interrupts: SCC=4 > pseudo-VIA2=2 > VIA1/PMU=1.
    // (The PMU-with-IER-$90 special case rides VIA1's line once the PG&E
    // lands.)
    int iplLevel() const;

    void tick(int cpuCycles);        // VIA timers, 60.15 Hz CA1, VBL

    // ── Peripheral event deadline (TODO § Fidélité) ─────────────────────
    // Machine cycles until the earliest moment a device here can change
    // observable state on its own. The PG&E is the binding source: its
    // 68HC05 executes continuously, so this normally lands near the
    // MCU-cycle bridge (~16 cycles at 33 MHz). Conservative by contract —
    // waking early only costs time, waking late moves emulated time.
    int cyclesToNextEvent() const;
    void forgetEvents() { events_.forgetAll(); }   // the host may have moved one

    Via6522& via1() { return via_; }
    PseudoVia& pseudoVia() { return pvia_; }
    AscV8& asc() { return asc_; }
    int ascAvailable() const { return asc_.available(); }
    int16_t ascPop() { return asc_.pop(); }
    Ncr5380& scsi() { return scsi_; }
    // A wait loop's register (PollHold.h)
    int pollHold(uint32_t a) const { return pom68k::pollHoldIo(a >> 24 == 0x50 ? a & 0xFFFFF : 0, scsi_, asc_, true); }
    void pollSkipped(uint32_t a, uint32_t reads) { pom68k::pollSkippedIo(a >> 24 == 0x50 ? a & 0xFFFFF : 0, scsi_, reads); }
    ScsiDisk& scsiDisk() { return scsiDisks_[0]; }
    // The CD-audio lead. The Duo has no internal optical bay, but its Dock
    // and its external SCSI port both take one, and a CD plays on machine
    // time whatever it is plugged into (CdAudioSink.h).
    void attachCdAudioSink(CdAudioSink* cd) {
        for (ScsiDisk& d : scsiDisks_) d.setCdAudioSink(cd);
    }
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
    bool attachCdrom(const std::string& path, int id = 3) {
        if (id < 0 || id > 6 || !scsiDisks_[id].openCdrom(path)) return false;
        scsi_.attach(&scsiDisks_[id], id);
        return true;
    }
    // The PMU boots first and releases the 68030 via its port E bit 2
    // (msc.cpp:151 + pmu_porte_w). Without roms/pge/pge_boot.bin there is
    // no PMU to do that, so the CPU runs free (the milestone-1 skeleton
    // behaviour — the ROM then stalls at the PMU handshake, loudly).
    // Held by the PMU at power-on, or by a full system sleep the guest
    // asked for through power_cycle_w (msc.cpp INPUT_LINE_HALT); only the
    // PMU's wake clears the latter.
    bool cpuHeld() const { return (pmu_.active() && pmu_.cpuHeld()) || sleeping_; }
    PgePmu& pmu() { return pmu_; }
    bool pgeActive() const { return pmu_.active(); }
    // Clock/PRAM live inside the PMU on Duos — same forwarder shape as the
    // other platforms' setRtcSeconds (e.g. V8Memory → egret). The ctor
    // already seeds from host time (MAME m68hc05pge.cpp:185-187 does it in
    // device_start); this lets the GUI re-seed like every other machine.
    void setRtcSeconds(uint32_t s) { pmu_.setSeconds(s); }
    // Battery persistence. The Duo is the one platform whose PRAM lives in
    // neither a discrete Rtc nor an Egret/Cuda — it is the PG&E's own
    // internal RAM + SRAM, persisted byte for byte in MAME's layout.
    // Wired by `runDuoGui` (GuiRunnerDuo.h) since the Duo became the 37th profile:
    // load after the boot image is resolved, save after the machine thread
    // joins. Details, incl. the $91 power-flag scrub, in MscMemory.cpp.
    bool loadPram(const std::string& path);
    void savePram(const std::string& path);
    // The PG&E scans the keyboard matrix. Duo trackballs use its
    // quadrature counters; JeDI's trackball is on its ADB modem cell.
    void keyEvent(uint8_t code, bool down) { pmu_.keyEvent(code, down); }
    void mouseMove(int dx, int dy) {
        if (isPb150()) pb150_.mouse.mouseMove(dx, dy); else pmu_.mouseMove(dx, dy);
    }
    void mouseButton(bool down) {
        if (isPb150()) pb150_.mouse.mouseButton(down); else pmu_.mouseButton(down);
    }
    void setClamshell(bool open) { pmu_.setClamshell(open); }
    bool clamshellOpen() const { return pmu_.clamshellOpen(); }
    // In the full system sleep power_cycle_w asked for: the 68030 halted
    // until the PG&E wakes it (a key — docs/DUO_BRINGUP.md milestone 6).
    // What the GUI shows as « Asleep »; never an input.
    bool asleep() const { return sleeping_; }
    bool overlay() const { return overlay_; }
    Scc8530& scc() { return scc_; }
    void sccIrqLine(bool s) { sccIrq_ = s; updateIrq(); }
    void ascIrq(bool s)  { pvia_.ascIrq(s);  updateIrq(); }
    void scsiIrq(bool s) { pvia_.scsiIrq(s); updateIrq(); }
    void scsiDrq(bool s) { pvia_.scsiDrq(s); updateIrq(); }

    // ── GSC video state (640×400 Duo / 640×480 JeDI) ──
    const uint8_t* vram() const { return vram_.data(); }
    uint8_t gscReg(int i) const { return gscRegs_[i & 0x1F]; }
    bool is040() const { return machineId_ == kIdDuo280; }
    bool isPb150() const { return machineId_ == kIdPb150; }
    bool attachIde(const std::string& path, bool writeBack = false) {
        if (!isPb150() || !pb150_.ide.open(path, writeBack)) return false;
        if (!scsi_.target(0)) scsi_.attach(&pb150_.agentTarget, 0);
        return true;
    }
    AtaDisk& ide() { return pb150_.ide; }
    const AtaDisk& ide() const { return pb150_.ide; }
    SonyDrive& internalDrive() { return pb150_.drive; }
    Swim1& swim() { return pb150_.swim; }
    static constexpr bool externalFloppyPort() { return false; }
    void attachDriveSounds(FloppySoundSink* floppy, FloppySoundSink* hdd) {
        if (isPb150()) pb150_.drive.setSoundSink(floppy);
        for (auto& disk : scsiDisks_) disk.setSoundSink(hdd);
    }
    bool hasCsc() const { return machineId_ == kIdDuo270c || is040(); }
    int screenHeight() const { return hasCsc() ? csc_.screenHeight() : isPb150() ? 480 : kScreenH; }
    uint8_t videoMode() const { return hasCsc() ? csc_.peek(0x12) : gscReg(4); }
    static constexpr int kScreenW = 640;
    static constexpr int kScreenH = 400;
    // Host decode (milestone 3): 00RRGGBB gray, W×H. Mode = GSC reg 4 bits
    // 0-1 (MAME gsc.cpp screen_update_gsc): 0 → 1 bpp, 1 → 2 bpp, 2 → 4 bpp;
    // pen p of 16 renders as the P2/P5 gray ((15-p)<<4 | $F).
    void decodeScreen(std::vector<uint32_t>& out) const {
        if (hasCsc()) { csc_.decode(out); return; }
        out.resize(size_t(kScreenW) * size_t(screenHeight()));
        const int mode = gscRegs_[4] & 3;
        for (int y = 0; y < screenHeight(); y++)
            for (int x = 0; x < kScreenW; x++) {
                uint8_t pen;
                if (mode == 0) {
                    uint8_t b = vram_[size_t(y) * 80 + size_t(x) / 8];
                    pen = uint8_t(((b >> (7 - (x & 7))) & 1) ? 15 : 0);
                } else if (mode == 1) {
                    uint8_t b = vram_[size_t(y) * 160 + size_t(x) / 4];
                    pen = uint8_t(((b >> (6 - 2 * (x & 3))) & 3) << 2);
                } else {
                    uint8_t b = vram_[(size_t(y) * 320 + size_t(x) / 2) & (kVramSize - 1)];
                    pen = (x & 1) ? uint8_t(b & 0xF) : uint8_t(b >> 4);
                }
                const uint8_t g = uint8_t(((15 - pen) << 4) | 0xF);
                out[size_t(y) * kScreenW + x] =
                    uint32_t(g) << 16 | uint32_t(g) << 8 | g;
            }
    }

    uint32_t romChecksum() const {
        if (rom_.size() < 4) return 0;
        return uint32_t(rom_[0]) << 24 | uint32_t(rom_[1]) << 16
             | uint32_t(rom_[2]) << 8  | uint32_t(rom_[3]);
    }

    // Diagnostic: first I/O accesses (duo_trace wires it)
    std::function<void(uint32_t, bool, uint32_t)> onIoAccess;

    // PMU wake (port G bit 5 falling): latched here, consumed by MscCpu at
    // a run boundary — a Moira reset from inside a memory callback would
    // re-enter the core mid-instruction.
    bool consumeWakeReset() { bool w = wakeReset_; wakeReset_ = false; return w; }
    // power_cycle_w writes that asked for a full system sleep (any value
    // but 0 / $5A000000 — MSCKillPower writes -1, PowerMgrPrimitives.a:
    // 1365-1370). An observable for the sleep gate, not state.
    long fullSleeps = 0;

    // ── Save states (V8Memory pattern) ─────────────────────────────────
    // ── Debugger (DeviceSnapshot.h): this board's devices, read from their
    // members — VIA, SCC, floppy, SCSI, ADB and video, never a bus access.
    void debugDevices(std::vector<pom68k::dev::Snapshot>& out) const {
        using pom68k::dev::add;
        add(out, "VIA", "VIA1", via_);
        add(out, "VIA", "VIA2 (MSC)", pvia_);
        add(out, "SCC", "Z85C30", scc_);
        add(out, "SCSI", "5380", scsi_);
        add(out, "ADB", "PG&E (Power Manager)", pmu_);
        {
            pom68k::dev::Snapshot v;
            v.kind = "Video";
            v.name = "MSC";
            POM_DEVICE_FIELDS(v.fields, mscConfig_, framePos_, vblState_);
            out.push_back(std::move(v));
        }
    }
    template <class Ar> void visit(Ar& ar) {
        ar.blob(ram_);
        ar.blob(vram_);
        ar(via_, pvia_, pmu_, asc_, scsi_, scc_, dayna_);
        for (auto& d : scsiDisks_) ar(d);
        // pmuReq_ is the HOST's half of the REQ wire: written through
        // pseudo-VIA2 PB2 and read back on every port-B read. The PMU's own
        // view of the same wire (PgePmu::reqLevel_) travels inside pmu_, so
        // leaving this one out restored a machine where the guest read back
        // a level it never wrote — the two ends of one wire disagreeing.
        // Idle-high at most sample points, which is exactly why it did not
        // show up as a test failure (2026-08-06 save-state walk).
        ar(totalRam_, overlay_, sccIrq_, mscConfig_, mscClockCtrl_, mscSoundCtrl_,
           pmuReq_);
        ar(viaAcc_, tickAcc_, c15Acc_, framePos_, vblState_, wakeReset_);
        ar(powerCycle_, sleeping_);
        ar.bytes(gscRegs_, sizeof gscRegs_);
        // New profile only: preserve the byte layout of existing GSC states.
        if (hasCsc()) ar(csc_);
        if (isPb150()) ar(pb150_);
        if constexpr (Ar::loading) { events_.forgetAll(); jitMapChanged(); }   // overlay_, ram_ and totalRam_ replaced
    }

private:
    pom68k::lle::Registry* lle_ = &pom68k::lle::processRegistry();

    // An access that may move a device's next event: they are asked again,
    // and the CPU's deadline placed again, once it is over.
    struct Rearm { MscMemory& m; ~Rearm(); };
    pom68k::EventBounds events_;     // derived: never saved
    uint8_t viaAccess8(uint32_t addr, bool write, uint8_t v);
    void viaSync();                  // E-clock stall (msc.cpp via_sync)
    uint8_t scsiDma_();
    void scsiDmaW_(uint8_t v);
    [[noreturn]] void busError() const;
    void powerCycleWrite(uint32_t command);

    std::vector<uint8_t> ram_, rom_, vram_;
    CscVideo csc_;
    MscPb150Devices pb150_;
    Via6522 via_;
    // APPLE_MSC_PSEUDOVIA: full 256-byte decode, port-B input = the PMU
    // handshake lines, MSC block at $20-$2F (clock-ctrl 1, sound-ctrl 2
    // with SOUND_BUSY read-clear), msc_config on the video hook.
    PseudoVia pvia_{PseudoVia::Flavour::Msc};
    PgePmu pmu_;                     // PG&E on the VIA1 shifter
    // ASC_MSC: an exact V8 clone whose only difference is the version byte
    // ($E9, from the Duo 210 ASCTester dump — MAME asc.cpp:1378-1417).
    AscV8 asc_{0xE9};
    Ncr5380 scsi_;
    ScsiDisk scsiDisks_[7];
    CdAudioPump cdPump_;      // see CdAudioPump.h: 1 ms grain
    DaynaPort dayna_;              // opt-in Ethernet target (DaynaPortBus.h)
    Scc8530 scc_;
    MscCpu* cpu_ = nullptr;

    uint32_t totalRam_;
    int64_t  cpuHz_;
    uint32_t machineId_;
    jit::CodeGuard* jitGuard_ = nullptr;
    bool overlay_ = true;
    bool sccIrq_ = false;
    uint8_t mscConfig_ = 0;          // msc_config_w (bit 1 halves CPU clock)
    uint8_t mscClockCtrl_ = 0;       // MSC block reg 1
    uint8_t mscSoundCtrl_ = 0;       // reg 2; bit 6 SOUND_BUSY read-clears
    uint8_t gscRegs_[0x20] = {};     // latched; decodeScreen() reads reg 4
    bool wakeReset_ = false;         // PMU wake → CPU reset at run boundary
    bool pmuReq_ = true;             // /PMU_REQ latch (host-written PB2)
    uint32_t powerCycle_ = 0;        // power_cycle_w byte lanes, assembling
    bool sleeping_ = false;          // full system sleep (CPU halted)

    int64_t viaAcc_ = 0;
    int64_t tickAcc_ = 0;
    int64_t c15Acc_ = 0;
    int64_t framePos_ = 0;
    bool vblState_ = false;

public:
    // ── CIIN, the 68030's cache inhibit input (boardCiin, MoiraCpu.h) ──
    // Negated on every read cycle: no logic on these boards drives it, so only
    // the MMU's CI bit keeps device registers out of the caches
    // (docs/CACHE_BUS_030.md § 2; the mapping each ROM sets up is measured
    // by the *_cimap_etalon gates, tests/CacheInhibitProbe.h).
    // [B] Duo, EVT board: SCH powerbook_duo_metropolis_evt.pdf, PDF p. 1 —
    //     pin 122 carries no off-sheet label, so no other sheet drives it;
    //     "pull-up only" is an earlier reading, not re-checked.
    // [F] Production Duo 210/230/250/270c and PowerBook 150: not read.
    //     Settled by: their schematics. Moira samples it on a 68030 only;
    //     the Duo 280/280c run a 68040.
    static constexpr bool ciin(uint32_t) noexcept { return false; }

    // ── Bus port: width and termination (boardBusPort, MoiraCpu.h) ──
    // Per-region table: tests/bus_port_board.tsv (bus_port_board_test).
    // [B] Duo EVT board RAM $00000000-$3FFFFFFF: 32-bit, the MSC drives
    //     STERM (pin 98), takes CBREQ (100) and drives CBACK (101): bursts
    //     (SCH powerbook_duo_metropolis_evt.pdf PDF p. 8, U20). [F] the
    //     production boards and the PowerBook 150.
    // [B] I/O $50000000-$5FFFFFFF: the MSC's /DSACK0 alone on D24-D31, an
    //     8-bit port (same sheet).
    // [F] ROM $40000000-$4FFFFFFF, GSC VRAM $60000000. Settled by: the
    //     production schematics or a bus capture. The Duo 280/280c relay
    //     this answer to a 68040, which has no dynamic bus sizing.
    // bus-port-pending: modelled 16-bit DSACK at every address (Moira's
    //     default width); hardware RAM 32-bit STERM | CBACK, I/O 8-bit.
    static constexpr pom68k::BusPort busPort(uint32_t) noexcept { return pom68k::bus::kPort16; }
};
