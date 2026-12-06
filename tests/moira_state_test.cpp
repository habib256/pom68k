// POM68K — instruction-boundary state on a flat bus, without a Macintosh.
// Save while a 68882 result or a 68030 bus error return is pending, restore
// into a fresh CPU, then compare execution with the uninterrupted CPU.
#include "MoiraCompat.h"
#include "../src/SaveState.h"
#include "CpuChunkMap.h"

#include <cstdio>
#include <string>
#include <vector>

// Cells for mechanisms Dirk Hoffmann's core does not have, each named so the
// report lists what is waiting (TODO.md):
//   POM68K_FORK_LATCHES     the fork's per-instruction restart latches (68030
//                           pre-switch pipe, MOVE16 buffer, access logs);
//                           his core restarts the instruction instead
//   POM68K_CONTINUATION_040 the 68040 CM continuation of MOVEM (MC68040UM
//                           8.4.6.7), an upstream gap
//   POM68K_CACHE040_MODEL   the architectural 68040 caches, not modelled
//   POM68K_FPU_BUSY_040     the 68040 unsupported data type BUSY frame
//   POM68K_FPU_MIDINSTR     a 6888x instruction interrupted mid-way (format
//                           $9 continuation); his FPU completes atomically
#define POM68K_FORK_LATCHES 0
#define POM68K_CONTINUATION_040 0
#define POM68K_CACHE040_MODEL 0
#define POM68K_FPU_BUSY_040 0
#define POM68K_FPU_MIDINSTR 0
namespace {
constexpr moira::u32 kHole = 0x80000;
class Cpu : public MoiraCompat {
public:
    using moira::Moira::flags;
    using moira::Moira::restart;
    using moira::Moira::fpu;
    std::vector<moira::u8> mem = std::vector<moira::u8>(1 << 20);
    mutable int holeReads = 0;
    mutable long reads16 = 0;
    bool wordHole040 = false;
    bool holeArmed = true;
    moira::i64 irqClock = -1;
    explicit Cpu(moira::CPUModel model, MoiraFpu fpu = MoiraFpu::NONE) {
        setModel(model); setFPUModel(fpu);
    }
    template<class Ar> void state(Ar& ar) { pomVisitState(ar); }
    void debugFlags(int value) { flags = (flags & ~debugMask()) | value; }
    int debugFlags() const { return flags & debugMask(); }
    static constexpr int debugMask() {
        return moira::State::CHECK_BP | moira::State::CHECK_WP |
               moira::State::CHECK_CP | moira::State::LOGGING;
    }
    void word(moira::u32 a, moira::u16 v) { mem[a] = v >> 8; mem[a + 1] = v; }
    void lng(moira::u32 a, moira::u32 v) { word(a, v >> 16); word(a + 2, v); }
    moira::u16 word(moira::u32 a) const { return mem[a] << 8 | mem[a + 1]; }
    void program(moira::u32 a, std::initializer_list<moira::u16> words) {
        for (auto w : words) { word(a, w); a += 2; }
    }
    void start() { lng(0, 0x8000); lng(4, 0x1000); reset(); }
private:
    moira::u8 read8(moira::u32 a) const override {
        pomBusAddr = a;                       // the address a /BERR reports
        if (a == kHole && holeArmed) { ++holeReads; const_cast<Cpu*>(this)->extBusError(); }
        return mem[a & 0xfffff];
    }
    moira::u16 read16(moira::u32 a) const override {
        pomBusAddr = a;
        ++reads16;
        if (wordHole040 && a == kHole) { ++holeReads; const_cast<Cpu*>(this)->extBusError040(); }
        return word(a & 0xfffff);
    }
    void write8(moira::u32 a, moira::u8 v) const override {
        const_cast<Cpu*>(this)->mem[a & 0xfffff] = v;
    }
    void write16(moira::u32 a, moira::u16 v) const override {
        const_cast<Cpu*>(this)->word(a & 0xfffff, v);
    }
    void sync(int cycles) override {
        clock += cycles;
        if (irqClock >= 0 && clock >= irqClock) { irqClock = -1; setIPL(3); }
    }
};
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("  %s: %s\n", ok ? "ok" : "FAIL", what);
    failures += !ok;
}
std::vector<moira::u8> save(Cpu& cpu) {
    std::vector<moira::u8> bytes;
    sav::Writer ar(bytes); cpu.state(ar); return bytes;
}
void restore(Cpu& src, Cpu& dst) {
    auto bytes = save(src);
    dst.mem = src.mem;
    sav::Reader ar(bytes.data(), bytes.size()); dst.state(ar);
    check(ar.ok() && ar.remaining() == 0, "CPU archive consumed exactly");
}
#if POM68K_FPU_MIDINSTR
void pending68882() {
    Cpu direct(moira::CPUModel::M68030, MoiraFpu::M68882);
    direct.program(0x1000, {0xf23c, 0x4000, 0, 4, 0xf200, 0x0004, 0x4e71});
    direct.lng(0x6c, 0x3400);
    direct.program(0x3400, {0xf321, 0xf359, 0x4e73}); // FSAVE, FRESTORE, RTE
    direct.start(); direct.execute();                // FP0 = 4
    direct.setSR(0x2000); direct.setA(1, 0x5000);
    direct.irqClock = direct.getClock() + 16;
    direct.execute();                               // interrupted SQRT
    check(direct.getPC0() == 0x3400 && direct.word(direct.getSP() + 6) == 0x906c,
          "68882: save at handler boundary with format-$9 continuation");
    Cpu loaded(moira::CPUModel::M68030, MoiraFpu::M68882);
    restore(direct, loaded);
    for (int i = 0; i < 3; ++i) { direct.execute(); loaded.execute(); }
    moira::u32 fp[3]; loaded.getFP(0, fp);
    check(fp[0] == 0x40000000 && fp[1] == 0x80000000 && fp[2] == 0,
          "68882: restored SQRT(4) completes with FP0 = 2");
    check(direct.mem == loaded.mem && save(direct) == save(loaded),
          "68882: restored FSAVE/FRESTORE/RTE matches uninterrupted state and RAM");
}
#endif
void clearedDf030() {
    Cpu direct(moira::CPUModel::M68030);
    direct.program(0x1000, {0x1039, 0x0008, 0x0000, 0x4e71}); // MOVE.B hole,D0
    direct.lng(8, 0x3000);
    direct.program(0x3000, {0x08af, 0, 0x000a, 0x4e73}); // BCLR #0,10(SP); RTE
    direct.start(); direct.execute();                 // /BERR
    const auto sp = direct.getSP();
    check(direct.getPC0() == 0x3000 && (direct.word(sp + 6) >> 12) == 0xb,
          "68030: operand fault reaches format-$B handler");
    direct.lng(sp + 44, 0x123456ab);                  // software data input buffer
    direct.execute();                                // clear DF, then save at RTE
    check(direct.getPC0() == 0x3006 && !(direct.word(sp + 10) & 0x0100) &&
          direct.holeReads == 1,
          "68030: save before RTE with the handler's completion in the frame");
    Cpu loaded(moira::CPUModel::M68030);
    restore(direct, loaded);
    direct.execute(); loaded.execute();              // RTE finishes the operand read
    check(loaded.getPC0() == 0x1006 && (loaded.getD(0) & 0xff) == 0xab && !loaded.holeReads,
          "68030: restored retry consumes stacked data without another bus read");
    check(direct.mem == loaded.mem && save(direct) == save(loaded),
          "68030: restored DF-cleared retry matches uninterrupted state and RAM");
}
#if POM68K_FORK_LATCHES
void pipe030() {
    Cpu direct(moira::CPUModel::M68030);
    direct.program(0x1000, {0xf010, 0x4000, 0x7001, 0x7202, 0x4e71, 0x4e71});
    direct.lng(0x4000, 0);                            // PMOVE (A0),TC (E stays clear)
    direct.start(); direct.setA(0, 0x4000); direct.execute();
    check(direct.getPC0() == 0x1004 && direct.pomMmuPipeLive(),
          "68030: PMOVE leaves the old instruction stream live at a boundary");
    direct.program(0x1004, {0x7007, 0x7208});          // old prefetched words must win
    Cpu loaded(moira::CPUModel::M68030);
    restore(direct, loaded);
    direct.execute(); loaded.execute();
    check(direct.getD(0) == 1 && loaded.getD(0) == 1,
          "68030: restored pipe executes captured MOVEQ #1, not patched #7");
    check(save(direct) == save(loaded), "68030: restored pipe matches uninterrupted CPU");
}
#endif
void frame040(bool busy) {
    Cpu direct(moira::CPUModel::M68040, MoiraFpu::M68040);
    direct.program(0x1000, {0xf200, moira::u16(busy ? 0x0080 : 0x0001), 0x4e71});
    direct.lng(busy ? 55 * 4 : 11 * 4, 0x3000);
    direct.program(0x3000, {0xf310, 0x4e71});          // FSAVE (A0)
    direct.start(); direct.setA(0, 0x4000);
    const moira::u32 fp[] = {busy ? 0u : 0x3fff0000u,
                           busy ? 0x40000000u : 0x80000000u, 0x12345678u};
    direct.setFP(0, fp); direct.execute();
    check(direct.getPC0() == 0x3000,
          busy ? "68040: datatype trap reaches boundary before FSAVE BUSY"
               : "68040: FINT trap reaches boundary before FSAVE UNIMP");
    Cpu loaded(moira::CPUModel::M68040, MoiraFpu::M68040);
    restore(direct, loaded);
    direct.execute(); loaded.execute();
    check(direct.word(0x4000) == (busy ? 0x4160 : 0x4130), "68040: expected FSAVE frame header");
    check(direct.mem == loaded.mem && save(direct) == save(loaded),
          busy ? "68040: restored BUSY micro-state gives identical FSAVE payload"
               : "68040: restored UNIMP micro-state gives identical FSAVE payload");
}
#if POM68K_CONTINUATION_040
// [B] MC68040UM-1993 §8.4.6.7: RTE produces a live CM continuation.
void movem040() {
    for (auto model : {moira::CPUModel::M68EC040, moira::CPUModel::M68LC040, moira::CPUModel::M68040}) {
        Cpu direct(model);
        direct.program(0x1000, {0x4cf0, 0x0103, 0x2800, 0x4e71, 0x4e71});
        direct.lng(8, 0x3000); direct.program(0x3000, {0x4e73, 0x4e71});
        direct.lng(kHole - 8, 0x11223344); direct.lng(kHole - 4, 0x55667788);
        direct.lng(kHole, 0x99aabbcc);
        direct.start(); direct.setA(0, kHole - 8); direct.setD(2, 0);
        direct.wordHole040 = true; direct.execute();
        check(direct.getPC0() == 0x3000 && (direct.word(direct.getSP() + 12) & 0x1000),
              "040: partial MOVEM produces CM in its access-error frame");
        // Re-fault once: the continuation must survive RTE and be consumed
        // into another frame without adopting the handler's changed An.
        direct.setA(0, 0x4000); direct.execute(); direct.execute();
        check(direct.getPC0() == 0x3000 && direct.holeReads == 2 &&
              (direct.word(direct.getSP() + 12) & 0x1000),
              "040: continued MOVEM can fault again with the original EA");
        direct.wordHole040 = false; direct.execute();
        check(direct.getPC0() == 0x1000 && direct.mmu040MovemArmed &&
              direct.mmu040MovemEa == kHole - 8,
              "040: save between guest RTE and the continued MOVEM");
        Cpu loaded(model); restore(direct, loaded);
        direct.execute(); loaded.execute();
        check(loaded.getD(0) == 0x11223344 && loaded.getD(1) == 0x55667788 &&
              loaded.getA(0) == 0x99aabbcc && !loaded.mmu040MovemArmed,
              "040: restored continuation uses the original EA and completes all transfers");
        check(direct.mem == loaded.mem && save(direct) == save(loaded),
              "040: guest-produced MOVEM continuation round-trips without new archive fields");
    }
}
#endif

