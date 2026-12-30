// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Mac II GLUE map + Apple HMMU (VIA2 PB3): RAM/overlay, ROM @$40000000,
// I/O @$50xxxxxx, NuBus. Source: MAME macii.cpp / m68kmmu.h (2026-07-20).

#pragma once
#include "EventBounds.h"
#include "PollHold.h"
#include "DeviceSnapshot.h"
#include "BusPort.h"
#include "CoreConfig.h"
#include "MachineCatalog.h"
#include "DaynaPortBus.h"
#include "Via6522.h"
#include "Rtc.h"
#include "NuBus.h"
#include "TobyVideo.h"
#include "DisplayCard824.h"
#include "Se30Video.h"
#include "DeclRom.h"
#include "AdbVia.h"
#include "AdbBus.h"
#include "Asc.h"
#include "Ncr5380.h"
#include "CdAudioPump.h"
#include "ScsiDisk.h"
#include "Swim1.h"
#include "SonyDrive.h"
#include "Scc8530.h"
#include "MacInput.h"
#include "jit/JitGuard.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Cpu020;

class MacIIMemory {
public:
    // The registry this machine reports its LLE/HLE outcomes into.
    // Injected with CoreConfig so a session owns it instead of the
    // process (2026-08-27); save states and the Périphériques window
    // read it back from the machine rather than from a global.
    pom68k::lle::Registry& lleRegistry() const { return *lle_; }

    static constexpr uint32_t kRomSize = 0x40000;    // 256 KB
    static constexpr int64_t  kCpuHz   = 15667200;
    int64_t cpuHz() const { return kCpuHz; }         // LocalTalk pace / 60 Hz quantum

    // Same GLUE board, ROM-sharing models (MAME macii.cpp): the original
    // **Mac II** (68020 + HMMU, 800K IWM), **II FDHD** (68020 + SWIM), and the 68030
    // variants **IIx**,
    // **IIcx** and **SE/30** — distinguished only by the VIA1 PA / VIA2 PB
    // machine-ID pins (iix_via2_in_b $87; iicx_via_in_a $C1; the SE/30 shows
    // both). The 68030 trio boot the mac2fdhd ROM; the original Mac II keeps
    // its own ROM. The SE/30 is the compact IIx: no NuBus slots, internal
    // 512×342 video on pseudo-slot $E (Se30Video).
    enum class Model { MacII, IIx, IIcx, SE30, MacIIFDHD };
    static constexpr Model modelFor(pom68k::SnapMachine profile) {
        switch (profile) {
            case pom68k::SnapMachine::IIx: return Model::IIx;
            case pom68k::SnapMachine::IIcx: return Model::IIcx;
            case pom68k::SnapMachine::SE30: return Model::SE30;
            case pom68k::SnapMachine::MacIIFDHD: return Model::MacIIFDHD;
            default: return Model::MacII;
        }
    }

    explicit MacIIMemory(
        const pom68k::CoreConfig& coreConfig, uint32_t ramSize = 0x800000,
        Model model = Model::MacII);
    Model model() const { return model_; }
    bool is030() const { return model_ == Model::IIx || model_ == Model::IIcx || model_ == Model::SE30; }
    bool hasSuperDrive() const { return model_ != Model::MacII; }
    ~MacIIMemory();

    bool loadRom(const std::vector<uint8_t>& data);
    void reset();
    bool installTobyVideo(const std::string& declRomPath = {});
    // The Display Card 8•24 in slot 9 instead of Toby (DisplayCard824.h).
    // Its 32 KB 341-0868 declaration ROM is required — the card has no
    // synthetic fallback, so a missing dump leaves the slot empty and
    // returns false. `monitor` is a DisplayCard824::Monitor.
    bool installDisplayCard824(const std::string& declRomPath, uint8_t monitor);
    // SE/30 internal video on pseudo-slot $E; the 8 KB se30vrom.uk6 dump is
    // its declaration ROM (linear, byteLanes $0F — no Toby descrambling).
    bool installSe30Video(const std::string& vromPath = {});

