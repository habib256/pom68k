// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── What the ROM and the System leave cachable, measured at the Finder ──
// POM68K_TEST_CIMAP=<profile slug> makes a 68030 boot etalon, once its own
// Finder verdict is in, read the MMU state the ROM and the System set up —
// TC, CRP, SRP, TT0, TT1 and CACR — and resolve every logical page of the
// 4 GB space for supervisor and user data reads into what the board
// decodes there: RAM, ROM, I/O (the device registers), video and slot space,
// each reached through the tables, a transparent translation or the MMU
// being off, and each cache-inhibited or not. The DaynaBootProbe.h /
// AgentBootProbe.h pattern: unset, the etalon is exactly the gate it was.
//
// Why: on every 68030 board whose schematic was read, CIIN is a pull-up
// that nothing drives (docs/CACHE_BUS_030.md § 2, ciin_board_test), so the
// MMU's CI bit is the ONLY thing that keeps a device register out of the
// 68030 data cache. The template tables that set it could not be extracted
// from the ROM images (note § 4.3); this probe reads the result instead.
//
// Three verdicts, all required:
//   1. the observed table equals the pin below for that profile and
//      addressing mode — the [C] contract of that ROM and System (an
//      emulator observation of what the guest code builds, not hardware);
//   2. the invariant: while CACR.ED is set, no page that reaches the I/O
//      space is cachable. A machine that breaks it is a FINDING, kept here
//      as a documented expectation (`ioCachable`), never hidden by
//      asserting CIIN over a range;
//   3. coherence: VIA1 T1C-L, a free-running counter, read twice through
//      the data cache path (Moira's DCache::read, then the bus when the
//      cache declines) with machine time between, gives two values.
//
// POM68K_TEST_CIMAP_MODE=24|32 sets PRAM $8A bits 0 and 2 before the boot
// ([C] mac-rom f40a647e Internal/Asm/InternalOnlyEqu.a:183-190: MMPRAMloc
// $8A, bit 0 MMStartMode "n=0 for 24 bit, n=1 for 32 bit", bit 2 MMSysheap)
// and requires the System to come up in that mode (MMU32Bit $0CB2).
//
// Semantics are the manual's, not the core's, where they differ:
//   [B] MC68030UM-1989 § 9.7.3 (PDF p. 477): "The TTx registers operate
//       independently of the E bit in the TC register";
//   [B] § 9.3 (PDF p. 447): "If both registers match, the CI bits are ORed
//       together to generate the CIOUT signal".
// Dirk's MMU030 (Moira::translate returns before the TT test when TC.E is
// clear; MMU030::translate takes the first matching register's CI) would
// differ only for a state where E is clear with a TT enabled, or where both
// TTs match with different CI. The probe reports such a state as a core
// divergence; none of the pinned machines reaches one.

#pragma once
#include "MachineCatalog.h"
#include "Mmu030Walk.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace cimap {

inline const char* slug() {
    const char* v = std::getenv("POM68K_TEST_CIMAP");
    return v && *v ? v : nullptr;
}
inline bool enabled() { return slug() != nullptr; }
// 0 = whatever the board's PRAM gives, 24 or 32 = forced through PRAM $8A.
inline int requestedMode() {
    const char* v = std::getenv("POM68K_TEST_CIMAP_MODE");
    return v ? std::atoi(v) : 0;
}

inline const pom68k::MachineProfile* profile() {
    if (!enabled()) return nullptr;
    for (const auto& p : pom68k::kMachineProfiles)
        if (std::string_view(p.slug) == slug()) return &p;
    return nullptr;
}