void hostState() {
    Cpu src(moira::CPUModel::M68LC040), dst(moira::CPUModel::M68LC040);
    src.start(); dst.start();
    src.debugFlags(moira::State::CHECK_BP);
    dst.debugFlags(moira::State::CHECK_WP);
    const auto plain = save(src);
    src.debugFlags(moira::State::LOGGING);
    check(save(src) == plain, "host: debugger requests do not enter the archive");
    restore(src, dst);
    check(dst.debugFlags() == moira::State::CHECK_WP && dst.getModel() == moira::CPUModel::M68LC040,
          "host: load preserves live debugger requests and model");
#if POM68K_CONTINUATION_040
    src.mmu040MovemArmed = true; src.mmu040MovemEa = 0x12345678;
    check(dst.mmu040MovemArmed && dst.mmu040MovemEa == 0x12345678,
          "host: explicitly armed MOVEM restart latch round-trips");
    src.mmu040MovemArmed = false;
    src.mmu040MovemEa = 0xabcdef00;
    const auto inactive = save(src);
    src.mmu040MovemEa = 0;
    check(save(src) == inactive, "host: inactive MOVEM scratch EA does not affect the archive");
    restore(src, dst);
    check(!dst.mmu040MovemArmed && !dst.mmu040MovemEa,
          "host: inactive saved latch clears an armed destination");
#endif
}

