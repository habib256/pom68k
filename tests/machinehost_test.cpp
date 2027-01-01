// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Gate for the GUI ↔ machine-thread contract (`src/MachineHost.h`).
//
// This contract had six copies in `main.cpp` and **zero gates**, for a
// structural reason: `main.cpp` is the only translation unit outside
// `pom68k_core`, so nothing living there can be linked by a test. That is why
// the contract was extracted before it was unified — a defect in the queue
// discipline, the publish cadence or the thread teardown was previously
// fixable in one of six places and observable in none.
//
// Real `Q605Memory` + `Cpu040` (the save-state slot instantiates
// `pom68k::save/load`, so fakes would not compile, and real types are what the
// GUI actually runs). The audio host IS a fake, because it is a template
// parameter and because both pacing branches have to be reachable on demand —
// the audio-clocked one never runs under a silent test otherwise.
//
// No ROM, no disk image: nothing here boots. What is gated is ordering,
// visibility and teardown.

#include "Cpu040.h"
#include "Cpu68k.h"
#include "MacMemory.h"
#include "PortableEnv.h"
#include "GuiSpeedGauge.h"
#include "HfsBlankVolume.h"
#include "MachineHost.h"
#include "MscCpu.h"
#include "MscMemory.h"
#include "Ncr53c96.h"
#include "Q605Memory.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

static int gFails = 0;
static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) gFails++;
}

namespace {

// Counts what the host asked of it, and lets the test choose whether the
// machine is "audible" and whether the ring is full.
struct FakeAudio {
    bool startedFlag = false;
    size_t bufferedCount = 0;
    size_t targetCount = 2225;
    int raw = 0, frame = 0, rawStereo = 0, frameStereo = 0;

    bool started() const { return startedFlag; }
    size_t buffered() const { return bufferedCount; }
    size_t targetBuffered() const { return targetCount; }
    void pushRaw(std::vector<float>&, int) { raw++; }
    void pushFrame(std::vector<float>&, int) { frame++; }
    void pushRawStereo(std::vector<float>&, int) { rawStereo++; }
    void pushFrameStereo(std::vector<float>&, int) { frameStereo++; }
};

// A platform that emulates nothing: the contract under test is the host's,
// and a quantum that really ran the 68040 would make the timing branches
// depend on how fast this machine is.
template <bool Stereo>
struct TestMachine
    : MachineHost<TestMachine<Stereo>, Q605Memory, Cpu040, FakeAudio> {
    using Base = MachineHost<TestMachine<Stereo>, Q605Memory, Cpu040, FakeAudio>;
    using Base::Base;
    using typename Base::Cmd;

    static constexpr bool kStereo = Stereo;

    // Atomic because the machine THREAD bumps these while the test reads
    // them: the lifecycle section starts the thread and spins on
    // `quanta`. Plain ints made that a data race — a real one by the
    // memory model, found by the first ThreadSanitizer run on this gate
    // (2026-08-27), in the harness rather than in MachineHost itself.
    std::atomic<int> quanta{0}, renders{0}, statusPublishes{0};
    bool audible = false;
    int frameW = 64, frameH = 32;

    int64_t frameCycles() const { return 1000; }
    void emulateQuantum() { quanta++; this->framesRun_++; }
    bool drainAudio() { return audible; }
    void renderFrame(std::vector<uint32_t>& fb, int& w, int& h) {
        renders++;
        w = frameW; h = frameH;
        fb.assign(size_t(w) * h, 0xFF112233u);
    }
    void publishStatus() { statusPublishes++; }

    // The pacing state is protected in the host; the test drives it directly
    // to reach the audio-clocked branch without a real sound device.
    void forceAudioClocked() { this->activeHold_ = 90; }
    int engineAtomic() const { return this->cpuEngine(); }
};

// The compact board behind the same host: drive index 2 is the SE's
// second internal mechanism (MacMemory::secondInternalDrive).
struct CompactMachine : MachineHost<CompactMachine, MacMemory, Cpu68k, FakeAudio> {
    using Base = MachineHost<CompactMachine, MacMemory, Cpu68k, FakeAudio>;
    using Base::Base;
    static constexpr bool kStereo = false;
    int64_t frameCycles() const { return 1000; }
    void emulateQuantum() { this->framesRun_++; }
    bool drainAudio() { return false; }
    void renderFrame(std::vector<uint32_t>& fb, int& w, int& h) { w = h = 1; fb.assign(1, 0); }
    void publishStatus() {}
};

// The Duo behind the same host: the one board with a lid switch.
struct DuoMachine : MachineHost<DuoMachine, MscMemory, MscCpu, FakeAudio> {
    using Base = MachineHost<DuoMachine, MscMemory, MscCpu, FakeAudio>;
    using Base::Base;
    static constexpr bool kStereo = false;
    int64_t frameCycles() const { return 1000; }
    void emulateQuantum() { this->framesRun_++; }
    bool drainAudio() { return false; }
    void renderFrame(std::vector<uint32_t>& fb, int& w, int& h) { w = h = 1; fb.assign(1, 0); }
    void publishStatus() {}
};

using MonoMachine = TestMachine<false>;
using StereoMachine = TestMachine<true>;

}  // namespace