    // Plain RAM on the 68020 boards with the overlay down is nearly every
    // read: served here through the same GLUE view physAddr() and ramAt()
    // give (24-bit mode folds the address; RAM never reaches $800000
    // there). The 68030 boards keep the full path — their PMMU decides
    // whether the GLUE remap runs at all.
    uint8_t read8(uint32_t addr) {
        if (!overlay_ && !is030()) [[likely]] {
            const uint32_t a = hmmu24_ ? addr & 0x00FFFFFFu : addr;
            if (a < fastRamEnd()) return ram_[a];
        }
        return read8Mapped(addr);
    }
    uint16_t read16(uint32_t addr) {
        if (!overlay_ && !is030()) [[likely]] {
            const uint32_t a = hmmu24_ ? addr & 0x00FFFFFFu : addr;
            if (a + 1 < fastRamEnd()) return uint16_t(ram_[a] << 8 | ram_[a + 1]);
        }
        return read16Mapped(addr);
    }
    uint8_t  read8Mapped(uint32_t addr);
    uint16_t read16Mapped(uint32_t addr);
    // The write twin of the inline reads. noteRam() is the guard call of
    // write8Decoded()'s RAM case, both views of an 8 MiB board included.
    void write8(uint32_t addr, uint8_t v) {
        if (!overlay_ && !is030()) [[likely]] {
            const uint32_t a = hmmu24_ ? addr & 0x00FFFFFFu : addr;
            if (a < fastRamEnd()) { noteRam(a); ram_[a] = v; return; }
        }
        write8Mapped(addr, v);
    }
    void write16(uint32_t addr, uint16_t v) {
        if (!overlay_ && !is030()) [[likely]] {
            const uint32_t a = hmmu24_ ? addr & 0x00FFFFFFu : addr;
            if (a + 1 < fastRamEnd()) {
                noteRam(a);     ram_[a] = uint8_t(v >> 8);
                noteRam(a + 1); ram_[a + 1] = uint8_t(v);
                return;
            }
        }
        write16Mapped(addr, v);
    }
    void     write8Mapped(uint32_t addr, uint8_t v);
    void     write16Mapped(uint32_t addr, uint16_t v);
    uint8_t  peek8(uint32_t addr) const;

    void setCpu(Cpu020* cpu) { cpu_ = cpu; }

    // ── JIT memory hooks (src/jit/POM68K_JIT.md § 4) ────────────────────
    // Both take a CPU-side address and run it through physAddr() exactly
    // as read8()/write8() do, because that is what the engine hands us:
    // pomJitProbeCode reports identity for the plain 020 (no MMU) and for
    // the 030 with TC.E clear, and a translated address once the 030's own
    // PMMU is on — which is precisely the split physAddr() already makes
    // (the GLUE 24-bit remap must not run on top of a PMMU translation).
    //
    // Only plain memory is handed out: RAM through the GLUE bank window
    // and ROM. Refused, and each for its own reason: the whole map while
    // the overlay is up (dropping it is a VIA side effect, and low memory
    // means ROM until then), all of $50xxxxxx I/O, and NuBus — a slot read
    // reaches a card's declaration ROM or a frame buffer, never a byte the
    // window may cache.
    const uint8_t* codeSpan(uint32_t phys, uint32_t& len) const;
    uint8_t* dataSpan(uint32_t phys, uint32_t& len, bool write);
    // Every path that can deposit code in guest RAM on a GLUE board passes
    // CodeGuard::note(). There are three store sites: the inline RAM fast
    // path of write8 and write16 above (noteRam() first) and write8Decoded
    // (MacIIMemory.cpp, note() first, then the byte through ramAt()); on an
    // 8 MiB board each notes BOTH bus addresses of a mirrored byte. The
    // 5380's pseudo-DMA port is read and written by guest MOVEs; the IWM/
    // SWIM, the SCC and ADB are polled; the ASC plays from its own FIFO;
    // the NuBus video card and the SE/30's built-in video own their VRAM
    // and never write system RAM. Generated-code stores cross the DTLB
    // codeMask into pomJitWrite -> write8/16, and dataSpan() hands the
    // write window out only under that same engine-side codeMask. No
    // modelled device masters the bus. `store_inventory_test` pins these
    // source properties; a board that grows a bus master (a NuBus card
    // with DMA) must flip this back and take the CACR SMC flush with it
    // (Cpu020::didChangeCACR).
    static constexpr bool kJitStoreInventoryComplete = true;