#if POM68K_FORK_LATCHES
// The MOVE16 line buffer and WB2A survive their instruction and are stacked
// by every later 68040 access-error frame (PD0-PD3, WB2A): a snapshot must
// carry them (format v33; tests/jit_program_fuzz.cpp --savestate seed 362).
void frameLatches040() {
    Cpu src(moira::CPUModel::M68LC040), dst(moira::CPUModel::M68LC040);
    src.start(); dst.start();
    for (int i = 0; i < 4; i++) src.mmu040Move16[i] = 0x11111111u * moira::u32(i + 1);
    src.mmu040Wb2Address = 0x00abcdef;
    restore(src, dst);
    bool same = dst.mmu040Wb2Address == 0x00abcdef;
    for (int i = 0; i < 4; i++) same &= dst.mmu040Move16[i] == src.mmu040Move16[i];
    check(same, "frame040: MOVE16 buffer and WB2A round-trip");
}
#endif

#if POM68K_FORK_LATCHES
void frameLatches030() {
    Cpu src(moira::CPUModel::M68030), dst(moira::CPUModel::M68030);
    src.start(); dst.start();
    src.mmuState[0] = 3; src.mmuState[1] = 0x0100; src.mmuState[2] = 0x22;
    for (int i = 0; i < 10; i++) src.mmuAd[i] = 0x01010101u * moira::u32(i + 1);
    src.mmuIdx = 4; src.mmuIdxDone = 2; src.mmuDataBuffer = 0xCAFEF00D;
    src.mmuDispStore[0] = 0x1234; src.mmuDispStore[1] = 0x5678;
    src.mmuOpcodeV = 0x4E72; src.mmuFixupReg[0] = 0x0C; src.mmuFixupVal[0] = 0x9000;
    src.mmuLogging = true; src.mmuCcrSave = 0x1F; src.mmuLastWritePc = 0x40070;
    // Outside STOP the latches are engine-dependent and the visitor saves
    // what the next instruction start would set (MoiraState.h).
    restore(src, dst);
    check(dst.mmuOpcodeV == 0xFFFFFFFF && dst.mmuDataBuffer == 0 && dst.mmuIdx == 0 &&
          dst.mmuAd[3] == 0 && dst.mmuFixupReg[0] == 0 && dst.mmuCcrSave == src.getCCR() &&
          src.mmuOpcodeV == 0x4E72,
          "frame030: outside STOP, canonical latches saved, the live core untouched");
    // While STOPped they are guest state (STOP always runs interpreted).
    src.flags |= moira::State::STOPPED;
    restore(src, dst);
    bool same = dst.mmuOpcodeV == 0x4E72 && dst.mmuCcrSave == 0x1F &&
                dst.mmuDataBuffer == 0xCAFEF00D && dst.mmuIdx == 4 && dst.mmuIdxDone == 2 &&
                dst.mmuState[1] == 0x0100 && dst.mmuState[2] == 0x22 &&
                dst.mmuDispStore[1] == 0x5678 && dst.mmuFixupReg[0] == 0x0C &&
                dst.mmuFixupVal[0] == 0x9000 && dst.mmuLogging && dst.mmuLastWritePc == 0x40070;
    for (int i = 0; i < 10; i++) same &= dst.mmuAd[i] == src.mmuAd[i];
    check(same, "frame030: per-instruction restart latches round-trip");

    // The RTE $B continuation latch lives between the RTE and the next
    // instruction start (format v36).
    src.mmuReplayArmed = true; src.mmuReplayDone = 3; src.mmuReplayPc = 0x41234;
    for (int i = 0; i < 10; i++) src.mmuReplayAd[i] = 0x10203040u + moira::u32(i);
    src.flags |= moira::State::RTE_REPLAY;
    restore(src, dst);
    bool replay = dst.mmuReplayArmed && dst.mmuReplayDone == 3 &&
                  dst.mmuReplayPc == 0x41234 && (dst.flags & moira::State::RTE_REPLAY);
    for (int i = 0; i < 9; i++) replay &= dst.mmuReplayAd[i] == src.mmuReplayAd[i];
    check(replay, "frame030: RTE $B continuation latch round-trips");
}
#endif

