// POM68K — 68020 on-chip instruction cache gate (upstream Moira's MoiraCache).
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// POM68K's configuration now has the cache too (inventory row 147); this
// gate links `moira_upstream_config` (upstream's settings, cache on), so the
// cache is held under the configuration upstream ships, and runs small hand-assembled programs on a flat bus whose address decides
// the port width (dsack). Each check states where its expectation comes from:
//
//   [B] MC68020UM-1992 (tests/core_manuals.lock, which holds the reviewed
//       locators): § 4.1 (PDF p. 45), § 4.2 and § 4.3.1 (p. 47), § 4.3.2
//       (p. 48), § 5.2.1 (p. 53), § 5.2.5 (p. 70).
//   [D] upstream Moira ce28239 — the program traces (every bus access with
//       its clock) of this file's programs were identical between upstream
//       ce28239 and the fork rebased onto it on 2026-11-20
//       (icache_compare, run on both cores), before the fork routed the
//       expired DBcc's read through the cache (inventory row 152), which
//       removes upstream's R16 at the DBcc's pc+2 and nothing else.
//   [F] cycle totals: the fork's corrected model (inventory row 147), whose
//       anchors are the manual's loops below, not a measurement.
//       Settled by: a 68020 bus capture of these programs.
//
// The gate fails if the cache is compiled out or ignored: a hit must make
// no bus cycle, which a cache-less core (every fetch on the bus) cannot do.
//
// It also holds the 68030's answer to the CIIN input (checkCiin030, both
// caches, [B] MC68030UM-1989 § 5.7.1, § 6.1, § 6.1.2.1), the core half of
// the board answers ciin_board_test holds (docs/CACHE_BUS_030.md), the
// CI bit of the 68030 transparent translation registers (checkTransparentCi030,
// upstream PR #65 and queue patch 18, [B] MC68030UM-1989 § 9.7.2, § 9.7.3,
// § 9.3), the
// /CDIS input of the 68020 and the 68030 (checkCdis, queue patch 16,
// [B] MC68020UM-1992 § 3.10, § 4.3; MC68030UM-1989 § 5.11.1, § 6.1), the
// core half of glue_cdis_test, and the 68030's bus termination
// (checkTermination030, queue patch 17, [B] MC68030UM-1989 § 6.1.3.2,
// § 7.2.8, § 7.2.10, § 7.3.7), the core half of bus_port_board_test.

#include "MoiraCompat.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

using namespace moira;
using Model = moira::CPUModel;

namespace {

constexpr u32 kMemSize = 1 << 20;
constexpr u32 kEnd = 0x0F00;           // BRA.S * : the run stops here
constexpr u32 kStack = 0x3F000;

struct Access {
    bool write; int size; u32 addr; u32 value; i64 clock;
    bool operator==(const Access &) const = default;
};
struct Step {
    u32 pc; i64 clock; u32 d1; std::vector<Access> bus;
    bool operator==(const Step &) const = default;
};

// Port width by address (dsack):
//   $00000-$3FFFF 32 bits, $40000-$7FFFF 16 bits, $80000-$BFFFF 8 bits.
class TestCpu : public MoiraCompat {
public:
    std::vector<u8> mem = std::vector<u8>(kMemSize, 0);
    mutable std::vector<Access> bus;

    u8 get8(u32 a) const { return mem[a & (kMemSize - 1)]; }
    void put8(u32 a, u8 v) { mem[a & (kMemSize - 1)] = v; }
    u16 get16(u32 a) const { return u16(get8(a) << 8 | get8(a + 1)); }
    void put16(u32 a, u16 v) { put8(a, u8(v >> 8)); put8(a + 1, u8(v)); }
    void put32(u32 a, u32 v) { put16(a, u16(v >> 16)); put16(a + 2, u16(v)); }

    // Drops the lines and the latch behind the core's back (not through
    // CACR.C, which the gate tests): the save-state control below.
    void dropCache() {
        iCache.flush();
        iCache.flushLatch();
    }
    // The cycle budget's balance (Moira::syncCp): below zero it is a debt.
    int balance() const { return budget.accumulated; }

    // CIIN (68030, checkCiin030): asserted for reads of [kCiinLo, kCiinHi)
    // while `ciinOn`; a program byte write to kCiinSwitch sets it.
    static constexpr u32 kCiinLo = 0x20000, kCiinHi = 0x30000, kCiinSwitch = 0x3FFF0;
    bool ciinOn = false;
    // CDIS (checkCdis): a program byte write to kCdisSwitch drives the pin
    // (non-zero asserts it), as a board's port bit would.
    static constexpr u32 kCdisSwitch = 0x3FFF4;
    // STERM/CBACK (checkTermination030, queue patch 17): sterm() answers
    // `stermAnswer` at every address (-1: Moira's default, the answer
    // POM68K's boards give today), and records each address it is asked for.
    int stermAnswer = -1;
    mutable std::vector<u32> stermAt;
    u8 defaultSterm(u32 a) const { return MoiraCompat::sterm(a); }

private:
    u8 sterm(u32 a) const override {
        stermAt.push_back(a);
        return stermAnswer < 0 ? MoiraCompat::sterm(a) : u8(stermAnswer);
    }
    bool ciin(u32 a) const override { return ciinOn && a >= kCiinLo && a < kCiinHi; }
    void control(u32 a, u32 v) const {
        if (a == kCiinSwitch) const_cast<TestCpu *>(this)->ciinOn = v != 0;
        if (a == kCdisSwitch) const_cast<TestCpu *>(this)->setCDIS(v != 0);
    }
    void note(bool w, int s, u32 a, u32 v) const { bus.push_back({w, s, a, v, getClock()}); }
    u8 read8(u32 a) const override { u8 v = get8(a); note(false, 1, a, v); return v; }
    u16 read16(u32 a) const override { u16 v = get16(a); note(false, 2, a, v); return v; }
    u32 read32(u32 a) const override {
        u32 v = u32(get16(a)) << 16 | get16(a + 2); note(false, 4, a, v); return v;
    }
    u16 read16OnReset(u32 a) const override { return get16(a); }
    u16 read16Dasm(u32 a) const override { return get16(a); }
    void write8(u32 a, u8 v) const override {
        note(true, 1, a, v); control(a, v); const_cast<TestCpu *>(this)->put8(a, v);
    }
    void write16(u32 a, u16 v) const override {
        note(true, 2, a, v); const_cast<TestCpu *>(this)->put16(a, v);
    }
    void write32(u32 a, u32 v) const override {
        note(true, 4, a, v); const_cast<TestCpu *>(this)->put32(a, v);
    }
    u8 dsack(u32 a) const override {
        switch ((a & (kMemSize - 1)) >> 18) {
            case 0:  return DSACK_32;
            case 2:  return DSACK_8;
            default: return DSACK_16;
        }
    }
};

// ── A cursor that emits big-endian words; `mark` records phase starts ───
struct Asm {
    TestCpu &c; u32 pc; std::vector<u32> *marks = nullptr;
    Asm &w(u16 v) { c.put16(pc, v); pc += 2; return *this; }
    Asm &l(u32 v) { w(u16(v >> 16)); return w(u16(v)); }
    Asm &mark() { if (marks) marks->push_back(pc); return *this; }