    void setJitGuard(jit::CodeGuard* g) { jitGuard_ = g; }
    // The address map itself moved — the one invalidation a write guard
    // cannot see. Three callers: the overlay latch dropping, the GLUE
    // HMMU bit (VIA2 PB3) flipping, and a restore.
    void jitMapChanged();

    void updateIrq();
    int  iplLevel() const;
    void tick(int cpuCycles);

    // ── Peripheral event deadline (TODO § Fidélité) ─────────────────────
    // CPU cycles until the earliest moment any device here can change
    // observable state on its own. Conservative by contract: a bound that is
    // too small only costs time, one that is too large moves emulated time.
    int cyclesToNextEvent() const;
    void forgetEvents() { events_.forgetAll(); }   // the host may have moved one

    Via6522& via1() { return via1_; }
    Via6522& via2() { return via2_; }
    NuBus& nubus() { return nubus_; }
    TobyVideo* toby() { return toby_; }
    DisplayCard824* card824() { return card824_; }
    // Whichever card slot 9 holds — what the machine thread rasters and the
    // GUI sizes its window from. Null on the SE/30 and on a bare board.
    NuBusDisplay* slotDisplay() {
        return toby_ ? static_cast<NuBusDisplay*>(toby_) : card824_;
    }
    Se30Video* se30() { return se30_; }