#if POM68K_CACHE040_MODEL
void cache040State(moira::CPUModel model, unsigned disabled) {
    Cpu direct(model);
    direct.program(0x1000, {0x7001, 0x7002, 0x4E71, 0x4E71});
    direct.start();
    direct.setPomCache040(true); direct.setCACR(0x80008000);
    direct.setDTT0(0x0000C020);                  // low memory, copyback
    direct.execute();                           // fill I-cache, MOVEQ #1
    direct.word(0x1002, 0x7007);                 // RAM newer than I-cache
    for (unsigned i = 0; i < 5; ++i) {
        direct.lng(0x4000 + i * 0x400, 0x11223344);
        direct.lng(0x4004 + i * 0x400, 0x55667788);
    }
    moira::u32 value = 0;
    check(direct.pomJitReadData(0x4000, 4, value), "040 cache: seed clean way");
    check(direct.pomJitWriteData(0x4403, 2, 0xA1B2), "040 cache: dirty two longwords");
    for (unsigned i = 2; i < 5; ++i)
        check(direct.pomJitWriteData(0x4008 + i * 0x400, 4, 0xA0B0C000 + i),
              "040 cache: fill conflicting dirty way");
    check(direct.pomCache040Data().rot == 1 && direct.word(0x4402) == 0x3344 &&
          direct.pomCache040Data().lookup(0x4400)->dirty == 3,
          "040 cache: nonzero replacement phase, dirty data absent from RAM");
    if (disabled == 1) direct.setCACR(0);
    if (disabled == 2) direct.setPomCache040(false);
    const auto clock = direct.getClock();
    const auto ram = direct.mem;
    const auto bytes = save(direct);
    check(direct.mem == ram && direct.getClock() == clock &&
          direct.pomCache040Data().lookup(0x4400)->dirty == 3,
          "040 cache: saving neither pushes data nor advances the clock");

    Cpu loaded(model);
    loaded.start();
    // A target with the opposite host cache setting and old derived state
    // cannot supply the restored mode or a fetch window from before load.
    loaded.setPomCache040(!direct.pomCache040Armed());
    loaded.pomJitArm(loaded.mem.data() + 0x1000, 0x1000, 0x1000, 16, true);
    const auto generation = loaded.pomJitMmuGen;
    loaded.mem = direct.mem;
    sav::Reader ar(bytes.data(), bytes.size()); loaded.state(ar);
    check(ar.ok() && ar.remaining() == 0 && save(loaded) == bytes,
          "040 cache: fresh CPU consumes archive and re-saves identical bytes");
    check(loaded.pomCache040Armed() == direct.pomCache040Armed() &&
          loaded.pomCache040Data().rot == direct.pomCache040Data().rot,
          "040 cache: runtime mode and replacement phase round-trip");
    check(!loaded.pomJitWindow.armed && loaded.pomJitMmuGen != generation,
          "040 cache: restored lines do not revive a previous JIT window");
    direct.setPomCache040(true); loaded.setPomCache040(true);
    direct.setCACR(0x80008000); loaded.setCACR(0x80008000);
    direct.execute(); loaded.execute();
    check(direct.getD(0) == 2 && loaded.getD(0) == 2,
          "040 cache: stale instruction bytes survive newer backing RAM");
    moira::u32 a = 0, b = 0;
    check(direct.pomJitReadData(0x4400, 4, a) &&
          loaded.pomJitReadData(0x4400, 4, b) && a == 0x112233A1 && b == a,
          "040 cache: restored copyback bytes remain newer than RAM");
    // The read above was a D-cache access (MC68040UM-1993 §4.1), so the
    // restored rot=1 is now 2: the next collision replaces way 2, the dirty
    // line at $4800, and writes its longword to RAM. Losing either the data
    // or the replacement phase changes which line is written back.
    check(direct.pomCache040Data().rot == 2 && loaded.pomCache040Data().rot == 2,
          "040 cache: the read hit advanced the restored replacement phase");
    check(direct.pomJitWriteData(0x5408, 4, 0xCAFEBABE) &&
          loaded.pomJitWriteData(0x5408, 4, 0xCAFEBABE), "040 cache: replacement after restore");
    check(direct.word(0x4808) == 0xA0B0 && direct.word(0x480A) == 0xC002 &&
          direct.mem == loaded.mem && save(direct) == save(loaded),
          "040 cache: restored dirty victim writes back identically");
}
#endif

