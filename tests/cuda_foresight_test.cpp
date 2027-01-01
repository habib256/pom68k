// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// CudaLle's foresight gate. The claim: running the microcontroller on to its
// next port write, and taking that back when the host moves a level it may
// have read, shows nowhere. Three Egret/Cuda boards run the same firmware
// under the same host:
//   * the reference, foresight off, woken at every port access;
//   * foresight, woken where cyclesToNextEvent() says;
//   * foresight, woken anywhere up to there.
// The host moves TIP, BYTEACK and the VIA's shift register, sometimes in
// bursts, moves the mouse, types, pokes the PRAM and looks. Every port write
// must fall on the same machine cycle with the same value, and the VIA and the
// whole Cuda must serialize to the same bytes at each of those instants.
//
// Random firmware always; the Apple dumps too where the tree has them.

#include "CudaLle.h"
#include "SaveState.h"
#include "Via6522.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

namespace {
int gFails = 0;
void check(bool ok, const char* what) {
    std::printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) gFails++;
}

struct Rng {
    uint64_t s;
    uint32_t next() { s = s * 6364136223846793005ull + 1442695040888963407ull; return uint32_t(s >> 33); }
    uint32_t below(uint32_t n) { return next() % n; }
};

// Polls port B, branches on what it reads, writes now and then. Branches only
// go forward and X stays in `xs`: the stream cannot leave the program.
std::vector<uint8_t> makeRom(uint64_t seed, bool talkative) {
    std::vector<uint8_t> rom(0x1100, 0x9D);
    size_t o = 0x100;                                        // $1000
    auto put = [&](std::initializer_list<uint8_t> bytes) { for (uint8_t v : bytes) rom[o++] = v; };
    Rng r{seed};
    static const uint8_t xs[] = {0x00, 0x01, 0x02, 0x09, 0x90, 0xA0, 0xB0};
    auto ram = [&] { return uint8_t(0x90 + r.below(0x30)); };
    put({0xA6, 0x80, 0xB7, 0x04, 0xA6, 0x32, 0xB7, 0x05, 0xA6, 0x08, 0xB7, 0x06});   // DDRs as wired
    put({0xA6, 0x03, 0xB7, 0x07, 0xA6, 0x20, 0xB7, 0x08, 0xA6, 0x10, 0xB7, 0x12, 0x9A});
    const size_t loop = o;
    for (int i = 0; i < 300; i++) {
        switch (r.below(talkative ? 20 : 17)) {
            case 0: put({0xB6, 0x01, 0xB7, ram()}); break;            // LDA PB; STA ram
            case 1: put({0x04, 0x01, 0x02, 0x3C, ram()}); break;      // BRSET 2,PB (BYTEACK)
            case 2: put({0x07, 0x01, 0x02, 0x3A, ram()}); break;      // BRCLR 3,PB (TIP)
            case 3: put({0x0A, 0x01, 0x02, 0x3C, ram()}); break;      // BRSET 5,PB (CB2)
            case 4: put({0x0C, 0x00, 0x02, 0x3C, ram()}); break;      // BRSET 6,PA (ADB)
            case 5: put({0xAE, xs[r.below(sizeof xs)]}); break;
            case 6: put({0xF6, 0xBB, ram()}); break;                  // LDA ,X; ADD ram
            case 7: put({0x7D, 0xE8, 0x01}); break;                   // TST ,X; EOR 1,X
            case 8: put({0xC4, 0x00, 0x01, 0xB7, ram()}); break;      // AND PB (extended)
            case 9: put({0xAE, uint8_t(1 + r.below(200)), 0x5A, 0x26, 0xFD, 0xAE, 0x90}); break;
            case 10: put({0xB6, 0x09, 0xB7, ram()}); break;           // the free-running counter
            case 11: put({0x1D, ram(), 0x3D, 0x01}); break;           // BCLR 6,ram; TST PB
            case 12: put({0x8F}); break;                              // WAIT
            case 13: put({0xB6, 0x04, 0xBB, ram(), 0xB7, ram()}); break;  // LDA DDRA
            case 14: put({0xCD, 0x1F, 0x00}); break;                  // JSR
            case 15: put({0xB3, 0x00, 0x99, 0x49}); break;            // CPX PA; SEC; ROLA
            case 16: put({0x3C, ram()}); break;
            case 17: put({0xA6, uint8_t(r.next()), 0xB7, 0x01}); break;   // STA PB
            case 18: put({uint8_t(0x10 + 2 * (r.below(2) ? 4 : 1) + r.below(2)), 0x01}); break;
            case 19: put({0xB6, ram(), 0xB7, uint8_t(r.below(3))}); break;
        }
    }
    if (!talkative) put({0x38, 0x01});                       // LSL PB
    put({0xCC, 0x10, uint8_t(loop)});
    o = 0x1000; put({0x3C, 0xC0, 0x81});                     // $1F00: INC; RTS
    o = 0x1010; put({0xA6, 0x20, 0xB7, 0x08, 0x3C, 0xC1, 0xB6, 0x01, 0xB7, 0xC2, 0x80});   // timer
    o = 0x1030; put({0xA6, 0x10, 0xB7, 0x12, 0x80});         // one second
    auto vector = [&](unsigned at, unsigned to) { rom[at - 0x0F00] = uint8_t(to >> 8); rom[at - 0x0EFF] = uint8_t(to); };
    vector(0x1FF6, 0x1F30); vector(0x1FF8, 0x1F10); vector(0x1FFA, 0x1F30);
    vector(0x1FFC, 0x1F30); vector(0x1FFE, 0x1000);
    return rom;
}

