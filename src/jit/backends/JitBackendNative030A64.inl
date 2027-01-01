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
// 4 KB page.

    // (x0 the CpuSeam, x1 the page)
    void prologue030(Asm& a) const {
        a.movRegX(27, 1);
        a.ldrLiteralX(26, icData_);
    }
    // ... what is the run's own: a link enters here
    void entry030(Asm& a, const Run& s) const {
        a.movW(21, 0);
        a.movW(22, 0);
        ldrHot(a, L_, 9, L_.srS, 1);
        a.movW(25, s.pc0 & ~0xFFu);
        a.orrW(25, 25, 9);
    }
    // The exit of post `idx` through its link, else past this code. The
    // state after it stays in the registers and in `chain_` (pend).
    void follow(Asm& a, const std::vector<PostRec>& posts, uint32_t idx) const {
        const PostRec& p = posts[idx];
        const int none = a.label();
        a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&p.link->target));
        a.ldrX(9, 9, 0);
        a.cbzX(9, none);
        a.ldrLiteralX(12, reinterpret_cast<uint64_t>(&chain_));
        a.ldrW(10, 12, offsetof(Chain, carry));
        a.addImmW(10, 10, p.count);
        if (p.loopLen) { a.movW(11, p.loopLen); a.mulW(11, 11, 21); a.addW(10, 10, 11); }
        a.strW(10, 12, offsetof(Chain, carry));
        a.strW(p.pen ? 22 : 31, 12, offsetof(Chain, pendPen));
        a.ldrLiteralX(11, reinterpret_cast<uint64_t>(&p));
        a.strX(11, 12, offsetof(Chain, pend));
        a.movW(11, p.pc0Done);
        strHot(a, L_, 11, L_.prevPc0, 4);
        a.br(9);
        a.bind(none);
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
        Need need[3];
        const unsigned n = plan(s, f, addr, words, need);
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
    void readAddress(Asm& a, const Run& s, const Item& it) const {
        if (it.d.op == Op::Aux) auxAddr(a, it.aux->src, 1);
        else if (it.d.op == Op::Unlk) ldA(a, 1, it.d.ry); else eaInto(a, s, it, readStep(it.d));
    }
    // The host byte of the `size` bytes at w1 into x17, from the page table at
    // `table` (stores_ or the CPU's pomReads030, whose entries are laid out
    // alike), else to `miss` (w3 to w6)
    void pageLookup(Asm& a, unsigned size, uint64_t table, int miss) const {
        using P = CpuSeam::PomPage030;
        static_assert(sizeof(P) == 64 && kStores030 == 32 && CpuSeam::kPomPages030 == 32, "the emitted page lookup's layout");
        if (size > 1) { a.addImmW(3, 1, size - 1); a.lsrW(3, 3, 12); } else a.lsrW(3, 1, 12);
        a.ubfxW(4, 1, 12, 5);
        a.ldrLiteralX(17, table); a.addXlsl(4, 17, 4, 6);
        a.ldrW(5, 4, 0); a.cmpW(5, 3); a.bCond(Asm::NE, miss);   // over a page's end: another tag
        a.ldrX(6, 4, offsetof(P, entry));
        a.ldrX(5, 6, 0); a.ldrX(17, 4, offsetof(P, pages)); a.cmpX(5, 17); a.bCond(Asm::NE, miss);
        a.ldrX(5, 6, 8); a.ldrX(17, 4, offsetof(P, state)); a.lslX(5, 5, 8); a.cmpX(5, 17); a.bCond(Asm::NE, miss);
        a.ldrX(5, 4, offsetof(P, delta)); a.addXuxtw(17, 5, 1);
    }
    // The operand into w17 from the data cache (DCache::read()'s hit), or to
    // `miss` with nothing changed: another tag, a longword not valid, an
    // operand over two longwords. The bits above its size are not cleared.
    // w25's low byte is the tag's: the supervisor bit.
    void readHit(Asm& a, const Run& s, const Item& it, int miss) const {
        const int sz = it.d.size;
        readAddress(a, s, it);
        if (s.uncached()) {
            pageLookup(a, unsigned(sz), readPages_, miss);
            loadBE(a, 17, 17, 0, sz);
            return;
        }
        if (sz > 1) {
            a.ubfxW(5, 1, 0, 2);
            if (sz == 4) a.cbnzW(5, miss); else { a.cmpImmW(5, 3); a.bCond(Asm::EQ, miss); }
        }
        unsigned base = 26, at = unsigned(dcData_ - icData_);
        if (!(dcData_ > icData_ && dcData_ - icData_ < 2048 && !(at & 3))) { a.ldrLiteralX(3, dcData_); base = 3; at = 0; }
        a.ubfxW(6, 1, 4, 4); a.addXlsl(6, base, 6, 2); a.ldrW(6, 6, at + CpuSeam::PomICache030::kTags);
        a.movRegW(17, 1); a.bfiW(17, 25, 0, 8);
        a.cmpW(6, 17); a.bCond(Asm::NE, miss);
        a.ubfxW(4, 1, 2, 6);
        a.addXlsl(6, base, 4, 0); a.ldrB(6, 6, at + CpuSeam::PomICache030::kValid);
        a.cbzW(6, miss);
        a.addXlsl(4, base, 4, 2); a.ldrW(17, 4, at);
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
        if ((s.mode & 5) == 1) routineCall(a, rt_.read[std::countr_zero(unsigned(it.d.size))]);
        else { a.movW(9, uint32_t(it.d.size)); routineCall(a, rt_.readAny); }   // (off, or frozen)
        a.cbzX(17, refuseL);
        a.b(have);
    }
    // ── Data writes ─────────────────────────────────────────────────────
    // Out of line, after the run: a page not in stores_, a cache update over
    // two longwords, and a read (readCold()) with what the code knew before it
    struct Cold030 {
        enum Kind : uint8_t { Page, Cache, Read, Movem, Call } kind;
        int from, back, refuse = 0, stale = 0;
        unsigned size = 0, value = 0;
        const Item* it = nullptr;
        Fetch before{};
        Live live{};
    };
    mutable std::vector<Cold030> cold030_;

    // The store of `size` bytes at w1: its host byte in x17, its address in
    // w8, else to `refuseL` with nothing changed
    void storeProof(Asm& a, unsigned size, int refuseL) const {
        const int miss = a.label(), have = a.label();
        a.movRegW(8, 1);
        pageLookup(a, size, reinterpret_cast<uint64_t>(stores_.data()), miss);
        Cold030 c{Cold030::Page, miss, have, refuseL};
        c.size = size; c.live = v_;
        cold030_.push_back(c);
        a.bind(have);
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
        storeBE(a, v, 17, 0, int(size));
        if (s.uncached()) return;
        const int over = a.label(), done = a.label();
        // Where one may allocate, an inhibited page's goes through storeCache(),
        // as one over two longwords does
        auto inhibited = [&](unsigned t, unsigned u) {
            a.ldrLiteralX(t, reinterpret_cast<uint64_t>(stores_.data()) + offsetof(CpuSeam::PomPage030, inhibited));
            a.ubfxW(u, 8, 12, 5); a.addXlsl(t, t, u, 6); a.ldrW(t, t, 0); a.cbnzW(t, over);
        };
        if (size == 4 && s.allocate()) inhibited(17, 5);
        if (size > 1) {
            a.ubfxW(5, 8, 0, 2);
            if (size == 4) a.cbnzW(5, over); else { a.cmpImmW(5, 3); a.bCond(Asm::EQ, over); }
        }
        Cold030 c{Cold030::Cache, over, done};
        c.size = size; c.value = v; c.live = v_;
        cold030_.push_back(c);
        if (dcData_ > icData_ && dcData_ - icData_ < 4096) a.addImmX(4, 26, unsigned(dcData_ - icData_));
        else a.ldrLiteralX(4, dcData_);
        a.ubfxW(6, 8, 4, 4); a.addXlsl(6, 4, 6, 2);      // its line
        a.ldrW(17, 6, D::kTags);
        a.movRegW(10, 8); a.bfiW(10, 25, 0, 8);
        a.ubfxW(12, 8, 2, 6);                            // its longword
        if (size == 4 && s.allocate()) {
            // held or not, it is there after: another tag's longwords go
            a.ldrW(5, 6, D::kValid);
            a.cmpW(17, 10); a.cselW(5, 5, 31, Asm::EQ);
            a.ubfxW(17, 8, 2, 2); a.lslW(17, 17, 3); a.movW(13, 1); a.lslVarW(13, 13, 17); a.orrW(5, 5, 13);
            a.strW(5, 6, D::kValid); a.strW(10, 6, D::kTags);
            a.addXlsl(12, 4, 12, 2); a.strW(v, 12, 0);
            a.bind(done);
            return;
        }
        const int absent = a.label();
        a.addXlsl(5, 4, 12, 0); a.ldrB(13, 5, D::kValid);
        a.cmpW(17, 10); a.cselW(13, 13, 31, Asm::EQ);
        a.cbzW(13, s.allocate() ? absent : done);
        a.addXlsl(12, 4, 12, 2);
        if (size == 4) a.strW(v, 12, 0);
        else {
            // byte `offset` of the longword, whose host order is reversed
            a.ubfxW(17, 8, 0, 2); a.movW(10, 4 - size); a.subW(17, 10, 17); a.addXuxtw(12, 12, 17);
            if (size == 2) a.strH(v, 12, 0); else a.strB(v, 12, 0);
        }
        if (s.allocate()) {
            a.b(done);
            a.bind(absent);
            inhibited(17, 10);
            a.strB(31, 5, D::kValid);                    // whatever its tag
        }
        a.bind(done);
    }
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
            c.live = v_;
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
                if (sz != 4 || !n || (s.mode & 5) != 1) { movemAsk(a, s, it, refuseL, fetch); return true; }
                // Longwords at an aligned address in one page proved: here
                Cold030 c{Cold030::Movem, a.label(), a.label(), refuseL, stale()};
                c.it = &it; c.before = f;
                if (d.mode == 4) { ldA(a, 1, d.an); a.subImmW(1, 1, n * sz); } else eaInto(a, s, it, sz);
                c.live = v_;
                a.ubfxW(9, 1, 0, 2); a.cbnzW(9, c.from);
                pageLookup(a, n * 4, load ? readPages_ : reinterpret_cast<uint64_t>(stores_.data()), c.from);
                if (!load) {
                    if (s.allocate()) { a.ldrW(5, 4, offsetof(CpuSeam::PomPage030, inhibited)); a.cbnzW(5, c.from); }
                    ownFetches(a, it, n * 4, c.from);
                }
                a.strW(1, 31, kTarget); a.strX(17, 31, kScratch);
                fetch();
                if (!v_.on) { a.ldrW(1, 31, kTarget); a.ldrX(17, 31, kScratch); }
                a.ldrLiteralX(8, dcData_);
                a.ldrLiteralX(10, load ? rt_.loadLong : rt_.storeLong[s.allocate()]);
                for (unsigned i = 0; i < 16; i++) {
                    if (!(list >> (d.mode == 4 ? 15 - i : i) & 1)) continue;   // -(An)'s list is reversed
                    if (load) { a.blr(10); strHot(a, L_, 11, L_.r + 4 * i, 4); continue; }
                    ldrHot(a, L_, 11, L_.r + 4 * i, 4);
                    if (d.mode == 4 && i == 8u + d.an) a.subImmW(11, 11, 4);
                    a.blr(10);
                }
                if (d.mode == 3 || d.mode == 4) {
                    a.ldrW(9, 31, kTarget);
                    if (d.mode == 3) a.addImmW(9, 9, n * 4);
                    strHot(a, L_, 9, L_.r + 4 * (8u + d.an), 4);
                }
                v_.valid = 0;
                a.bind(c.back);
                cold030_.push_back(c);
                return true;
            }
            default:
                return false;
        }
    }
    // MOVEM by movemProof() and movemMake(), `fetch` between the two
    template <class Fetched>
    void movemAsk(Asm& a, const Run& s, const Item& it, int refuseL, Fetched fetch) const {
        const DirectInstr& d = it.d;
        const uint32_t sz = d.size, list = word(s, it.firstExt), n = uint32_t(std::popcount(list));
        auto call = [&](uint64_t fn) {
            if (d.mode == 4) { ldA(a, 1, d.an); a.subImmW(1, 1, n * sz); } else eaInto(a, s, it, sz);
            a.movRegX(0, 19);
            a.movW(2, list | sz << 16 | uint32_t(d.op == Op::MovemLoad) << 20 | uint32_t(d.mode) << 24 | uint32_t(d.an) << 28);
            uint32_t lo, hi;
            fetchRange(it, lo, hi);
            a.addImmX(3, 27, lo); a.movW(4, hi - lo);
            a.ldrLiteralX(9, fn);
            a.blr(9);
            v_.valid = 0;
        };
        call(reinterpret_cast<uint64_t>(&movemProof));
        a.cbzX(0, refuseL);
        fetch();
        call(reinterpret_cast<uint64_t>(&movemMake));
    }
    // BSR, JSR, JMP and RTS end a run, at any target whose two fetches
    // pomNative030Target() proves: made there by the core's own cache
    // (nothing of them is compiled in), after the push, as Moira does.
    template <class Stale>
    void call030(Asm& a, const Run& s, const Item& it, Fetch& f, int refuseL, Stale stale) const {
        const DirectInstr& d = it.d;
        const bool ret = d.op == Op::Rts;
        const bool ext = d.op == Op::BsrL || ((d.op == Op::Jsr || d.op == Op::Jmp) && d.mode == 8);
        if (it.aux || ext || d.op == Op::Rtd || (ret && (s.mode & 5) != 1)) { callAsk(a, s, it, f, refuseL, stale); return; }
        // ... here when the pages are proved already (the shared routines)
        Cold030 c{Cold030::Call, a.label(), a.label(), refuseL, stale()};
        c.it = &it; c.before = f;
        const bool push = !ret && d.op != Op::Jmp;
        if (ret) { ldA(a, 1, 7); c.live = v_; routineCall(a, rt_.back); a.cbzW(17, c.from); }
        else {
            jumpTarget(a, s, it);
            if (push) {
                a.strW(1, 31, kTarget + 4);
                ldA(a, 1, 7); a.subImmW(1, 1, 4);
                storeProof(a, 4, refuseL);
                a.strX(17, 31, kScratch); a.strW(8, 31, kTarget);
                a.ldrW(1, 31, kTarget + 4);
            }
            c.live = v_;
            routineCall(a, rt_.flow[push]);
            a.cbzW(17, c.from);
            if (push) {
                a.ldrX(17, 31, kScratch); a.ldrW(8, 31, kTarget);
                a.movW(11, it.next);
                strHot(a, L_, 8, L_.r + 4 * 15, 4);
                storeMake(a, s, 4, 11);
            }
        }
        v_.valid = 0;
        a.bind(c.back);
        cold030_.push_back(c);
    }
    void jumpTarget(Asm& a, const Run& s, const Item& it) const {
        const DirectInstr& d = it.d;
        if (d.op == Op::Jsr || d.op == Op::Jmp) { formEa(a, s, d.mode, d.an, it.firstExt, 4, 1); return; }
        a.movW(1, it.pc0 + 2 + (d.op == Op::BsrB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                              : d.op == Op::BsrW ? uint32_t(int32_t(int16_t(word(s, it.firstExt))))
                              : uint32_t(word(s, it.firstExt)) << 16 | word(s, it.firstExt + 1)));
    }
    // The same by C++: target030() and the functions above it
    template <class Stale>
    void callAsk(Asm& a, const Run& s, const Item& it, Fetch& f, int refuseL, Stale stale) const {
        const DirectInstr& d = it.d;
        auto call = [&](uint64_t fn) { a.movRegX(0, 19); a.ldrLiteralX(9, fn); a.blr(9); };
        if (d.op == Op::Rts) {
            call(reinterpret_cast<uint64_t>(&returnFlow));
            a.cbzX(0, refuseL);
            a.subImmW(22, 0, 1);
            return;
        }
        if (it.aux) {
            const Aux& x = *it.aux;
            auxCall(a, it, reinterpret_cast<uint64_t>(&auxProof));
            a.cbzX(0, refuseL);
            if (x.trap) {
                a.movW(1, x.pc0);
                call(reinterpret_cast<uint64_t>(&trapMake));
                a.movRegW(22, 0);
                return;
            }
            const bool pen = x.src.words && fetches(a, s, f, it.pc0 + 4, x.src.words, stale);
            if (x.src.ptr && !x.src.prog) auxCall(a, it, reinterpret_cast<uint64_t>(&auxMake));
            a.movW(1, x.next);
            call(x.push ? reinterpret_cast<uint64_t>(&callMake) : reinterpret_cast<uint64_t>(&jumpMake));
            if (pen) a.addW(22, 22, 0); else a.movRegW(22, 0);
            if (it.extra) a.addImmW(22, 22, unsigned(it.extra));
            return;
        }
        const bool push = d.op != Op::Jmp;
        // (the words it fetches itself, before the push)
        const uint32_t ext = d.op == Op::BsrL || ((d.op == Op::Jsr || d.op == Op::Jmp) && d.mode == 8);
        jumpTarget(a, s, it);
        a.movW(2, ext ? it.pc0 + 4 : 1u);
        call(reinterpret_cast<uint64_t>(push ? &callProof : &jumpProof));
        a.cbzX(0, refuseL);
        const bool pen = ext && fetches(a, s, f, it.pc0 + 4, ext, stale);
        a.movW(1, it.next);
        call(reinterpret_cast<uint64_t>(push ? &callMake : &jumpMake));
        if (pen) a.addW(22, 22, 0); else a.movRegW(22, 0);
    }
    void emitCold030(Asm& a, const Run& s) const {
        for (size_t i = 0; i < cold030_.size(); i++) {
            const Cold030 c = cold030_[i];
            v_ = c.live;
            if (c.kind == Cold030::Read) {
                readCold(a, s, *c.it, c.before, c.from, c.back, c.refuse, [&] { return c.stale; });
                continue;
            }
            if (c.kind == Cold030::Call) {
                a.bind(c.from);
                Fetch f = c.before;
                callAsk(a, s, *c.it, f, c.refuse, [&] { return c.stale; });
                a.b(c.back);
                continue;
            }
            if (c.kind == Cold030::Movem) {
                a.bind(c.from);
                Fetch f = c.before;
                movemAsk(a, s, *c.it, c.refuse, [&] { fetches(a, s, f, c.it->pc0 + 4, c.it->fetches, [&] { return c.stale; }); });
                a.b(c.back);
                continue;
            }
            a.bind(c.from);
            if (c.kind == Cold030::Page) {
                a.movW(9, c.size);
                routineCall(a, rt_.page);
                a.cbzX(17, c.refuse);
            } else {
                a.movRegW(9, c.value);
                routineCall(a, rt_.cache[s.allocate()][c.size == 4]);
            }
            a.b(c.back);
        }
        cold030_.clear();
        v_ = Live{};
    }
