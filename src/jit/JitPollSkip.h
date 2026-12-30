// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The turns of a wait loop on a device register ──
// A ROM waits on a device by reading one register again and again:
//     @1  btst #6,$40(a3)     |   @1  move.b $804(a3),d0
//         dbne d1,@1          |       btst   #1,d0
//                             |       beq    @1
// Until the next thing a device does by itself, every turn is the last one
// again, a counter one less and the clock later. The engine makes these
// turns in one step. What it leaves is what the interpreter leaves, cycle
// for cycle: the turn is known from five in a row that left the CPU the same
// just after the read, and cost the same two by two, and the step ends before
//   - the wrapper's next device deadline and the end of the slice,
//   - the clock until which the board says the read holds
//     (MemoryHooks' owner: Memory::pollHold(), through CpuSeam::pomPollHold),
//   - the counter's last turn.
// The turn itself is decoded, so that nothing but the read reaches memory:
// one byte read of a fixed address, compares between data registers, and the
// branch back. The instructions between two reads are counted: with one
// branch, the last, they are these. An interrupt in between shows as more.
// Gate: jit_poll_skip_test (the turns made against the interpreter's), and
// jit_lockstep_board_test, whose engines must agree on every cycle.

#pragma once
#include "JitCpuSeam.h"
#include <algorithm>
#include <cstring>

namespace jit {

struct PollLoop {
    // From the words of the loop (`word(address, out)`: false when the CPU
    // would not take that word again from where it stands). `head`: the
    // read, `next`: the instruction after it.
    int length = 0;        // instructions in a turn, 0: not such a loop
    int counter = -1;      // DBcc's register