struct Write {
    int64_t t;
    int port;
    uint8_t v;
    bool operator==(const Write&) const = default;
};

struct Board {
    Via6522 via;
    CudaLle cuda;
    int64_t t = 0, writesAt = 0;
    long wakes = 0;
    std::vector<Write> log;

    Board(const std::vector<uint8_t>& rom, int64_t hz, CudaLle::Flavor flavor, bool foresight)
        : cuda(via, hz, flavor) {
        cuda.setForesight(foresight);
        cuda.setI2cDfac(flavor == CudaLle::Flavor::Cuda);
        cuda.onMcuPortWrite = [this](int p, uint8_t v) { log.push_back({writesAt, p, v}); };
        cuda.loadFirmware(rom);
        via.reset();
        cuda.reset();
        via.write(Via6522::DDRB, 0x30);
        via.write(Via6522::ORB, 0x30);
        cuda.portBChanged(via.portB());
    }
    void run(int64_t until, Rng* slices) {
        while (t < until) {
            int n = int(std::min<int64_t>(cuda.cyclesToNextEvent(), until - t));
            if (slices && slices->below(3)) n = 1 + int(slices->below(uint32_t(n)));
            t += n;
            writesAt = t;
            wakes++;
            cuda.tick(n);
        }
    }
    void host(int what, uint8_t v) {
        switch (what) {
            case 0: case 1: case 2:
                via.write(Via6522::ORB, v);
                cuda.portBChanged(via.portB());
                break;
            case 3: case 4: via.write(Via6522::SR, v); break;
            case 5: via.write(Via6522::ACR, v & 1 ? 0x0C : 0x1C); break;
            case 6: cuda.adbLine().mouseMove(int8_t(v), 3); break;
            case 7: cuda.adbLine().keyEvent(v & 0x7F, v & 0x80); break;
            case 8: cuda.setPram(v, uint8_t(v * 7)); break;
            case 9: (void)cuda.pram(v); break;
            case 10: (void)cuda.mcu().pc(); break;
            case 11: (void)via.read(Via6522::SR); break;
        }
    }
    std::vector<sav::u8> bytes() {
        std::vector<sav::u8> out;
        sav::Writer ar(out);
        ar(via, cuda);
        return out;
    }
};

struct Tally { long writes = 0, wakes = 0, fewer = 0; };

