// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── /CDIS on the GLUE boards follows VIA2 PB0 (board level) ──
// MacIIMemory owns VIA2 and relays PB0 to the CPU's /CDIS
// (MacIIMemory::cdisAsserted/updateCdis; docs/CACHE_BUS_030.md § 3):
//   [B] IIcx: SCH 050-0245-A, PDF pp. 1 and 4; SE/30: SCH se30_original.pdf
//       (050-0253-01), PDF p. 4 — VIA2 PB0 wired straight to the CPU pin.
//   [B] Mac II, IIx: Guide to the Macintosh Family Hardware 2nd ed., Table
//       4-15, PDF p. 213 — v2CDis, "0 = disable".
// The pin is asserted only while the VIA drives PB0 low; an input PB0 is
// taken as negated ([F], the level of the undriven net; settled by a
// voltmeter on a real board). The core half — what the pin does to the
// caches — is icache020_test's checkCdis.
//
// For each GLUE profile (II, II FDHD, IIx, IIcx, SE/30): VIA2 DDRB/ORB
// writes through the bus assert and negate the pin; the ROM's own VIA2
// initialisation leaves it negated; a board reset negates it; a save state
// restores it through the machine container; and when the two chunks
// disagree (a CPU payload whose pin byte contradicts VIA2) the pin follows
// the restored VIA2 whichever chunk is restored last. A source check
// keeps every other board from driving the pin: their /CDIS is pulled up
// (docs/CACHE_BUS_030.md § 3).
//
// Asset-free: the board's blank ROM (filled $FF), a synthetic SE/30
// video declaration ROM, no disk.

#include "Cpu020.h"
#include "MacIIMemory.h"
#include "SaveState.h"
#include "SaveStateMachines.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const char* model, const char* what) {
    std::printf("%s %s: %s\n", ok ? "ok" : "FAIL", model, what);
    if (!ok) ++failures;
}

// VIA2 on the GLUE map: base $50F02000, $200 register stride (the ROM's
// own `movea.l #$50F02000,a0; move.b #$05,(a0); move.b #$80,$400(a0)`).
constexpr std::uint32_t kOrb  = 0x50F02000;
constexpr std::uint32_t kDdrb = 0x50F02400;

struct Board {
    pom68k::CoreConfig core = pom68k::defaultCoreConfig();
    MacIIMemory mem;
    Cpu020 cpu;
    Board(MacIIMemory::Model model, bool is030)
        : mem(core, 0x800000, model),
          cpu(mem, jit::defaultResolvedConfig(), core.cpu, true, is030) {
        mem.setCpu(&cpu);
        // The SE/30 chunk carries its built-in video, which needs a
        // declaration ROM: a synthetic 8 KB image (the real dump is a
        // private input, and nothing here reads it).
        if (model == MacIIMemory::Model::SE30) {
            const auto vrom = std::filesystem::temp_directory_path()
                              / "glue_cdis_test_se30vrom.bin";
            { std::ofstream f(vrom, std::ios::binary);
              const std::vector<char> bytes(0x2000, 0);
              f.write(bytes.data(), std::streamsize(bytes.size())); }
            mem.installSe30Video(vrom.string());
        }
        mem.reset();
    }
    void orb(std::uint8_t v)  { mem.write8(kOrb, v); }
    void ddrb(std::uint8_t v) { mem.write8(kDdrb, v); }
    bool pin() const { return cpu.getCDIS(); }
    std::vector<std::uint8_t> memBlob() {
        std::vector<std::uint8_t> b; sav::Writer w(b); w(mem); return b;
    }
    std::vector<std::uint8_t> cpuBlob() {
        std::vector<std::uint8_t> b; sav::Writer w(b); w(cpu); return b;
    }
    bool loadMem(const std::vector<std::uint8_t>& b) {
        sav::Reader r(b.data(), b.size()); r(mem); return r.ok();
    }
    bool loadCpu(const std::vector<std::uint8_t>& b) {
        sav::Reader r(b.data(), b.size()); r(cpu); return r.ok();
    }
};