    // The opcodes of the read a turn starts with
    static bool reads(uint16_t op) {
        return (op & 0xFFC0) == 0x0800 || (op & 0xF1C0) == 0x0100 || (op & 0xFFC0) == 0x4A00 ||
               (op & 0xF1C0) == 0x1000 || (op & 0xFFC0) == 0x0C00;
    }
    template <class Word> bool decode(uint32_t head, uint32_t next, Word&& word) {
        length = 0;
        counter = -1;
        uint16_t op = 0, ext = 0;
        if (!word(head, op)) return false;
        uint32_t at = head + 2;
        uint32_t uses = 0;                       // data registers a turn reads or writes
        if ((op & 0xFFC0) == 0x0800) at += 2;                        // BTST #n,<ea>
        else if ((op & 0xF1C0) == 0x0100) uses |= 1u << (op >> 9 & 7);   // BTST Dn,<ea>
        else if ((op & 0xFFC0) == 0x4A00) {}                         // TST.B <ea>
        else if ((op & 0xF1C0) == 0x1000) uses |= 1u << (op >> 9 & 7);   // MOVE.B <ea>,Dn
        else if ((op & 0xFFC0) == 0x0C00) at += 2;                   // CMPI.B #n,<ea>
        else return false;
        switch (op >> 3 & 7) {
            case 2: break;                       // (An)
            case 5: at += 2; break;              // (d16,An)
            case 7: if ((op & 7) > 1) return false; at += (op & 7) ? 4 : 2; break;   // absolute
            default: return false;
        }
        if (at != next) return false;
        for (int n = 2; n <= 6; n++) {
            if (!word(at, op)) return false;
            if ((op & 0xF0F8) == 0x50C8) {       // DBcc
                if (!word(at + 2, ext) || at + 2 + uint32_t(int32_t(int16_t(ext))) != head) return false;
                counter = op & 7;
                if (uses >> counter & 1) return false;
                length = n;
                return true;
            }
            if ((op & 0xF000) == 0x6000) {       // Bcc
                if ((op & 0x0F00) == 0x0100 || (op & 0xFF) == 0xFF) return false;
                int32_t d = int8_t(op & 0xFF);
                if (!d) { if (!word(at + 2, ext)) return false; d = int16_t(ext); }
                if (at + 2 + uint32_t(d) != head) return false;
                length = n;
                return true;
            }
            uses |= 1u << (op & 7);
            if ((op & 0xFFF8) == 0x0800 || (op & 0xFFF8) == 0x0C00 || (op & 0xFFF8) == 0x0200) at += 4;   // BTST, CMPI.B, ANDI.B
            else if ((op & 0xFFF8) == 0x4A00) at += 2;                                                    // TST.B
            else if ((op & 0xF1F8) == 0x0100 || (op & 0xF1F8) == 0xB000) { uses |= 1u << (op >> 9 & 7); at += 2; }   // BTST, CMP.B
            else return false;
        }
        return false;
    }
};

// After an instruction Moira executed: the turns made, in instructions.
// `done`: the instructions of this window so far, that one included.
inline uint32_t CpuSeam::pomPollSkip(uint32_t done, int64_t clockTarget) {
    PomPoll& p = pomPoll;
    if (reg.prev_pc0 != p.head) [[likely]] { p.head = reg.prev_pc0; p.seen = 0; p.turns = 0; return 0; }
    // An instruction no such loop starts with, met again and again: not looked
    // at until another one comes between (a program's own loop that leaves one
    // instruction a turn to Moira paid all of the below each time)
    if (p.turns == PomPoll::kNever) [[likely]] return 0;
    if (++p.turns == 4) {
        u16 op = 0;
        if (pomPollWord(p.head, op) && !PollLoop::reads(op)) { p.turns = PomPoll::kNever; return 0; }
        p.turns = 0;
    }
    const u16 sr = getSR();
    const PomPoll::Time now{clock, *pomPeriphClock, budget.accumulated, budget.stalled};
    int counter = -1;
    bool same = p.seen && sr == p.sr && reg.pc0 == p.next && reg.ipl == p.ipl;
    for (int i = 0; same && i < 16; i++) {
        if (reg.r[i] == p.r[i]) continue;
        same = i < 8 && counter < 0 && reg.r[i] == ((p.r[i] & 0xFFFF0000u) | u16(p.r[i] - 1));
        counter = i;
    }
    const uint32_t length = done - p.done;
    const u8 icounter = mmu.mmu040.icounter, dcounter = mmu.mmu040.dcounter;
    uint32_t made = 0;
    // An odd cost leaves the clock's odd cycle every second turn: two turns
    // are the step, known from the two pairs before.
    // A read that ticks the devices does so before its own cycles are charged:
    // a tick on the clock itself is a deadline's, and no part of a turn.
    const int64_t cost = now.clock - p.at[1].clock, flushed = now.periph - p.at[1].periph;
    auto apart = [cost, flushed](const PomPoll::Time& a, const PomPoll::Time& b) {
        return a.clock - b.clock == cost && a.periph - b.periph == flushed && (!flushed || a.periph < a.clock) &&
               a.accumulated == b.accumulated && a.stalled == b.stalled;
    };
    if (same && length == p.length && p.seen >= 4 && cost > 0 && (flushed == 0 || flushed == cost) &&
        apart(now, p.at[1]) && apart(p.at[1], p.at[3]) && apart(p.at[0], p.at[2])) {
        PollLoop loop;
        if (loop.decode(p.head, reg.pc0, [this](u32 a, u16& w) { return pomPollWord(a, w); }) &&
            uint32_t(loop.length) == length && loop.counter == counter) {
            const int64_t end = std::min({*pomBatchDeadline, moira::i64(clockTarget), pomPollHold(this)});
            int64_t turns = end > clock ? (end - 1 - clock) / cost : 0;   // pairs
            if (counter >= 0) turns = std::min<int64_t>(turns, u16(reg.r[counter]) / 2);
            if (turns > 0) {
                const auto pairs = uint32_t(std::min<int64_t>(turns, 1 << 20)), k = 2 * pairs;
                if (counter >= 0) reg.r[counter] -= k;   // (no borrow: k is at most the low word)
                mmu.mmu040.icounter = u8((icounter + k * u32(icounter - p.icounter)) & 3);
                mmu.mmu040.dcounter = u8((dcounter + k * u32(dcounter - p.dcounter)) & 3);
                pomPollSkipped(this, k, pairs * cost, flushed != 0);
                made = k * length;
            }
        }
    }
    p.seen = same ? u8(std::min(p.seen + 1, 4)) : u8(1);
    if (made)                                    // (as if the turns had been seen)
        for (auto& t : p.at) { t.clock += clock - now.clock; if (flushed) t.periph += clock - now.clock; }
    p.length = length;
    p.at[3] = p.at[2];
    p.at[2] = p.at[1];
    p.at[1] = p.at[0];
    p.at[0] = {clock, *pomPeriphClock, budget.accumulated, budget.stalled};
    std::memcpy(p.r, &reg.r[0], sizeof p.r);
    p.sr = sr;
    p.next = reg.pc0;
    p.ipl = reg.ipl;
    p.icounter = mmu.mmu040.icounter;
    p.dcounter = mmu.mmu040.dcounter;
    p.done = done + made;
    return made;
}

// The word a fetch at `a` would take in the loop: from the 68030's
// instruction cache when it is on (a word it does not hold is refused), else
// from the memory behind the page.
inline bool CpuSeam::pomPollWord(u32 a, u16& w) {
    const u8* host = nullptr;
    if (cpuModel == moira::CPUModel::M68030) {
        if (iCache.active) {
            if (!pomICache.data || !pomICacheHolds(a & ~3u)) return false;
            const u32 v = pomICache.data[a >> 2 & 63];
            w = u16(a & 2 ? v : v >> 16);
            return true;
        }
        u32 phys = a;
        if (mmu.mmu030.isEnabled()) {
            const auto* e = pomAtc030(a, reg.sr.s ? 6 : 2, false);
            if (!e) return false;
            phys = e->physical | (a & mmu.mmu030.pageMask());
        }
        host = fillWindow(phys & ~3u);
        if (host) host += phys & 2;
    } else {
        host = pomDirectCovers(a) ? pomDirectHostAt(a) : nullptr;
    }
    if (!host) return false;
    w = u16(host[0] << 8 | host[1]);
    return true;
}

}  // namespace jit