bool same(const std::vector<uint8_t>& rom, int64_t hz, CudaLle::Flavor flavor, uint64_t seed, int events, bool look, Tally& tally) {
    Board ref(rom, hz, flavor, false), due(rom, hz, flavor, true), any(rom, hz, flavor, true);
    Rng r{seed}, slices{seed ^ 0x5DEECE66Dull};
    int64_t t = 0;
    for (int i = 0; i < events; i++) {
        t += r.below(4) ? 1 + r.below(2000) : 1 + r.below(uint32_t(hz / 50));
        const int what = int(r.below(12));
        const uint8_t v = uint8_t(r.next());
        ref.run(t, nullptr);
        due.run(t, nullptr);
        any.run(t, &slices);
        for (Board* b : {&ref, &due, &any}) b->host(what, v);
        if (look || i + 1 == events || r.below(20) == 0) {
            const auto now = ref.bytes();
            if (now != due.bytes() || now != any.bytes()) {
                std::printf("    state differs after event %d (%d) at %lld\n", i, what, (long long)t);
                return false;
            }
        }
        if (due.log.size() != ref.log.size() || any.log.size() != ref.log.size()) return false;
    }
    tally.writes += long(ref.log.size());
    tally.wakes += ref.wakes;
    tally.fewer += due.wakes;
    if (ref.log != due.log) { std::printf("    a port write moved\n"); return false; }
    // Sliced anywhere, a write is told at the end of its slice: the values
    bool ok = true;
    for (size_t i = 0; i < ref.log.size(); i++)
        ok = ok && ref.log[i].port == any.log[i].port && ref.log[i].v == any.log[i].v && ref.log[i].t == any.log[i].t;
    if (!ok) std::printf("    a port write moved under random slices\n");
    return ok;
}
}  // namespace

int main() {
    std::printf("cuda_foresight_test — what the firmware does next is known, and can be taken back\n");
    using Flavor = CudaLle::Flavor;
    for (const Flavor flavor : {Flavor::Cuda, Flavor::Egret}) {
        const char* name = flavor == Flavor::Cuda ? "Cuda" : "Egret";
        for (const int64_t hz : {int64_t(25000000), int64_t(15667200), int64_t(40000000)}) {
            Tally tally;
            bool ok = true;
            for (uint64_t seed = 1; seed <= 30 && ok; seed++)
                ok = same(makeRom(seed * 7919, seed & 1), hz, flavor, seed, 400, seed % 3 == 0, tally);
            char what[120];
            std::snprintf(what, sizeof what, "%s at %lld Hz: 30 random programs, same writes, same state", name, (long long)hz);
            check(ok && tally.writes > 10000, what);
            std::printf("    %ld port writes, wake-ups %ld -> %ld\n", tally.writes, tally.wakes, tally.fewer);
        }
    }
    struct Dump { const char* path; Flavor flavor; };
    for (const Dump& d : {Dump{"roms/cuda/341s0788.bin", Flavor::Cuda}, Dump{"roms/cuda/341s0417.bin", Flavor::Cuda},
                          Dump{"roms/egret/341s0851.bin", Flavor::Egret}, Dump{"roms/egret/344s0100.bin", Flavor::Egret}}) {
        std::ifstream f(d.path, std::ios::binary);
        const std::vector<uint8_t> rom{std::istreambuf_iterator<char>(f), {}};
        if (rom.size() != 0x1100) { std::printf("  (no %s here)\n", d.path); continue; }
        Tally tally;
        bool ok = true;
        for (uint64_t seed = 1; seed <= 4 && ok; seed++) ok = same(rom, 25000000, d.flavor, seed, 1500, false, tally);
        check(ok && tally.fewer * 3 < tally.wakes, (std::string(d.path) + ": same writes, same state").c_str());
        std::printf("    %ld port writes, wake-ups %ld -> %ld\n", tally.writes, tally.wakes, tally.fewer);
    }
    std::printf(gFails ? "FAILED (%d)\n" : "PASS\n", gFails);
    return gFails ? 1 : 0;
}