    Asm &nop()                    { return w(0x4E71); }
    Asm &moveqD0(int8_t n)        { return w(u16(0x7000 | u8(n))); }
    Asm &moveLImmD0(u32 v)        { return w(0x203C).l(v); }
    Asm &setCacr(u32 v)           { return moveLImmD0(v).w(0x4E7B).w(0x0002); }  // MOVEC D0,CACR
    Asm &setCaar(u32 v)           { return moveLImmD0(v).w(0x4E7B).w(0x0802); }  // MOVEC D0,CAAR
    Asm &addqL1D1()               { return w(0x5281); }
    Asm &dbraD0(u32 target)       { w(0x51C8); return w(u16(target - pc)); }
    Asm &jsr(u32 a)               { mark(); return w(0x4EB9).l(a); }
    Asm &rts()                    { return w(0x4E75); }
    Asm &end()                    { mark(); return w(0x4EF9).l(kEnd); }        // JMP kEnd
    Asm &moveLAbsD2(u32 a)        { return w(0x2439).l(a); }                   // MOVE.L a,D2
    Asm &moveLD0Abs(u32 a)        { return w(0x23C0).l(a); }                   // MOVE.L D0,a
    Asm &moveB1Abs(u32 a)         { return w(0x13FC).w(0x0001).l(a); }         // MOVE.B #1,a
    Asm &moveB0Abs(u32 a)         { return w(0x13FC).w(0x0000).l(a); }         // MOVE.B #0,a
    // D0 = n-1; loop: ADDQ.L #1,D1 ; NOP ; DBRA D0,loop
    Asm &loop(int n) { moveqD0(int8_t(n - 1)); u32 top = pc; addqL1D1(); nop(); return dbraD0(top); }
};

struct Program {
    const char *name;
    void (*build)(TestCpu &, std::vector<u32> &marks);
    u32 entry;
};

// A loop of 6 passes; its body occupies the lines $xx0C and $xx10.
void loopOn(TestCpu &c, std::vector<u32> &m)   { Asm a{c, 0x01000, &m}; a.setCacr(1).loop(6).end(); }
void loopOff(TestCpu &c, std::vector<u32> &m)  { Asm a{c, 0x01000, &m}; a.setCacr(0).loop(6).end(); }
void loop16(TestCpu &c, std::vector<u32> &m)   { Asm a{c, 0x41000, &m}; a.setCacr(1).loop(6).end(); }
void loop8(TestCpu &c, std::vector<u32> &m)    { Asm a{c, 0x81000, &m}; a.setCacr(1).loop(6).end(); }

// The subroutine used by the phase programs: lines $2000, $2004, $2008.
void sub(TestCpu &c, u32 at) { Asm s{c, at}; s.loop(3).rts(); }

// Phases: fill (E) | E off | E on again.
void enable(TestCpu &c, std::vector<u32> &m)
{
    sub(c, 0x2000);
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2000).setCacr(0).jsr(0x2000).setCacr(1).jsr(0x2000).end();
}
// Phases: fill $2000 (E) | $3000 under E|F | $2000 under E|F.
void freeze(TestCpu &c, std::vector<u32> &m)
{
    sub(c, 0x2000); sub(c, 0x3000);
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2000).setCacr(3).jsr(0x3000).jsr(0x2000).end();
}
// Phases: fill | CE with CAAR=$2004, then call again.
void clearEntry(TestCpu &c, std::vector<u32> &m)
{
    sub(c, 0x2000);
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2000).setCaar(0x2004).setCacr(1 | 4).jsr(0x2000).end();
}
// Phases: fill | C, then call again.
void clearAll(TestCpu &c, std::vector<u32> &m)
{
    sub(c, 0x2000);
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2000).setCacr(1 | 8).jsr(0x2000).end();
}
// Phases: fill in supervisor mode | user call 1 | user call 2 | TRAP #0.
void userTag(TestCpu &c, std::vector<u32> &m)
{
    c.put32(32 * 4, kEnd);                       // TRAP #0 vector
    sub(c, 0x2000);
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2000)
     .w(0x027C).w(0xDFFF)                        // ANDI #$DFFF,SR: user mode
     .w(0x4FF9).l(0x30000)                       // LEA $30000,A7
     .jsr(0x2000).jsr(0x2000).mark().w(0x4E40);  // TRAP #0
}
// The loop body rewrites its own ADDQ.L #1,D1 (at $2002) into ADDQ.L #2,D1.
// Phases: call 1 | call 2 | C, call 3.
void selfModifying(TestCpu &c, std::vector<u32> &m)
{
    Asm s{c, 0x2000};
    s.moveqD0(3).addqL1D1().w(0x33FC).w(0x5481).l(0x2002).dbraD0(0x2002).rts();
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2000).jsr(0x2000).setCacr(1 | 8).jsr(0x2000).end();
}

// The raw program reads of the 68020 core: the refill after an SR or CCR
// write (MOVE to SR, ORI to CCR), TRAPV's pc+2 and the vector jump's first
// fetch. Phases: call 1 (fills) | call 2 (all cached).
void refills(TestCpu &c, std::vector<u32> &m)
{
    c.put32(7 * 4, 0x2080);                      // TRAPV vector (line index 32)
    c.put16(0x2080, 0x4E73);                     // RTE
    Asm s{c, 0x2040};                            // lines 16-20, clear of the caller's
    s.moveqD0(2);                                // $2040
    s.w(0x46FC).w(0x2700);                       // $2042 MOVE #$2700,SR
    s.w(0x003C).w(0x0002);                       // $2046 ORI #2,CCR (V)
    s.w(0x4E76);                                 // $204A TRAPV
    s.dbraD0(0x2042).rts();                      // $204C DBRA, $2050 RTS
    Asm a{c, 0x1000, &m};
    a.setCacr(1).jsr(0x2040).jsr(0x2040).end();
}

const Program kPrograms[] = {
    { "loop-on",        loopOn,        0x01000 },
    { "loop-off",       loopOff,       0x01000 },
    { "loop-port16",    loop16,        0x41000 },
    { "loop-port8",     loop8,         0x81000 },
    { "enable",         enable,        0x01000 },
    { "freeze",         freeze,        0x01000 },
    { "clear-entry",    clearEntry,    0x01000 },
    { "clear-all",      clearAll,      0x01000 },
    { "user-tag",       userTag,       0x01000 },
    { "self-modifying", selfModifying, 0x01000 },
    { "refills",        refills,       0x01000 },
};

std::vector<u32> boot(TestCpu &c, Model model, const Program &p)
{
    std::vector<u32> marks;
    c.setModel(model);
    p.build(c, marks);
    c.put16(kEnd, 0x60FE);                       // BRA.S *
    c.put32(0, kStack); c.put32(4, p.entry);
    c.reset();
    for (int i = 0; i < 8; i++) c.setD(i, 0);
    return marks;
}

void run(TestCpu &c, int limit, std::vector<Step> &out)
{
    for (int n = 0; c.getPC() != kEnd && n < limit; n++) {
        const u32 pc = c.getPC();
        c.bus.clear();
        c.execute();
        out.push_back({pc, c.getClock(), c.getD(1), c.bus});
    }
}

struct Trace {
    std::vector<Step> steps;
    std::vector<u32> marks;
    i64 cycles = 0;
    u32 d1 = 0;
    u16 at2002 = 0;                    // the word self-modifying rewrites
    // Steps of phase k: from the k-th mark's instruction to the next one's.
    std::vector<Access> phase(size_t k) const {
        std::vector<Access> r; bool in = false; size_t seen = 0;
        for (auto &s : steps) {
            if (seen < marks.size() && s.pc == marks[seen]) { in = (seen == k); seen++; }
            if (in) r.insert(r.end(), s.bus.begin(), s.bus.end());
        }
        return r;
    }
    std::vector<Access> all() const {
        std::vector<Access> r;
        for (auto &s : steps) r.insert(r.end(), s.bus.begin(), s.bus.end());
        return r;
    }
};

Trace execute(Model model, const Program &p)
{
    auto c = std::make_unique<TestCpu>();
    Trace t;
    t.marks = boot(*c, model, p);
    run(*c, 100000, t.steps);
    t.cycles = c->getClock();
    t.d1 = c->getD(1);
    t.at2002 = c->get16(0x2002);
    return t;
}

// Reads of `size` bytes in [lo, hi) (size 0: any).
int reads(const std::vector<Access> &bus, u32 lo, u32 hi, int size = 0)
{
    int n = 0;
    for (auto &a : bus)
        if (!a.write && a.addr >= lo && a.addr < hi && (size == 0 || a.size == size)) n++;
    return n;
}

int failures = 0;
const char *modelName = "";
#define CHECK(c, ...) do { if (!(c)) { \
    std::printf("  FAIL %s %s:%d: ", modelName, __FILE__, __LINE__); \
    std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

const Program &prog(const char *name)
{
    for (auto &p : kPrograms) if (!std::strcmp(p.name, name)) return p;
    std::printf("no program %s\n", name); std::exit(2);
}