    // ── Raster geometry (VideoBeam.h) ───────────────────────────────────
    // The SE/30's internal video has no CRTC of its own, so its beam rides
    // the SAME 60 Hz accumulator that raises VIA1 CA1 and the slot-$E VBL —
    // one source of frame time, never a second clock. (The Toby card on the
    // Mac II proper owns its own CRTC clock and does not use these.)
    int64_t framePos() const { return tickAcc_; }
    int64_t frameCycles() const { return kCpuHz / 60; }
    uint64_t frameCount() const { return frameCount_; }
    AdbBus& adb() { return adb_; }
    AdbVia& adbVia() { return adbVia_; }
    AscV8& asc() { return asc_; }
    Ncr5380& scsi() { return scsi_; }
    // A wait loop's register (PollHold.h)
    int pollHold(uint32_t a) const {
        uint32_t off = 0;
        if (!isIo(a, off)) return 0;
        // (The ADB byte model counts by the tick() it is given: no two are made one.)
        return off >= 0x14000 && !adbVia_.lle() ? 0 : pom68k::pollHoldIo(off, scsi_, asc_, true);
    }
    void pollSkipped(uint32_t a, uint32_t reads) {
        uint32_t off = 0;
        if (isIo(a, off)) pom68k::pollSkippedIo(off, scsi_, reads);
    }
    ScsiDisk& scsiDisk() { return scsiDisks_[0]; }
    // The DaynaPort SCSI/Link, if POM68K_DAYNAPORT put one on the bus
    // (DaynaPortBus.h); AtalkHub wires it to the in-process NAT.
    DaynaPort& daynaPort() { return dayna_; }
    // Mount a CD image at a SCSI ID. Call AFTER attachScsi: the disk is
    // mirrored across every ID below (a boot-scan workaround), so the CD
    // must overwrite its own slot afterwards to be seen as a CD.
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
    bool attachScsi(const std::string& path, bool writeBack = false, int id = 0) {
        if (id < 0 || id > 6 || !scsiDisks_[id].open(path, writeBack)) return false;
        // One ID, one target — the same correction IIfxMemory took on
        // 2026-08-04, for the same reason and now with the same evidence
        // here. This used to mirror the disk on all seven IDs so that
        // StartBoot's 7→0 scan would not burn multi-second BSY waits on
        // empty targets ($40826CC0), on the belief that the Mac II ROM
        // dedupes what the IIfx ROM does not ($B2E). It does not: a screen
        // dump after macii_persist_etalon's reboot shows SEVEN "Macintosh
        // HD" volumes on the desktop, each carrying its own copy of the
        // folder the gesture created — seven VCBs writing one store, which
        // is precisely what corrupted the IIfx's 7.6 volume. The empty-ID
        // selection timeouts are the price of a truthful bus.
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
    Iwm& iwm() { return swim_.iwm(); }
    Swim1& swim() { return swim_; }
    SonyDrive& internalDrive() { return drive_; }
    SonyDrive& externalDrive() { return externalDrive_; }
    // The FDHD-ROM quartet connects drive B by default in MAME (maciihd:
    // add_35_hd twice); the original Mac II leaves it `add_35_nc`.
    bool externalFloppyPort() const { return model_ != Model::MacII; }
    // Mechanical drive sounds (GUI only; headless leaves sinks null).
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
    Scc8530& scc() { return scc_; }
    Rtc& rtc() { return rtc_; }
    // Battery file (Rtc.h) — the extended XPRAM the Mac II ROM actually
    // uses, so monitor depth, startup disk and AppleTalk state survive.
    bool loadPram(const std::string& path) { return rtc_.loadPram(path); }
    void savePram(const std::string& path) { rtc_.savePram(path); }
    bool insertDisk(const std::string& path) { return drive_.insert(path); }
    void ejectDisk() { drive_.eject(); }
    bool insertExternalDisk(const std::string& path) {
        return externalFloppyPort() && externalDrive_.insert(path);
    }
    void ejectExternalDisk() { externalDrive_.eject(); }
    bool overlay() const { return overlay_; }
    bool hmmu24() const { return hmmu24_; }
    uint8_t nubusIrqState() const { return nubusIrqState_; }
    long vblPulses() const { return vblPulses_; }
    long tickCalls() const { return tickCalls_; }
    long vblPulseNoIrq() const { return vblPulseNoIrq_; }

    void keyEvent(uint8_t code, bool down) { adbVia_.keyEvent(code, down); }
    void mouseMove(int dx, int dy) { adbVia_.mouseMove(dx, dy); }
    void mouseButton(bool down, int button = 0) { adbVia_.mouseButton(down, button); }

    // Soft-post keyDown Return into EvQ (ADB modem may be wedged). Used to
    // clear Sys7 AppleTalk CautionAlerts when EtherTalk is selected but no
    // NuBus ethernet is present.

    // ── Save states (SaveState.h) ───────────────────────────────────────
    uint32_t ramBytes() const { return ramSize_; }
    // A Mac ROM's first longword IS its checksum (V8Memory pattern).
    uint32_t romChecksum() const {
        if (rom_.size() < 4) return 0;
        return uint32_t(rom_[0]) << 24 | uint32_t(rom_[1]) << 16
             | uint32_t(rom_[2]) << 8  | uint32_t(rom_[3]);
    }
    // The machine chunk. The slot-9 card is optional wiring
    // (installTobyVideo / installDisplayCard824), so which card is fitted
    // is recorded and must match on restore — a snapshot taken with a card
    // cannot load into a machine without it or with the other one. The
    // byte was a Toby flag (0/1) before the 8•24, so 2 extends it without
    // touching existing snapshots. Out:
    // rom_/model_ (profile identity), cpu_ (pointer), the vbl debug longs.
    // ── Debugger (DeviceSnapshot.h): this board's devices, read from their
    // members — VIA, SCC, floppy, SCSI, ADB and video, never a bus access.
    void debugDevices(std::vector<pom68k::dev::Snapshot>& out) const {
        using pom68k::dev::add;
        add(out, "VIA", "VIA1", via1_);
        add(out, "VIA", "VIA2", via2_);
        add(out, "SCC", "Z8530", scc_);
        add(out, "Floppy", "SWIM", swim_);
        add(out, "SCSI", "5380", scsi_);
        add(out, "ADB", "ADB transceiver", adbVia_);
        add(out, "ADB", "ADB bus", adb_);
        if (toby_) add(out, "Video", "Toby (NuBus)", *toby_);
        if (card824_) add(out, "Video", "Display Card 8•24 (NuBus)", *card824_);
    }
    template <class Ar> void visit(Ar& ar) {
        ar.blob(ram_);
        ar(via1_, via2_, rtc_, nubus_, adbVia_, adb_, asc_,
           scsi_, swim_, drive_, externalDrive_, scc_, mouse_, dayna_);
        for (auto& d : scsiDisks_) ar(d);
        std::uint8_t card = slotCard();
        ar(card);
        if constexpr (Ar::loading) {
            if (card != slotCard()) { ar.fail(); return; }
        }
        if (toby_) ar(*toby_);
        if (card824_) ar(*card824_);
        ar(ramSize_, overlay_, glueRamSize_, nubusIrqState_, sccIrq_,
           via2Irq_, via2Pb7_, hmmu24_, viaPhase_, tickAcc_, secAcc_,
           frameCount_);
        // SE/30-only tail: the header pins the profile, so the II/IIx/IIcx
        // chunk layout (and their existing snapshots) is untouched.
        if (model_ == Model::SE30) {
            if constexpr (Ar::loading) {
                if (!se30_) { ar.fail(); return; }
            }
            if (se30_) ar(*se30_);
            ar(se30VblEnable_, se30VblPhase_);
        }
        if constexpr (Ar::loading) {
            // RAM and the whole address map just changed wholesale, which
            // no write guard can express (V8Memory pattern) — say so, or
            // the engine replays blocks recorded against the previous
            // session's memory.
            events_.forgetAll();
            jitMapChanged();
            updateCdis();                    // VIA2 PB0 was just restored
        }
    }

private:
    pom68k::lle::Registry* lle_ = &pom68k::lle::processRegistry();
    // The firmware policy this board was built with — what the Toby
    // declaration ROM choice reads when the card is installed (TobyDeclChoice.h).
    pom68k::CoreFirmwareConfig firmware_{};

    bool adbViaTrace_ = false;
    // Save-state tag of the slot-9 card: 0 none, 1 Toby, 2 Display Card 8•24.
    std::uint8_t slotCard() const { return toby_ ? 1 : card824_ ? 2 : 0; }
    bool isIo(uint32_t addr, uint32_t& off) const;
    // An access that may move a device's next event: they are asked again,
    // and the CPU's deadline placed again, once it is over.
    struct Rearm { MacIIMemory& m; ~Rearm(); };
    void scsiLine();
    void viaSync();
    uint16_t viaAccess(Via6522& via, uint32_t addr, bool write, uint16_t v,
                       bool isVia1);
    void refreshVia1PortB();
    void refreshVia2PortA();
    void updateHmmuFromVia2();
    uint32_t physAddr(uint32_t addr) const;
    void noteRam(uint32_t a) {
        if (!jitGuard_) return;
        jitGuard_->note(a, 1);
        if (ramSize_ == 0x800000) {
            if (a < 0x400000)       jitGuard_->note(a + 0x800000, 1);
            else if (a >= 0x800000) jitGuard_->note(a - 0x800000, 1);
        }
    }
    uint32_t fastRamEnd() const {
        return hmmu24_ && ramSize_ > 0x800000u ? 0x800000u : ramSize_;
    }
    uint8_t read8Decoded(uint32_t addr);
    void write8Decoded(uint32_t addr, uint8_t v);
    void nubusSlotIrq(int slot, bool active);
    // True when Slot Manager has a CA1 ($D04) task for this VIA2 PA bit —
    // raising VIA2 CA1 with an empty queue is SysError(51) at ROM $408062DC.
    bool via2Ca1SlotTaskArmed(int bit) const;
    uint32_t peek32(uint32_t addr) const {
        return (uint32_t(peek8(addr) << 24) | (uint32_t(peek8(addr + 1)) << 16) |
                (uint32_t(peek8(addr + 2)) << 8) | peek8(addr + 3));
    }
    void applyRamBank();
    uint8_t* ramAt(uint32_t addr);
    const uint8_t* ramAt(uint32_t addr) const;
    // ramAt() with the span the GLUE window stays linear for — the shared
    // half of codeSpan/dataSpan (MacIIMemory.cpp).
    const uint8_t* ramSpan(uint32_t addr, uint32_t& len) const;
    [[noreturn]] void busError() const;
    uint8_t scsiDma(bool berIfNoDrq = true);
    void scsiDmaW(uint8_t v, bool berIfNoDrq = true);

    std::vector<uint8_t> ram_, rom_;
    Via6522 via1_, via2_;
    Rtc rtc_;
    NuBus nubus_;
    TobyVideo* toby_ = nullptr;
    DisplayCard824* card824_ = nullptr;
    Se30Video* se30_ = nullptr;
    AdbVia adbVia_;
    AdbBus adb_;
    AscV8 asc_{0x00};   // Mac II discrete ASC (version $00), not V8
    Ncr5380 scsi_;
    ScsiDisk scsiDisks_[7];
    CdAudioPump cdPump_;      // see CdAudioPump.h: 1 ms grain
    DaynaPort dayna_;              // opt-in Ethernet target (DaynaPortBus.h)
    Swim1 swim_;
    SonyDrive drive_;
    SonyDrive externalDrive_;
    Scc8530 scc_;
    MacMouse mouse_;
    pom68k::EventBounds events_;     // derived: never saved
    Cpu020* cpu_ = nullptr;
    jit::CodeGuard* jitGuard_ = nullptr;     // not serialized: machine wiring

    uint32_t ramSize_;
    Model model_ = Model::MacII;
    bool overlay_ = true;
    uint8_t glueRamSize_ = 0x00;             // MAME: via2_out_a(0x3f) → 0
    uint8_t nubusIrqState_ = 0x3F;
    bool sccIrq_ = false;
    bool via2Irq_ = false;
    bool via2Pb7_ = true;                    // last VIA2 PB7 level (→ VIA1 CA1)
    bool hmmu24_ = false;                    // VIA2 PB3=0 → M68K_HMMU_ENABLE_II
    // SE/30 VBL as pseudo-slot $E (MAME se30_via_out_b / vblank_irq): VIA1
    // PB6=0 enables; the phase toggle asserts every other frame, the driver
    // clears by flipping PB6.
    bool se30VblEnable_ = false;
    bool se30VblPhase_ = false;
    int viaPhase_ = 0;
    int64_t tickAcc_ = 0;
    uint64_t frameCount_ = 0;        // completed 60 Hz frames (raster seq)
    int64_t secAcc_ = 0;
    long vblPulses_ = 0;
    long tickCalls_ = 0;
    long vblPulseNoIrq_ = 0;

public:
    // ── CIIN, the 68030's cache inhibit input (boardCiin, MoiraCpu.h) ──
    // Negated on every read cycle: no logic on these boards drives it, so only
    // the MMU's CI bit keeps device registers out of the caches
    // (docs/CACHE_BUS_030.md § 2; the mapping each ROM sets up is measured
    // by the *_cimap_etalon gates, tests/CacheInhibitProbe.h).
    // [B] IIcx: SCH 050-0245-A, PDF p. 1 — UK10 L1 on the 030PU pull-up net,
    //     with CBACK and STERM.
    // [B] SE/30: SCH se30.pdf (KiCad redraw of 050-0253-01), PDF pp. 1 and 8
    //     — CIIN* held by RP8 (1K) only; the original's pull-up sheet was not
    //     re-checked.
    // [F] IIx: schematic not read. Settled by: the IIx logic board schematic.
    // Moira samples it on a 68030 only; the Mac II and II FDHD run a 68020.
    static constexpr bool ciin(uint32_t) noexcept { return false; }

    // ── Bus port: width and termination (boardBusPort, MoiraCpu.h) ──
    // Asked for the 68020 (II, II FDHD) and the 68030 (IIx, IIcx, SE/30):
    // the width on every data cycle, cache fill and code fetch, the
    // termination by the 68030 on a cache miss from a 32-bit port. Per-region
    // table: tests/bus_port_board.tsv (bus_port_board_test).
    // [B] RAM $00000000-$3FFFFFFF, ROM $40000000-$4FFFFFFF: 32-bit ports
    //     terminated by the GLUE's /DSACK0 and /DSACK1 (GMFH PDF pp. 136,
    //     173, 177; DCD3 PDF p. 358 for the SE/30 RAM). STERM and CBACK are
    //     pulled up (SCH IIcx 050-0245-A PDF p. 1, SE/30 PDF p. 8): no cycle
    //     is synchronous and none bursts.
    // [B] I/O $50000000-$5FFFFFFF: every device address is acknowledged with
    //     /DSACK0 alone, an 8-bit port (GMFH PDF p. 177).
    // [F] NuBus $60000000-$FFFFFFFF (SE/30 video at $FE000000) through the
    //     NuChip. Settled by: the Mac II/IIx schematics or a bus capture.
    // The burst is unreached at the Finder: the 97221136 ROM never sets IBE
    // or DBE, and System 7.0 on the SE/30 writes CACR = $2109.
    // bus-port-pending: modelled 32-bit STERM | CBACK at every address (the
    //     wrapper's fixed DSACK_32 and Moira's default termination, kept so
    //     that nothing moves); hardware RAM/ROM 32-bit DSACK, I/O 8-bit DSACK.
    //     A per-region answer must decode as the board does: in 24-bit mode
    //     the GLUE folds the CPU-side address (physAddr()), so it becomes a
    //     member function there.
    static constexpr pom68k::BusPort busPort(uint32_t) noexcept { return pom68k::bus::kBurst32; }

    // ── /CDIS, the CPU's cache disable input, from VIA2 PB0 ──
    // This class owns VIA2, so it owns the pin: updateCdis() drives the
    // CPU's /CDIS (Moira::setCDIS, queue patch 16) from cdisAsserted() after
    // every VIA2 ORB or DDRB write, after reset() and after a load (here and
    // in Cpu020::visit, so the pin follows the restored VIA2 whichever chunk
    // is restored last). docs/CACHE_BUS_030.md § 3.
    // [B] IIcx: SCH 050-0245-A, PDF pp. 1 and 4 — VIA2 UH6 PB0 (pin 10)
    //     wired straight to the 68030's CDIS (UK10 H12).
    // [B] SE/30: SCH se30_original.pdf (050-0253-01), PDF p. 4 — VIA2 UK11
    //     PB0 (pin 10) to CDIS*.
    // [B] Mac II (68020), IIx: Guide to the Macintosh Family Hardware 2nd
    //     ed., Table 4-15, PDF p. 213 — v2CDis = VIA2 PB0, "0 = disable main
    //     processor's instruction and data caches"; schematics not read.
    // [B] MC68030UM-1989 § 5.11.1, § 6.1 and MC68020UM-1992 § 3.10, § 4.3:
    //     asserted, the pin disables the caches whatever CACR says, without
    //     flushing them.
    // [C] mac-rom f40a647e HardwareEqu.a:1205-1221 and ROM 97221136
    //     $00714-$0073C: the ROM keeps PB0 an input and no code writes
    //     v2CDis, so a shipping ROM never asserts the pin.
    // Asserted only while the VIA drives PB0 low (DDRB bit 0 = 1, ORB bit
    // 0 = 0). An input PB0 is taken as negated:
    // [F] Unknown: the level the pin sees while PB0 is an input — no pull-up
    //     is drawn on that net. Settled by: the 65C22's input-pin level on
    //     this net, a voltmeter on a real board.
    bool cdisAsserted() const {
        return (via2_.ddrb() & 0x01) && !(via2_.portB() & 0x01);
    }
    void updateCdis();
};
