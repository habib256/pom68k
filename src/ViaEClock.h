// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── The VIA E clock ──
// A 6522's φ2 on a Mac is the E clock: a fixed **783.36 kHz** (C7M ÷ 10),
// generated on the board and ASYNCHRONOUS to the CPU. On machines whose CPU
// clock is an integer multiple of it the two coincide and an integer divisor
// is exact — Plus 7.8336 MHz ÷ 10, Mac II / IIfx 15.6672 MHz ÷ 20. On the
// 040 boards it is not: 25 MHz ÷ 783 360 = 31.914, 33.33 MHz ÷ 783 360 =
// 42.55. Rounding those to 32 and 43 ran the VIA 0.27 % slow and 1.0 % fast
// respectively (`LLE_VS_HLE.md` § 1.2, "the E-clock ratio wants a fractional
// accumulator like the ASC drain").
//
// This header owns that arithmetic so it exists ONCE. Two things need it and
// they must not drift apart:
//
//   1. the **rate** — how many E-clock cycles a span of machine cycles is
//      worth (`Ticker`, a fractional accumulator, no rounding drift);
//   2. the **phase grid** — where `viaSync()` stalls the CPU so a VIA access
//      lands on an E-clock edge. That one is load-bearing: mis-scaling it is
//      what wedged the IIsi and blacked out the LC III in 2026-07-25, and the
//      pinned lesson from that day is that bus time is charged in MACHINE
//      cycles, never the boosted core clock. Callers must pass a machine-cycle
//      count; this header cannot check that for them.

#pragma once
#include <cstdint>

namespace via_eclock {

inline constexpr int64_t kHz = 783360;          // C7M ÷ 10, default

// E-clock cycles elapsed by machine cycle `c`.
inline int64_t cycleAt(int64_t c, int64_t cpuHz) {
    if (cpuHz <= 0) return 0;
    // Each whole second spans an integral number of E cycles. Only
    // multiply the residual machine cycles by the E frequency.
    return (c / cpuHz) * kHz + (c % cpuHz) * kHz / cpuHz;
}

// The stall target `viaSync()` aims at: the middle of the NEXT E-clock cycle,
// plus one. Identical to the old integer `(viaCycle + 1) * D + D / 2 + 1`
// when D divides evenly, exact when it does not.
inline int64_t syncTarget(int64_t c, int64_t cpuHz, int64_t viaHz = kHz) {
    if (cpuHz <= 0 || viaHz <= 0) return c;
    // The grid repeats every second. At 40 MHz the original absolute
    // half-cycle product overflowed in less than two days.
    const int64_t local = c % cpuHz;
    const int64_t base = c - local;
    const int64_t tick = local * viaHz / cpuHz;
    const int64_t edge = ((2 * tick + 3) * cpuHz) / (2 * viaHz) + 1;
    return edge > 0 && base > INT64_MAX - edge ? INT64_MAX : base + edge;
}

// Machine cycles → E-clock cycles, carrying the remainder so the rate has no
// rounding drift (the pattern `SonoraMemory`/`RbvMemory`/`VaspMemory` already
// use for their VIA, and `Asc` for its drain).
struct Ticker {
    int64_t acc = 0;

    int advance(int machineCycles, int64_t cpuHz) {
        if (cpuHz <= 0) return 0;
        acc += int64_t(machineCycles) * kHz;
        const int n = int(acc / cpuHz);
        acc -= int64_t(n) * cpuHz;
        return n;
    }

    int cyclesToNext(int64_t cpuHz) const {
        if (cpuHz <= 0) return 1;
        const int64_t need = cpuHz - acc;
        return int((need + kHz - 1) / kHz);
    }

    template <class Ar> void visit(Ar& ar) { ar(acc); }
};

// Machine cycles until the Ticker with remainder `acc` has delivered
// `eTicks` more E-clock cycles: the exact inverse of Ticker::advance, so a
// deadline placed here flushes on the very cycle the VIA's own bound
// (Via6522::cyclesToNextEvent, in E ticks) names. 0x7fffffff passes through
// as "no event". `cyclesToNext` is this for eTicks == 1 — the bound that is
// always safe and says nothing (CHANGELOG 2026-08-13).
inline int bridge(int eTicks, int64_t acc, int64_t cpuHz) {
    if (eTicks == 0x7fffffff || cpuHz <= 0) return eTicks;
    const int64_t need = int64_t(eTicks) * cpuHz - acc;
    if (need <= 0) return 1;
    if (need > int64_t(0x7fffffff) * kHz) return 0x7fffffff;
    return int((need + kHz - 1) / kHz);
}

} // namespace via_eclock