void checkModel(Model model)
{
    // ── Hits make no bus cycle; a miss fills a line with one long cycle ──
    // [B] § 4.1: a hit ends the cycle on chip; a miss fetches from memory and
    //     fills the entry, both words, with a long-word-aligned bus cycle.
    // [B] § 5.2.5: on a hit the external cycle aborts and AS is not asserted.
    // The loop body is two lines ($100C, $1010); six passes, two fills.
    // This is also the compiled-out detector: without the cache every pass
    // fetches its lines from the bus (12 reads, as with E clear below).
    const Trace on = execute(model, prog("loop-on"));
    CHECK(reads(on.all(), 0x100C, 0x1014) == 2 &&
          reads(on.all(), 0x100C, 0x1014, 4) == 2,
          "loop-on: %d reads of the loop lines, expected 2 R32 fills "
          "(cache compiled out or ignored?)", reads(on.all(), 0x100C, 0x1014));
    CHECK(on.d1 == 6, "loop-on: D1=%X, expected 6", on.d1);

    // [B] § 4.3.1 E: E clear disables the cache. Every pass fetches both
    // lines: 6 x 2 long reads. [D] the count of 12 (the latch serves the
    // second word of a longword, so one read per line per pass).
    const Trace off = execute(model, prog("loop-off"));
    CHECK(reads(off.all(), 0x100C, 0x1014, 4) == 12,
          "loop-off: %d R32 of the loop lines, expected 12",
          reads(off.all(), 0x100C, 0x1014, 4));

    // ── Fill split by port width ─────────────────────────────────────────
    // [B] § 5.2.1: a long-word read from a 16-bit port takes two cycles, from
    // an 8-bit port four. [B] § 4.1: the fill is a long-word read. After
    // the fills the loop hits: two lines, 2 x 2 or 2 x 4 cycles in all.
    const Trace p16 = execute(model, prog("loop-port16"));
    const auto b16 = p16.all();
    CHECK(reads(b16, 0x4100C, 0x41014) == 4 && reads(b16, 0x4100C, 0x41014, 2) == 4,
          "loop-port16: %d reads of the loop lines, expected 4 R16",
          reads(b16, 0x4100C, 0x41014));
    CHECK(reads(b16, 0x4100C, 0x4100D, 2) == 1 && reads(b16, 0x4100E, 0x4100F, 2) == 1,
          "loop-port16: line $4100C not filled as R16 $4100C + R16 $4100E");
    const Trace p8 = execute(model, prog("loop-port8"));
    const auto b8 = p8.all();
    CHECK(reads(b8, 0x8100C, 0x81014) == 8 && reads(b8, 0x8100C, 0x81014, 1) == 8,
          "loop-port8: %d reads of the loop lines, expected 8 R8",
          reads(b8, 0x8100C, 0x81014));
    for (u32 a = 0x8100C; a < 0x81010; a++)
        CHECK(reads(b8, a, a + 1, 1) == 1, "loop-port8: byte $%05X not read once", a);
    CHECK(p16.d1 == 6 && p8.d1 == 6, "narrow-port loops: D1=%X/%X", p16.d1, p8.d1);

    // Phase counts below are every read of the subroutine's lines, of any
    // size. [B] § 8.2.15: DBcc with the count expired, cache case 10(0/0/0),
    // makes no instruction access when the code is cached. Upstream ce28239
    // read the word after the displacement as an R16 straight from the bus
    // (execDbcc), past the cache, on every pass; the fork routes it through
    // the cache (inventory row 152), so a hit phase reads nothing at all.
    auto fills = [](const Trace &t, size_t k, u32 base) {
        return reads(t.phase(k), base, base + 12);
    };

    // ── E clear bypasses valid lines; set again, they hit ───────────────
    // [B] § 4.3.1 E: "Disabling the instruction cache does not flush the
    // entries. If the cache is reenabled, the previously valid entries
    // remain valid and may be used." [D] 10 R32 with E clear: the three
    // lines on each of the 3 passes, and $2008 again for the RTS.
    const Trace en = execute(model, prog("enable"));
    CHECK(fills(en, 0, 0x2000) == 3, "enable: fill phase %d R32, expected 3", fills(en, 0, 0x2000));
    CHECK(fills(en, 1, 0x2000) == 10, "enable: E-off phase %d R32, expected 10 (valid lines bypassed)",
          fills(en, 1, 0x2000));
    CHECK(fills(en, 2, 0x2000) == 0, "enable: E-on-again phase %d R32, expected 0",
          fills(en, 2, 0x2000));

    // ── F freezes allocation, hits continue ──────────────────────────────
    // [B] § 4.3.1 F: with F set a miss does not replace the entry; § 4.1:
    // the valid bit is set on a miss "unless the F-bit in the CACR is set".
    // $3000 under F misses on each of its 3 passes ([D] 10 R32, as with E
    // clear above);
    // $2000, filled before, still hits.
    const Trace fr = execute(model, prog("freeze"));
    CHECK(fills(fr, 0, 0x2000) == 3, "freeze: fill phase %d R32", fills(fr, 0, 0x2000));
    CHECK(fills(fr, 1, 0x3000) == 10, "freeze: frozen $3000 phase %d R32, expected 10",
          fills(fr, 1, 0x3000));
    CHECK(fills(fr, 2, 0x2000) == 0, "freeze: $2000 under F %d R32, expected 0 (hits)",
          fills(fr, 2, 0x2000));

    // ── CE + CAAR clears one line ────────────────────────────────────────
    // [B] § 4.3.1 CE, § 4.3.2: the CAAR index (A7-A2) names the one entry
    // cleared. CAAR = $2004: only that line is fetched again.
    const Trace ce = execute(model, prog("clear-entry"));
    const auto ce1 = ce.phase(1);
    CHECK(reads(ce1, 0x2000, 0x200C, 4) == 1 && reads(ce1, 0x2004, 0x2005, 4) == 1,
          "clear-entry: second call %d R32, expected only $2004",
          reads(ce1, 0x2000, 0x200C, 4));

    // ── C clears all ─────────────────────────────────────────────────────
    // [B] § 4.3.1 C: all valid bits cleared; every line is fetched again.
    const Trace ca = execute(model, prog("clear-all"));
    CHECK(fills(ca, 1, 0x2000) == 3, "clear-all: second call %d R32, expected 3",
          fills(ca, 1, 0x2000));

    // ── User and supervisor lines do not alias ───────────────────────────
    // [B] § 4.1: the tag is A31-A8 and FC2. Lines filled in supervisor mode
    // miss in user mode; the user fill then hits.
    const Trace ut = execute(model, prog("user-tag"));
    CHECK(fills(ut, 0, 0x2000) == 3 && fills(ut, 1, 0x2000) == 3 && fills(ut, 2, 0x2000) == 0,
          "user-tag: R32 per call %d/%d/%d, expected 3/3/0",
          fills(ut, 0, 0x2000), fills(ut, 1, 0x2000), fills(ut, 2, 0x2000));

    // ── Self-modifying code runs the stale opcode until C ────────────────
    // [B] § 4.1 NOTE: data accesses are not cached; entries are cleared only
    // by C, CE or reset (§ 4.2, § 4.3.1). The rewritten ADDQ (#1 -> #2) is
    // served from the stale line in calls 1 and 2; after C, call 3 fetches it.
    // D1 = 4 + 4 + 8.
    const Trace sm = execute(model, prog("self-modifying"));
    u32 d1AfterCall[3] = {0, 0, 0};
    {
        size_t seen = 0;
        for (auto &s : sm.steps) {
            if (seen < sm.marks.size() && s.pc == sm.marks[seen]) seen++;
            if (seen >= 1 && seen <= 3) d1AfterCall[seen - 1] = s.d1;
        }
    }
    CHECK(d1AfterCall[0] == 4 && d1AfterCall[1] == 8 && sm.d1 == 16,
          "self-modifying: D1 after calls %X/%X/%X, expected 4/8/10",
          d1AfterCall[0], d1AfterCall[1], sm.d1);
    CHECK(sm.at2002 == 0x5481, "self-modifying: memory not patched ($%04X)", sm.at2002);

    // ── Raw program reads go through the cache ──────────────────────────
    // [B] § 8.2.7 MOVE EA,SR 8(0/0/0) and ORI to CCR 12(0/0/0), § 8.2.17
    // TRAPV (Trap) 25(1/0/5) and the exception's handler fetch, cache case:
    // no instruction access when the code is cached. Upstream ce28239 read
    // the refill word, TRAPV's pc+2 and the handler's first word straight
    // from the bus (inventory row 154). Second call: no read of the
    // subroutine or the handler at all.
    const Trace rf = execute(model, prog("refills"));
    const auto rf1 = rf.phase(1);
    CHECK(reads(rf1, 0x2040, 0x2054) == 0 && reads(rf1, 0x2080, 0x2084) == 0,
          "refills: second call %d reads of the cached code, %d of the cached "
          "handler, expected 0", reads(rf1, 0x2040, 0x2054), reads(rf1, 0x2080, 0x2084));

    // ── Cycle totals ─────────────────────────────────────────────────────
    // The fork's corrected fetch charges (readInstr, inventory row 147): a
    // hit or a latch word adds 0 to the cache-case tables, a bus cycle +2
    // from a 32-bit port and +6 from a narrower one. Upstream ce28239
    // charged 38/58/58/58/128/116/90/82/122/114 here, below the manual's
    // cache case, by discounting every hit 2 more (checkManualLoops holds
    // the [B] anchors). [F] for silicon: no capture of these programs.
    struct { const Trace *t; const char *n; i64 cycles; } totals[] = {
        { &on, "loop-on", 100 }, { &off, "loop-off", 120 },
        { &p16, "loop-port16", 120 }, { &p8, "loop-port8", 120 },
        { &en, "enable", 260 }, { &fr, "freeze", 238 },
        { &ce, "clear-entry", 190 }, { &ca, "clear-all", 172 },
        { &ut, "user-tag", 240 },
        { &sm, "self-modifying", 332 },
    };
    for (auto &x : totals)
        CHECK(x.t->cycles == x.cycles, "%s: %lld cycles, expected %lld", x.n,
              (long long)x.t->cycles, (long long)x.cycles);
}

