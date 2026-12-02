// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Every 68030 profile answers CIIN negated (board level) ──
// A regression lock: on every 68030 board whose schematic was read, CIIN goes
// to a pull-up and nothing drives it ([B], docs/CACHE_BUS_030.md § 2; each
// memory class cites its sheet next to its ciin()). So the board answer is
// `false` everywhere, and caching of device registers is kept off by the
// MMU's CI bit alone (the *_cimap_etalon gates measure the mapping the ROMs
// set up). A future "alignment" that asserted CIIN over an I/O range —
// MAME and other emulators do not model the pin — would hide a mapping
// fault the real machine has, and fails here.
//
// The roster comes from the catalogue: every profile whose CPU is a 68030 is
// swept through the relay its CPU wrapper calls (pom68k::boardCiin, the
// MoiraCpu::ciin override), at every 1 MB of the 4 GB physical space and at
// the named RAM, ROM, I/O, slot and video addresses of the board. A 68030
// platform with no memory class mapped below fails, so a new board has to
// state its wiring before it can pass.
//
// Asset-free: no ROM, no disk, no memory instance (the answer is a static
// constexpr function of the address).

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
#include <vector>

using pom68k::MachineProfile; using pom68k::kMachineProfiles;
using pom68k::CpuFamily; using pom68k::PlatformKind;

namespace {

// Every 68030 board class declares its own answer: none falls back on the
// relay's default (which would mean nobody stated the wiring).
template <class Memory>
constexpr bool states = requires(std::uint32_t a) { { Memory::ciin(a) } -> std::same_as<bool>; };
static_assert(states<MacIIMemory> && states<IIfxMemory> && states<RbvMemory> &&
              states<V8Memory> && states<SonoraMemory> && states<VaspMemory> &&
              states<Pb030Memory> && states<MscMemory>,
              "a 68030 board class without ciin(): state its CIIN wiring");

// RAM, ROM, I/O (and its 24-bit $00F00000 view on the V8 decode), NuBus
// super and minor slots, and the video apertures of the boards:
// Toby slot 9, SE/30 $FE, Sonora/VASP/MSC/Niagra $60000000, V8 $50F40000,
// Jaws $FEE00000, Pangola $FC000000. RBV video is system RAM.
constexpr std::uint32_t kNamed[] = {
    0x00000000, 0x00001000, 0x00100000, 0x007FFFFC, 0x00A00000, 0x00F00000,
    0x00F40000, 0x40000000, 0x40800000, 0x4FFFFFFC, 0x50000000, 0x50F00000,
    0x50F02000, 0x50F04000, 0x50F10000, 0x50F14000, 0x50F16000, 0x50F24000,
    0x50F26000, 0x50F40000, 0x5FFFFFFC, 0x60000000, 0x6FFFFFFC, 0xF9000000,
    0xF9FFFFFC, 0xFC000000, 0xFE000000, 0xFEE00000, 0xFFFFFFFC,
};

template <class Memory>
int sweep(const MachineProfile& p) {
    int asserted = 0;
    std::uint32_t first = 0;
    auto probe = [&](std::uint32_t a) {
        if (pom68k::boardCiin<Memory>(a)) {
            if (!asserted++) first = a;
        }
    };
    for (std::uint64_t a = 0; a < (std::uint64_t(1) << 32); a += 0x100000)
        probe(std::uint32_t(a));
    for (std::uint32_t a : kNamed) probe(a);
    if (asserted)
        std::printf("FAIL %s (%s): CIIN asserted at %d probed addresses, first $%08X\n",
                    p.slug, p.label, asserted, first);
    return asserted ? 1 : 0;
}

}  // namespace

int main() {
    int failures = 0, profiles = 0;
    for (const MachineProfile& p : kMachineProfiles) {
        if (p.cpu != CpuFamily::M68030) continue;
        profiles++;
        switch (p.platform) {
            case PlatformKind::Glue:    failures += sweep<MacIIMemory>(p); break;
            case PlatformKind::Oss:     failures += sweep<IIfxMemory>(p); break;
            case PlatformKind::Rbv:     failures += sweep<RbvMemory>(p); break;
            case PlatformKind::V8:      failures += sweep<V8Memory>(p); break;
            case PlatformKind::Sonora:  failures += sweep<SonoraMemory>(p); break;
            case PlatformKind::Vasp:    failures += sweep<VaspMemory>(p); break;
            case PlatformKind::Msc:     failures += sweep<MscMemory>(p); break;
            case PlatformKind::Jaws:
            case PlatformKind::Niagra:
            case PlatformKind::Pangola: failures += sweep<Pb030Memory>(p); break;
            default:
                std::printf("FAIL %s (%s): a 68030 profile on a platform with no memory "
                            "class mapped in ciin_board_test\n", p.slug, p.label);
                failures++;
        }
    }
    // The roster is the catalogue's; an empty sweep would prove nothing.
    if (profiles < 30) {
        std::printf("FAIL: only %d 68030 profiles in the catalogue (expected at least 30)\n",
                    profiles);
        failures++;
    }
    if (failures) {
        std::printf("[ciin_board_test] FAIL: %d\n", failures);
        return 1;
    }
    std::printf("[ciin_board_test] OK: %d 68030 profiles answer CIIN negated at every "
                "1 MB and at %zu named RAM/ROM/I/O/slot/video addresses\n",
                profiles, std::size(kNamed));
    return 0;
}
