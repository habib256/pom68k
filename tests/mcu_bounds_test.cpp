// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── What the microcontrollers promise the boards ──
// A board sleeps until its microcontroller may next touch what the 68k sees.
//   - PIC1654S (ADB transceiver) and M740 (PowerBook PMU): a shortest path
//     over the program (cyclesToPortB(), reach()). Random programs run here,
//     and no port may be written before the cycle promised; on a program
//     whose way to the write is single, the promise is that cycle.
//   - 68HC05 PG&E (Duo): it runs ahead of its budget through the instructions
//     nothing outside observes. However the budget is sliced, each port write
//     and read must fall on the same cycle, and the core stand in one state.
//
// Asset-free. Exit 0 = OK.

#include "M68hc05Pge.h"
#include "M740.h"
#include "Pic1654s.h"
#include "SaveState.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <iterator>
#include <utility>

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) failures++;
}

struct Random {
    uint32_t s = 0x1C9A73D;
    uint32_t operator()(uint32_t n) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s % n; }
};

// What was promised at any earlier instant still binds
struct Promise {
    long long until = 0;
    long kept = 0, broken = 0, sum = 0, asked = 0;
    void at(long long clock, int bound) { until = std::max(until, clock + bound); sum += bound; asked++; }
    void wrote(long long clock) { (clock < until ? broken : kept)++; until = 0; }
};

void pic() {
    Random r;
    Promise p;
    for (int program = 0; program < 3000; program++) {
        std::vector<uint8_t> image(1024);
        for (size_t i = 0; i < image.size(); i += 2) {
            unsigned word = r(0x1000);
            while ((word >> 8) == 8) word = r(0x1000);     // RETLW, from calls that were not made
            // Port B is one register in 32: leave it to one word in eight of those
            if (word < 0x800 && (word & 0x1F) == 6 && r(8)) word ^= 0x10;
            image[i] = uint8_t(word); image[i + 1] = uint8_t(word >> 8);
        }
        Pic1654s mcu;
        bool wrote = false;
        mcu.readA = mcu.readB = [&r] { return uint8_t(r(256)); };
        mcu.writeB = [&wrote](uint8_t) { wrote = true; };
        mcu.loadRom(image.data(), image.size());
        mcu.reset();
        p.until = 0;
        long long clock = 0;
        for (int step = 0; step < 500; step++) {
            p.at(clock, mcu.cyclesToPortB());
            wrote = false;
            const long long before = clock;
            clock += mcu.run(1);
            if (wrote) p.wrote(before);
        }
    }
    std::printf("  PIC1654S: %ld broken, %ld writes, %.1f cycles promised on average\n", p.broken, p.kept + p.broken, double(p.sum) / double(p.asked));
    check(p.broken == 0 && p.kept > 1000, "PIC1654S: no write to port B before the cycle promised");
    // NOP to the reset vector's GOTO at 0; at 9 MOVWF PORTB, then around
    std::vector<uint8_t> image(1024);
    image[18] = 0x26;
    image[20] = 0x00; image[21] = 0x0A;                    // GOTO 0
    image[1022] = 0x00; image[1023] = 0x0A;
    Pic1654s mcu;
    mcu.loadRom(image.data(), image.size());
    mcu.reset();
    mcu.run(2);
    check(mcu.pc() == 0 && mcu.cyclesToPortB() == 9, "PIC1654S: nine instructions to the write are nine cycles");
}

