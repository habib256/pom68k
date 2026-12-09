// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Naming a byte offset inside the CPU chunk ──
// The save-state determinism checks report "first divergence at byte N".
// That number is where a real defect was found on 2026-08-12 — and it cost a
// diagnostic round to learn that byte 312 meant `writeBuffer`, because
// nothing in the tree mapped an offset back to a field. This header is that
// map, so the next failure names itself.
//
// WHY THIS IS THE CLASS DETECTOR, and worth keeping sharp. A restore
// disarms the JIT (`pomJitDisarm`), so the restored machine runs an
// interpreted warm-up window the direct machine never runs. Any SERIALIZED
// field that the interpreter maintains and the JIT does not therefore
// diverges — and `jit_lockstep_*` cannot see it, since that gate compares
// registers, the stacks, the clock, 2 KB of RAM and a dozen IPL fields, not
// the chunk. The determinism check is the only thing standing between this
// tree and that whole class of defect.
//
// Scope note, so nobody over-trusts it: these gates run a synthetic
// counter loop. They catch a field touched by ORDINARY integer work — which
// is exactly what `writeBuffer` was, a store buffer written by every
// `writeOp`. They do NOT exercise exceptions, traces, the FPU or the PMMU,
// so a field that only moves there is out of reach. That is a smaller gap
// than it looks: the JIT only diverges on instructions it EMITS NATIVELY,
// and those are the integer moves, ALU ops and branches this loop is made
// of; everything else falls back through `pomJitExecOne` into the same
// interpreter both engines share.
//
// The layout mirrors `src/MoiraCompat.h`'s pomVisitState(), in order:
// POM68K's soft-FPU flag, then Dirk's Moira::serialize()
// (MoiraSerialize_cpp.h) with his units' serialize() bodies. Keep the two in
// step: a field added there and not here shifts every name after it, which
// is worse than no map at all. `moira_state_test` checks that the map's
// total equals a bare CPU's payload.

#pragma once
#include <cstddef>
#include <cstdio>

namespace cpuchunk {

struct Field { const char* name; int size; };

// One Registers record (Moira::serialize(A&, Registers&)).
#define POM68K_CHUNK_REGS(p)                                                  \
    {p "pc", 4}, {p "pc0", 4}, {p "prev_pc0", 4},                             \
    {p "sr.t1", 1}, {p "sr.t0", 1}, {p "sr.s", 1}, {p "sr.m", 1},             \
    {p "sr.x", 1}, {p "sr.n", 1}, {p "sr.z", 1}, {p "sr.v", 1},               \
    {p "sr.c", 1}, {p "sr.ipl", 1},                                           \
    {p "r[0..15]", 64}, {p "usp", 4}, {p "isp", 4}, {p "msp", 4},            \
    {p "ipl", 1}, {p "vbr", 4}, {p "sfc", 1}, {p "dfc", 1},                   \
    {p "cacr", 4}, {p "caar", 4}

inline constexpr Field kFields[] = {
    {"lc040SoftFpu", 1},
    {"moira.version[4]", 16},
    {"cpuModel", 1}, {"dasmModel", 1}, {"cpModel", 1},
    {"clock", 8},
    POM68K_CHUNK_REGS("reg."),
    {"queue.edb", 2}, {"queue.irc", 2}, {"queue.ird", 2},
    {"budget.penalty", 4}, {"budget.accumulated", 4}, {"budget.stalled", 4},
    {"ipl", 1}, {"cdis", 1}, {"nmiTaken", 1}, {"fcl", 1}, {"fcSource", 1},
    {"loopModeDelay", 4}, {"readBuffer", 2}, {"writeBuffer", 2},
    {"flags", 4},
    {"restart.valid", 1},
    POM68K_CHUNK_REGS("restart.pre."),
    POM68K_CHUNK_REGS("restart.fault."),
    {"restart.preSr", 2}, {"restart.pc", 4}, {"restart.frameSp", 4},
    {"restart.frameSr", 2}, {"restart.framePC", 4}, {"restart.entrySsp", 4},
    {"restart.entryUsp", 4},
    {"dataCycle.completed", 1}, {"dataCycle.pc", 4}, {"dataCycle.addr", 4},
    {"dataCycle.ssw", 2}, {"dataCycle.data", 4},
    {"writeBacks.count", 4},
    {"writeBacks.wb x2 (addr, ssw, data)", 2 * 10},
    {"iCache lines (data, tag, valid) x64", 64 * 9},
    {"iCache.latch", 8},
    {"dCache lines (data, tag, valid) x64", 64 * 9},
    {"mmu030 crp/srp/tc/tt0/tt1/mmusr", 32},
    {"mmu030 ATC x22", 22 * 15},
    {"mmu040 urp/srp/tc/itt0/itt1/dtt0/dtt1/mmusr", 32},
    {"mmu040 icounter/dcounter", 2},
    {"mmu040 instruction ATC x64", 64 * 14},
    {"mmu040 data ATC x64", 64 * 14},
    {"fpu.env (mode, prec, limit, flags)", 4},
    {"fpu.fpr[8] (signExp, mantissa)", 8 * 10},
    {"fpu.fpcr", 4}, {"fpu.fpsr", 4}, {"fpu.fpiar", 4},
    {"fpu.resetState", 1}, {"fpu.pendingTrap", 2},
    {"fpu.unimp.valid", 1}, {"fpu.unimp.frame[12]", 48},
    // Past this point: the CPU wrapper's own fields (peripheral clocks).
};
#undef POM68K_CHUNK_REGS

// The size of pomVisitState()'s payload, the wrapper's fields excluded.
inline constexpr std::size_t payloadSize() {
    std::size_t n = 0;
    for (const Field& f : kFields) n += std::size_t(f.size);
    return n;
}

// Name the field containing `off`, an offset into the CPU chunk PAYLOAD
// (not into the container). Writes the offset within that field to
// `fieldOff`. Offsets past Moira's payload are the wrapper's fields.
inline const char* fieldAt(std::size_t off, std::size_t* fieldOff) {
    std::size_t at = 0;
    for (const Field& f : kFields) {
        if (off < at + std::size_t(f.size)) {
            if (fieldOff) *fieldOff = off - at;
            return f.name;
        }
        at += f.size;
    }
    if (fieldOff) *fieldOff = off - at;
    return "CPU wrapper fields";
}

// Print "byte N of M" together with the chunk and field it lands in, given
// the container offset and the CPU chunk's payload start. Pass
// `cpuPayloadAt` = 0 when the offset is already chunk-relative.
inline void explain(std::size_t containerOffset, std::size_t cpuPayloadAt,
                    std::size_t total) {
    if (containerOffset < cpuPayloadAt) {
        std::printf("    first divergence at byte %zu of %zu (before the CPU chunk)\n",
                    containerOffset, total);
        return;
    }
    const std::size_t rel = containerOffset - cpuPayloadAt;
    std::size_t fo = 0;
    const char* fn = fieldAt(rel, &fo);
    std::printf("    first divergence at byte %zu of %zu"
                " — CPU chunk +%zu = %s +%zu\n",
                containerOffset, total, rel, fn, fo);
}

} // namespace cpuchunk
