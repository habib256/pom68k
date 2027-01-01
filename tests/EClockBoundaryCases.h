#pragma once
#include "ViaEClock.h"
#include <climits>
#include <string>

template<class Check>
void eClockBoundaryCases(Check check) {
    using namespace via_eclock;
    // Whole seconds contain an exact number of both clocks. Compute the
    // reference using only the short residual, even after years of uptime.
    for (int64_t hz : {7833600, 15667200, 25000000, 33333333, 40000000}) {
        auto test = [&](bool ok, std::string name) {
            check(ok, (name + " at " + std::to_string(hz) + " Hz").c_str());
        };
        for (int64_t seconds : {1, 200000, 432000, 1728000, 315360000}) {
            const int64_t base = seconds * hz;
            const int64_t offset = hz - 17;
            const int64_t ticks = offset * kHz / hz;
            const int64_t edge = (2 * ticks + 3) * hz / (2 * kHz) + 1;
            test(cycleAt(base + offset, hz) == seconds * kHz + ticks &&
                 syncTarget(base + offset, hz) == base + edge,
                 "phase after " + std::to_string(seconds) + " seconds");
        }
        test(syncTarget(INT64_MAX - 1, hz) == INT64_MAX, "last representable stall");
        test(bridge(INT_MAX - 1, 0, hz) == INT_MAX, "distant deadline saturates");
        const int ticks = int(int64_t(INT_MAX) * kHz / hz);
        const auto expected = (ticks * hz + kHz - 1) / kHz;
        test(bridge(ticks, 0, hz) == expected, "last reachable deadline");
    }
}
