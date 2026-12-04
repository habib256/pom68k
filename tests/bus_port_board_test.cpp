// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Each board's bus port per region, against tests/bus_port_board.tsv ──
// Moira asks the host for the port width of every bus cycle (dsack()) and,
// on a 68030 cache miss from a 32-bit port, for its termination (sterm(),
// queue patch 18): DSACKx, STERM, or STERM with the burst acknowledge CBACK.
// Each board's memory class answers both with a static constexpr busPort(),
// relayed by pom68k::boardBusPort (the MoiraCpu::dsack/sterm overrides);
// docs/CACHE_BUS_030.md § 5 holds the evidence.
//
// The table has one row per board and region: its bounds, the hardware's
// width and termination with their grades and sources, and the value POM68K
// models. This gate fails when a board's answer anywhere in a region differs
// from the row's model columns, when a profile of a relayed platform has no
// row, or when a row names a profile of another board. It does not fail on a
// row whose known hardware answer differs from the model: it lists those,
// the switches still to make (TODO.md), and counts the unknown ([F]) cells.
//
// Asset-free: no ROM, no disk, no memory instance.
// Usage: bus_port_board_test <path to tests/bus_port_board.tsv>

#include "MachineCatalog.h"
#include "MoiraCpu.h"
#include "IIfxMemory.h"
#include "MacIIMemory.h"
#include "MscMemory.h"
#include "Pb030Memory.h"
#include "RbvMemory.h"
#include "SonoraMemory.h"
#include "V8Memory.h"
#include "VaspMemory.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using pom68k::BusPort; using pom68k::MachineProfile; using pom68k::kMachineProfiles;
using pom68k::PlatformKind;
namespace bus = pom68k::bus;

namespace {

// Every board class whose wrapper relays it states its own answer: none falls
// back on the relay's default (which would mean nobody stated the wiring).
template <class Memory>
constexpr bool states = requires(std::uint32_t a) { { Memory::busPort(a) } -> std::same_as<BusPort>; };
static_assert(states<MacIIMemory> && states<IIfxMemory> && states<RbvMemory> &&
              states<V8Memory> && states<SonoraMemory> && states<VaspMemory> &&
              states<Pb030Memory> && states<MscMemory>,
              "a board class without busPort(): state its bus port");

// A class that states nothing gets Moira's defaults (the 68040 boards and
// the Portable): 16 bits, DSACK-terminated.
struct Silent {};
static_assert(pom68k::boardBusPort<Silent>(0) == bus::kPort16 &&
              bus::coreDefault(bus::kDsack32) == bus::kBurst32 &&
              bus::coreDefault(bus::kDsack8) == bus::kPort8,
              "the relay's default is Moira's");

using Probe = BusPort (*)(std::uint32_t);
template <class Memory> BusPort probe(std::uint32_t a) { return pom68k::boardBusPort<Memory>(a); }

const std::map<std::string, Probe> kBoards = {
    {"MacIIMemory", probe<MacIIMemory>}, {"IIfxMemory", probe<IIfxMemory>},
    {"RbvMemory", probe<RbvMemory>},     {"V8Memory", probe<V8Memory>},
    {"SonoraMemory", probe<SonoraMemory>}, {"VaspMemory", probe<VaspMemory>},
    {"Pb030Memory", probe<Pb030Memory>}, {"MscMemory", probe<MscMemory>},
};

// The class each platform's CPU wrapper relays (MoiraCpu<…, Memory>).
const char* boardOf(PlatformKind k) {
    switch (k) {
        case PlatformKind::Glue:    return "MacIIMemory";
        case PlatformKind::Oss:     return "IIfxMemory";
        case PlatformKind::Rbv:     return "RbvMemory";
        case PlatformKind::V8:      return "V8Memory";
        case PlatformKind::Sonora:  return "SonoraMemory";
        case PlatformKind::Vasp:    return "VaspMemory";
        case PlatformKind::Jaws:
        case PlatformKind::Niagra:
        case PlatformKind::Pangola: return "Pb030Memory";
        case PlatformKind::Msc:     return "MscMemory";
        default:                    return nullptr;
    }
}

struct Row {
    int line;
    std::string board, profiles, region, hwWidth, widthGrade, hwTerm, termGrade, source,
        modelWidth, modelTerm;
    std::uint32_t lo, hi;
};

int failures = 0;
#define FAIL(...) do { std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); \
    failures++; } while (0)

