// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── What a board's device answers a bus cycle: port width and termination ──
// The value each 68030 board's memory class returns from its static
// constexpr busPort(physical address), relayed by MoiraCpu to Moira's
// dsack() and sterm() delegates (pom68k::boardBusPort, MoiraCpu.h). Kept
// free of the CPU core's headers so a board states its wiring without
// including Moira; MoiraCpu.h checks that the codes equal Moira's.
//   [B] MC68030UM-1989 § 7.1.7 (PDF p. 326), § 7.2.1 Table 7-1: DSACK1/0
//       give the port width (L/L 32, L/H 16, H/L 8 bits); STERM ends a
//       synchronous cycle of a 32-bit port only.
//   [B] § 6.1.3.2 (p. 316), § 7.3.7 (p. 371): a burst fill needs STERM and
//       CBACK; CBACK is ignored on a cycle terminated by DSACKx.
// Per-board answers with their grades: tests/bus_port_board.tsv, held by
// bus_port_board_test; the plan in docs/CACHE_BUS_030.md § 5-§ 7.

#pragma once
#include <cstdint>

namespace pom68k {

struct BusPort {
    std::uint8_t dsack;   // port width as the DSACK code (Moira DSACK_32/16/8)
    std::uint8_t sterm;   // Moira STERM | CBACK flags; 0 = terminated by DSACKx
    constexpr bool operator==(const BusPort&) const = default;
};

namespace bus {
inline constexpr std::uint8_t kDsack32 = 0b00, kDsack16 = 0b01, kDsack8 = 0b10;
inline constexpr std::uint8_t kSterm = 0b01, kCback = 0b10;

inline constexpr BusPort kAsync32{kDsack32, 0};                 // 32-bit, DSACKx
inline constexpr BusPort kSync32{kDsack32, kSterm};             // 32-bit, STERM, no burst
inline constexpr BusPort kBurst32{kDsack32, kSterm | kCback};   // 32-bit, STERM + CBACK
inline constexpr BusPort kPort16{kDsack16, 0};                  // 16-bit, DSACKx
inline constexpr BusPort kPort8{kDsack8, 0};                    // 8-bit, DSACKx

// Moira's answer for a host that states nothing: dsack() = DSACK_16, and
// sterm() = STERM | CBACK on a 32-bit port, else 0 (queue patch 19).
constexpr BusPort coreDefault(std::uint8_t dsack) {
    return {dsack, dsack == kDsack32 ? std::uint8_t(kSterm | kCback) : std::uint8_t(0)};
}
}  // namespace bus

}  // namespace pom68k
