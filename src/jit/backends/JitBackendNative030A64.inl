// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030's AArch64 emitter: the fetches of a run ──
// Included by JitBackendNative040.inl inside NativeBackend's body, behind
// JitBackendNative040A64.inl, whose emit() calls these members for a guest
// with an instruction cache (G::kICache). What a run may assume of it is
// JitBackendNative030.inl's comment.
//
// w22 the penalty of the last instruction that looked a longword up, w25 the
// cache tag of the run's 256-byte block (its address bits and the live
// supervisor bit), x26 the cache's data[0], x27 the host byte 0 of the run's
// 4 KB page, [sp, #kSumIn] x28 at entry.

    static constexpr uint32_t kSumIn = 120;

    // What the code emitted so far knows of the instruction cache: the
    // longword in the latch, and per line the block its tag names (1: not
    // known) with the longwords valid in it. A longword known valid is the
    // snapshot's: a run stores nothing, and proved it there.
    struct Fetch {
        uint32_t latch = ~0u;
        struct { uint32_t block = 1; uint8_t valid = 0; } line[16];
    };

    static uint32_t longAt(const Run& s, uint32_t addr) { return hostLong(s.page, addr & 0xFFCu); }
    static uint16_t pageWord(const Run& s, uint32_t addr) {
        return uint16_t(s.page[addr & 0xFFF] << 8 | s.page[(addr & 0xFFF) + 1]);
    }

    // (x0 the CpuSeam, x1 the page)
    void prologue030(Asm& a, const Run& s) const {
        a.movW(22, 0);
        a.movRegX(27, 1);
        ldrHot(a, L_, 9, L_.srS, 1);
        a.movW(25, s.pc0 & ~0xFFu);
        a.orrW(25, 25, 9);
        a.ldrLiteralX(26, icData_);
    }

    // The `words` fetches of one instruction from `addr` on, as
    // Moira::readInstr() makes them (ICache::served(), then ICache::fill()):
    // a word of the latch's longword costs nothing; a longword valid under
    // its tag is served by the cache; any other is read from memory, drops
    // its line when the tag was another's, goes into the cache and costs
    // s.cost cycles. All of them are proved first — the value the CPU would
    // be served is the snapshot's, else to `stale` with nothing changed —
    // then made. True: their penalty is in w22 (false: there is none).
    // Hit or miss, tag, longword and valid bit are written: on a hit they
    // are the values already there. No branch on it, a miss being as
    // frequent as a hit (measured, TODO.md § 68030).
    // (`stale()` makes that exit's label.)
    template <class Stale>
    bool fetches(Asm& a, const Run& s, Fetch& f, uint32_t addr, unsigned words, Stale stale) const {
        struct Need { uint32_t at; bool tagKnown, sameLine; } need[2];
        unsigned n = 0;
        for (unsigned i = 0; i < words; i++) {
            const uint32_t at = (addr + 2 * i) & ~3u, block = at & ~0xFFu;
            if (at == f.latch) continue;
            f.latch = at;
            bool known = false;
            for (const Long& l : longs_) known |= l.off == (at & 0xFFC);
            if (!known) longs_.push_back({at & 0xFFC, longAt(s, at)});
            auto& line = f.line[at >> 4 & 15];
            const uint8_t bit = uint8_t(1u << (at >> 2 & 3));
            if (line.block == block && (line.valid & bit)) continue;
            // (two longwords at most, and side by side: an instruction in
            // scope has three words)
            need[n] = {at, line.block == block, n && (need[0].at & ~15u) == (at & ~15u)};
            n++;
            if (line.block != block) line = {block, 0};
            line.valid |= bit;
        }
        if (!n) return false;
        const int staleL = stale();
        // Per longword: the line's valid bytes, its wanted tag, the
        // snapshot's value, its penalty. Scratch: w10, w12, w13.
        static constexpr unsigned kV[2] = {9, 0}, kT[2] = {11, 1}, kK[2] = {16, 3}, kP[2] = {14, 2};
        for (unsigned j = 0; j < n; j++) {
            const Need& x = need[j];
            const uint32_t slot = x.at >> 2 & 63, line = slot >> 2;
            const unsigned v = x.sameLine ? kV[0] : kV[j];
            if (!x.sameLine) {
                a.ldrW(v, 26, CpuSeam::PomICache030::kValid + 4 * line);
                if (!x.tagKnown) {
                    const int32_t delta = int32_t((x.at & ~0xFFu) - (s.pc0 & ~0xFFu));
                    a.ldrW(10, 26, CpuSeam::PomICache030::kTags + 4 * line);
                    if (delta >= 0) a.addImmW(kT[j], 25, unsigned(delta)); else a.subImmW(kT[j], 25, unsigned(-delta));
                    a.cmpW(10, kT[j]);
                    a.cselW(v, v, 31, Asm::EQ);
                }
            }
            a.ldrW(12, 26, 4 * slot);
            a.ldrW(13, 27, x.at & 0xFFC); a.rev32W(13, 13);
            a.ubfxW(kP[j], v, 8 * (slot & 3), 1);
            a.cmpImmW(kP[j], 0);
            a.cselW(12, 12, 13, Asm::NE);
            a.movW(13, s.cost);
            a.cselW(kP[j], 31, 13, Asm::NE);
            a.movW(kK[j], longAt(s, x.at));
            a.cmpW(12, kK[j]);
            a.bCond(Asm::NE, staleL);
        }
        for (unsigned j = 0; j < n; j++) {
            const Need& x = need[j];
            const uint32_t slot = x.at >> 2 & 63, line = slot >> 2;
            const unsigned v = x.sameLine ? kV[0] : kV[j];
            a.movW(13, 1u << (8 * (slot & 3))); a.orrW(v, v, 13);
            a.strW(v, 26, CpuSeam::PomICache030::kValid + 4 * line);
            if (!x.sameLine && !x.tagKnown) a.strW(kT[j], 26, CpuSeam::PomICache030::kTags + 4 * line);
            a.strW(kK[j], 26, 4 * slot);
        }
        if (n == 2) a.addW(22, kP[0], kP[1]); else a.movRegW(22, kP[0]);
        return true;
    }

    // exitAt()'s state for the 68030 (w3 the penalty register)
    template <bool due>
    static int exit030(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t penalty, const PostRec* posts) {
        const PostRec& p = posts[idx];
        const uint32_t prev = p.prev == 0 ? p.prevPc0
                            : (p.prev == 2 && iters) ? p.lastPc0 : c->pomReg().prev_pc0;
        if (p.stale) self(c)->stale_ = true;
        const int k = int(p.count + iters * p.loopLen);
        c->pomNativeExit030(p.pc, p.ird, p.irc, p.latch, p.pc0Done, prev, p.pen ? int(penalty) : 0, due);
        return k;
    }