bool widthCode(const std::string& w, std::uint8_t& out) {
    if (w == "32") { out = bus::kDsack32; return true; }
    if (w == "16") { out = bus::kDsack16; return true; }
    if (w == "8")  { out = bus::kDsack8;  return true; }
    return false;
}
bool termCode(const std::string& t, std::uint8_t& out) {
    if (t == "dsack") { out = 0; return true; }
    if (t == "sterm") { out = bus::kSterm; return true; }
    if (t == "burst") { out = bus::kSterm | bus::kCback; return true; }
    return false;
}
const char* widthName(std::uint8_t d) {
    return d == bus::kDsack32 ? "32" : d == bus::kDsack16 ? "16" : d == bus::kDsack8 ? "8" : "?";
}
const char* termName(std::uint8_t s) {
    return s == 0 ? "dsack" : s == bus::kSterm ? "sterm"
         : s == (bus::kSterm | bus::kCback) ? "burst" : "CBACK alone";
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out; std::string f; std::istringstream in(s);
    while (std::getline(in, f, sep)) out.push_back(f);
    if (!s.empty() && s.back() == sep) out.emplace_back();
    return out;
}

std::vector<Row> load(const char* path) {
    std::vector<Row> rows;
    std::ifstream in(path);
    if (!in) { FAIL("cannot read %s", path); return rows; }
    std::string text; int n = 0; bool header = false;
    while (std::getline(in, text)) {
        n++;
        if (text.empty() || text[0] == '#') continue;
        const auto f = split(text, '\t');
        if (!header) {
            header = true;
            if (f.size() != 12 || f[0] != "board" || f[11] != "model_term")
                FAIL("%s:%d: unexpected header", path, n);
            continue;
        }
        if (f.size() != 12) { FAIL("%s:%d: %zu columns, expected 12", path, n, f.size()); continue; }
        Row r{n, f[0], f[1], f[2], f[5], f[6], f[7], f[8], f[9], f[10], f[11], 0, 0};
        char* end = nullptr;
        r.lo = std::uint32_t(std::strtoul(f[3].c_str(), &end, 16));
        const bool loOk = end && !*end && f[3].size() == 8;
        r.hi = std::uint32_t(std::strtoul(f[4].c_str(), &end, 16));
        if (!loOk || !end || *end || f[4].size() == 0 || f[4].size() != 8 || r.lo > r.hi) {
            FAIL("%s:%d: bad bounds %s-%s", path, n, f[3].c_str(), f[4].c_str());
            continue;
        }
        rows.push_back(r);
    }
    if (rows.empty()) FAIL("%s: no rows", path);
    return rows;
}