// ── Manual loops: warm on the cache case, cache off towards the worst ──
// Eight copies of one instruction and DBF D7,top, 200 iterations, from the
// 32-bit port (the conditions of the MC68020UM-1992 §8.2 tables). These are
// the loops of the 2026-11-20 finding on upstream ce28239, where a warm
// loop was charged below the manual's best case (8 x NOP + DBF: 4.5 clocks
// per iteration against best 19) because the tables are the cache case and
// a hit was discounted 2 more (inventory row 147).
// [B] § 8.2.16 NOP 2/2/3, § 8.2.6 MOVE Rn,(An) 3/4/5, § 8.2.15 DBcc count
//     not expired 3/6/9 (best/cache/worst): per iteration
//     8 x NOP + DBF 19/22/33, 8 x MOVE.L D0,(A0) + DBF 27/38/49, DBF 3/6/9.
// Warm, every fetch hits: exactly the cache case. CACR = 0, every longword
// is a bus cycle at +2: 32, 48 and 8, one clock under the worst case
// (33, 49, 9; the manual's figures are per instruction, the fill serves
// two words). [F] for silicon: no capture of these loops.
struct LoopRun { double warm; long long cold; int minBalance; };

LoopRun runLoop(Model model, u16 op, int n, u32 cacr, u32 base = 0x1000, int sterm = -1,
                int *stermCalls = nullptr)
{
    auto c = std::make_unique<TestCpu>();
    c->setModel(model);
    c->stermAnswer = sterm;
    Asm a{*c, base};
    a.moveLImmD0(cacr).w(0x4E7B).w(0x0002);      // MOVEC D0,CACR
    a.w(0x41F9).l(0x20000);                      // LEA $20000,A0
    a.w(0x3E3C).w(199);                          // MOVE.W #199,D7
    a.nop().nop();
    const u32 top = a.pc;
    for (int i = 0; i < n; i++) a.w(op);
    a.w(0x51CF); a.w(u16(top - a.pc));           // DBF D7,top
    a.w(0x60FE);                                 // BRA.S *
    c->put32(0, kStack); c->put32(4, base);
    c->reset();
    while (c->getPC() != top) c->execute();
    long long start[200]; int it = 0, minBalance = c->balance();
    while (it < 200) {
        if (c->getPC() == top) {
            if (it == 100) c->stermAt.clear();   // stermCalls: the measured passes
            start[it++] = c->getClock();
        }
        if (it == 200) break;
        c->execute();
        if (c->balance() < minBalance) minBalance = c->balance();
    }
    if (stermCalls) *stermCalls = int(c->stermAt.size());
    return { double(start[199] - start[99]) / 100.0, start[1] - start[0], minBalance };
}

void checkManualLoops(Model model)
{
    struct { const char *name; u16 op; int n; int cache; long long off; } loops[] = {
        { "8 x NOP + DBF",          0x4E71, 8, 22, 32 },
        { "8 x MOVE.L D0,(A0) + DBF", 0x2080, 8, 38, 48 },
        { "DBF alone",              0x4E71, 0,  6, 8 },
    };
    for (auto &l : loops) {
        const LoopRun on = runLoop(model, l.op, l.n, 1);
        const LoopRun off = runLoop(model, l.op, l.n, 0);
        CHECK(on.warm == double(l.cache), "%s: warm %.2f clocks per iteration, "
              "manual cache case %d", l.name, on.warm, l.cache);
        CHECK(off.warm == double(l.off), "%s: CACR=0 %.2f clocks per iteration, "
              "expected %lld", l.name, off.warm, l.off);
        // The budget never borrows: no balance below zero over 200 passes.
        CHECK(on.minBalance >= 0 && off.minBalance >= 0, "%s: the cycle budget "
              "went into debt (%d / %d)", l.name, on.minBalance, off.minBalance);
    }
}

// ── 68040: the discarded word of an expired DBcc is charged in the DBcc ──
// Without an emulated instruction cache (the 68040 family), queue patch 12
// sends the discarded refill through readInstr(), which charges a word
// fetched from a narrow port. Upstream reads the word of an expired DBcc
// after CYCLES_68020(10), and the next instruction resets the penalty, so
// that charge was lost; patch 13 reads it first on a model without a cache.
// The DBcc then pays two narrow-port words on a 16-bit port (the refetch and
// the discarded word) where a 32-bit port pays none: 8 cycles per pass.
// [F] The 16-bit dsack of the 68040 wrappers is itself a tuned setting
// (TODO, port width of the 68040 wrappers); this cell pins the queue's
// accounting, which the Quadra 605 AFP etalons are sensitive to.
long long expiredDbcc040(u32 base, int n)
{
    auto c = std::make_unique<TestCpu>();
    c->setModel(Model::M68040);
    Asm a{*c, base};
    for (int i = 0; i < n; i++) { a.w(0x7200); a.w(0x51C9).w(0x0002); }  // MOVEQ #0,D1 ; DBF D1,*+4
    a.w(0x4EF9).l(kEnd);                                                  // JMP kEnd
    c->put16(kEnd, 0x60FE);
    c->put32(0, kStack); c->put32(4, base);
    c->reset();
    for (int k = 0; c->getPC0() != kEnd && k < 100000; k++) c->execute();
    return c->getClock();
}

void checkExpiredDbcc040()
{
    // Two lengths cancel the reset and the final jump.
    const long long p32 = expiredDbcc040(0x01000, 200) - expiredDbcc040(0x01000, 100);
    const long long p16 = expiredDbcc040(0x41000, 200) - expiredDbcc040(0x41000, 100);
    CHECK(p16 - p32 == 800, "68040 expired DBcc: a 16-bit port costs %lld cycles more "
          "per 100 passes than a 32-bit port, expected 800 (two charged words)", p16 - p32);
}

// ── 68030: what the caches do with CIIN (Moira::ciin) ───────────────────
// The Macintosh boards hold CIIN negated (docs/CACHE_BUS_030.md § 2), so this
// is the chip's behaviour a board WOULD get, held here so that a board answer
// can be trusted to mean what it says. MMU off (TC = 0 after reset), so no
// CI bit is involved; the host asserts CIIN for reads of $20000-$2FFFF (a
// 32-bit port), from the start or once the program writes kCiinSwitch.
//   [B] MC68030UM-1989 § 5.7.1 (PDF p. 299): CIIN "prevents data from being
//       loaded into the MC68030 instruction and data caches", is
//       "interpreted on a bus-cycle-by-bus-cycle basis" and "is ignored
//       during all write cycles".
//   [B] § 6.1 (PDF p. 307): an access is cachable only if, among others,
//       "the CIIN signal is negated for the access"; and "whenever a read
//       access occurs and the required instruction word or data operand is
//       resident in the appropriate on-chip cache (no external bus cycle is
//       required), the MMU is completely ignored" — a hit makes no bus
//       cycle, so there is no CIIN to sample.
//   [B] § 6.1.2.1 (PDF p. 310): with WA = 1, "when a tag miss occurs on a
//       write of long-word data that is long-word aligned, the corresponding
//       tag is replaced, and only the long word being written is marked as
//       valid".
struct Run030 { std::vector<Access> bus; u32 d2 = 0; u32 at20010 = 0; };