#if POM68K_CACHE040_MODEL
void invalidCacheLinesAreNotState() {
    Cpu cpu(moira::CPUModel::M68040);
    cpu.start();
    const auto plain = save(cpu);
    auto& line = cpu.pomCache040Data().sets[0][0];
    line.tag = 0x12345; line.dirty = 15; line.data[3] = 0xA5;
    cpu.pomCache040Data().hits = 17;
    check(save(cpu) == plain, "040 cache: invalid bytes and diagnostic counters are omitted");
    Cpu loaded(moira::CPUModel::M68040);
    loaded.pomCache040Data().sets[0][0] = line;
    restore(cpu, loaded);
    const auto& restored = loaded.pomCache040Data().sets[0][0];
    check(!restored.valid && !restored.tag && !restored.dirty && !restored.data[3],
          "040 cache: loading an invalid slot clears target garbage");
}
#endif
}
// The 68020 i-cache of POM68K's configuration (MoiraConfig.h, inventory row
// 147): its lines, latch and cycle budget are guest state (save-state
// format v38). Save in the middle of a warm loop, restore into a fresh CPU:
// the restored one must make no bus read for the cached loop and end where
// the uninterrupted one ends, clock included.
void warmIcache020() {
    if (!MOIRA_EMULATE_ICACHE) { check(false, "68020 i-cache compiled in"); return; }
    for (auto model : {moira::CPUModel::M68020, moira::CPUModel::M68EC020}) {
        Cpu direct(model);
        direct.program(0x1000, {0x203c, 0x0000, 0x0001,   // MOVE.L #1,D0
                                0x4e7b, 0x0002,           // MOVEC D0,CACR
                                0x7e63,                   // MOVEQ #99,D7
                                0x5281, 0x4e71,           // top: ADDQ.L #1,D1; NOP
                                0x51cf, 0xfffa,           // DBF D7,top
                                0x60fe});                 // BRA.S *
        direct.start();
        for (int i = 0; i < 120; ++i) direct.execute();
        Cpu loaded(model);
        restore(direct, loaded);
        const long before = loaded.reads16;
        const auto c0 = direct.getClock(), l0 = loaded.getClock();
        for (int i = 0; i < 60; ++i) { direct.execute(); loaded.execute(); }
        check(loaded.reads16 == before,
              "68020: restored warm loop runs from the restored cache lines");
        check(loaded.getClock() - l0 == direct.getClock() - c0 &&
              save(direct) == save(loaded),
              "68020: restored warm i-cache matches uninterrupted clock and state");
    }
}

// ── Dirk's serialize() as the CPU payload (MoiraCompat.h, format v42) ──
// The payload is the field map's size: tests/CpuChunkMap.h names the bytes
// the savestate determinism gates report.
void chunkMap() {
    Cpu cpu(moira::CPUModel::M68030, MoiraFpu::M68882);
    cpu.start();
    check(save(cpu).size() == cpuchunk::payloadSize(),
          "layout: the payload is the size CpuChunkMap.h names");
    if (save(cpu).size() != cpuchunk::payloadSize())
        std::printf("  payload %zu bytes, map %zu\n", save(cpu).size(), cpuchunk::payloadSize());
}

// A translated, cached, FPU-using loop: ADDQ.L #1 on (A0) through a mapped
// data page, FADD.X FP0,FP1, DBF. Saved warm (valid ATC entries, cache
// lines, a non-default FPCR and raised FPSR bits), restored into a fresh
// CPU, then run on in step with the uninterrupted one.
void mappedLoop(Cpu& c, bool m040) {
    c.program(0x1000, {0x2010, 0x5280, 0x2080, 0xf200, 0x00a2,
                       0x51cf, 0xfff4, 0x60fe});
    c.start();
    if (m040) {
        // [B] MC68040UM § 3.2: three-level tables, 4K pages; code and
        // stack (0x00xxxxxx) transparent, the operand page translated.
        c.setITT0(0x0000c000); c.setDTT0(0x0000c000);
        c.lng(0x4000 + 0x20, 0x4202);            // root[8] -> pointer table
        c.lng(0x4200, 0x10002);                  // pointer[0] -> page table
        c.lng(0x10000, 0x50019);                 // page -> 0x50000, U/M set
        c.setSRP040(0x4000); c.setURP040(0x4000); c.setTC040(0x8000);
        c.setA(0, 0x10000000);
    } else {
        // [B] MC68030UM § 9.5: one short-format level, 32K pages: page 0
        // identity, logical 0x10000 on physical 0x50000.
        c.lng(0x40000, 0x19); c.lng(0x40008, 0x50019);
        c.setCRP((moira::u64(0x7fff0002) << 32) | 0x40000);
        c.setTC(0x80f89000);
        c.setCACR(0x0101);                       // EI, ED
        c.setA(0, 0x10000);
    }
    const moira::u32 one[] = {0x3fff0000, 0x80000000, 0};
    c.setFP(0, one); c.setFP(1, one);
    c.setFPCR(0x0010);                           // round toward zero
    c.setD(7, 400);
}
int validAtc(Cpu& c, bool m040) {
    int n = 0;
    if (m040) for (int i = 0; i < moira::ATC040_ENTRIES; ++i)
        n += c.mmu.mmu040.iatc[i].valid + c.mmu.mmu040.datc[i].valid;
    else for (auto& e : c.mmu.mmu030.atc) n += e.valid;
    return n;
}
void mappedRoundTrip(bool m040) {
    const auto model = m040 ? moira::CPUModel::M68040 : moira::CPUModel::M68030;
    const auto fpu = m040 ? MoiraFpu::M68040 : MoiraFpu::M68882;
    const char* name = m040 ? "68040" : "68030";
    Cpu direct(model, fpu);
    mappedLoop(direct, m040);
    for (int i = 0; i < 150; ++i) direct.execute();
    std::printf("  %s: %d valid ATC entries, FPSR %08x at the save\n", name,
                validAtc(direct, m040), unsigned(direct.getFPSR()));
    Cpu loaded(model, fpu), flushed(model, fpu);
    restore(direct, loaded);
    restore(direct, flushed);
    flushed.pomFlushAtcs();                      // the pre-v42 load
    check(validAtc(direct, m040) > 0 && validAtc(loaded, m040) == validAtc(direct, m040) &&
          save(loaded) == save(direct),
          m040 ? "68040: I/D ATCs, FPU state and registers restored"
               : "68030: ATC, cache lines, FPU state and registers restored");
    bool same = true;
    const long d0 = direct.reads16, l0 = loaded.reads16, f0 = flushed.reads16;
    for (int i = 0; i < 300; ++i) {
        direct.execute(); loaded.execute(); flushed.execute();
        same &= loaded.getClock() == direct.getClock();
    }
    check(same && loaded.reads16 - l0 == direct.reads16 - d0 &&
          save(loaded) == save(direct) && loaded.mem == direct.mem,
          m040 ? "68040: save, load, run equals the uninterrupted run cycle for cycle"
               : "68030: save, load, run equals the uninterrupted run cycle for cycle");
    // Control: the ATCs matter here. Emptied, the restored CPU walks the
    // tables again (descriptor reads) and its clock leaves the direct one.
    check(flushed.reads16 - f0 != direct.reads16 - d0 ||
          flushed.getClock() != direct.getClock(),
          m040 ? "68040: control, a flushed ATC diverges (the round trip is not vacuous)"
               : "68030: control, a flushed ATC diverges (the round trip is not vacuous)");
}