int main() {
    {
        pom68k::RealtimeGauge gauge;
        auto r = gauge.observe(1000, 1000, 10.0);
        check(!r.updated && r.ratio == 0.0,
              "the GUI speed gauge arms without inventing a first sample");
        r = gauge.observe(1250, 1000, 10.25);
        check(!r.updated && r.ratio == 0.0,
              "the GUI speed gauge waits for a half-second window");
        r = gauge.observe(2000, 1000, 11.0);
        check(r.updated && r.ratio == 1.0,
              "the GUI speed gauge reports exact real-time progress");
        r = gauge.observe(100, 1000, 11.1);
        check(!r.updated && r.ratio == 0.0,
              "a machine-clock reset re-arms the GUI speed gauge");
    }

    static Q605Memory mem(pom68k::defaultCoreConfig(), 32u << 20);
    static Cpu040 cpu(mem, jit::defaultResolvedConfig(),
                      pom68k::defaultCoreConfig().cpu,
                      pom68k::defaultCoreConfig().diagnostics);
    mem.setCpu(&cpu);
    FakeAudio audio;

    {
        MonoMachine m(mem, cpu, audio);
        check(!m.turbo.load(std::memory_order_relaxed),
              "GUI fast-forward starts disabled so double-click timing is preserved");

        // ── The framebuffer is not visible before the first publish ────────
        std::vector<uint32_t> out;
        int w = 0, h = 0;
        check(!m.latchFrame(out, w, h),
              "latchFrame refuses before the first frame exists");

        m.publish(true);
        check(m.renders == 1, "publish(force) renders exactly one frame");
        check(m.machineHz() == mem.cpuHz(),
              "the GUI speed gauge uses the platform's real machine rate");
        check(m.machineClock() == cpu.machineClock(),
              "publish exposes real machine cycles, not boosted core cycles");
        check(m.latchFrame(out, w, h), "latchFrame succeeds after publish");
        check(w == 64 && h == 32 && out.size() == 64 * 32,
              "the latched frame carries the platform's geometry");
        check(out[0] == 0xFF112233u, "the latched frame carries its pixels");

        // A latch is a COPY: the GUI must be able to hold it while the
        // machine thread renders the next one.
        m.frameW = 16; m.frameH = 8;
        m.publish(true);
        check(out.size() == 64 * 32 && out[0] == 0xFF112233u,
              "an already-latched frame is not mutated by the next publish");
        std::vector<uint32_t> out2;
        int w2 = 0, h2 = 0;
        check(m.latchFrame(out2, w2, h2) && w2 == 16 && h2 == 8,
              "the next latch sees the new geometry");
        m.frameW = 64; m.frameH = 32;

        // ── publish() is rate-limited unless a frame was emulated ─────────
        const int before = m.renders;
        m.publish();
        check(m.renders == before,
              "publish() inside the 16 ms window with no frame run is a no-op");
        m.emulateQuantum();
        m.publish();
        check(m.renders == before + 1,
              "a frame emulated since the last publish forces one through");

        // ── The engine tick follows the MACHINE, not the click ────────────
        // This is the invariant the CPU menu is built on: between the click
        // and the machine thread applying it, the tick must still read the
        // engine that is actually running.
#ifndef POM68K_NO_JIT
        check(m.cpuEngine() == 1, "a 68040 starts on the accelerated engine");
        m.push({MonoMachine::Cmd::CpuEngine, 0});
        check(m.cpuEngine() == 1,
              "cpuEngine() does NOT follow the click before the queue drains");
        m.stepTick();
        check(m.cpuEngine() == 0, "cpuEngine() follows the machine after apply");
        check(cpu.engine() == 0, "the CPU really swapped to the reference engine");
#else
        // The engine is compiled out (POM68K_JIT=OFF): the CPU runs the
        // interpreter, and a request for the accelerated engine leaves it there.
        check(m.cpuEngine() == 0, "no JIT compiled: a 68040 starts on the interpreter");
        m.push({MonoMachine::Cmd::CpuEngine, 1});
        m.stepTick();
        check(m.cpuEngine() == 0 && cpu.engine() == 0,
              "no JIT compiled: a request for it keeps the interpreter");
#endif

        // ── The queue is FIFO ─────────────────────────────────────────────
        // Two conflicting commands in one batch: the LAST one must win, or a
        // rapid click pair would leave the machine on the wrong engine.
        m.push({MonoMachine::Cmd::CpuEngine, 0});
        m.push({MonoMachine::Cmd::CpuEngine, 1});
        m.push({MonoMachine::Cmd::CpuEngine, 0});
        m.stepTick();
        check(m.cpuEngine() == 0 && cpu.engine() == 0,
              "a batch of conflicting commands applies in order, last wins");

        // ── Floppy flag round trip ────────────────────────────────────────
        m.setFloppyInserted(true);
        check(m.floppyInserted(), "setFloppyInserted is visible to the GUI");
        m.requestEjectFloppy();
        m.stepTick();
        check(!m.floppyInserted(), "EjectFloppy clears the flag on apply");
        // An insert whose path does not exist must NOT claim a disk.
        m.requestInsertFloppy("hdv/definitely-not-here.dsk");
        m.stepTick();
        check(!m.floppyInserted(),
              "InsertFloppy of a missing path leaves the flag clear");

        // Payload belongs to the command, not to the batch. The former
        // single floppyPending_ slot made both commands below use the second
        // path, so the valid first insert vanished entirely.
        const std::string fifoDisk = pom68kTempPath("pom68k_machinehost_fifo.dsk");
        {
            std::ofstream f(fifoDisk, std::ios::binary | std::ios::trunc);
            f.seekp(409600 - 1); f.put('\0');
        }
        m.requestInsertFloppy(fifoDisk);
        m.requestInsertFloppy(pom68kTempPath("pom68k_machinehost_missing.dsk"));
        m.stepTick();
        check(m.floppyInserted() && mem.internalDrive().hasDisk(),
              "each batched floppy command keeps its own path");
        check(m.floppyPath() == fifoDisk,
              "failed later insert keeps the successful media path");
        auto& floppy = mem.internalDrive();
        const bool previousWriteBack = floppy.writeBackEnabled();
        floppy.setWriteBack(true);
        uint8_t changedSector[512]{0x42};
        check(floppy.writeSector(0, 0, 0, changedSector), "dirty the mounted disk");
        const auto staging = fifoDisk + ".tmp";
        if (std::filesystem::create_directory(staging)) {
            m.requestEjectFloppy();
            m.stepTick();
            check(m.floppyInserted() && m.floppyPath() == fifoDisk && floppy.dirty(),
                  "failed eject keeps the mounted path and pending changes");
            std::filesystem::remove(staging);
        } else check(false, "create staging obstruction");
        m.requestEjectFloppy();
        m.stepTick();
        floppy.setWriteBack(previousWriteBack);
        check(m.floppyPath().empty(), "eject clears the published media path");

        // The Quadra 605 has no external floppy port (MAME iosb.cpp wires
        // drive B `add_35_nc`, CHANGELOG 2026-10-02 (late night)): a drive-B
        // insert is refused and publishes nothing, and drive A is untouched.
        // The lane semantics themselves are the compacts' and the FDHD Glue
        // trio's, where the board wires drive B (storage_profile_test).
        check(!m.externalFloppyPort(), "the Quadra 605 board has no drive B");
        m.requestInsertFloppy(fifoDisk, 1);
        m.stepTick();
        check(!m.floppyInserted(1) && m.floppyPath(1).empty() &&
              !mem.externalDrive().hasDisk() && !m.floppyInserted(0),
              "a drive-B insert on a portless board is refused");

        // ── The GUEST ejects, and the GUI has to hear about it ───────────
        // The command queue is one direction only. A Finder "Ranger" reaches
        // `SonyDrive::eject()` without passing through it, and until
        // 2026-08-15 nothing published that: the Disques window kept naming
        // a disk the drive no longer had, with an « Éjecter » button for it.
        // The drive is the authority; `publish()` takes its answer.
        m.requestInsertFloppy(fifoDisk);
        m.stepTick();
        check(m.floppyInserted() && m.floppyPath() == fifoDisk,
              "a disk is in the drive and named");
        mem.internalDrive().eject();                 // the guest's own eject
        m.stepTick();
        check(!m.floppyInserted(),
              "a guest-side eject clears the published floppy flag");
        check(m.floppyPath().empty(),
              "a guest-side eject clears the published media path");

        m.requestInsertFloppy(fifoDisk, 1);
        m.stepTick();
        mem.externalDrive().eject();
        m.stepTick();
        check(!m.floppyInserted(1) && m.floppyPath(1).empty(),
              "an external guest-side eject clears its published lane");

        // ── Bay commands are accepted and stay in their lane ──────────────
        // Q605Memory carries insertBayMedia/ejectBayMedia, so these arms are
        // compiled in here; a platform without them compiles the same
        // template with no arm at all (the `requires` in applyCmds()).
        // The disk is inserted for real rather than with `setFloppyInserted`:
        // since publish() mirrors the drive, a flag set behind the drive's
        // back is corrected on the next tick — which is the point of the
        // change, and would make a fake here fail for the right reason.
        m.requestInsertFloppy(fifoDisk);
        m.requestInsertBay(3, "hdv/definitely-not-here.iso");
        m.requestEjectBay(3);
        m.stepTick();
        check(m.floppyInserted(),
              "a bay command does not disturb the floppy flag");
        m.requestEjectFloppy();
        m.stepTick();
        std::remove(fifoDisk.c_str());

        // ── Pausing still publishes ──────────────────────────────────────
        // A paused machine must keep the window painted, or « pause » looks
        // like a freeze.
        m.running.store(false);
        const int r0 = m.renders, q0 = m.quanta;
        const int sleepUs = m.stepTick();
        check(m.quanta == q0, "a paused machine emulates nothing");
        check(m.renders == r0 + 1 || sleepUs == 5000,
              "a paused machine still services the queue and sleeps");
        m.running.store(true);

        // ── The time-budgeted branch runs quanta ─────────────────────────
        const int q1 = m.quanta;
        const int pacedSleep = m.stepTick();
        check(m.quanta == q1 + 1 && pacedSleep > 0,
              "default pacing runs one guest frame and requests a real-time sleep");

        const int q2 = m.quanta;
        m.turbo.store(true);
        m.stepTick();
        check(m.quanta > q2, "the fast-forward branch emulates at least one quantum");
        check(audio.frame == 0 && audio.raw == 0,
              "a silent machine pushes no audio");

        // ── The audio-clocked branch ─────────────────────────────────────
        m.audible = true;
        m.stepTick();
        check(audio.frame == 1,
              "the first audible drain pushes a frame and arms audio pacing");
        audio.startedFlag = true;
        audio.targetCount = 4800;             // a native 48 kHz callback
        audio.bufferedCount = 3000;           // above the old fixed 2225
        m.forceAudioClocked();
        const int rawBefore = audio.raw;
        m.stepTick();
        check(audio.raw > rawBefore,
              "native-rate target keeps audio-clocked pacing on the host clock");
        check(audio.rawStereo == 0 && audio.frameStereo == 0,
              "a mono platform never reaches the stereo entry points");
    }

    // ── Stereo platforms take the other entry points ─────────────────────
    {
        FakeAudio stereoAudio;
        StereoMachine s(mem, cpu, stereoAudio);
        s.audible = true;
        s.stepTick();
        check(stereoAudio.frameStereo == 1 && stereoAudio.frame == 0,
              "a stereo platform uses pushFrameStereo()");
        stereoAudio.startedFlag = true;
        s.forceAudioClocked();
        s.stepTick();
        check(stereoAudio.rawStereo > 0 && stereoAudio.raw == 0,
              "a stereo platform uses pushRawStereo()");
    }

    // ── The save-state slot is wired and refuses politely ─────────────────
    {
        MonoMachine m(mem, cpu, audio);
        m.state.request(false);                    // save, profile not wired
        m.stepTick();
        check(m.state.message().find("unsupported profile") != std::string::npos,
              "an unwired save-state profile is refused, not crashed into");
    }

    // ── Input recording taps applyCmds() ──────────────────────────────────
    // The journal names pin the Cmd::T ↔ InputEventType pairing: every
    // command type is pushed IN ENUM ORDER and the file must name them in
    // the same order — a re-order of either enum fails here instead of
    // silently breaking every recorded journal. Start/stop travel like a
    // save-state request: queued by the GUI, performed by the machine
    // thread between two quanta, the menu tick following the machine.
    {
        MonoMachine m(mem, cpu, audio);
        m.state.kind = pom68k::SnapMachine::Q605;
        m.setRecordingIdentity({{"profile", "q605"}});
        m.requestRecordingStart("machinehost_test.rec");
        check(!m.recordingActive(),
              "recording: the tick follows the machine, not the click");
        using Cmd = MonoMachine::Cmd;
        m.push({Cmd::MouseMove, 3, 2});
        m.push({Cmd::MouseButton, 0, 1});
        m.push({Cmd::Key, 0x37, 1});
        m.push({Cmd::HardReset});
        m.push({Cmd::CpuEngine, cpu.engine()});
        m.push({Cmd::InsertFloppy, 1, 0, "disks35/pas-la.dsk"});
        m.push({Cmd::EjectFloppy});
        m.push({Cmd::InsertBay, 3, 0, "cd/pas-la.iso"});
        m.push({Cmd::EjectBay, 3});
        m.push({Cmd::Sense, 6, 0});
        m.push({Cmd::AttachDisk, 2, 0, "hdv/pas-la.vhd"});
        m.push({Cmd::AgentMount, 2});
        m.push({Cmd::AgentUnmount, 2});
        m.push({Cmd::DetachDisk, 2});
        m.push({Cmd::Clamshell, 0});   // no lid on a Q605: journaled, inert
        m.stepTick();
        check(m.recordingActive(),
              "recording: the start lands between two quanta");
        m.requestRecordingStop();
        m.stepTick();
        check(!m.recordingActive(),
              "recording: the stop lands between two quanta");
        check(m.recordingMessage().find("15") != std::string::npos,
              "recording: the outcome names its event count");
        m.stop();

        pom68k::InputJournal j;
        std::string err;
        check(pom68k::loadInputJournal("machinehost_test.rec", j, err),
              "recording: the journal reads back");
        check(j.complete, "recording: the stop wrote the end record");
        check(j.note("profile") == "q605",
              "recording: the identity notes ride in the header");
        check(j.events.size() == 15, "recording: all fifteen commands recorded");
        bool namesMatch = j.events.size() == 15;
        for (size_t i = 0; namesMatch && i < j.events.size(); i++)
            namesMatch = j.events[i].type == int(i);
        check(namesMatch,
              "recording: journal names mirror Cmd::T in enum order, SCSI and lid commands included");
        check(j.events.size() > 13 && j.events[10].path == "hdv/pas-la.vhd" &&
              j.events[13].type == int(pom68k::InputEventType::DetachDisk) &&
              j.events[13].type != int(pom68k::InputEventType::StateRestore),
              "recording: a SCSI command is named, never mistaken for the restore marker");
        bool monotone = true;
        for (size_t i = 1; i < j.events.size(); i++)
            monotone = monotone && j.events[i].clk >= j.events[i - 1].clk;
        check(monotone && (j.events.empty() ||
                           j.events.front().clk >= j.startClk),
              "recording: clocks are monotone from the start record");
        check(j.events.size() > 5 &&
              j.events[5].path == "disks35/pas-la.dsk" &&
              j.events[5].a == 1,
              "recording: media path and external-drive index ride together");

        // The armed snapshot exists and matches the hash the journal notes.
        std::FILE* f = std::fopen("machinehost_test.rec.pomss", "rb");
        check(f != nullptr, "recording: the initial snapshot was written");
        if (f) {
            std::fseek(f, 0, SEEK_END);
            std::vector<uint8_t> blob(size_t(std::ftell(f)));
            std::fseek(f, 0, SEEK_SET);
            check(std::fread(blob.data(), 1, blob.size(), f) == blob.size(),
                  "recording: the snapshot reads back whole");
            std::fclose(f);
            char hex[17];
            std::snprintf(hex, sizeof hex, "%016llx",
                          (unsigned long long) sav::hash(blob));
            check(j.note("statehash") == hex,
                  "recording: the journal's statehash matches the snapshot");
        }
        std::remove("machinehost_test.rec");
        std::remove("machinehost_test.rec.pomss");
    }

    // ── Live detach (docs/SCSI_HOTPLUG.md § 7): the fixed disk leaves the
    //    bus between two quanta; a detach that would land inside an open
    //    session on the target is re-queued and lands once the bus is free.
    {
        const std::string img = pom68kTempPath("machinehost_detach.img");
        check(hfsblank::writeFile(img, hfsblank::build(4ull << 20, "Retire")),
              "detach: the synthetic image is written");
        MonoMachine m(mem, cpu, audio);
        using Cmd = MonoMachine::Cmd;
        m.push({Cmd::DetachDisk, 2});
        m.stepTick();
        check(m.bayMessage().find("nothing to remove") != std::string::npos,
              "detach: an empty bay says so");
        m.push({Cmd::AttachDisk, 2, 0, img});
        m.stepTick();
        check(mem.scsi().target(2) != nullptr, "detach: the disk is on the bus first");
        // A session on that very target: IDENTIFY + TEST UNIT READY selected
        // and left pending, the way the agent's poll or a driver's probe
        // sits between two quanta at most once in a blue moon. The Q605's
        // 53C96 defers its interrupts by the MAME-derived delay model,
        // which Q605Memory::tick pumps; nothing here runs the machine, so
        // the delays are paid by hand.
        auto settle = [] { mem.scsi().tick(10'000'000); };
        mem.scsi().write(Ncr53c96::R_CONFIG1, 0x07);
        mem.scsi().write(Ncr53c96::R_COMMAND, Ncr53c96::CM_FLUSH_FIFO);
        mem.scsi().write(Ncr53c96::R_FIFO, 0xC0);
        for (int i = 0; i < 6; i++) mem.scsi().write(Ncr53c96::R_FIFO, 0);
        mem.scsi().write(Ncr53c96::R_STATUS, 2);
        mem.scsi().write(Ncr53c96::R_COMMAND, Ncr53c96::CD_SELECT_ATN);
        settle();
        check(mem.scsi().sessionOn(2), "detach: a session is open on the target");
        m.push({Cmd::DetachDisk, 2});
        m.stepTick();
        check(mem.scsi().target(2) != nullptr && m.bayMessage().find("removed") == std::string::npos,
              "detach: refused inside the session, and re-queued rather than reported");
        m.stepTick();
        check(mem.scsi().target(2) != nullptr, "detach: still waiting while the session lasts");
        // The session ends: STATUS + message accepted → bus free.
        (void)mem.scsi().read(Ncr53c96::R_ISTAT);
        mem.scsi().write(Ncr53c96::R_COMMAND, Ncr53c96::CI_COMPLETE);
        settle();
        (void)mem.scsi().read(Ncr53c96::R_ISTAT);
        (void)mem.scsi().read(Ncr53c96::R_FIFO);
        (void)mem.scsi().read(Ncr53c96::R_FIFO);
        mem.scsi().write(Ncr53c96::R_COMMAND, Ncr53c96::CI_MSG_ACCEPT);
        settle();
        (void)mem.scsi().read(Ncr53c96::R_ISTAT);
        check(!mem.scsi().sessionOn(2), "detach: the session is over");
        m.stepTick();
        check(mem.scsi().target(2) == nullptr && !mem.scsiDiskAt(2).present(),
              "detach: the re-queued detach lands at the next quantum");
        check(m.bayMessage().find("removed from bus") != std::string::npos,
              "detach: the outcome is reported once it happened");
        m.stop();
        std::remove(img.c_str());
    }

    // ── The lid (MachineHost::hasClamshell): a capability of the board,
    //    queued like a key, applied between two quanta, followed by the
    //    published state rather than the click, and carried by a save
    //    state. No ROM: nothing here sleeps; the guest's answer to the lid
    //    is duo230_sleep_etalon's.
    {
        check(!MonoMachine::kHasClamshell && !CompactMachine::kHasClamshell &&
              DuoMachine::kHasClamshell,
              "lid: only the board with a clamshell switch reports one");
        static MscMemory duoMem(pom68k::defaultCoreConfig(), 8u << 20);
        static MscCpu duoCpu(duoMem, jit::defaultResolvedConfig(),
                             pom68k::defaultCoreConfig().cpu, false);
        duoMem.setCpu(&duoCpu);
        DuoMachine d(duoMem, duoCpu, audio);
        d.publish(true);
        check(d.hasClamshell() && d.clamshellOpen() && duoMem.clamshellOpen() &&
              !d.asleep(), "lid: a Duo starts with its lid open and awake");
        d.requestClamshell(false);
        check(d.clamshellOpen() && duoMem.clamshellOpen(),
              "lid: the request waits for the machine thread");
        d.stepTick();
        check(!duoMem.clamshellOpen() && !duoMem.pmu().clamshellOpen(),
              "lid: Close reaches the PG&E's switch between two quanta");
        check(!d.clamshellOpen(), "lid: the published state follows the machine");

        const std::string path = pom68kTempPath("machinehost_lid.pomss");
        std::remove(path.c_str());
        d.state.kind = pom68k::SnapMachine::Duo230;
        d.state.setPath(path);
        d.state.request(false);
        d.stepTick();
        d.requestClamshell(true);
        d.stepTick();
        check(duoMem.clamshellOpen() && d.clamshellOpen(),
              "lid: Open reaches the switch too");
        d.state.request(true);
        d.stepTick();
        check(!duoMem.clamshellOpen() && !d.clamshellOpen(),
              "lid: a restored state brings back the closed lid, and the "
              "published state follows it");
        std::printf("     (slot: %s)\n", d.state.message().c_str());
        d.stop();
        std::remove(path.c_str());

        MonoMachine m(mem, cpu, audio);
        m.push({MonoMachine::Cmd::Clamshell, 0});
        m.stepTick();
        check(!m.hasClamshell() && m.clamshellOpen() && !m.asleep(),
              "lid: a board without one ignores the command");
        m.stop();
    }

    // ── Recording without a wired profile refuses, loudly, and survives ──
    {
        MonoMachine m(mem, cpu, audio);
        m.requestRecordingStart("machinehost_test.rec2");
        m.push({MonoMachine::Cmd::MouseMove, 1, 1});
        m.stepTick();                              // kind unset: refused
        m.stop();
        check(!m.recordingActive() &&
                  m.recordingMessage().find("unsupported profile") != std::string::npos,
              "recording: an unwired profile is refused with its reason");
        pom68k::InputJournal j;
        std::string err;
        check(!pom68k::loadInputJournal("machinehost_test.rec2", j, err),
              "recording: an unwired profile leaves no journal behind");
    }

    // ── The menu form derives a stamped path beside the state file ────────
    {
        MonoMachine m(mem, cpu, audio);
        m.state.kind = pom68k::SnapMachine::Q605;
        m.state.setPath("machinehost_test.base.pomss");
        m.requestRecordingStart();                 // no path: the menu form
        m.stepTick();
        check(m.recordingActive(), "recording: the menu form arms too");
        const std::string msg = m.recordingMessage();
        const size_t at = msg.find("machinehost_test.base-");
        const size_t ext = msg.find(".journal");
        check(at != std::string::npos && ext != std::string::npos && ext > at,
              "recording: the derived path is stamped beside the state file");
        m.stop();                                  // teardown finishes it
        check(!m.recordingActive() &&
                  m.recordingMessage().find("Recorded") == 0,
              "recording: session teardown closes an open recording");
        if (at != std::string::npos && ext != std::string::npos && ext > at) {
            const std::string path = msg.substr(at, ext + 8 - at);
            pom68k::InputJournal j;
            std::string err;
            check(pom68k::loadInputJournal(path, j, err) && j.complete,
                  "recording: the teardown-closed journal reads back whole");
            std::remove(path.c_str());
            std::remove((path + ".pomss").c_str());
        }
    }

    // ── Thread lifecycle ─────────────────────────────────────────────────
    // The destructor must join. A joinable std::thread destroyed unjoined
    // calls std::terminate, which is how this class of bug announces itself.
    {
        MonoMachine m(mem, cpu, audio);
        m.start();
        // Let the thread take at least one slice.
        for (int i = 0; i < 200 && m.quanta == 0; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(m.quanta > 0, "the machine thread runs quanta of its own accord");
        m.stop();
        check(true, "stop() joins without hanging");
        m.stop();
        check(true, "stop() is idempotent");
    }
    check(true, "destruction after an explicit stop() does not terminate");

    {
        MonoMachine m(mem, cpu, audio);
        m.start();
    }
    check(true, "destruction WITHOUT an explicit stop() joins the thread");

    // ── Drive 2: the SE's second internal floppy ──────────────────────────
    // Queued like the other two, applied between quanta, reported back by
    // the drive's own answer; an SE without the mechanism, or a Plus,
    // takes nothing on index 2.
    {
        const std::string image = "machinehost_test_second.dsk";
        { std::ofstream f(image, std::ios::binary); f << std::string(819200, '\0'); }
        for (const bool fitted : {true, false}) {
            pom68k::CoreConfig core = pom68k::defaultCoreConfig();
            core.storage.secondInternalFloppy = fitted;
            MacMemory se(core, MacMemory::Model::SE);
            Cpu68k seCpu(se, jit::defaultResolvedConfig());
            CompactMachine m(se, seCpu, audio);
            m.running.store(false);                // commands only, no guest code
            m.requestInsertFloppy(image, 2);
            m.stepTick();
            const bool in = m.floppyInserted(2) && se.secondInternalDrive().hasDisk();
            if (fitted) {
                check(m.secondInternalFloppy() && in && m.floppyPath(2) == image &&
                          !se.internalDrive().hasDisk(),
                      "drive 2 reaches the SE's second internal mechanism, and only it");
                m.requestEjectFloppy(2);
                m.stepTick();
                check(!m.floppyInserted(2) && !se.secondInternalDrive().hasDisk(),
                      "drive 2's eject empties that mechanism");
            } else {
                check(!m.secondInternalFloppy() && !in,
                      "an SE without the second mechanism takes nothing on drive 2");
            }
            m.stop();
        }
        pom68k::CoreConfig core = pom68k::defaultCoreConfig();
        core.storage.secondInternalFloppy = true;     // ignored off the SE family
        MacMemory plus(core, MacMemory::Model::Plus);
        check(!plus.hasSecondInternalDrive() && !plus.canFitSecondInternalDrive(),
              "a Plus has no second internal connector, whatever the option says");
        std::remove(image.c_str());
    }

    std::printf("%s\n", gFails ? "FAILED" : "PASS");
    return gFails ? 1 : 0;
}
