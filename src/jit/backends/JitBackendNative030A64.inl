// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030's AArch64 emitter: the fetches of a run ──
// Included by JitBackendNative040.inl inside NativeBackend's body, behind
// JitBackendNative040A64.inl, whose emit() calls these members for a guest
// with an instruction cache (G::kICache). What a run may assume of it is
// JitBackendNative030.inl's comment.
//
// x22 the penalty of the last instruction that had one (its fills, and
// compareLess()'s cycle: signed), w25 the
// cache tag of the run's 256-byte block (its address bits and the live
// supervisor bit), x26 the cache's data[0], x27 the host byte 0 of the run's
// 4 KB page, [sp, #kSumIn] x28 at entry.

    static constexpr uint32_t kSumIn = 120;

    // What the code emitted so far knows of the instruction cache: the
    // longword in the latch, and per line the block its tag names (1: not
    // known) with the longwords valid in it. A longword known valid is the
    // snapshot's: the run proved it there, and a store does not reach the
    // instruction cache.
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
    // (`prove`: the proof alone, nothing made.)
    template <class Stale>
    bool fetches(Asm& a, const Run& s, Fetch& f, uint32_t addr, unsigned words, Stale stale,
                 bool prove = false) const {
        // `line`: the first of them in its cache line, whose registers it shares
        struct Need { uint32_t at; bool tagKnown; unsigned line; } need[3];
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
            // (three longwords at most, side by side: an instruction in
            // scope has five words)
            need[n] = {at, line.block == block, n && (need[n - 1].at & ~15u) == (at & ~15u) ? need[n - 1].line : n};
            n++;
            if (line.block != block) line = {block, 0};
            line.valid |= bit;
        }
        if (!n) return false;
        const int staleL = stale();
        // Per longword: the line's valid bytes, its wanted tag, the
        // snapshot's value, its penalty. Scratch: w10, w12, w13.
        static constexpr unsigned kV[3] = {9, 0, 4}, kT[3] = {11, 1, 5}, kK[3] = {16, 3, 6}, kP[3] = {14, 2, 7};
        for (unsigned j = 0; j < n; j++) {
            const Need& x = need[j];
            const uint32_t slot = x.at >> 2 & 63, line = slot >> 2;
            const unsigned v = kV[x.line];
            if (x.line == j) {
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
        if (prove) return true;
        for (unsigned j = 0; j < n; j++) {
            const Need& x = need[j];
            const uint32_t slot = x.at >> 2 & 63, line = slot >> 2;
            const unsigned v = kV[x.line];
            a.movW(13, 1u << (8 * (slot & 3))); a.orrW(v, v, 13);
            a.strW(v, 26, CpuSeam::PomICache030::kValid + 4 * line);
            if (x.line == j && !x.tagKnown) a.strW(kT[j], 26, CpuSeam::PomICache030::kTags + 4 * line);
            a.strW(kK[j], 26, 4 * slot);
        }
        if (n >= 2) a.addW(22, kP[0], kP[1]); else a.movRegW(22, kP[0]);
        if (n == 3) a.addW(22, 22, kP[2]);
        return true;
    }

    // ── Data reads ──────────────────────────────────────────────────────
    static uint32_t readStep(const DirectInstr& d) { return (d.an == 7 && d.size == 1) ? 2u : uint32_t(d.size); }
    // CMP and CMPA of an operand not at an absolute address cost one cycle less
    // than the 68020's table (Moira::cmpEaAdjustment030())
    static bool compareLess(const DirectInstr& d) {
        return (d.op == Op::LdCmp || d.op == Op::CmpaM) && d.mode != 7 && d.mode != 8;
    }
    void readAddress(Asm& a, const Run& s, const Item& it) const {
        if (it.d.op == Op::Unlk) ldA(a, 1, it.d.ry); else eaInto(a, s, it, readStep(it.d));
    }
    // The operand into w17 from the data cache (DCache::read()'s hit), or to
    // `miss` with nothing changed: another tag, a longword not valid, an
    // operand over two longwords. The bits above its size are not cleared.
    // w25's low byte is the tag's: the supervisor bit.
    void readHit(Asm& a, const Run& s, const Item& it, int miss) const {
        const int sz = it.d.size;
        readAddress(a, s, it);
        if (sz > 1) {
            a.ubfxW(5, 1, 0, 2);
            if (sz == 4) a.cbnzW(5, miss); else { a.cmpImmW(5, 3); a.bCond(Asm::EQ, miss); }
        }
        if (dcData_ > icData_ && dcData_ - icData_ < 4096) a.addImmX(8, 26, unsigned(dcData_ - icData_));
        else a.ldrLiteralX(8, dcData_);
        a.ubfxW(6, 1, 4, 4); a.addXlsl(6, 8, 6, 2); a.ldrW(6, 6, CpuSeam::PomICache030::kTags);
        a.movRegW(7, 1); a.bfiW(7, 25, 0, 8);
        a.cmpW(6, 7); a.bCond(Asm::NE, miss);
        a.ubfxW(4, 1, 2, 6);
        a.addXlsl(6, 8, 4, 0); a.ldrB(6, 6, CpuSeam::PomICache030::kValid);
        a.cbzW(6, miss);
        a.addXlsl(4, 8, 4, 2); a.ldrW(17, 4, 0);
        if (sz == 4) return;
        // >> 8 * (4 - size - offset)
        if (sz == 1) a.ubfxW(5, 1, 0, 2);
        a.movW(6, 4u - unsigned(sz)); a.subW(5, 6, 5); a.lslW(5, 5, 3);
        a.lsrVarW(17, 17, 5);
    }
    // The other reads. The instruction's extension words made the address: the
    // ones it fetches itself are proved (against what the code knew before
    // it, `f`) before the read may insert a longword; the fetches
    // themselves come after, as on a hit.
    template <class Stale>
    void readCold(Asm& a, const Run& s, const Item& it, Fetch f, int miss, int have, int refuseL, Stale stale) const {
        a.bind(miss);
        fetches(a, s, f, it.pc0 + 4, it.fetches, stale, true);
        readAddress(a, s, it);
        a.movRegX(0, 19);
        a.movW(2, uint32_t(it.d.size));
        a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&readHelper));
        a.blr(9);
        a.cbzX(0, refuseL);
        a.movRegW(17, 0);
        a.b(have);
    }
    static uint64_t readHelper(CpuSeam* c, uint32_t ea, uint32_t size) {
        return c->pomNative030Read(ea, size, self(c)->ports_.data());
    }

    // ── Data writes ─────────────────────────────────────────────────────
    // The 68030's own timings where direct040's table is the 68020's column:
    // Moira::execBsr(), execJsr(), execRts()
    static unsigned cycles030(const DirectInstr& d) {
        switch (d.op) {
            case Op::BsrB: case Op::BsrW: case Op::BsrL: return 6;
            case Op::Rts: return 9;
            case Op::Jsr: return (d.mode == 6 || d.mode == 10) ? 10 : (d.mode == 5 || d.mode == 9) ? 8 : 6;
            default: return d.cycles;
        }
    }
    // Out of line, after the run: a page not in stores_, a cache update over
    // two longwords, and a read (readCold()) with what the code knew before it
    struct Cold030 {
        enum Kind : uint8_t { Page, Cache, Read } kind;
        int from, back, refuse = 0, stale = 0;
        unsigned size = 0, value = 0;
        const Item* it = nullptr;
        Fetch before{};
    };
    mutable std::vector<Cold030> cold030_;

    // The store of `size` bytes at w1: its host byte in x17, its address in
    // w8, else to `refuseL` with nothing changed
    void storeProof(Asm& a, unsigned size, int refuseL) const {
        using P = CpuSeam::PomPage030;
        const int miss = a.label(), have = a.label();
        a.movRegW(8, 1);
        if (size > 1) { a.addImmW(3, 1, size - 1); a.lsrW(3, 3, 12); } else a.lsrW(3, 1, 12);
        a.ubfxW(4, 1, 12, 5);
        a.ldrLiteralX(7, reinterpret_cast<uint64_t>(stores_.data())); a.addXlsl(4, 7, 4, 6);
        a.ldrW(5, 4, 0); a.cmpW(5, 3); a.bCond(Asm::NE, miss);   // over a page's end: another tag
        a.ldrX(6, 4, offsetof(P, entry));
        a.ldrX(5, 6, 0); a.ldrX(7, 4, offsetof(P, pages)); a.cmpX(5, 7); a.bCond(Asm::NE, miss);
        a.ldrX(5, 6, 8); a.ldrX(7, 4, offsetof(P, state)); a.lslX(5, 5, 8); a.cmpX(5, 7); a.bCond(Asm::NE, miss);
        a.ldrX(5, 4, offsetof(P, delta)); a.addXuxtw(17, 5, 1);
        Cold030 c{Cold030::Page, miss, have, refuseL};
        c.size = size;
        cold030_.push_back(c);
        a.bind(have);
    }
    static uint8_t* storePage(CpuSeam* c, uint32_t ea, uint32_t span) {
        if ((ea ^ (ea + span - 1)) >> 12) return nullptr;
        auto& e = self(c)->stores_[ea >> 12 & (kStores030 - 1)];
        CpuSeam::PomPage030 n;
        if (!c->pomNative030Store(ea, n)) return nullptr;
        e = n;
        return reinterpret_cast<uint8_t*>(e.delta + ea);
    }
    // The instruction's own fetches come after its store, and were proved
    // before it: a store into their longwords is Moira's. Later instructions
    // prove theirs after it.
    static void fetchRange(const Item& it, uint32_t& lo, uint32_t& hi) {
        lo = (it.pc0 + 4) & 0xFFCu;
        hi = (((it.pc0 + 4) & 0xFFFu) + 2 * it.fetches - 1 | 3u) + 1;
    }
    static void ownFetches(Asm& a, const Item& it, unsigned size, int refuseL) {
        uint32_t lo, hi;
        fetchRange(it, lo, hi);
        a.subX(10, 17, 27);
        if (lo >= size - 1) a.subImmX(10, 10, lo - (size - 1)); else a.addImmX(10, 10, size - 1 - lo);
        a.cmpImmX(10, hi - lo + size - 1);
        a.bCond(Asm::CC, refuseL);
    }
    // The store of w`v` (9, 11 or 31) at x17, and the data cache's part
    // (DCache::write()), for the address in w8. The instruction's last act.
    void storeMake(Asm& a, const Run& s, unsigned size, unsigned v) const {
        using D = CpuSeam::PomICache030;
        const int over = a.label(), done = a.label();
        storeBE(a, v, 17, 0, int(size));
        if (size > 1) {
            a.ubfxW(5, 8, 0, 2);
            if (size == 4) a.cbnzW(5, over); else { a.cmpImmW(5, 3); a.bCond(Asm::EQ, over); }
            Cold030 c{Cold030::Cache, over, done};
            c.size = size; c.value = v;
            cold030_.push_back(c);
        }
        if (dcData_ > icData_ && dcData_ - icData_ < 4096) a.addImmX(4, 26, unsigned(dcData_ - icData_));
        else a.ldrLiteralX(4, dcData_);
        a.ubfxW(6, 8, 4, 4); a.addXlsl(6, 4, 6, 2);      // its line
        a.ldrW(7, 6, D::kTags);
        a.movRegW(10, 8); a.bfiW(10, 25, 0, 8);
        a.ubfxW(12, 8, 2, 6);                            // its longword
        if (size == 4 && s.allocate) {
            // held or not, it is there after: another tag's longwords go
            a.ldrW(5, 6, D::kValid);
            a.cmpW(7, 10); a.cselW(5, 5, 31, Asm::EQ);
            a.ubfxW(7, 8, 2, 2); a.lslW(7, 7, 3); a.movW(13, 1); a.lslVarW(13, 13, 7); a.orrW(5, 5, 13);
            a.strW(5, 6, D::kValid); a.strW(10, 6, D::kTags);
            a.addXlsl(12, 4, 12, 2); a.strW(v, 12, 0);
            a.bind(done);
            return;
        }
        const int absent = a.label();
        a.addXlsl(5, 4, 12, 0); a.ldrB(13, 5, D::kValid);
        a.cmpW(7, 10); a.cselW(13, 13, 31, Asm::EQ);
        a.cbzW(13, s.allocate ? absent : done);
        a.addXlsl(12, 4, 12, 2);
        if (size == 4) a.strW(v, 12, 0);
        else {
            // byte `offset` of the longword, whose host order is reversed
            a.ubfxW(7, 8, 0, 2); a.movW(10, 4 - size); a.subW(7, 10, 7); a.addXuxtw(12, 12, 7);
            if (size == 2) a.strH(v, 12, 0); else a.strB(v, 12, 0);
        }
        if (s.allocate) {
            a.b(done);
            a.bind(absent);
            a.strB(31, 5, D::kValid);                    // whatever its tag
        }
        a.bind(done);
    }
    static void storeCache(CpuSeam* c, uint32_t ea, uint32_t size, uint32_t v) { c->pomNative030Cache(ea, size, v); }

    // The instructions that write data, UNLK, and MOVEM both ways. Every
    // proof, then the fetches, then the effects. `pen`: fetches()'s answer.
    template <class Stale>
    bool data030(Asm& a, const Run& s, const Item& it, Fetch& f, int refuseL, Stale stale, bool& pen) const {
        const DirectInstr& d = it.d;
        const unsigned sz = d.size;
        const uint32_t step = readStep(d);
        auto fetch = [&] { pen = fetches(a, s, f, it.pc0 + 4, it.fetches, stale); };
        auto read = [&] {
            Cold030 c{Cold030::Read, a.label(), a.label(), refuseL, stale()};
            c.it = &it; c.before = f;
            readHit(a, s, it, c.from);
            a.bind(c.back);
            cold030_.push_back(c);
        };
        auto spill = [&] { a.strX(17, 31, kScratch); a.strW(8, 31, kTarget); };
        auto unspill = [&] { a.ldrX(17, 31, kScratch); a.ldrW(8, 31, kTarget); };
        switch (d.op) {
            case Op::StMove: case Op::ClrM:
                eaInto(a, s, it, step);
                storeProof(a, sz, refuseL);
                ownFetches(a, it, sz, refuseL);
                fetch();
                if (d.op == Op::ClrM) {
                    stepAn(a, d, step);
                    moveFlagsConst(a, int(sz), 0);
                    strHot(a, L_, 31, L_.writeBuffer, 2);
                    storeMake(a, s, sz, 31);
                    return true;
                }
                ldR(a, 9, d.ry);
                if (sz == 4 && d.mode != 4) a.lsrW(10, 9, 16);
                else if (sz == 1) a.ubfxW(10, 9, 0, 8);
                else a.movRegW(10, 9);
                strHot(a, L_, 10, L_.writeBuffer, 2);
                stepAn(a, d, step);
                moveFlags(a, int(sz), 9);
                storeMake(a, s, sz, 9);
                return true;
            case Op::Rmw:
                eaInto(a, s, it, step);
                storeProof(a, sz, refuseL);
                ownFetches(a, it, sz, refuseL);
                spill();
                read();
                fetch();
                stepAn(a, d, step);
                a.movRegW(10, 17);
                if (sz < 4) a.ubfxW(10, 10, 0, 8 * sz);
                ldD(a, 9, d.rx);
                switch (d.sub) {
                    case 0: arith(a, int(sz), false, true, true); break;
                    case 1: arith(a, int(sz), true, true, true); break;
                    case 2: a.andW(11, 9, 10); moveFlags(a, int(sz), 11); break;
                    case 3: a.orrW(11, 9, 10); moveFlags(a, int(sz), 11); break;
                    default: a.eorW(11, 9, 10); moveFlags(a, int(sz), 11); break;
                }
                if (d.sub >= 2) {
                    if (sz == 4) a.lsrW(12, 11, 16); else if (sz == 1) a.ubfxW(12, 11, 0, 8); else a.movRegW(12, 11);
                    strHot(a, L_, 12, L_.writeBuffer, 2);
                }
                unspill();
                storeMake(a, s, sz, 11);
                return true;
            case Op::MoveMM: {
                const uint32_t dstep = (d.dr == 7 && sz == 1) ? 2u : uint32_t(sz);
                // from An as the source's (An)+ or -(An) leaves it
                formEa(a, s, d.dm, d.dr, it.firstExt + unsigned(eaExt(d.mode)), dstep, 1);
                if (d.dm >= 2 && d.dm <= 6 && d.dr == d.an) {
                    if (d.mode == 3) a.addImmW(1, 1, step);
                    if (d.mode == 4) a.subImmW(1, 1, step);
                }
                storeProof(a, sz, refuseL);
                ownFetches(a, it, sz, refuseL);
                spill();
                read();
                fetch();
                a.movRegW(9, 17);
                if (sz == 1) a.ubfxW(9, 9, 0, 8);
                stepAn(a, d, step);
                if (d.dm != 8) {
                    if (sz == 4 && d.dm != 4) a.lsrW(10, 9, 16); else a.movRegW(10, 9);
                    strHot(a, L_, 10, L_.writeBuffer, 2);
                }
                if (d.dm == 3 || d.dm == 4) {
                    ldA(a, 10, d.dr);
                    if (d.dm == 3) a.addImmW(10, 10, dstep); else a.subImmW(10, 10, dstep);
                    stA(a, 10, d.dr);
                }
                moveFlags(a, int(sz), 9);
                unspill();
                storeMake(a, s, sz, 9);
                return true;
            }
            case Op::Pea: case Op::LinkW:
                ldA(a, 1, 7); a.subImmW(1, 1, 4);
                storeProof(a, 4, refuseL);
                ownFetches(a, it, 4, refuseL);
                fetch();
                if (d.op == Op::Pea) {
                    formEa(a, s, d.mode, d.an, it.firstExt, 4, 11);
                    stA(a, 8, 7);
                } else {
                    ldA(a, 11, d.ry);
                    stA(a, 8, d.ry);
                    a.movW(10, uint32_t(int32_t(int16_t(word(s, it.firstExt)))));
                    a.addW(10, 8, 10);
                    stA(a, 10, 7);
                }
                storeMake(a, s, 4, 11);
                return true;
            case Op::Unlk:
                read();
                fetch();
                ldA(a, 10, d.ry);
                if (d.ry != 7) a.addImmW(10, 10, 4);
                stA(a, 10, 7);
                stA(a, 17, d.ry);
                return true;
            case Op::MovemLoad: case Op::MovemStore: {
                const uint32_t list = word(s, it.firstExt), n = uint32_t(std::popcount(list));
                const bool load = d.op == Op::MovemLoad;
                auto call = [&](uint64_t fn) {
                    a.movRegX(0, 19);
                    if (d.mode == 4) { ldA(a, 1, d.an); a.subImmW(1, 1, n * sz); } else eaInto(a, s, it, sz);
                    a.movW(2, list | sz << 16 | uint32_t(load) << 20 | uint32_t(d.mode) << 24 | uint32_t(d.an) << 28);
                    uint32_t lo, hi;
                    fetchRange(it, lo, hi);
                    a.addImmX(3, 27, lo); a.movW(4, hi - lo);
                    a.ldrLiteralX(9, fn);
                    a.blr(9);
                };
                call(reinterpret_cast<uint64_t>(&movemProof));
                a.cbzX(0, refuseL);
                fetch();
                call(reinterpret_cast<uint64_t>(&movemMake));
                return true;
            }
            default:
                return false;
        }
    }
    // MOVEM, its list in one 4 KB page: pack = list | size << 16 | load << 20
    // | mode << 24 | An << 28; [code, code + bytes) its own fetches
    static uint64_t movemProof(CpuSeam* c, uint32_t ea, uint32_t pack, const uint8_t* code, uint32_t bytes) {
        const uint32_t size = pack >> 16 & 15, n = uint32_t(std::popcount(pack & 0xFFFF));
        const bool load = pack >> 20 & 1;
        const uint32_t span = n * size + (load && size == 2 ? 2 : 0);   // .W reads a word too many
        if (load) {
            if ((ea ^ (ea + span - 1)) >> 12) return 0;
            // (counted: a list may end the address space)
            uint32_t at = ea & ~3u;
            for (uint32_t k = ((ea & 3) + span + 3) >> 2; k; k--, at += 4)
                if (!c->pomNative030Read(at, 4, self(c)->ports_.data(), false)) return 0;
            return 1;
        }
        uint8_t* p = storePage(c, ea, span);
        if (!p || (p < code + bytes && code < p + span)) return 0;
        self(c)->span_ = p;
        return 1;
    }
    static void movemMake(CpuSeam* c, uint32_t ea, uint32_t pack, const uint8_t*, uint32_t) {
        const uint32_t size = pack >> 16 & 15, mode = pack >> 24 & 15, an = pack >> 28;
        auto& r = c->pomReg().r;
        if (pack >> 20 & 1) {
            for (uint32_t i = 0; i < 16; i++) {
                if (!(pack >> i & 1)) continue;
                const uint32_t v = uint32_t(c->pomNative030Read(ea, size, self(c)->ports_.data()));
                r[i] = size == 2 ? uint32_t(int32_t(int16_t(v))) : v;
                ea += size;
            }
            if (mode == 3) r[8 + an] = ea;
            if (size == 2) c->pomNative030Read(ea, 2, self(c)->ports_.data());
            return;
        }
        uint8_t* p = self(c)->span_;
        uint32_t at = ea;
        for (uint32_t i = 0; i < 16; i++) {
            if (!(pack >> (mode == 4 ? 15 - i : i) & 1)) continue;   // -(An)'s list is reversed
            uint32_t v = r[i];
            if (mode == 4 && i == 8 + an) v -= size;
            for (uint32_t k = 0; k < size; k++) p[at - ea + k] = uint8_t(v >> 8 * (size - 1 - k));
            c->pomNative030Cache(at, size, v);
            at += size;
        }
        if (mode == 4) r[8 + an] = ea;
    }

    // BSR, JSR, JMP and RTS end a run, at any target whose two fetches
    // pomNative030Target() proves: made there by the core's own cache
    // (nothing of them is compiled in), after the push, as Moira does.
    template <class Stale>
    void call030(Asm& a, const Run& s, const Item& it, Fetch& f, int refuseL, Stale stale) const {
        const DirectInstr& d = it.d;
        auto call = [&](uint64_t fn) { a.movRegX(0, 19); a.ldrLiteralX(9, fn); a.blr(9); };
        if (d.op == Op::Rts) {
            call(reinterpret_cast<uint64_t>(&returnFlow));
            a.cbzX(0, refuseL);
            a.subImmW(22, 0, 1);
            return;
        }
        const bool push = d.op != Op::Jmp;
        uint32_t ext = 0;            // the words it fetches itself, before the push
        if (d.op == Op::Jsr || d.op == Op::Jmp) {
            formEa(a, s, d.mode, d.an, it.firstExt, 4, 1);
            ext = d.mode == 8;
        } else {
            a.movW(1, it.pc0 + 2 + (d.op == Op::BsrB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                  : d.op == Op::BsrW ? uint32_t(int32_t(int16_t(word(s, it.firstExt))))
                                  : uint32_t(word(s, it.firstExt)) << 16 | word(s, it.firstExt + 1)));
            ext = d.op == Op::BsrL;
        }
        call(reinterpret_cast<uint64_t>(push ? &callProof : &jumpProof));
        a.cbzX(0, refuseL);
        const bool pen = ext && fetches(a, s, f, it.pc0 + 4, ext, stale);
        a.movW(1, it.next);
        call(reinterpret_cast<uint64_t>(push ? &callMake : &jumpMake));
        if (pen) a.addW(22, 22, 0); else a.movRegW(22, 0);
    }
    static bool target030(CpuSeam* c, uint32_t target) {
        Flow& f = self(c)->flow_;
        f.pc = target;
        return c->pomNative030Target(target, self(c)->ports_.data(), f.cost);
    }
    static uint64_t jumpProof(CpuSeam* c, uint32_t target) { return target030(c, target); }
    static int jumpMake(CpuSeam* c, uint32_t) {
        Flow& f = self(c)->flow_;
        return c->pomNative030Flow(f.pc, f.cost, f.words);
    }
    static uint64_t callProof(CpuSeam* c, uint32_t target) {
        if (!target030(c, target)) return 0;
        self(c)->span_ = storePage(c, c->pomReg().sp - 4, 4);
        return self(c)->span_ != nullptr;
    }
    static int callMake(CpuSeam* c, uint32_t next) {
        const uint32_t sp = c->pomReg().sp -= 4;
        uint8_t* p = self(c)->span_;
        for (int k = 0; k < 4; k++) p[k] = uint8_t(next >> (24 - 8 * k));
        c->pomNative030Cache(sp, 4, next);
        return jumpMake(c, 0);
    }
    // 1 + the penalty, 0 a refusal
    static uint64_t returnFlow(CpuSeam* c) {
        auto* b = self(c);
        const uint32_t sp = c->pomReg().sp;
        const uint64_t v = c->pomNative030Read(sp, 4, b->ports_.data(), false);
        if (!v || !target030(c, uint32_t(v))) return 0;
        c->pomNative030Read(sp, 4, b->ports_.data());
        c->pomReg().sp = sp + 4;
        return 1 + uint64_t(jumpMake(c, 0));
    }

    void emitCold030(Asm& a, const Run& s) const {
        for (size_t i = 0; i < cold030_.size(); i++) {
            const Cold030 c = cold030_[i];
            if (c.kind == Cold030::Read) {
                readCold(a, s, *c.it, c.before, c.from, c.back, c.refuse, [&] { return c.stale; });
                continue;
            }
            a.bind(c.from);
            if (c.kind == Cold030::Page) a.strW(1, 31, kTarget);
            else { a.movRegW(3, c.value); a.movRegW(1, 8); }
            a.movRegX(0, 19);
            a.movW(2, c.size);
            a.ldrLiteralX(9, c.kind == Cold030::Page ? reinterpret_cast<uint64_t>(&storePage)
                                                     : reinterpret_cast<uint64_t>(&storeCache));
            a.blr(9);
            if (c.kind == Cold030::Page) {
                a.cbzX(0, c.refuse);
                a.movRegX(17, 0);
                a.ldrW(8, 31, kTarget);
            }
            a.b(c.back);
        }
        cold030_.clear();
    }

    // exitAt()'s state for the 68030 (w3 the penalty register)
    template <bool due>
    static int exit030(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t penalty, const PostRec* posts) {
        const PostRec& p = posts[idx];
        const uint32_t prev = p.prev == 0 ? p.prevPc0
                            : (p.prev == 2 && iters) ? p.lastPc0 : c->pomReg().prev_pc0;
        if (p.stale) self(c)->stale_ = true;
        const int k = int(p.count + iters * p.loopLen);
        if (p.words) {               // a target only the run knew (call030())
            const Flow& f = self(c)->flow_;
            const uint32_t latch = *c->pomICache.latchData;
            c->pomNativeExit030(f.pc + 2, f.words[0], f.words[1], latch, p.pc0Done, prev, int(penalty), false, due);
            return k;
        }
        c->pomNativeExit030(p.pc, p.ird, p.irc, p.latch, p.pc0Done, prev, p.pen ? int(penalty) : 0, p.fclData, due);
        return k;
    }