Run030 run030(void (*build)(Asm &), bool ciinFromStart)
{
    auto c = std::make_unique<TestCpu>();
    c->setModel(Model::M68030);
    std::vector<u32> marks;
    c->put32(0x20000, 0x12345678);
    { Asm s{*c, 0x21000}; s.loop(3).rts(); }      // a subroutine inside the CIIN range
    Asm a{*c, 0x1000, &marks};
    build(a);
    c->put16(kEnd, 0x60FE);
    c->put32(0, kStack); c->put32(4, 0x1000);
    c->reset();
    c->ciinOn = ciinFromStart;
    std::vector<Step> steps;
    run(*c, 100000, steps);
    Run030 r;
    for (auto &s : steps) r.bus.insert(r.bus.end(), s.bus.begin(), s.bus.end());
    r.d2 = c->getD(2); r.at20010 = c->get16(0x20010) << 16 | c->get16(0x20012);
    return r;
}

// Reads of the subroutine's three lines ($21000-$2100B) over the whole run.
int subReads(void (*build)(Asm &), bool ciin)
{
    return reads(run030(build, ciin).bus, 0x21000, 0x2100C);
}

void iCall(Asm &a)      { a.setCacr(CACR::E).jsr(0x21000).end(); }
void iCallOff(Asm &a)   { a.setCacr(0).jsr(0x21000).end(); }
void iFillThenCiin(Asm &a)
{
    a.setCacr(CACR::E).jsr(0x21000).moveB1Abs(TestCpu::kCiinSwitch).jsr(0x21000).end();
}
void dThree(Asm &a)     { a.setCacr(CACR::ED).moveLAbsD2(0x20000).moveLAbsD2(0x20000).moveLAbsD2(0x20000).end(); }
void dFillThenCiin(Asm &a)
{
    a.setCacr(CACR::ED).moveLAbsD2(0x20000).moveB1Abs(TestCpu::kCiinSwitch)
     .moveLAbsD2(0x20000).moveLAbsD2(0x20000).end();
}
void dWriteAlloc(Asm &a)
{
    a.setCacr(CACR::ED | CACR::WA).moveLImmD0(0xCAFEBABE).moveLD0Abs(0x20010).moveLAbsD2(0x20010).end();
}
void dWriteNoAlloc(Asm &a)
{
    a.setCacr(CACR::ED).moveLImmD0(0xCAFEBABE).moveLD0Abs(0x20010).moveLAbsD2(0x20010).end();
}

void checkCiin030()
{
    // ── Instruction cache: a miss under CIIN is not filled ───────────────
    // The subroutine runs three passes over three lines: filled, the
    // passes after the first hit (3 reads in all); under CIIN every pass
    // fetches again, exactly as with the cache disabled.
    const int filled = subReads(iCall, false);
    const int off = subReads(iCallOff, false);
    const int inhibited = subReads(iCall, true);
    CHECK(filled == 3, "CIIN negated: %d reads of the subroutine's lines, expected 3 fills", filled);
    CHECK(off > filled && inhibited == off,
          "CIIN asserted: %d reads of the subroutine's lines, expected %d as with E clear "
          "(no fill)", inhibited, off);

    // ── Instruction cache: entries already present still hit ──────────────
    // Filled with CIIN negated, then CIIN asserted: the second call makes no
    // bus cycle for the subroutine at all.
    const Run030 ih = run030(iFillThenCiin, false);
    CHECK(reads(ih.bus, 0x21000, 0x2100C) == 3,
          "CIIN asserted after the fill: %d reads of the cached subroutine, expected 3 "
          "(the first call's fills, then hits)", reads(ih.bus, 0x21000, 0x2100C));

    // ── Data cache: a miss under CIIN is not filled ──────────────────────
    const Run030 dn = run030(dThree, false), di = run030(dThree, true);
    CHECK(reads(dn.bus, 0x20000, 0x20004) == 1,
          "data, CIIN negated: %d reads of $20000 for three MOVE.L, expected 1 (fill, hits)",
          reads(dn.bus, 0x20000, 0x20004));
    CHECK(reads(di.bus, 0x20000, 0x20004) == 3 && di.d2 == 0x12345678,
          "data, CIIN asserted: %d reads of $20000 for three MOVE.L, expected 3 (no fill); D2=%08X",
          reads(di.bus, 0x20000, 0x20004), di.d2);

    // ── Data cache: an entry already present still hits ──────────────────
    const Run030 dh = run030(dFillThenCiin, false);
    CHECK(reads(dh.bus, 0x20000, 0x20004) == 1 && dh.d2 == 0x12345678,
          "data, CIIN asserted after the fill: %d reads of $20000, expected 1 (the fill, "
          "then hits); D2=%08X", reads(dh.bus, 0x20000, 0x20004), dh.d2);

    // ── Data cache: CIIN is ignored on writes, so WA still allocates ─────
    // An aligned long word written with WA = 1 is valid in the cache: the
    // read after it makes no bus cycle although CIIN is asserted. With
    // WA = 0 the write does not allocate and the read misses (and, under
    // CIIN, is not filled either).
    const Run030 wa = run030(dWriteAlloc, true), nwa = run030(dWriteNoAlloc, true);
    CHECK(reads(wa.bus, 0x20010, 0x20014) == 0 && wa.d2 == 0xCAFEBABE && wa.at20010 == 0xCAFEBABE,
          "WA=1 under CIIN: %d reads of $20010 after the aligned MOVE.L write, expected 0 "
          "(allocated); D2=%08X, memory %08X", reads(wa.bus, 0x20010, 0x20014), wa.d2, wa.at20010);
    CHECK(reads(nwa.bus, 0x20010, 0x20014) == 1 && nwa.d2 == 0xCAFEBABE,
          "WA=0 under CIIN (control): %d reads of $20010, expected 1; D2=%08X",
          reads(nwa.bus, 0x20010, 0x20014), nwa.d2);
}

// ── 68030: the CI bit of a transparent translation register ─────────────
// Upstream PR #65 and queue patch 18. The TT registers map supervisor data ($00xxxxxx,
// FC 5, reads and writes) unchanged; their CI bit is the only thing they
// change, so the data cache is what shows them: two MOVE.L of $20000 make
// one bus read (fill, then a hit) when the access is cachable, two when it
// is cache-inhibited. No CIIN, no CDIS.
//   [B] MC68030UM-1989 § 9.7.3 (PDF p. 477): "The TTx registers operate
//       independently of the E bit in the TC register and the state of the
//       MMUDIS signal"; § 9.7.2 (p. 476): "The state of the E bit does not
//       affect the use of the transparent translation registers"; § 9.2.3
//       (p. 445): "the assertion of MMUDIS does not affect the operation of
//       the transparent translation registers" (MMUDIS is not modelled).
//       Upstream since PR #65 (5fee18c), queue patch 18 until 2026-12-15.
//   [B] § 9.3 (PDF p. 447): "If both registers match, the CI bits are ORed
//       together to generate the CIOUT signal"; § 9.2.1 (p. 443): the
//       logical address is used as the physical address "when one or both
//       of the registers match". Queue patch 18.
//   [B] § 6.1 (PDF p. 307): "Whenever the appropriate CI bit is set ...
//       CIOUT is asserted and the instruction and data caches are ignored
//       for the access"; an access is cachable only if "The CIOUT signal is
//       negated for the access".
constexpr u32 kTtData = 0x00008150;          // $00xxxxxx, E, RWM, FC 5 only
constexpr u32 kTtCi = 0x0400;                // CI
constexpr u32 kTcOn = 0x80000000u | 0xCu << 20 | 0xAu << 12 | 0xAu << 8;
constexpr u32 kTtAll = 0x00008107;           // $00xxxxxx, E, RWM, any FC
constexpr u32 kTtUser = 0x00008110;          // $00xxxxxx, E, RWM, FC 1 only
// A root pointer to a table of zeros: any table search finds an invalid
// descriptor and faults, which the run cannot survive.
constexpr u64 kCrpInvalid = u64(0x7FFF0002u) << 32 | 0x30000;