// Before the boot, after the board's PRAM defaults are in place. False = the
// board offers no PRAM write here; the etalon must fail (the leg was
// registered for a board that cannot take it).
template <class M>
bool prepare(M& mem) {
    const int mode = requestedMode();
    if (!enabled() || mode == 0) return true;
    if (mode != 24 && mode != 32) {
        std::printf("[cimap] FAIL: POM68K_TEST_CIMAP_MODE=%d (24 or 32)\n", mode);
        return false;
    }
    auto edit = [mode](uint8_t v) {
        return uint8_t(mode == 32 ? (v | 0x05) : (v & ~0x05));
    };
    if constexpr (requires { mem.setPramByte(0x8A, uint8_t(0)); mem.pramByte(0x8A); }) {
        mem.setPramByte(0x8A, edit(mem.pramByte(0x8A)));
        std::printf("[cimap] PRAM $8A := $%02X (%d-bit requested)\n", mem.pramByte(0x8A), mode);
        return true;
    } else if constexpr (requires { mem.rtc().setXpram(uint8_t(0x8A), uint8_t(0)); mem.rtc().xpram(uint8_t(0x8A)); }) {
        mem.rtc().setXpram(0x8A, edit(mem.rtc().xpram(0x8A)));
        std::printf("[cimap] XPRAM $8A := $%02X (%d-bit requested)\n", mem.rtc().xpram(0x8A), mode);
        return true;
    } else {
        std::printf("[cimap] FAIL: this board offers no PRAM write for a %d-bit leg\n", mode);
        return false;
    }
}

// ── What the board decodes at a physical address ───────────────────────
enum Cls { Ram, Rom, Io, Video, Slot, kClasses };
inline constexpr const char* kClassName[kClasses] = { "ram", "rom", "io", "video", "slot" };

// The decode of each memory class (src/*Memory.cpp read8), reduced to the
// five classes. The GMFH 32-bit map ($0 RAM, $4 ROM, $5 I/O, $6-$F slots) for
// every board but the V8, which sees A31 and A23-A0 only (V8Memory.cpp
// read8: addrMask_ 0x80FFFFFF), so I/O answers wherever A23-A20 = $F.
inline Cls classify(const pom68k::MachineProfile& p, uint32_t a) {
    using pom68k::PlatformKind;
    if (p.platform == PlatformKind::V8) {
        if (a & 0x80000000u) return Slot;                    // PDS $E
        const uint32_t low = a & 0x00FFFFFFu;
        if (low < 0x00A00000u) return Ram;
        if (low < 0x00B00000u) return Rom;
        if (low < 0x00F00000u) return Slot;                   // open bus, no card
        if (low >= 0x00F40000u && low < 0x00FC0000u) return Video;
        return Io;
    }
    if (a < 0x40000000u) return Ram;                          // RBV video is RAM bank A
    if (a < 0x50000000u) return Rom;
    if (a < 0x60000000u) return Io;
    const std::string_view s = p.slug;
    switch (p.platform) {
        case PlatformKind::Glue:
            if (s == "se30") return (a >> 24) == 0xFE ? Video : Slot;
            [[fallthrough]];
        case PlatformKind::Oss:                               // Toby in slot 9
            return ((a >> 24) == 0xF9 || (a >> 28) == 0x9) ? Video : Slot;
        case PlatformKind::Sonora: case PlatformKind::Vasp: case PlatformKind::Msc:
            return (a >> 28) == 0x6 ? Video : Slot;
        case PlatformKind::Jaws:
            return (a >= 0xFEE00000u && a < 0xFEE10000u) ? Video : Slot;
        case PlatformKind::Niagra: case PlatformKind::Pangola:
            return ((a >> 28) == 0x6 || (a >> 24) == 0xFC || (a >> 24) == 0xFE) ? Video : Slot;
        default:
            return Slot;
    }
}

// ── One logical page, resolved for a data read ─────────────────────────
struct Page { bool mapped = false; uint32_t phys = 0; bool ci = false; char via = '-'; };

struct Regs { uint32_t tc, tt0, tt1, cacr; uint64_t crp, srp; };