// A fault in flight: saved at the entry of the bus error handler, with the
// 68020's restart record live (his core keeps the registers of the faulted
// instruction and rolls them back at RTE), so the handler's RTE rolls the
// instruction back from the record of a CPU that never took the fault.
void restartInFlight020() {
    Cpu direct(moira::CPUModel::M68020);
    direct.program(0x1000, {0x1018, 0x4e71, 0x4e71}); // MOVE.B (A0)+,D0
    direct.lng(8, 0x3000);
    direct.program(0x3000, {0x5285, 0x4e73});         // ADDQ.L #1,D5; RTE
    direct.start(); direct.setA(0, kHole); direct.execute();
    check(direct.getPC0() == 0x3000 && direct.restart.valid,
          "68020: save at handler entry with the restart record live");
    Cpu loaded(moira::CPUModel::M68020);
    restore(direct, loaded);
    check(loaded.restart.valid, "68020: the restart record is restored");
    direct.holeArmed = loaded.holeArmed = false;     // the retry succeeds
    bool same = true;
    for (int i = 0; i < 3; ++i) {
        direct.execute(); loaded.execute();
        same &= loaded.getClock() == direct.getClock();
    }
    check(same && loaded.getPC0() == direct.getPC0() &&
          loaded.getA(0) == kHole + 1 && direct.getA(0) == kHole + 1 &&
          save(loaded) == save(direct) && loaded.mem == direct.mem,
          "68020: restored handler, RTE and retried MOVE match the uninterrupted CPU");
}