struct TtRun { int reads = 0; u32 d2 = 0; };

TtRun runTt(u32 tc, u32 tt0, u32 tt1)
{
    auto c = std::make_unique<TestCpu>();
    c->setModel(Model::M68030);
    c->put32(0x20000, 0x12345678);
    Asm a{*c, 0x1000};
    a.setCacr(CACR::ED).moveLAbsD2(0x20000).moveLAbsD2(0x20000).end();
    c->put16(kEnd, 0x60FE);
    c->put32(0, kStack); c->put32(4, 0x1000);
    c->reset();
    c->setTC(tc); c->setTT0(tt0); c->setTT1(tt1); c->setCRP(kCrpInvalid);
    std::vector<Step> steps;
    run(*c, 100000, steps);
    TtRun r;
    for (auto &s : steps) r.reads += reads(s.bus, 0x20000, 0x20004);
    r.d2 = c->getD(2);
    return r;
}

void checkTransparentCi030()
{
    // ── TC.E clear: a matching TT register still inhibits (PR #65) ───────
    struct Case { u32 tc, tt0, tt1; int reads; const char *what; };
    const Case cases[] = {
        { 0, 0, 0,                  1, "TC.E clear, no TT (control)" },
        { 0, kTtData, 0,            1, "TC.E clear, TT0 without CI" },
        { 0, kTtData | kTtCi, 0,    2, "TC.E clear, TT0 with CI" },
        { 0, 0, kTtData | kTtCi,    2, "TC.E clear, TT1 with CI" },
    // An enabled TT register that does not match: with TC.E clear the
    // address still passes unchanged, with no table search (the root
    // pointer leads to invalid descriptors).
        { kTcOn & ~0x80000000u, kTtUser | kTtCi, 0, 1,
          "TC.E clear, TT0 enabled for user data only (supervisor data passes untranslated)" },
    // ── Both registers match: the CI bits are ORed (patch 18) ────────────
    // TT0 covers every function code (the program's fetches too, so the
    // tables are never walked with E set), TT1 supervisor data only.
        { kTcOn, kTtAll, kTtData | kTtCi,  2, "TC.E set, TT0 without CI, TT1 with CI" },
        { kTcOn, kTtAll | kTtCi, kTtData,  2, "TC.E set, TT0 with CI, TT1 without CI" },
        { kTcOn, kTtAll, kTtData,          1, "TC.E set, both match, neither CI (control)" },
        { 0, kTtAll, kTtData | kTtCi,      2, "TC.E clear, TT0 without CI, TT1 with CI" },
    };
    for (const Case &k : cases) {
        const TtRun r = runTt(k.tc, k.tt0, k.tt1);
        CHECK(r.reads == k.reads && r.d2 == 0x12345678,
              "%s: %d reads of $20000 for two MOVE.L, expected %d (%s); D2=%08X", k.what,
              r.reads, k.reads, k.reads == 1 ? "fill, then a hit" : "cache-inhibited", r.d2);
    }
}

// ── 68030: bus termination, STERM and CBACK (Moira::sterm) ─────────────
// Queue patch 17. The host answers sterm() for a 32-bit port: 0 (DSACKx),
// STERM, or STERM | CBACK; the boards' answers per region are
// bus_port_board_test's (tests/bus_port_board.tsv). MMU off, no CIIN.
//   [B] MC68030UM-1989 § 6.1.3.2 (PDF p. 316): "the current cycle must be a
//       32-bit synchronous transfer (STERM must be asserted) ... The device
//       must also assert CBACK"; "The MC68030 ignores the assertion of CBACK
//       during cycles terminated with DSACKx." § 7.3.7 (p. 371): burst
//       filling "only from 32-bit ports that terminate bus cycles with" STERM
//       and assert CBACK. § 6.1.3.1 (p. 312): otherwise "the bus controller
//       transfers a single long word for the corresponding cache entry".
//   [B] § 7.2.8 (p. 344): a DSACKx cycle takes "a minimum of three clock
//       cycles"; § 7.2.10 (p. 346): STERM, "a minimum access time transfer
//       in two clock periods"; § 11.3.3 (p. 560): the timing tables assume
//       two-clock bus cycles. Moira charges a fill 2 clocks, so a
//       DSACK-terminated instruction fill from a 32-bit port costs one more.
//   [F] Cycle totals are Moira's model, not a capture. Settled by: a 68030
//       bus capture of these loops on a DSACK and on a STERM port.
// Ports (TestCpu::dsack): $00000-$3FFFF 32 bits, $40000-$7FFFF 16 bits.
constexpr int kDefault = -1, kAsync = 0, kSync = STERM, kCbackOnly = CBACK, kBurst = STERM | CBACK;
constexpr int kAnswers[] = { kDefault, kAsync, kSync, kCbackOnly, kBurst };

struct TermRun {
    std::vector<Access> bus; std::vector<u32> stermAt; u32 d2 = 0;
    int firstFill = 0;   // reads of the line [kLine, kLine + 16) by the step that first reads it
};

TermRun runTerm(void (*build)(Asm &), int answer, u32 line = 0)
{
    auto c = std::make_unique<TestCpu>();
    c->setModel(Model::M68030);
    c->stermAnswer = answer;
    for (u32 base : { 0x20000u, 0x60000u })
        for (u32 i = 0; i < 4; i++) c->put32(base + 4 * i, 0x01010101u * (i + 1));
    { Asm s{*c, 0x21000}; s.loop(3).rts(); }      // a 32-bit port
    { Asm s{*c, 0x61000}; s.loop(3).rts(); }      // a 16-bit port
    Asm a{*c, 0x1000};
    build(a);
    c->put16(kEnd, 0x60FE);
    c->put32(0, kStack); c->put32(4, 0x1000);
    c->reset();
    std::vector<Step> steps;
    run(*c, 100000, steps);
    TermRun r;
    for (auto &s : steps) {
        r.bus.insert(r.bus.end(), s.bus.begin(), s.bus.end());
        if (!r.firstFill) r.firstFill = reads(s.bus, line, line + 16);
    }
    r.stermAt = c->stermAt; r.d2 = c->getD(2);
    return r;
}

int askedIn(const std::vector<u32> &at, u32 lo, u32 hi)
{
    int n = 0;
    for (u32 a : at) n += a >= lo && a < hi;
    return n;
}

// MOVE.L of the third, then the fourth long word of a line.
void dBurst32(Asm &a) { a.setCacr(CACR::ED | CACR::DBE).moveLAbsD2(0x20008).moveLAbsD2(0x2000C).end(); }
void dBurst16(Asm &a) { a.setCacr(CACR::ED | CACR::DBE).moveLAbsD2(0x60008).moveLAbsD2(0x6000C).end(); }
void iBurst32(Asm &a) { a.setCacr(CACR::E | CACR::IBE).jsr(0x21000).end(); }
void iBurst16(Asm &a) { a.setCacr(CACR::E | CACR::IBE).jsr(0x61000).end(); }

const char *answerName(int answer)
{
    switch (answer) {
        case kDefault: return "default"; case kAsync: return "0"; case kSync: return "STERM";
        case kCbackOnly: return "CBACK"; default: return "STERM|CBACK";
    }
}

