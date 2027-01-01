// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
#pragma once

#include <algorithm>
#include <cstdint>

namespace pom68k {
// Journal deltas can span the full signed 32-bit range. Add before
// clamping so an opposing movement can cancel the queued steps.
inline int accumulateMotion(int pending, int delta, int low = -256, int high = 256) {
    return int(std::clamp<std::int64_t>(std::int64_t(pending) + delta, low, high));
}
} // namespace pom68k