inline bool ttMatch(uint32_t tt, uint32_t addr, uint8_t fc) {
    if (!(tt & 0x8000u)) return false;                          // E
    const uint32_t base = tt >> 24, mask = (tt >> 16) & 0xFF;
    if (((addr >> 24) | mask) != (base | mask)) return false;
    const uint32_t fcb = (tt >> 4) & 7, fcm = tt & 7;
    if ((fc | fcm) != (fcb | fcm)) return false;
    const bool rwm = tt & 0x100, rw = tt & 0x200;               // a read: R/W = 1
    return rwm || rw;
}

struct Run { uint32_t log, phys; uint64_t len; };
// Contiguous in both spaces: one more page extends the last run.
inline void extend(std::vector<Run>& v, uint32_t log, uint32_t phys, uint32_t page) {
    if (!v.empty() && v.back().log + v.back().len == log && v.back().phys + v.back().len == phys)
        v.back().len += page;
    else v.push_back({log, phys, page});
}
struct ClassStat {
    long pages = 0, ci = 0; bool viaT = false, viaX = false, viaI = false;
    std::vector<Run> ciRuns, cachableRuns;    // the first runs of each state
};

struct Leg {
    uint8_t fc;
    ClassStat cls[kClasses];
    // Runs of logical pages that reach I/O cachable.
    std::vector<Run> ioCachable;
    long coreDivergent = 0;   // pages where Dirk's TT reading would differ
    std::string pin() const {
        std::string s;
        for (int c = 0; c < kClasses; c++) {
            const ClassStat& k = cls[c];
            s += kClassName[c];
            s += ':';
            if (!k.pages) { s += "- "; continue; }
            if (k.viaT) s += 'T';
            if (k.viaX) s += 'X';
            if (k.viaI) s += 'I';
            s += k.ci == 0 ? 'c' : k.ci == k.pages ? 'C' : 'm';
            s += ' ';
        }
        if (!s.empty()) s.pop_back();
        return s;
    }
};

template <class Read32>
Leg resolve(const pom68k::MachineProfile& p, const Regs& r, uint8_t fc, Read32&& read32) {
    Leg leg{fc, {}, {}, 0};
    const bool enabled = r.tc & 0x80000000u;
    const unsigned ps = (r.tc >> 20) & 15, is = (r.tc >> 16) & 15;
    const uint32_t page = enabled ? (1u << ps) : 0x1000u;
    // The table result repeats every 2^(32-IS) bytes: with IS >= 8 one 16 MB
    // block's walk serves them all (24-bit mode: IS = 8).
    const bool foldBlocks = enabled && is >= 8;
    std::vector<Page> block0;
    auto walk = [&](uint32_t log) {
        Page pg;
        if (!enabled) { pg.mapped = true; pg.phys = log; pg.via = 'I'; return pg; }
        uint32_t phys = 0, descrAddr = 0; bool ci = false; uint16_t status = 0; int descrNum = 0;
        pom68k::mmu030::tableWalk<false>(r.tc, r.crp, r.srp, log, fc, false, 0,
            read32, [](uint32_t, uint32_t) {}, phys, ci, status, descrAddr, descrNum);
        if (status & (0x0400 | 0x2000)) return pg;              // I, S: no read here
        pg.mapped = true; pg.phys = phys; pg.ci = ci; pg.via = 'T';
        return pg;
    };
    for (uint64_t b = 0; b < 256; b++) {
        const uint32_t blk = uint32_t(b << 24);
        const bool t0 = ttMatch(r.tt0, blk, fc), t1 = ttMatch(r.tt1, blk, fc);
        const bool tt = t0 || t1;
        const bool ttCi = (t0 && (r.tt0 & 0x400)) || (t1 && (r.tt1 & 0x400));
        if (tt) {
            const bool firstCi = t0 ? (r.tt0 & 0x400) != 0 : (r.tt1 & 0x400) != 0;
            const long n = long((uint64_t(1) << 24) / page);
            if (!enabled || firstCi != ttCi) leg.coreDivergent += n;
        }
        if (foldBlocks && !tt && block0.empty()) {
            block0.reserve(size_t((uint64_t(1) << 24) / page));
            for (uint64_t o = 0; o < (uint64_t(1) << 24); o += page) block0.push_back(walk(uint32_t(o)));
        }
        size_t i = 0;
        for (uint64_t o = 0; o < (uint64_t(1) << 24); o += page, i++) {
            const uint32_t log = blk | uint32_t(o);
            Page pg;
            if (tt) { pg.mapped = true; pg.phys = log; pg.ci = ttCi; pg.via = 'X'; }
            else if (foldBlocks) pg = block0[i];
            else pg = walk(log);
            if (!pg.mapped) continue;
            const Cls c = classify(p, pg.phys);
            ClassStat& k = leg.cls[c];
            k.pages++;
            if (pg.ci) k.ci++;
            if (pg.via == 'T') k.viaT = true;
            if (pg.via == 'X') k.viaX = true;
            if (pg.via == 'I') k.viaI = true;
            auto& runs = pg.ci ? k.ciRuns : k.cachableRuns;
            if (runs.size() < 16 || (runs.back().log + runs.back().len == log &&
                                     runs.back().phys + runs.back().len == pg.phys))
                extend(runs, log, pg.phys, page);
            if (c == Io && !pg.ci) extend(leg.ioCachable, log, pg.phys, page);
        }
    }
    return leg;
}