void checkTermination030()
{
    // ── The default answer is today's: every 32-bit port bursts ──────────
    {
        TestCpu c;
        c.setModel(Model::M68030);
        CHECK(c.defaultSterm(0x20000) == (STERM | CBACK) && c.defaultSterm(0x60000) == 0 &&
              c.defaultSterm(0xA0000) == 0,
              "default sterm(): %X/%X/%X for 32/16/8-bit ports, expected 3/0/0",
              c.defaultSterm(0x20000), c.defaultSterm(0x60000), c.defaultSterm(0xA0000));
    }
    for (int answer : kAnswers) {
        const bool bursts = answer == kDefault || answer == kBurst;
        // ── Data cache, 32-bit port: a burst needs STERM and CBACK ───────
        // Burst: the miss on $20008 reads the whole line (wrap-around), the
        // MOVE.L of $2000C hits. Single entry: two long reads.
        const TermRun d = runTerm(dBurst32, answer);
        CHECK(reads(d.bus, 0x20000, 0x20010, 4) == (bursts ? 4 : 2) && d.d2 == 0x04040404,
              "data, 32-bit port, sterm %s: %d long reads of the line, expected %d; D2=%08X",
              answerName(answer), reads(d.bus, 0x20000, 0x20010, 4), bursts ? 4 : 2, d.d2);
        // ── Data cache, 16-bit port: never a burst, never asked ──────────
        const TermRun d16 = runTerm(dBurst16, answer);
        CHECK(reads(d16.bus, 0x60000, 0x60010, 2) == 4 && askedIn(d16.stermAt, 0x40000, 0x80000) == 0,
              "data, 16-bit port, sterm %s: %d word reads of the line (expected 4), sterm() "
              "asked %d times there (expected 0)", answerName(answer),
              reads(d16.bus, 0x60000, 0x60010, 2), askedIn(d16.stermAt, 0x40000, 0x80000));
        // ── Instruction cache, the same rule ─────────────────────────────
        // The subroutine and its prefetch span the whole line ($21000-$2100F),
        // fetched once in either mode; a burst reads it all in the step of
        // the first miss (the JSR), a single-entry fill one long word there.
        const TermRun i = runTerm(iBurst32, answer, 0x21000);
        CHECK(reads(i.bus, 0x21000, 0x21010, 4) == 4 && i.firstFill == (bursts ? 4 : 1),
              "instruction, 32-bit port, sterm %s: %d long reads of the line (expected 4), "
              "%d by the first miss (expected %d)", answerName(answer),
              reads(i.bus, 0x21000, 0x21010, 4), i.firstFill, bursts ? 4 : 1);
        const TermRun i16 = runTerm(iBurst16, answer, 0x61000);
        CHECK(reads(i16.bus, 0x61000, 0x61010, 2) == 8 && i16.firstFill == 2 &&
              askedIn(i16.stermAt, 0x40000, 0x80000) == 0,
              "instruction, 16-bit port, sterm %s: %d word reads (expected 8), %d by the first "
              "miss (expected 2), sterm() asked %d times there (expected 0)", answerName(answer),
              reads(i16.bus, 0x61000, 0x61010, 2), i16.firstFill,
              askedIn(i16.stermAt, 0x40000, 0x80000));
    }

    // ── Fill charge: +1 only for a 68030 DSACK fill from a 32-bit port ───
    // 8 x NOP + DBF, 200 passes, five long words per pass. CACR = 0: every
    // long word is a fill (the 68020 manual loop's 32 clocks per pass, as
    // checkManualLoops holds for the 68020); CACR = E: every fetch hits (22)
    // and sterm() is never asked. A 16-bit port adds 4 per fill (52) whatever
    // the answer, and is never asked. The default reproduces today's counts.
    for (Model model : { Model::M68030, Model::M68020 }) {
        modelName = model == Model::M68030 ? "68030" : "68020";
        for (int answer : kAnswers) {
            const bool slow = model == Model::M68030 && (answer == kAsync || answer == kCbackOnly);
            int asked = 0, askedHit = 0, asked16 = 0;
            const LoopRun cold = runLoop(model, 0x4E71, 8, 0, 0x1000, answer, &asked);
            const LoopRun warm = runLoop(model, 0x4E71, 8, CACR::E, 0x1000, answer, &askedHit);
            const LoopRun narrow = runLoop(model, 0x4E71, 8, 0, 0x41000, answer, &asked16);
            CHECK(cold.warm == (slow ? 37.0 : 32.0),
                  "CACR=0, 32-bit port, sterm %s: %.2f clocks per pass, expected %d",
                  answerName(answer), cold.warm, slow ? 37 : 32);
            CHECK(warm.warm == 22.0, "cache hits, sterm %s: %.2f clocks per pass, expected 22",
                  answerName(answer), warm.warm);
            CHECK(narrow.warm == 52.0, "CACR=0, 16-bit port, sterm %s: %.2f clocks per pass, "
                  "expected 52", answerName(answer), narrow.warm);
            CHECK(askedHit == 0 && asked16 == 0 && (model == Model::M68030 || asked == 0),
                  "sterm %s: asked %d times on hits, %d on a 16-bit port, %d on the %s "
                  "(expected 0, 0, %s)", answerName(answer), askedHit, asked16, asked,
                  modelName, model == Model::M68030 ? "any" : "0");
            CHECK(model == Model::M68020 || asked > 0,
                  "sterm %s: never asked on 68030 fills from a 32-bit port", answerName(answer));
        }
    }
    modelName = "68030";
}

// ── Save state: lines, latch and cycle budget travel (MoiraCompat.h) ────
struct Writer {
    static constexpr bool loading = false;
    std::vector<u8> &buf;
    template <class... T> void operator()(T &...v) { (put(v), ...); }
    template <class T> void put(T &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        auto p = reinterpret_cast<const u8 *>(&v); buf.insert(buf.end(), p, p + sizeof v);
    }
};
struct Reader {
    static constexpr bool loading = true;
    const std::vector<u8> &buf; size_t pos = 0;
    template <class... T> void operator()(T &...v) { (get(v), ...); }
    template <class T> void get(T &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        std::memcpy(&v, buf.data() + pos, sizeof v); pos += sizeof v;
    }
};

// Runs k steps, saves, restores into a fresh core holding a copy of the
// memory and finishes there. `dropCache` clears the restored lines first.
std::vector<Step> splitRun(Model model, const Program &p, int k, bool dropCache)
{
    auto a = std::make_unique<TestCpu>();
    boot(*a, model, p);
    std::vector<Step> out;
    run(*a, k, out);
    std::vector<u8> state;
    Writer w{state}; a->pomVisitState(w);
    auto b = std::make_unique<TestCpu>();
    b->setModel(model);
    b->mem = a->mem;
    Reader r{state}; b->pomVisitState(r);
    if (r.pos != state.size()) { std::printf("  FAIL save state: %zu of %zu bytes read\n", r.pos, state.size()); failures++; }
    if (dropCache) b->dropCache();
    run(*b, 100000, out);
    return out;
}

void checkSaveState(Model model)
{
    for (auto &p : kPrograms) {
        const Trace whole = execute(model, p);
        const int n = int(whole.steps.size());
        for (int k : { n / 3, n / 2, (2 * n) / 3 })
            CHECK(splitRun(model, p, k, false) == whole.steps,
                  "save state: %s split at %d of %d differs", p.name, k, n);
    }
    // Control: the round trip is not vacuous. Split self-modifying in call 2
    // (stale line cached, memory already patched) and drop the restored
    // lines: the fresh fetch sees ADDQ #2 and D1 ends elsewhere.
    const Program &sm = prog("self-modifying");
    const Trace whole = execute(model, sm);
    size_t k = 0, seen = 0;
    for (; k < whole.steps.size(); k++) {
        if (seen < whole.marks.size() && whole.steps[k].pc == whole.marks[seen]) seen++;
        if (seen == 2 && whole.steps[k].pc == 0x2002) break;   // call 2, first ADDQ
    }
    const auto dropped = splitRun(model, sm, int(k), true);
    CHECK(!dropped.empty() && dropped.back().d1 != whole.d1,
          "save-state control: dropping the restored lines changed nothing (D1=%X)",
          whole.d1);
}

// ── /CDIS: the cache disable input (68020 i-cache, 68030 both caches) ──
// Queue patch 16 (Moira::setCDIS). MMU off, no CIIN; the program drives the
// pin through kCdisSwitch, or the host asserts it before the run.
//   [B] MC68030UM-1989 § 6.1 (PDF p. 305): "The assertion of CDIS disables
//       the caches, regardless of the state of the enable bits in CACR";
//       (p. 307) an access is cachable only if "the CDIS signal is negated".
//   [B] MC68030UM-1989 § 5.11.1 (PDF p. 301): "CDIS does not flush the data
//       and instruction caches; entries remain unaltered, and become
//       available again when CDIS is negated."
//   [B] MC68020UM-1992 § 4.3 (PDF p. 47): "The assertion of CDIS disables
//       the cache, regardless of the state of the E-bit in the CACR";
//       § 3.10 (p. 43): "CDIS does not flush the instruction cache; entries
//       remain unaltered and become available again when CDIS is negated."
struct CdisRun { std::vector<Access> bus; u32 d2 = 0; u32 cacr = 0; bool pin = false; };