void m740() {
    constexpr uint16_t kBase = 0xF000;
    Random r;
    Promise p;
    for (int program = 0; program < 400; program++) {
        std::array<uint8_t, 65536> mem{};
        for (size_t a = kBase; a < mem.size(); a++) {
            // Loads, counts, compares, short branches, flags; now and then
            // STA zero page, whose operand may be the port ($E8: also INX).
            // No return from calls that were not made.
            static constexpr uint8_t kPlain[] = {0xA9, 0xA2, 0xA0, 0xE8, 0xCA, 0xC8, 0x88, 0xEA, 0x69, 0xC9, 0xE0, 0x18, 0x38,
                                                 0xD0, 0xF0, 0x90, 0xB0, 0x10, 0x30, 0xAA, 0x8A, 0x58, 0x78, 0x08, 0x06, 0x14};
            mem[a] = r(60) == 0 ? 0x85 : kPlain[r(sizeof kPlain)];
        }
        for (unsigned v = 0xFFF0; v < 0x10000; v += 2) mem[v + 1] = uint8_t(0xF0 | r(16));
        M740 mcu;
        bool wrote = false;
        mcu.read8 = [&](uint16_t a) { return a >= kBase ? mem[a] : uint8_t(r(256)); };
        mcu.write8 = [&](uint16_t a, uint8_t) { wrote |= a == 0xE8 || a == 0xE9; };
        const auto reach = M740::reach(mem.data() + kBase, mem.size() - kBase, kBase, 0xE8, 0xE9);
        mcu.reset();
        p.until = 0;
        long long clock = 0;
        for (int step = 0; step < 500 && !mcu.illegalOpcode(); step++) {
            if (r(40) == 0) mcu.setInterrupt(r(5), r(2));
            p.at(clock, mcu.cyclesTo(reach));
            wrote = false;
            const long long before = clock;
            clock += mcu.step();
            if (wrote) p.wrote(before);
        }
    }
    std::printf("  M740: %ld writes, %.1f cycles promised on average\n", p.kept + p.broken, double(p.sum) / double(p.asked));
    check(p.broken == 0 && p.kept > 200, "M740: no write to the port before the cycle promised");
    // JSR $F100; STA $E8; BRA *-8 / $F100: DEX; BNE; RTS. No handler but an RTI
    std::array<uint8_t, 65536> mem{};
    const auto put = [&mem](uint16_t a, std::initializer_list<uint8_t> v) { for (uint8_t b : v) mem[a++] = b; };
    put(0xF000, {0x20, 0x00, 0xF1, 0x85, 0xE8, 0x80, 0xF9});
    put(0xF100, {0xCA, 0xD0, 0xFD, 0x60});
    put(0xF200, {0x40});
    for (uint16_t v = 0xFFF2; v < 0xFFFE; v += 2) put(v, {0x00, 0xF2});
    put(0xFFFE, {0x00, 0xF0});
    M740 mcu;
    int64_t at = -1;
    mcu.read8 = [&mem](uint16_t a) { return mem[a]; };
    mcu.write8 = [&](uint16_t a, uint8_t v) { if (a == 0xE8 && at < 0) at = mcu.cycleCount(); mem[a] = v; };
    const auto reach = M740::reach(mem.data() + kBase, mem.size() - kBase, kBase, 0xE8, 0xE9);
    mcu.reset();
    mcu.r.x = 1;                                           // the loop's shortest
    mcu.r.sp = 0xBF;
    const int bound = mcu.cyclesTo(reach);
    int spent = 0;
    while (at < 0 && spent < 200) { const int c = mcu.step(); if (at < 0) spent += c; }
    std::printf("  M740: promised %d, written after %d\n", bound, spent);
    check(at >= 0 && bound == spent, "M740: through a call and its loop, the promise is the shortest way");
}

void pge() {
    // Port H out, then for ever: a loop of 1 to 16 turns, a counter in RAM,
    // out on port H, port F read into RAM; the timers' flags beside it.
    std::vector<uint8_t> rom(512, 0x9D);
    const uint8_t code[] = {
        0xA6, 0xFF, 0xB7, 0x27,                            // LDA #$FF; STA DDRH
        0xB6, 0x50, 0xA4, 0x0F, 0x97, 0x5C,                // LDA $50; AND #15; TAX; INCX
        0x5A, 0x26, 0xFD,                                  // DECX; BNE
        0x3C, 0x50, 0xB6, 0x50, 0xB7, 0x26,                // INC $50; LDA $50; STA PORTH
        0xB6, 0x22, 0xB7, 0x51, 0x20, 0xEB};               // LDA PORTF; STA $51; BRA
    std::copy(std::begin(code), std::end(code), rom.begin());
    rom[0x1FE] = 0xFE; rom[0x1FF] = 0x00;
    struct Rig {
        M68hc05Pge mcu;
        std::vector<std::pair<int64_t, int>> seen;         // cycle, value << 1 | written
        int debt = 0;
        explicit Rig(const std::vector<uint8_t>& image) {
            mcu.configure(pom68k::defaultCoreConfig().peripherals);
            mcu.loadBootRom(image);
            mcu.reset();
            mcu.writePort = [this](int p, uint8_t v) { if (p == M68hc05Pge::H) seen.push_back({mcu.cycleCount(), v << 1 | 1}); };
            mcu.readPort = [this](int p) { if (p == M68hc05Pge::F) seen.push_back({mcu.cycleCount(), 0}); return uint8_t(mcu.cycleCount()); };
        }
        void slice(int cycles) {                           // PgePmu::tick()
            cycles -= debt;
            const int used = mcu.run(cycles);
            debt = used > cycles ? used - cycles : 0;
        }
        std::vector<uint8_t> state() { std::vector<uint8_t> out; sav::Writer w(out); w(mcu); return out; }
    };
    Rig one(rom), some(rom);
    Random r;
    bool same = true;
    int ahead = 0;
    for (int round = 0; round < 3000 && same; round++) {
        const int total = 1 + int(r(900));
        for (int i = 0; i < total; i++) one.slice(1);
        for (int left = total; left > 0;) { const int n = std::min(left, 1 + int(r(300))); some.slice(n); left -= n; }
        same = one.seen == some.seen && one.debt == some.debt && one.state() == some.state();
        ahead = std::max(ahead, one.debt);
    }
    std::printf("  PG&E: %zu port accesses, up to %d cycles ahead\n", one.seen.size(), ahead);
    check(same && one.seen.size() > 10000, "PG&E: the slicing moves no port access and no state");
    check(!one.mcu.illegal() && ahead > 40, "PG&E: the core does run ahead");
}

}  // namespace

int main() {
    pic();
    m740();
    pge();
    std::printf("mcu_bounds_test: %s\n", failures ? "FAIL" : "OK");
    return failures ? 1 : 0;
}
