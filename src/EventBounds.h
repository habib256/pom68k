// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── When a board's devices next do something by themselves ──
// A board answers cyclesToNextEvent() with the nearest of its devices'
// events, and its CPU wrapper runs until then: the devices take their tick()
// at the machine cycle something happens, neither every few cycles nor late.
// Each event is kept as an absolute time on the board's device clock, so a
// device is asked again only once its time has passed or an access to it may
// have moved it (forget). Derived, never saved: a load forgets them all.
// Gates: event_bounds_test, the board boots, and jit_lockstep_board_test,
// whose two engines must reach the same event on the same cycle.

#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>

namespace pom68k {

class EventBounds {
public:
    // One entry per kind of device; a board uses those it has.
    enum Source { Via, Ca1, Vbl, Asc, Scc, Second, kSources };
    static constexpr int kNone = 0x7fffffff;                  // the devices' own "never"
    static constexpr int64_t kNever = std::numeric_limits<int64_t>::max();

    void advance(int cycles) { now_ += cycles; }
    void forget(Source s) { at_[s] = -1; }
    void forgetAll() { std::fill(std::begin(at_), std::end(at_), int64_t(-1)); }

    // best = min(best, the source's event), in cycles from now; `ask` gives
    // the cycles until it, or kNever.
    template <class Ask> void take(Source s, int& best, Ask&& ask) const {
        int64_t& at = at_[s];
        if (at <= now_) {
            const int64_t cycles = ask();
            at = cycles == kNever ? kNever : now_ + std::max<int64_t>(cycles, 1);
        }
        if (at != kNever && at - now_ < best) best = int(at - now_);
    }

    // Cycles until an accumulator that gains `rate` a cycle, and gives one
    // device cycle for each `unit` in it, has given `n` more.
    static int64_t cyclesFor(int n, int64_t acc, int64_t rate, int64_t unit) {
        if (n == kNone) return kNever;
        const int64_t need = int64_t(n) * unit - acc;
        return need <= 0 ? 1 : (need + rate - 1) / rate;
    }

private:
    int64_t now_ = 0;
    mutable int64_t at_[kSources] = {-1, -1, -1, -1, -1, -1};
};

}  // namespace pom68k
