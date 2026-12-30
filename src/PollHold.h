// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── How long a device register reads the same ──
// The JIT makes the turns of a wait loop in one step (jit/JitPollSkip.h) and
// asks the board first: Memory::pollHold(address) answers for how many
// machine cycles after the devices' last tick() another read of that byte
// returns what the last one did and changes nothing. 0: not known, the loop
// runs turn by turn. pollSkipped() then counts the reads not made.
// The 53C80 has no time of its own: its registers move on an access alone.
// The sound chip's status moves at its next sample, once ticked there.

#pragma once
#include <cstdint>

namespace pom68k {

inline constexpr int kPollForever = 0x7fffffff;

// `low`: the offset in the I/O page, on the boards that decode it alike
// ($10000 the 53C80, $10 apart, its pseudo-DMA in register 6; $14000 the
// sound chip). `ticked`: a sound read ticks the devices first.
template <class Scsi, class Asc>
int pollHoldIo(uint32_t low, const Scsi& scsi, const Asc& asc, bool ticked) {
    if (low >= 0x10000 && low < 0x12000)
        return (low >> 4 & 7) != 6 && !scsi.onAccess ? kPollForever : 0;
    if (low >= 0x14000 && low < 0x16000)
        return asc.onRead ? 0 : ticked ? asc.cyclesToNextEvent() : kPollForever;
    return 0;
}
template <class Scsi>
void pollSkippedIo(uint32_t low, Scsi& scsi, uint32_t reads) {
    if (low >= 0x10000 && low < 0x12000) scsi.reads += long(reads);
}

// The 68040 boards' sound chip, whose reads tick nothing. Their VIAs and,
// Quadra 700 apart, their SCC answer on an edge of the 783.36 kHz E clock:
// the turns there do not all cost the same, whatever a few of them did.
template <class Asc> int pollHoldSound(uint32_t low, const Asc& asc) {
    return low >= 0x14000 && low < 0x15000 && !asc.onRead ? kPollForever : 0;
}

}  // namespace pom68k