// Refusals: a wrong Moira version, an invalid configuration, another CPU
// model and a truncated stream fail the archive with a reason, never with
// an exception, and leave the session's configuration in place.
// Payload bytes: [0] soft-FPU flag, [1..16] his version (four i32, sav
// little-endian), [17] CPU model, [18] disassembler model, [19] coprocessor.
bool refused(Cpu& dst, const std::vector<moira::u8>& bytes, const char* needle) {
    sav::Reader ar(bytes.data(), bytes.size());
    try { dst.state(ar); } catch (...) { return false; }
    return !ar.ok() && ar.reason().find(needle) != std::string::npos;
}
bool loads(Cpu& dst, const std::vector<moira::u8>& bytes) {
    sav::Reader ar(bytes.data(), bytes.size());
    try { dst.state(ar); } catch (...) { return false; }
    return ar.ok() && ar.remaining() == 0;
}
bool sameFp(Cpu& a, Cpu& b) {
    for (int n = 0; n < 8; ++n) {
        moira::u32 x[3], y[3];
        a.getFP(n, x); b.getFP(n, y);
        if (x[0] != y[0] || x[1] != y[1] || x[2] != y[2]) return false;
    }
    return a.getFPCR() == b.getFPCR() && a.getFPSR() == b.getFPSR() &&
           a.getFPIAR() == b.getFPIAR();
}
// The FPU of a CPU that never had one: hard reset values, nothing pending.
bool fpuAtReset(Cpu& cpu) {
    moira::u32 w[3];
    cpu.getFP(0, w);
    return (w[0] >> 16) == 0x7fff && cpu.getFPCR() == 0 && cpu.getFPSR() == 0 &&
           cpu.getFPIAR() == 0 && cpu.fpu.resetState && !cpu.fpu.pendingTrap &&
           !cpu.fpu.unimp.valid;
}
// The bytes a session saves right after a load: the stream's, with the
// session's soft-FPU flag and models.
std::vector<moira::u8> asSession(std::vector<moira::u8> bytes, const Cpu& session) {
    bytes[0] = session.getFPUModel() == MoiraFpu::M68882 &&
               session.getModel() == moira::CPUModel::M68LC040;
    bytes[17] = bytes[18] = moira::u8(session.getModel());
    bytes[19] = moira::u8(session.getCPModel());
    return bytes;
}
// A CPU at $1000 in front of FADD.X FP0,FP1 twice, its F-line handler at
// $3000, FP0 = FP1 = 1.0, the FPU control registers and D3 set.
void fpuProgram(Cpu& cpu) {
    cpu.program(0x1000, {0xf200, 0x00a2, 0xf200, 0x00a2, 0x4e71});
    cpu.lng(0x2c, 0x3000);
    cpu.start();
    if (cpu.hasFPU()) {
        const moira::u32 one[] = {0x3fff0000, 0x80000000, 0};
        cpu.setFP(0, one);
        cpu.setFP(1, one);
        cpu.setFPCR(0x0010);
        cpu.setFPSR(0x0208);
        cpu.setFPIAR(0x0ffe);
    }
    cpu.setD(3, 0xc0ffee03);
}
bool tookFline(Cpu& cpu) {
    cpu.execute();
    return cpu.getPC0() == 0x3000 && (cpu.word(cpu.getSP() + 6) & 0x0fff) == 0x2c;
}
void refusals() {
    Cpu src(moira::CPUModel::M68030, MoiraFpu::M68882);
    src.start();
    const auto good = save(src);
    check(good[1] == moira::Version::major && good[17] == moira::u8(moira::CPUModel::M68030) &&
          good[19] == moira::u8(moira::CPModel::M68882),
          "refusal: the payload starts with the flag, his version and models");
    Cpu dst(moira::CPUModel::M68030, MoiraFpu::M68882);
    dst.start(); dst.setD(3, 0x1234);
    const auto before = save(dst);
    auto bad = good; bad[1] = moira::u8(moira::Version::major + 1);
    check(refused(dst, bad, "Moira") && save(dst) == before,
          "refusal: another Moira version, named, the CPU untouched");
    bad = good; bad[17] = 0x7f;
    check(refused(dst, bad, "invalid CPU configuration") && save(dst) == before,
          "refusal: an invalid CPU model, named, the CPU untouched");

    // Another CPU model: refused, the session's models put back.
    Cpu m020(moira::CPUModel::M68020, MoiraFpu::M68881);
    m020.start();
    check(refused(m020, good, "this session's is 68020 with a 68881") &&
          m020.getModel() == moira::CPUModel::M68020 && m020.getFPUModel() == MoiraFpu::M68881,
          "refusal: a 68030 state in a 68020 session, the configuration kept");
    Cpu lc040(moira::CPUModel::M68LC040, MoiraFpu::M68882);
    lc040.start();
    check(refused(lc040, good, "this session's is 68LC040 with the soft 68882") &&
          lc040.getModel() == moira::CPUModel::M68LC040 && lc040.hasFPU(),
          "refusal: a 68030 state in a 68LC040 session, the configuration kept");

    // A truncated stream read as zeros (a 68000 to his load) puts back the
    // 68LC040 and its soft-FPU table.
    Cpu soft(moira::CPUModel::M68LC040, MoiraFpu::M68882);
    fpuProgram(soft);
    const auto softState = save(soft);
    Cpu target(moira::CPUModel::M68LC040, MoiraFpu::M68882);
    target.start();
    const std::vector<moira::u8> cut(softState.begin(), softState.begin() + 17);
    sav::Reader ar(cut.data(), cut.size());
    target.state(ar);
    check(!ar.ok() && target.getModel() == moira::CPUModel::M68LC040 &&
          target.getFPUModel() == MoiraFpu::M68882 && target.hasFPU(),
          "refusal: a truncated stream keeps the 68LC040 with its soft 68882");
    target.mem = soft.mem;
    sav::Reader again(softState.data(), softState.size());
    target.state(again);
    soft.execute(); soft.execute(); target.execute(); target.execute();
    check(again.ok() && target.getPC0() == 0x1008 && save(target) == save(soft),
          "refusal: the same CPU then loads a good state and runs its FADDs");
}

