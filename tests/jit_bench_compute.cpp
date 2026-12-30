// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// The engine against the interpreter on a program that computes, on a host
// that owns no ROM: the figure a CI runner can give. A boot, which the other
// benches time, waits for devices much of its time; these eight kernels
// (tests/compute/kernels.c, compiled by tests/compute/build.sh) never do.
// They run in RAM on the LC III's board (68030, 68882) and the Quadra 605's
// (68040), MMU and caches on, each a fixed budget of machine cycles.
//
//   jit_bench_compute [68030|68040] [cycles]     default both, 25 000 000
//
// Each arm runs POM68K_BENCH_COMPARE times (3 at least), in alternation, on
// fresh machines; the registers, the clock and all of RAM must agree, or it
// fails (exit 1). POM68K_JIT_BACKEND chooses the second arm's backend, and
// the first arm's is always the interpreter. --quick runs each arm once.

#include "BenchHarness.h"
#include "Cpu040.h"
#include "JitTestConfig.h"
#include "Q605Memory.h"
#include "SonoraCpu.h"
#include "SonoraMemory.h"
#include "compute/kernels.h"

#include <cmath>
#include <memory>

namespace {

constexpr const char* kNames[8] = { "sieve", "records, strings", "quicksort", "products, quotients",
                                    "shifted blit", "byte-code machine", "checksum, packer", "floating point" };

struct Shot { double secs = 0; uint64_t fp = 0; uint32_t laps = 0, errors = 0; std::string backend; };

std::vector<uint8_t> rom(int kernel, bool is040) {
    std::vector<uint8_t> r(0x100000, 0);
    auto put = [&](uint32_t at, uint32_t v) { for (int i = 0; i < 4; i++) r[at + i] = uint8_t(v >> (24 - 8 * i)); };
    put(4, 0x40800400);
    put(8, uint32_t(kernel));
    put(12, is040);
    std::copy(std::begin(kComputeKernels), std::end(kComputeKernels), r.begin() + 0x400);
    uint32_t sum = 0;                         // the checksum, which is the reset SP too
    for (size_t i = 4; i < r.size(); i += 2) sum += uint32_t(r[i] << 8 | r[i + 1]);
    put(0, sum);
    return r;
}

template <class Mem, class Cpu> Shot shoot(Mem& mem, Cpu& cpu, int kernel, bool is040, int engine, int64_t cycles) {
    mem.loadRom(rom(kernel, is040));
    mem.setCpu(&cpu);
    cpu.setEngine(engine);
    cpu.hardReset();
    mem.setRtcSeconds(3000000000u);
    for (long g = 0; mem.cpuHeld() && g < 400000; g++) mem.tick(1000);
    const bench::Result r = bench::run(cpu, 50, cycles / 50);
    Shot s;
    s.secs = r.secs;
    s.fp = r.fp;
    for (uint32_t p = 0; p < 0x60000; p++) s.fp = (s.fp ^ mem.peek8(p)) * 1099511628211ull;
    auto word = [&](uint32_t a) { return uint32_t(mem.peek8(a) << 24 | mem.peek8(a + 1) << 16 | mem.peek8(a + 2) << 8 | mem.peek8(a + 3)); };
    s.laps = word(0x400);
    s.errors = word(0x408);
    s.backend = cpu.jit().backendName();
    return s;
}

Shot shoot(int kernel, bool is040, int engine, int64_t cycles, const jit::ResolvedConfig& config) {
    pom68k::CoreConfig core;
    if (is040) {
        auto mem = std::make_unique<Q605Memory>(core, 8u << 20);
        auto cpu = std::make_unique<Cpu040>(*mem, config, core.cpu, core.diagnostics);
        return shoot(*mem, *cpu, kernel, is040, engine, cycles);
    }
    auto mem = std::make_unique<SonoraMemory>(core, 8u << 20);
    auto cpu = std::make_unique<SonoraCpu>(*mem, config, core.cpu, true);
    return shoot(*mem, *cpu, kernel, is040, engine, cycles);
}

}  // namespace

int main(int argc, char** argv) {
    std::string only;
    int64_t cycles = 25'000'000;
    bool quick = false, engineOnly = false;      // --profile: the engine's arm alone, once
    int one = -1;                                // --kernel=N: one of the eight
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--quick") quick = true;
        else if (a.rfind("--kernel=", 0) == 0) one = std::atoi(a.c_str() + 9);
        else if (a == "--profile") { quick = true; engineOnly = true; }
        else if (a.rfind("680", 0) == 0) only = a;
        else cycles = std::atoll(a.c_str());
    }
    const jit::ResolvedConfig config = testjit::resolveFromEnvironment();
    const int repeats = quick ? 1 : std::max(3, bench::compareRepeats());
    int failures = 0;
    for (const bool is040 : { false, true }) {
        if (!only.empty() && only != (is040 ? "68040" : "68030")) continue;
        double logs = 0;
        std::printf("%s, %lld machine cycles, median of %d, %s\n", is040 ? "68040 (Quadra 605)" : "68030 (LC III)",
                    static_cast<long long>(cycles), repeats, bench::loadStamp().c_str());
        for (int k = 0; k < 8; k++) {
            if (one >= 0 && k != one) continue;
            if (engineOnly) {
                const Shot e = shoot(k, is040, 1, cycles, config);
                std::printf("  %-20s %s %7.3f s   laps %u\n", kNames[k], e.backend.c_str(), e.secs, e.laps);
                continue;
            }
            std::vector<double> t[2];
            Shot first, s;
            bool same = true;
            if (!quick) for (int arm : { 0, 1 }) shoot(k, is040, arm, cycles / 5, config);    // warm-up
            for (int r = 0; r < repeats; r++)
                for (int o = 0; o < 2; o++) {
                    const int arm = (r + o) & 1;
                    s = shoot(k, is040, arm, cycles, config);
                    if (r + o == 0) first = s;
                    same = same && s.fp == first.fp;
                    t[arm].push_back(s.secs);
                }
            for (auto& v : t) std::sort(v.begin(), v.end());
            const double a = t[0][t[0].size() / 2], b = t[1][t[1].size() / 2];
            const bool good = same && !s.errors && s.laps;
            failures += !good;
            logs += std::log(a / b);
            std::printf("  %-20s interp %7.3f s   %s %7.3f s   x%5.2f   laps %u%s\n", kNames[k], a, s.backend.c_str(), b, a / b,
                        s.laps, !same ? "   FAIL: the engines differ" : good ? "" : "   FAIL: the program did not run");
        }
        if (one < 0 && !engineOnly) std::printf("  geometric mean                                        x%5.2f\n", std::exp(logs / 8));
    }
    std::printf("jit_bench_compute: %s\n", failures ? "FAIL" : "OK");
    return failures ? 1 : 0;
}