void checkModel(MacIIMemory::Model model, pom68k::SnapMachine kind,
                bool is030, const char* name) {
    Board b(model, is030);
    check(!b.pin(), name, "negated after the board reset (VIA2 PB0 an input)");

    // ── DDRB/ORB through the bus ─────────────────────────────────────────
    b.ddrb(0x01);                        // ORB is 0 after the VIA reset
    check(b.pin(), name, "DDRB bit 0 = 1 with ORB bit 0 = 0 asserts the pin");
    b.orb(0x01);
    check(!b.pin(), name, "ORB bit 0 = 1 negates it");
    b.orb(0x00);
    check(b.pin(), name, "ORB bit 0 = 0 asserts it again");
    b.ddrb(0x00);
    check(!b.pin(), name, "PB0 back to an input negates it ([F] level taken as negated)");
    b.orb(0x00);
    check(!b.pin(), name, "ORB bit 0 = 0 with PB0 an input leaves it negated");

    // The ROM's VIA2 initialisation ([C] ROM 97221136 $00714-$0073C).
    b.orb(0x05); b.ddrb(0x80);
    check(!b.pin(), name, "the ROM's VIA2 init (ORB $05, DDRB $80) leaves it negated");

    // ── Reset: the VIA's reset makes PB0 an input ────────────────────────
    b.orb(0x00); b.ddrb(0x81);
    check(b.pin(), name, "asserted before the reset");
    b.mem.reset();
    check(!b.pin(), name, "the board reset negates it (VIA2 DDRB cleared)");

    // ── Save state through the machine container (format v43) ────────────
    b.orb(0x00); b.ddrb(0x01);
    std::vector<std::uint8_t> snap;
    pom68k::save(b.mem, b.cpu, kind, snap);
    b.ddrb(0x00);
    std::string err;
    const bool loaded = pom68k::load(b.mem, b.cpu, kind, snap.data(), snap.size(), err);
    check(loaded && b.pin(), name, "save -> negate -> load restores the asserted pin");
    if (!loaded) std::printf("  load: %s\n", err.c_str());

    // ── The two chunks disagree: the pin follows the restored VIA2 ───────
    // Asserted VIA2 with a negated CPU byte, and the converse, restored in
    // both orders (the container restores the machine chunk first).
    b.orb(0x00); b.ddrb(0x01);
    const auto memOn = b.memBlob();
    b.ddrb(0x00);
    const auto memOff = b.memBlob();
    const auto cpuOff = b.cpuBlob();
    b.ddrb(0x01);
    const auto cpuOn = b.cpuBlob();
    check(b.loadMem(memOn) && b.loadCpu(cpuOff) && b.pin(), name,
          "VIA2 driving PB0 low, then a CPU byte saying negated: asserted");
    check(b.loadCpu(cpuOff) && b.loadMem(memOn) && b.pin(), name,
          "a CPU byte saying negated, then VIA2 driving PB0 low: asserted");
    check(b.loadMem(memOff) && b.loadCpu(cpuOn) && !b.pin(), name,
          "VIA2 with PB0 an input, then a CPU byte saying asserted: negated");
    check(b.loadCpu(cpuOn) && b.loadMem(memOff) && !b.pin(), name,
          "a CPU byte saying asserted, then VIA2 with PB0 an input: negated");
}

// Only the GLUE board drives the pin: every other board's /CDIS is pulled
// up or not wired to anything the emulator models (docs/CACHE_BUS_030.md
// § 3), so no other source file may call setCDIS().
void checkSingleDriver() {
    namespace fs = std::filesystem;
    const fs::path src = "src";
    if (!fs::is_directory(src)) {
        check(false, "source", "src/ not found (run from the source tree)");
        return;
    }
    int callers = 0;
    for (const auto& e : fs::recursive_directory_iterator(src)) {
        if (!e.is_regular_file()) continue;
        const auto ext = e.path().extension();
        if (ext != ".cpp" && ext != ".h") continue;
        std::ifstream f(e.path());
        const std::string text{std::istreambuf_iterator<char>(f), {}};
        if (text.find("setCDIS(") == std::string::npos) continue;
        ++callers;
        if (e.path().filename() != "MacIIMemory.cpp") {
            std::printf("  setCDIS() called from %s\n", e.path().string().c_str());
            check(false, "source", "setCDIS() is called outside MacIIMemory.cpp");
        }
    }
    check(callers == 1, "source", "MacIIMemory.cpp is the one caller of setCDIS()");
}

}  // namespace

int main() {
    using M = MacIIMemory::Model;
    using K = pom68k::SnapMachine;
    checkModel(M::MacII, K::MacII, false, "Mac II");
    checkModel(M::MacIIFDHD, K::MacIIFDHD, false, "II FDHD");
    checkModel(M::IIx, K::IIx, true, "IIx");
    checkModel(M::IIcx, K::IIcx, true, "IIcx");
    checkModel(M::SE30, K::SE30, true, "SE/30");
    checkSingleDriver();
    if (failures) {
        std::printf("[glue_cdis_test] FAIL: %d check(s)\n", failures);
        return 1;
    }
    std::printf("[glue_cdis_test] OK: VIA2 PB0 drives /CDIS on the five GLUE profiles "
                "(bus writes, reset, save state in both restore orders); one driver\n");
    return 0;
}