// Another FPU option: the state loads into the session's configuration
// (the rule before v42). The integer state is the stream's exactly, the FPU
// state too where the session has an FPU; a session without one keeps a
// reset FPU and takes the F-line exception on the next FPU instruction.
void fpuOptions() {
    // 68030: a 68882 state, with an arithmetic trap pending, into a 68881
    // session and into a session without FPU.
    Cpu src(moira::CPUModel::M68030, MoiraFpu::M68882);
    fpuProgram(src);
    src.fpu.pendingTrap = 50;
    const auto state = save(src);
    Cpu with881(moira::CPUModel::M68030, MoiraFpu::M68881);
    with881.start(); with881.mem = src.mem;
    check(loads(with881, state) && with881.getFPUModel() == MoiraFpu::M68881 &&
          save(with881) == asSession(state, with881) && sameFp(with881, src) &&
          with881.fpu.pendingTrap == 50,
          "FPU option: a 68882 state loads into a 68881 session, all of it kept");
    Cpu bare030(moira::CPUModel::M68030);
    bare030.start(); bare030.mem = src.mem;
    check(loads(bare030, state) && bare030.getFPUModel() == MoiraFpu::NONE &&
          !bare030.hasFPU() && bare030.getD(3) == 0xc0ffee03 &&
          bare030.getPC0() == src.getPC0() && bare030.getClock() == src.getClock() &&
          fpuAtReset(bare030),
          "FPU option: a 68882 state loads into a 68030 without FPU, the FPU reset");
    check(tookFline(bare030), "FPU option: that 68030 takes the F-line on its FADD");
    // And back: the bare 68030's state into a 68882 session, then its FADDs.
    const auto bareState = save(bare030);
    Cpu with882(moira::CPUModel::M68030, MoiraFpu::M68882);
    with882.start(); with882.mem = bare030.mem;
    check(loads(with882, bareState) && with882.getFPUModel() == MoiraFpu::M68882 &&
          save(with882) == asSession(bareState, with882) && fpuAtReset(with882),
          "FPU option: a no-FPU 68030 state loads into a 68882 session");

    // 68LC040: the soft 68882 off, then on.
    // The 68LC040 sources run their first FADD before the save, so the
    // state has a filled i-cache latch to carry across a CPU model change.
    Cpu soft(moira::CPUModel::M68LC040, MoiraFpu::M68882);
    fpuProgram(soft);
    soft.execute();
    const auto softState = save(soft);
    Cpu bare(moira::CPUModel::M68LC040);
    bare.start(); bare.mem = soft.mem;
    check(loads(bare, softState) && bare.getModel() == moira::CPUModel::M68LC040 &&
          !bare.hasFPU() && bare.getD(3) == 0xc0ffee03 && fpuAtReset(bare),
          "FPU option: a soft-68882 state loads into a bare 68LC040, the FPU reset");
    check(tookFline(bare), "FPU option: the bare 68LC040 takes the F-line on its FADD");
    Cpu bareSrc(moira::CPUModel::M68LC040);
    fpuProgram(bareSrc);
    Cpu soft2(moira::CPUModel::M68LC040, MoiraFpu::M68882);
    soft2.start(); soft2.mem = bareSrc.mem;
    const auto bareSrcState = save(bareSrc);
    check(loads(soft2, bareSrcState) && soft2.hasFPU() &&
          save(soft2) == asSession(bareSrcState, soft2),
          "FPU option: a bare 68LC040 state loads into one with the soft 68882");
    soft2.execute(); soft2.execute();
    check(soft2.getPC0() == 0x1008, "FPU option: the soft 68882 then runs its FADDs");

    // 68040 against 68LC040: the profiles whose FPU option selects the CPU.
    Cpu full(moira::CPUModel::M68040, MoiraFpu::M68040);
    fpuProgram(full);
    full.execute();
    const auto fullState = save(full);
    Cpu lcSoft(moira::CPUModel::M68LC040, MoiraFpu::M68882);
    lcSoft.start(); lcSoft.mem = full.mem;
    check(loads(lcSoft, fullState) && lcSoft.getModel() == moira::CPUModel::M68LC040 &&
          lcSoft.getFPUModel() == MoiraFpu::M68882 &&
          save(lcSoft) == asSession(fullState, lcSoft) && sameFp(lcSoft, full),
          "FPU option: a 68040 state loads into a 68LC040 with the soft 68882");
    full.execute(); lcSoft.execute();
    moira::u32 a[3], b[3];
    full.getFP(1, a); lcSoft.getFP(1, b);
    check(lcSoft.getPC0() == 0x1008 && a[0] == b[0] && a[1] == b[1] && a[2] == b[2],
          "FPU option: both then run the same FADDs to the same FP1");
    Cpu lcBare(moira::CPUModel::M68LC040);
    lcBare.start(); lcBare.mem = soft.mem;
    Cpu full2(moira::CPUModel::M68040, MoiraFpu::M68040);
    full2.start(); full2.mem = soft.mem;
    check(loads(full2, softState) && full2.getModel() == moira::CPUModel::M68040 &&
          full2.getFPUModel() == MoiraFpu::M68040 &&
          save(full2) == asSession(softState, full2) && sameFp(full2, soft),
          "FPU option: a soft-68882 68LC040 state loads into a 68040");
    full2.execute();
    check(full2.getPC0() == 0x1008, "FPU option: the 68040 then runs its FADDs");
    Cpu fullSrc(moira::CPUModel::M68040, MoiraFpu::M68040);
    fpuProgram(fullSrc);
    lcBare.mem = fullSrc.mem;
    check(loads(lcBare, save(fullSrc)) && lcBare.getModel() == moira::CPUModel::M68LC040 &&
          !lcBare.hasFPU() && lcBare.getD(3) == 0xc0ffee03 && fpuAtReset(lcBare) &&
          tookFline(lcBare),
          "FPU option: a 68040 state into a bare 68LC040, the FPU reset, then F-line");
}

int main() {
#if POM68K_FPU_MIDINSTR
    pending68882();
#endif
    clearedDf030(); frame040(false);
#if POM68K_FPU_BUSY_040
    frame040(true);
#endif
    hostState();
#if POM68K_FORK_LATCHES
    pipe030(); frameLatches040(); frameLatches030();
#endif
#if POM68K_CONTINUATION_040
    movem040();
#endif
#if POM68K_CACHE040_MODEL
    for (auto model : {moira::CPUModel::M68LC040, moira::CPUModel::M68040})
        for (unsigned disabled = 0; disabled < 3; ++disabled)
            cache040State(model, disabled);
    invalidCacheLinesAreNotState();
#endif
    warmIcache020();
    chunkMap();
    mappedRoundTrip(false); mappedRoundTrip(true);
    restartInFlight020();
    refusals();
    fpuOptions();
    std::printf("moira_state_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