const MachineProfile* profile(const std::string& slug) {
    for (const MachineProfile& p : kMachineProfiles)
        if (slug == p.slug) return &p;
    return nullptr;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: %s tests/bus_port_board.tsv\n", argv[0]);
        return 2;
    }
    const std::vector<Row> rows = load(argv[1]);
    std::map<std::string, std::set<std::string>> covered;   // slug -> regions
    std::vector<const Row*> pending;
    int unknownCells = 0, probes = 0;

    for (const Row& r : rows) {
        const auto board = kBoards.find(r.board);
        if (board == kBoards.end()) { FAIL("line %d: no board class %s", r.line, r.board.c_str()); continue; }

        // Grammar of the hardware and model cells.
        const std::set<std::string> grades = {"A", "B", "C", "D", "E", "F"};
        std::uint8_t mw = 0, mt = 0, hw = 0, ht = 0;
        const bool hwW = widthCode(r.hwWidth, hw), hwT = termCode(r.hwTerm, ht);
        if (!hwW && r.hwWidth != "?") FAIL("line %d: hardware width '%s'", r.line, r.hwWidth.c_str());
        if (!hwT && r.hwTerm != "?" && r.hwTerm != "-")
            FAIL("line %d: hardware termination '%s'", r.line, r.hwTerm.c_str());
        if (!grades.count(r.widthGrade) || !grades.count(r.termGrade))
            FAIL("line %d: grades '%s'/'%s'", r.line, r.widthGrade.c_str(), r.termGrade.c_str());
        if ((r.hwWidth == "?" && r.widthGrade != "F") || (r.hwTerm == "?" && r.termGrade != "F"))
            FAIL("line %d: an unknown cell is graded F", r.line);
        if (r.source.empty()) FAIL("line %d: no source", r.line);
        if (!widthCode(r.modelWidth, mw) || !termCode(r.modelTerm, mt)) {
            FAIL("line %d: model '%s'/'%s'", r.line, r.modelWidth.c_str(), r.modelTerm.c_str());
            continue;
        }
        // STERM ends a cycle of a 32-bit port only (MC68030UM-1989 § 7.2.10).
        if (mw != bus::kDsack32 && mt != 0)
            FAIL("line %d: a %s-bit port modelled with STERM", r.line, r.modelWidth.c_str());
        if (hwW && hw != bus::kDsack32 && hwT && ht != 0)
            FAIL("line %d: a %s-bit port recorded with STERM", r.line, r.hwWidth.c_str());

        // Profiles: in the catalogue and relayed through this class.
        for (const std::string& slug : split(r.profiles, ',')) {
            const MachineProfile* p = profile(slug);
            if (!p) { FAIL("line %d: no profile '%s'", r.line, slug.c_str()); continue; }
            const char* b = boardOf(p->platform);
            if (!b || r.board != b)
                FAIL("line %d: %s relays %s, not %s", r.line, slug.c_str(), b ? b : "no board class",
                     r.board.c_str());
            covered[slug].insert(r.region);
        }

        // The answer over the region: both bounds, the middle and every 16 MB.
        const BusPort model{mw, mt};
        int wrong = 0; std::uint32_t first = 0; BusPort got{};
        auto check = [&](std::uint32_t a) {
            probes++;
            const BusPort b = board->second(a);
            if (b != model && !wrong++) { first = a; got = b; }
        };
        check(r.lo); check(r.hi); check(r.lo + (r.hi - r.lo) / 2);
        for (std::uint64_t a = r.lo; a <= r.hi; a += 0x1000000) check(std::uint32_t(a));
        if (wrong)
            FAIL("line %d: %s %s at $%08X answers %s/%s, the table models %s/%s (%d probes)",
                 r.line, r.board.c_str(), r.region.c_str(), first, widthName(got.dsack),
                 termName(got.sterm), r.modelWidth.c_str(), r.modelTerm.c_str(), wrong);

        unknownCells += (r.hwWidth == "?") + (r.hwTerm == "?");
        if ((hwW && hw != mw) || (hwT && ht != mt)) pending.push_back(&r);
    }

    // Every profile whose wrapper relays one of these classes has its RAM,
    // ROM and I/O rows (or one row for the whole space).
    for (const MachineProfile& p : kMachineProfiles) {
        if (!boardOf(p.platform)) continue;
        const auto it = covered.find(p.slug);
        const bool whole = it != covered.end() && it->second.count("all");
        for (const char* region : {"RAM", "ROM", "I/O"})
            if (!whole && (it == covered.end() || !it->second.count(region)))
                FAIL("%s (%s): relayed through %s but has no %s row", p.slug, p.label,
                     boardOf(p.platform), region);
    }

    std::printf("[bus_port_board_test] modelled differs from the hardware on %zu rows "
                "(the remaining switches):\n", pending.size());
    for (const Row* r : pending)
        std::printf("  %-12s %-34s %-9s $%08X-$%08X  hardware %s/%s [%s/%s], modelled %s/%s\n",
                    r->board.c_str(), r->profiles.c_str(), r->region.c_str(), r->lo, r->hi,
                    r->hwWidth.c_str(), r->hwTerm.c_str(), r->widthGrade.c_str(),
                    r->termGrade.c_str(), r->modelWidth.c_str(), r->modelTerm.c_str());
    std::printf("[bus_port_board_test] %d unknown hardware cells ([F]) left as modelled\n",
                unknownCells);
    if (failures) {
        std::printf("[bus_port_board_test] FAIL: %d\n", failures);
        return 1;
    }
    std::printf("[bus_port_board_test] OK: %zu rows, %zu profiles, %d probes: every board "
                "answers its modelled port\n", rows.size(), covered.size(), probes);
    return 0;
}