CdisRun runCdis(Model model, void (*build)(Asm &), bool cdisFromStart)
{
    auto c = std::make_unique<TestCpu>();
    c->setModel(model);
    c->put32(0x20000, 0x12345678);
    { Asm s{*c, 0x21000}; s.loop(3).rts(); }
    Asm a{*c, 0x1000};
    build(a);
    c->put16(kEnd, 0x60FE);
    c->put32(0, kStack); c->put32(4, 0x1000);
    c->reset();
    c->setCDIS(cdisFromStart);
    std::vector<Step> steps;
    run(*c, 100000, steps);
    CdisRun r;
    for (auto &s : steps) r.bus.insert(r.bus.end(), s.bus.begin(), s.bus.end());
    r.d2 = c->getD(2); r.cacr = c->getCACR(); r.pin = c->getCDIS();
    return r;
}

void cdisCall(Asm &a)     { a.setCacr(CACR::E).jsr(0x21000).end(); }
void cdisCallOff(Asm &a)  { a.setCacr(0).jsr(0x21000).end(); }
// Fill (pin negated) | call under the pin | call after negation.
void cdisPulse(Asm &a)
{
    a.setCacr(CACR::E).jsr(0x21000).moveB1Abs(TestCpu::kCdisSwitch).jsr(0x21000)
     .moveB0Abs(TestCpu::kCdisSwitch).jsr(0x21000).end();
}
void cdisData(Asm &a)     { a.setCacr(CACR::ED).moveLAbsD2(0x20000).moveLAbsD2(0x20000).moveLAbsD2(0x20000).end(); }
// Fill (pin negated) | two reads under the pin | one read after negation.
void cdisDataPulse(Asm &a)
{
    a.setCacr(CACR::ED).moveLAbsD2(0x20000).moveB1Abs(TestCpu::kCdisSwitch)
     .moveLAbsD2(0x20000).moveLAbsD2(0x20000).moveB0Abs(TestCpu::kCdisSwitch)
     .moveLAbsD2(0x20000).end();
}

void checkCdis(Model model)
{
    // ── The pin's default, and the CACR it leaves alone ──────────────────
    {
        TestCpu c;
        c.setModel(model);
        CHECK(!c.getCDIS(), "CDIS: asserted in the power-up state");
    }
    const CdisRun on = runCdis(model, cdisCall, true);
    CHECK(on.pin && on.cacr == CACR::E,
          "CDIS asserted: pin %d, CACR %X, expected the pin kept and CACR = E", on.pin, on.cacr);

    // ── Instruction cache: no hit, no fill ───────────────────────────────
    const int filled = reads(runCdis(model, cdisCall, false).bus, 0x21000, 0x2100C);
    const int off = reads(runCdis(model, cdisCallOff, false).bus, 0x21000, 0x2100C);
    const int disabled = reads(on.bus, 0x21000, 0x2100C);
    CHECK(filled == 3, "CDIS negated: %d reads of the subroutine's lines, expected 3 fills", filled);
    CHECK(off > filled && disabled == off,
          "CDIS asserted with E set: %d reads of the subroutine's lines, expected %d as "
          "with E clear (no hit, no fill)", disabled, off);

    // ── Instruction cache: entries survive and serve again ───────────────
    // First call fills (3 reads), the second under the pin reads as a call
    // with E clear, the third after negation makes no read at all: the
    // entries filled before the pin are served again.
    const int pulse = reads(runCdis(model, cdisPulse, false).bus, 0x21000, 0x2100C);
    CHECK(pulse == filled + off,
          "CDIS pulse: %d reads of the subroutine's lines, expected %d (fill %d, "
          "disabled call %d, then hits)", pulse, filled + off, filled, off);

    // ── Save state: the pin travels, and still disables after the load ───
    for (bool pin : { false, true }) {
        auto a = std::make_unique<TestCpu>();
        a->setModel(model);
        a->reset();
        a->setCDIS(pin);
        std::vector<u8> state;
        Writer w{state}; a->pomVisitState(w);
        auto b = std::make_unique<TestCpu>();
        b->setModel(model);
        Reader r{state}; b->pomVisitState(r);
        CHECK(r.pos == state.size() && b->getCDIS() == pin,
              "CDIS save state: pin %d restored as %d (%zu of %zu bytes)",
              pin, b->getCDIS(), r.pos, state.size());
        b->reset();
        CHECK(b->getCDIS() == pin, "CDIS: reset() changed the pin (%d -> %d)", pin, b->getCDIS());
    }

    if (model != Model::M68030) return;

    // ── Data cache (68030): no hit, no fill ──────────────────────────────
    const CdisRun dn = runCdis(model, cdisData, false), dd = runCdis(model, cdisData, true);
    CHECK(reads(dn.bus, 0x20000, 0x20004) == 1,
          "data, CDIS negated: %d reads of $20000 for three MOVE.L, expected 1",
          reads(dn.bus, 0x20000, 0x20004));
    CHECK(reads(dd.bus, 0x20000, 0x20004) == 3 && dd.d2 == 0x12345678,
          "data, CDIS asserted: %d reads of $20000 for three MOVE.L, expected 3 (no hit, "
          "no fill); D2=%08X", reads(dd.bus, 0x20000, 0x20004), dd.d2);

    // ── Data cache (68030): the entry survives and serves again ──────────
    const CdisRun dp = runCdis(model, cdisDataPulse, false);
    CHECK(reads(dp.bus, 0x20000, 0x20004) == 3 && dp.d2 == 0x12345678,
          "data, CDIS pulse: %d reads of $20000, expected 3 (fill, two under the pin, "
          "then a hit); D2=%08X", reads(dp.bus, 0x20000, 0x20004), dp.d2);
}

// --dump: every program's trace, for comparing cores (icache_compare).
void dump()
{
    for (Model m : { Model::M68020, Model::M68EC020 }) {
        for (auto &p : kPrograms) {
            const Trace t = execute(m, p);
            std::printf("=== %s %s: %zu instructions, %lld cycles, D1=%X\n",
                        m == Model::M68020 ? "68020" : "68EC020", p.name,
                        t.steps.size(), (long long)t.cycles, t.d1);
            for (auto &s : t.steps) {
                std::printf("%06X -> %lld\n", s.pc, (long long)s.clock);
                for (auto &a : s.bus)
                    std::printf("  %c%d %06X =%08X @%lld\n", a.write ? 'W' : 'R', a.size * 8,
                                a.addr, a.value, (long long)a.clock);
            }
        }
    }
}

} // namespace

int main(int argc, char **argv)
{
    if (argc > 1 && !std::strcmp(argv[1], "--dump")) { dump(); return 0; }
    if (!MOIRA_EMULATE_ICACHE) {
        std::printf("[icache020_test] FAIL: built with MOIRA_EMULATE_ICACHE false; "
                    "link moira_upstream_config\n");
        return 1;
    }
    const std::pair<Model, const char *> models[] = {
        { Model::M68020, "68020" }, { Model::M68EC020, "68EC020" } };
    for (auto [m, name] : models) {
        modelName = name;
        checkModel(m);
        checkManualLoops(m);
        checkSaveState(m);
        checkCdis(m);
    }
    modelName = "68040";
    checkExpiredDbcc040();
    modelName = "68030";
    checkCiin030();
    checkTransparentCi030();
    checkCdis(Model::M68030);
    checkTermination030();
    if (failures) {
        std::printf("[icache020_test] FAIL: %d check(s)\n", failures);
        return 1;
    }
    std::printf("[icache020_test] OK: 68020/EC020 i-cache hit/miss, port split, "
                "E/F/CE/C, FC2 tag, stale code, cycles, save state, CDIS; 68030 CIIN, TT CI, "
                "CDIS, STERM/CBACK\n");
    return 0;
}