// ── The pins: [C] what each ROM + System builds, observed in POM68K ─────
// Key: profile slug and the addressing mode the System came up in. `regs`
// pins TC, TT0 and TT1; `sup`/`user` the class table for supervisor (FC 5)
// and user (FC 1) data reads (kSame: as supervisor): per class, the ways it
// is reached (T tables, X transparent translation, I MMU off), then c (no
// page CI), C (every page CI) or m (mixed); "-" not reachable. `ioCachable`
// would record a machine that leaves I/O cachable with the data cache on
// (a finding, docs/CACHE_BUS_030.md § 4.3); none does. Measured 2026-12-03
// on the boot etalons' own media (ROM checksum, System version below).
inline constexpr const char* kSame = nullptr;
struct Pin {
    const char* slug; int mode; const char* regs; const char* sup; const char* user;
    bool ioCachable;
};
inline constexpr Pin kPins[] = {
    // ── The mode each board's own PRAM gives ──
    // iifx: ROM 4147DD77, System 7.5
    { "iifx", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // lcii: ROM 35C28F5F, System 7.5.5
    { "lcii", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tm rom:Tc io:TC video:TC slot:Tm",
      kSame, false },
    // classic2: ROM 3193670E (header $31936688 after the V8Memory patch), System 7.5
    { "classic2", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tm rom:Tm io:TC video:TC slot:Tc",
      kSame, false },
    // iisi: ROM 36B7FB6C, System 7.5
    { "iisi", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // iici: ROM 368CADFE, System 7.5
    { "iici", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // cclassic: ROM ECD99DC0, System 7.5
    { "cclassic", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:Tm",
      kSame, false },
    // lc3: ROM ECBBC41C, System 7.5.3
    { "lc3", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // mactv: ROM EAF1678D, System 7.5
    { "mactv", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:Tm",
      kSame, false },
    // lc3plus: ROM ECBBC41C, System 7.5.3
    { "lc3plus", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // lc520: ROM EDE66CBD, System 7.5.3
    { "lc520", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // se30: ROM 97221136, System 6.0.7
    { "se30", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // lc550: ROM EDE66CBD, System 7.5
    { "lc550", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // cclassic2: ROM EDE66CBD, System 7.5
    { "cclassic2", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // duo230: ROM ECFA989B, System 7.5.5
    { "duo230", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // iivx: ROM 4957EB49, System 7.5
    { "iivx", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // iix: ROM 97221136, System 6.0.7
    { "iix", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // iicx: ROM 97221136, System 6.0.7
    { "iicx", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // duo210: ROM ECFA989B, System 7.5.5
    { "duo210", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // iivi: ROM 4957EB49, System 7.5
    { "iivi", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // duo250: ROM ECFA989B, System 7.5.5
    { "duo250", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // duo270c: ROM 0024D346, System 7.5.5
    { "duo270c", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // pb140: ROM 420DBFF3, System 7.5.5
    { "pb140", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:-",
      kSame, false },
    // pb145: ROM 420DBFF3, System 7.5.5
    { "pb145", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:-",
      kSame, false },
    // pb145b: ROM 420DBFF3, System 7.5.5
    { "pb145b", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:-",
      kSame, false },
    // pb170: ROM 420DBFF3, System 7.5.5
    { "pb170", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:-",
      kSame, false },
    // pb150: ROM FDA22562, System 7.5.5
    { "pb150", 32, "TC=80D07750 TT0=600F8507 TT1=807F8507",
      "ram:Tc rom:Tc io:TC video:XC slot:XC",
      kSame, false },
    // pb160: ROM E33B2724, System 7.5.5
    { "pb160", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb165: ROM E33B2724, System 7.5.5
    { "pb165", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb180: ROM E33B2724, System 7.5.5
    { "pb180", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb165c: ROM E33B2724, System 7.5.5
    { "pb165c", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb180c: ROM E33B2724, System 7.5.5
    { "pb180c", 24, "TC=80D86500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // ── The other mode, forced through PRAM $8A (POM68K_TEST_CIMAP_MODE) ──
    // iifx: ROM 4147DD77, System 7.5, mode forced through PRAM $8A
    { "iifx", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb140: ROM 420DBFF3, System 7.5.5, mode forced through PRAM $8A
    { "pb140", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:TC",
      kSame, false },
    // lcii: ROM 35C28F5F, System 7.5.5, mode forced through PRAM $8A
    { "lcii", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tm rom:Tm io:TC video:TC slot:Tm",
      kSame, false },
    // iisi: ROM 36B7FB6C, System 7.5, mode forced through PRAM $8A
    { "iisi", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // iici: ROM 368CADFE, System 7.5, mode forced through PRAM $8A
    { "iici", 24, "TC=80F84500 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:- slot:TC",
      kSame, false },
    // classic2: ROM 3193670E (header $31936688 after the V8Memory patch), System 7.5, mode forced through PRAM $8A
    { "classic2", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tm rom:Tc io:TC video:- slot:Tc",
      kSame, false },
    // cclassic: ROM ECD99DC0, System 7.5, mode forced through PRAM $8A
    { "cclassic", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tm rom:Tm io:TC video:TC slot:Tm",
      kSame, false },
    // lc3: ROM ECBBC41C, System 7.5.3, mode forced through PRAM $8A
    { "lc3", 32, "TC=80D07750 TT0=600F8507 TT1=807F8507",
      "ram:Tc rom:Tc io:TC video:XC slot:XC",
      kSame, false },
    // mactv: ROM EAF1678D, System 7.5, mode forced through PRAM $8A
    { "mactv", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tm rom:Tm io:TC video:TC slot:Tm",
      kSame, false },
    // lc520: ROM EDE66CBD, System 7.5.3, mode forced through PRAM $8A
    { "lc520", 32, "TC=80D07750 TT0=600F8507 TT1=807F8507",
      "ram:Tc rom:Tc io:TC video:XC slot:XC",
      kSame, false },
    // lc3plus: ROM ECBBC41C, System 7.5.3, mode forced through PRAM $8A
    { "lc3plus", 32, "TC=80D07750 TT0=600F8507 TT1=807F8507",
      "ram:Tc rom:Tc io:TC video:XC slot:XC",
      kSame, false },
    // lc550: ROM EDE66CBD, System 7.5, mode forced through PRAM $8A
    { "lc550", 32, "TC=80D07750 TT0=600F8507 TT1=807F8507",
      "ram:Tc rom:Tc io:TC video:XC slot:XC",
      kSame, false },
    // cclassic2: ROM EDE66CBD, System 7.5, mode forced through PRAM $8A
    { "cclassic2", 32, "TC=80D07750 TT0=600F8507 TT1=807F8507",
      "ram:Tc rom:Tc io:TC video:XC slot:XC",
      kSame, false },
    // pb145: ROM 420DBFF3, System 7.5.5, mode forced through PRAM $8A
    { "pb145", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:TC",
      kSame, false },
    // pb145b: ROM 420DBFF3, System 7.5.5, mode forced through PRAM $8A
    { "pb145b", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:TC",
      kSame, false },
    // pb170: ROM 420DBFF3, System 7.5.5, mode forced through PRAM $8A
    { "pb170", 32, "TC=80F05750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:Tc slot:TC",
      kSame, false },
    // iivi: ROM 4957EB49, System 7.5, mode forced through PRAM $8A
    { "iivi", 32, "TC=80D07750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb160: ROM E33B2724, System 7.5.5, mode forced through PRAM $8A
    { "pb160", 32, "TC=80D07750 TT0=600F8507 TT1=00000000",
      "ram:Tc rom:Tm io:TC video:TXC slot:TC",
      kSame, false },
    // pb165: ROM E33B2724, System 7.5.5, mode forced through PRAM $8A
    { "pb165", 32, "TC=80D07750 TT0=600F8507 TT1=00000000",
      "ram:Tc rom:Tm io:TC video:TXC slot:TC",
      kSame, false },
    // iivx: ROM 4957EB49, System 7.5, mode forced through PRAM $8A
    { "iivx", 32, "TC=80D07750 TT0=00000000 TT1=00000000",
      "ram:Tc rom:Tc io:TC video:TC slot:TC",
      kSame, false },
    // pb180: ROM E33B2724, System 7.5.5, mode forced through PRAM $8A
    { "pb180", 32, "TC=80D07750 TT0=600F8507 TT1=00000000",
      "ram:Tc rom:Tm io:TC video:TXC slot:TC",
      kSame, false },
    // pb165c: ROM E33B2724, System 7.5.5, mode forced through PRAM $8A
    { "pb165c", 32, "TC=80D07750 TT0=600F8507 TT1=00000000",
      "ram:Tc rom:Tm io:TC video:TXC slot:TC",
      kSame, false },
    // pb180c: ROM E33B2724, System 7.5.5, mode forced through PRAM $8A
    { "pb180c", 32, "TC=80D07750 TT0=600F8507 TT1=00000000",
      "ram:Tc rom:Tm io:TC video:TXC slot:TC",
      kSame, false },
};

inline const Pin* findPin(const char* s, int mode) {
    for (const Pin& p : kPins)
        if (p.slug && std::string_view(p.slug) == s && p.mode == mode) return &p;
    return nullptr;
}

// ── The check, at the end of the etalon ────────────────────────────────
template <class M, class C>
bool check(M& mem, C& cpu, long long frameCycles, bool ok) {
    if (!enabled()) return ok;
    const pom68k::MachineProfile* prof = profile();
    if (!prof) { std::printf("[cimap] FAIL: unknown profile %s\n", slug()); return false; }
    if (!ok) { std::printf("[cimap] not measured: the boot verdict failed\n"); return false; }

    auto peek32 = [&](uint32_t a) {
        return uint32_t(mem.peek8(a)) << 24 | uint32_t(mem.peek8(a + 1)) << 16 |
               uint32_t(mem.peek8(a + 2)) << 8 | mem.peek8(a + 3);
    };
    auto logical8 = [&](uint32_t la) -> int {
        uint32_t phys = la;
        if ((cpu.getTC() & 0x80000000u) && !cpu.debugTranslate(la, true, phys)) return -1;
        return mem.peek8(phys);
    };

    // CACR over two seconds of Finder idle: the System rewrites it (an
    // SE/30 under System 7.0 writes $2109 22 times a frame, CHANGELOG
    // 2026-11-12), so one sample could miss ED.
    bool edSeen = false; uint32_t cacrOr = 0, cacrAnd = 0xFFFFFFFFu;
    for (int f = 0; f < 120 && !cpu.isHalted(); f++) {
        cpu.runCycles(frameCycles);
        const uint32_t v = cpu.getCACR();
        cacrOr |= v; cacrAnd &= v;
        edSeen |= (v & 0x100) != 0;
    }
    const Regs r{ cpu.getTC(), cpu.getTT0(), cpu.getTT1(), cpu.getCACR(), cpu.getCRP(), cpu.getSRP() };
    const int mmu32 = logical8(0x0CB2);
    const int mode = mmu32 < 0 ? 0 : (mmu32 ? 32 : 24);
    const int sv = logical8(0x015A), sv2 = logical8(0x015B);
    // The ROM's checksum, its first long word ([C] the image header).
    const uint32_t romSum = peek32(prof->platform == pom68k::PlatformKind::V8 ? 0x00A00000u : 0x40000000u);
    std::printf("[cimap] %s: ROM %08X (catalogue %s), SysVersion $%02X%02X, MMU32Bit %d -> %d-bit\n",
                prof->slug, romSum, prof->romCrc32 ? prof->romCrc32 : "-", sv & 0xFF, sv2 & 0xFF,
                mmu32, mode);
    std::printf("[cimap] TC=$%08X CRP=$%016llX SRP=$%016llX TT0=$%08X TT1=$%08X\n",
                r.tc, (unsigned long long)r.crp, (unsigned long long)r.srp, r.tt0, r.tt1);
    std::printf("[cimap] CACR over 120 frames: OR $%04X AND $%04X (ED %s)\n",
                cacrOr, cacrAnd, edSeen ? "seen set" : "never set");

    bool pass = true;
    if (requestedMode() && requestedMode() != mode) {
        std::printf("[cimap] FAIL: %d-bit requested through PRAM, the System runs %d-bit\n",
                    requestedMode(), mode);
        pass = false;
    }

    Leg legs[2] = { resolve(*prof, r, 5, peek32), resolve(*prof, r, 1, peek32) };
    for (const Leg& leg : legs) {
        std::printf("[cimap] FC%u  class   pages     CI     via\n", leg.fc);
        for (int c = 0; c < kClasses; c++) {
            const ClassStat& k = leg.cls[c];
            std::printf("[cimap]      %-6s %8ld %8ld   %s%s%s\n", kClassName[c], k.pages, k.ci,
                        k.viaT ? "tables " : "", k.viaX ? "TT " : "", k.viaI ? "MMU-off" : "");
            // The minority state of a mixed class, by its first runs.
            if (k.ci && k.ci != k.pages) {
                const bool ciMinor = k.ci * 2 <= k.pages;
                const auto& runs = ciMinor ? k.ciRuns : k.cachableRuns;
                for (size_t i = 0; i < runs.size() && i < 6; i++)
                    std::printf("[cimap]        %s logical $%08X-$%08llX -> physical $%08X\n",
                                ciMinor ? "CI      " : "cachable", runs[i].log,
                                (unsigned long long)(runs[i].log + runs[i].len - 1), runs[i].phys);
            }
        }
        for (size_t i = 0; i < leg.ioCachable.size() && i < 8; i++) {
            const auto& run = leg.ioCachable[i];
            std::printf("[cimap]      I/O cachable: logical $%08X-$%08llX -> physical $%08X\n",
                        run.log, (unsigned long long)(run.log + run.len - 1), run.phys);
        }
        if (leg.coreDivergent)
            std::printf("[cimap]      %ld pages where Dirk's TT reading differs from the manual\n",
                        leg.coreDivergent);
    }
    char regs[64];
    std::snprintf(regs, sizeof regs, "TC=%08X TT0=%08X TT1=%08X", r.tc, r.tt0, r.tt1);
    const std::string sup = legs[0].pin(), user = legs[1].pin();
    const bool ioCachable = !legs[0].ioCachable.empty() || !legs[1].ioCachable.empty();
    std::printf("[cimap] observed: { \"%s\", %d, \"%s\",\n"
                "[cimap]     \"%s\",\n[cimap]     \"%s\", %s },\n",
                prof->slug, mode, regs, sup.c_str(), user.c_str(), ioCachable ? "true" : "false");

    // 1. The pin.
    const Pin* pin = findPin(prof->slug, mode);
    if (!pin) {
        std::printf("[cimap] FAIL: no pin for %s in %d-bit mode\n", prof->slug, mode);
        pass = false;
    } else if (std::string_view(pin->regs) != regs || std::string_view(pin->sup) != sup ||
               std::string_view(pin->user ? pin->user : pin->sup) != user ||
               pin->ioCachable != ioCachable) {
        std::printf("[cimap] FAIL: the mapping differs from the pin\n"
                    "[cimap]   pinned: %s | %s | %s | ioCachable %d\n",
                    pin->regs, pin->sup, pin->user ? pin->user : "(as supervisor)",
                    pin->ioCachable);
        pass = false;
    }
    // 2. The invariant.
    if (ioCachable && edSeen) {
        std::printf("[cimap] %s: I/O reachable cachable while CACR.ED is set%s\n",
                    pin && pin->ioCachable ? "FINDING (pinned expectation)" : "FAIL",
                    pin && pin->ioCachable ? "" : " — a mapping fault the real 68030 would cache");
        if (!(pin && pin->ioCachable)) pass = false;
    }
    if (legs[0].coreDivergent || legs[1].coreDivergent) {
        std::printf("[cimap] FAIL: the core's TT reading differs from the manual here\n");
        pass = false;
    }
    // 3. Coherence: VIA1 T1C-L (register 4, +$800 in the VIA1 block at the
    //    start of the I/O space: $50F00000, or its $50000000 view on the
    //    boards that mirror A23-A20 — GLUE, OSS, RBV, Sonora; $xxF00000 on
    //    the V8 decode) through the data cache path, twice, with machine
    //    time between.
    uint32_t viaLog = 0; bool found = false;
    for (uint32_t target : { 0x50F00000u, 0x50000000u }) {
        for (uint64_t la = 0; la < (uint64_t(1) << 32) && !found; la += 0x1000) {
            uint32_t phys = uint32_t(la);
            if ((r.tc & 0x80000000u) && !cpu.debugTranslate(uint32_t(la), true, phys)) continue;
            const bool hit = prof->platform == pom68k::PlatformKind::V8
                ? (phys & 0x80FFF000u) == 0x00F00000u : (phys & ~0xFFFu) == target;
            if (hit) { viaLog = uint32_t(la) | 0x800u; found = true; }
        }
        if (found) break;
    }
    if (!found) {
        std::printf("[cimap] FAIL: no logical page reaches VIA1\n");
        pass = false;
    } else {
        const bool active = cpu.dCache.active;
        auto readT1 = [&](bool& cached) -> uint8_t {
            uint32_t v = 0;
            cached = active && cpu.dCache.read(viaLog & ~3u, 5, v);
            if (cached) return uint8_t(v >> 24);
            uint32_t phys = viaLog;
            if (r.tc & 0x80000000u) cpu.debugTranslate(viaLog, true, phys);
            return mem.read8(phys);
        };
        bool c1 = false, c2 = false;
        const uint8_t v1 = readT1(c1);
        cpu.runCycles(frameCycles / 8);
        const uint8_t v2 = readT1(c2);
        std::printf("[cimap] coherence: VIA1 T1C-L at logical $%08X, data cache %s: $%02X%s then "
                    "$%02X%s\n", viaLog, active ? "on" : "off", v1, c1 ? " (cache)" : "",
                    v2, c2 ? " (cache)" : "");
        if (v1 == v2 || c2) {
            std::printf("[cimap] FAIL: the second read of a free-running counter %s\n",
                        c2 ? "was served by the data cache" : "returned the first value");
            pass = false;
        }
    }
    std::printf("[cimap] %s\n", pass ? "PASS" : "FAIL");
    return pass;
}

}  // namespace cimap
