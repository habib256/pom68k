// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030's x86-64 emitter ──
// Included by JitBackendNative040.inl inside NativeBackend's body, behind
// JitBackendNative040X64.inl, whose emit() calls these members for a guest
// with an instruction cache (G::kICache). It follows the AArch64 one
// (JitBackendNative030A64.inl) member for member; what a run may assume is
// JitBackendNative030.inl's comment.
//
// r13 the penalty of the last instruction that had one (signed: its fills,
// and compareLess()'s cycle), rbp the host byte 0 of the run's 4 KB page.
// The two caches are members of the CpuSeam, so rbx reaches them; the
// supervisor bit of a tag is read from the CPU. An operand read is in T12,
// a store's host byte in T12 and its address in kAddr: fetches() uses eax,
// ecx, edx and edi alone, so both live across it. A store's and a read's
// follow each other through the frame (spill()).

    // A byte of the instruction (data) cache's arrays, from its data[0]
    x64::Mem icAt(uint32_t off) const { return cacheAt(icData_, off); }
    x64::Mem cacheAt(uint64_t base, uint32_t off) const {
        return x64::mem(kCpu, int32_t(int64_t(base - cpuAt_)) - bias() + int32_t(off));
    }
    // Whether both lie where a displacement reaches (they are the CpuSeam's
    // own members; asked before a run is emitted)
    bool cachesNear() const {
        auto near = [&](uint64_t p) { const int64_t d = int64_t(p - cpuAt_); return d > -(1 << 30) && d < (1 << 30); };
        return near(icData_) && near(dcData_);
    }
    // The tag of the block at `block` into r: with the live supervisor bit
    void tagOf(Asm& a, XReg r, uint32_t block) const {
        a.movzx(Sz::B, r, cpuAt(L_.srS));
        a.aluRI(AOp::ADD, Sz::L, r, int32_t(block));
    }
    // ... of the address in kAddr, into eax (ecx)
    void tagOfAddr(Asm& a) const {
        a.movzx(Sz::B, XReg::RAX, cpuAt(L_.srS));
        a.movRR(Sz::L, XReg::RCX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RCX, ~0xFF);
        a.aluRR(AOp::OR, Sz::L, XReg::RAX, XReg::RCX);
    }

    // What is the run's own: the engine and a link enter here
    static void entry030(Asm& a) {
        a.aluRR(AOp::XOR, Sz::L, kIters, kIters);
        a.aluRR(AOp::XOR, Sz::L, kPen, kPen);
    }
    // The exit of post `p` through its link, else past this code (the
    // AArch64 emitter's comment)
    void follow(Asm& a, const PostRec& p) const {
        Label& none = *a.fresh();
        a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(&p.link->target));
        a.movRM(Sz::Q, XReg::RCX, x64::mem(XReg::RCX, 0));
        a.testRR(Sz::Q, XReg::RCX, XReg::RCX); a.jcc(Cc::E, none);
        a.movRI64(T9, reinterpret_cast<uint64_t>(&chain_));
        if (p.loopLen) {
            a.movRI(XReg::RAX, p.loopLen); a.imulRR(XReg::RAX, kIters);
            a.aluMR(AOp::ADD, Sz::L, x64::mem(T9, offsetof(Chain, carry)), XReg::RAX);
        }
        a.aluMI(AOp::ADD, Sz::L, x64::mem(T9, offsetof(Chain, carry)), int32_t(p.count));
        if (p.pen) a.movMR(Sz::L, x64::mem(T9, offsetof(Chain, pendPen)), kPen);
        else a.movMI(Sz::L, x64::mem(T9, offsetof(Chain, pendPen)), 0);
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(&p));
        a.movMR(Sz::Q, x64::mem(T9, offsetof(Chain, pend)), XReg::RAX);
        stFI(a, L_.prevPc0, 4, int32_t(p.pc0Done));
        a.jmpR(XReg::RCX);
        a.bind(none);
    }

    // The fetches of one instruction (the AArch64 emitter's comment): all of
    // them proved, else to `stale` with nothing changed, then made; true:
    // their penalty is in r13. eax, ecx, edx, edi.
    template <class Stale>
    bool fetches(Asm& a, const Run& s, Fetch& f, uint32_t addr, unsigned words, Stale stale,
                 bool prove = false) const {
        using D = CpuSeam::PomICache030;
        Need need[3];
        const unsigned n = plan(s, f, addr, words, need);
        if (!n) return false;
        Label& staleL = stale();
        for (unsigned j = 0; j < n; j++) {
            const Need& x = need[j];
            const uint32_t slot = x.at >> 2 & 63, line = slot >> 2;
            // ecx: 1 where the cache serves it
            a.movzx(Sz::B, XReg::RCX, icAt(D::kValid + slot));
            if (!need[x.line].tagKnown) {   // (the line's tag is written below)
                tagOf(a, XReg::RAX, x.at & ~0xFFu);
                a.aluRR(AOp::XOR, Sz::L, XReg::RDX, XReg::RDX);
                a.aluRM(AOp::CMP, Sz::L, XReg::RAX, icAt(D::kTags + 4 * line));
                a.cmovccRR(Cc::NE, Sz::L, XReg::RCX, XReg::RDX);
            }
            a.movRM(Sz::L, XReg::RDX, x64::mem(kHost, int32_t(x.at & 0xFFC))); a.bswap(XReg::RDX);
            a.testRR(Sz::L, XReg::RCX, XReg::RCX);
            a.cmovccRM(Cc::NE, Sz::L, XReg::RDX, icAt(4 * slot));
            // its penalty, added in edi
            if (!prove) {
                a.aluRI(AOp::SUB, Sz::L, XReg::RCX, 1);   // 0, or all ones on a miss
                a.aluRI(AOp::AND, Sz::L, XReg::RCX, int32_t(s.cost));
                if (j) a.aluRR(AOp::ADD, Sz::L, XReg::RDI, XReg::RCX); else a.movRR(Sz::L, XReg::RDI, XReg::RCX);
            }
            a.aluRI(AOp::CMP, Sz::L, XReg::RDX, int32_t(longAt(s, x.at)));
            a.jcc(Cc::NE, staleL);
        }
        if (prove) return true;
        for (unsigned j = 0; j < n; j++) {
            const Need& x = need[j];
            const uint32_t slot = x.at >> 2 & 63, line = slot >> 2;
            if (x.line == j && !x.tagKnown) {
                // another tag's longwords go
                tagOf(a, XReg::RAX, x.at & ~0xFFu);
                a.aluRR(AOp::XOR, Sz::L, XReg::RCX, XReg::RCX);
                a.movRM(Sz::L, XReg::RDX, icAt(D::kValid + 4 * line));
                a.aluRM(AOp::CMP, Sz::L, XReg::RAX, icAt(D::kTags + 4 * line));
                a.cmovccRR(Cc::NE, Sz::L, XReg::RDX, XReg::RCX);
                a.movMR(Sz::L, icAt(D::kValid + 4 * line), XReg::RDX);
                a.movMR(Sz::L, icAt(D::kTags + 4 * line), XReg::RAX);
            }
            a.movMI(Sz::B, icAt(D::kValid + slot), 1);
            a.movMI(Sz::L, icAt(4 * slot), int32_t(longAt(s, x.at)));
        }
        a.movRR(Sz::L, kPen, XReg::RDI);
        return true;
    }

    // ── Data reads ──────────────────────────────────────────────────────
    void readAddress(Asm& a, const Run& s, const Item& it) const {
        if (it.d.op == Op::Aux) auxAddr(a, it.aux->src, kAddr);
        else if (it.d.op == Op::Unlk) ldA(a, kAddr, it.d.ry); else eaInto(a, s, it, readStep(it.d));
    }
    // An operand of `size` bytes at kAddr over two longwords goes to `over`
    static void overLongword(Asm& a, unsigned size, Label& over) {
        if (size < 2) return;
        a.movRR(Sz::L, XReg::RAX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RAX, 3);
        if (size == 4) { a.jcc(Cc::NE, over); return; }
        a.aluRI(AOp::CMP, Sz::L, XReg::RAX, 3); a.jcc(Cc::E, over);
    }
    // rdi the data cache's data[0], rdx kAddr's line in it (its tag at
    // kTags, its valid bytes at kValid)
    void dataLine(Asm& a) const {
        a.leaRM(XReg::RDI, cacheAt(dcData_, 0));
        a.movRR(Sz::L, XReg::RDX, kAddr); a.shiftRI(Sz::L, XReg::RDX, 5, 4); a.aluRI(AOp::AND, Sz::L, XReg::RDX, 15);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RDX, 4, 0);
    }
    // kAddr's longword in the cache, 0 to 63, in ecx
    static void dataSlot(Asm& a) {
        a.movRR(Sz::L, XReg::RCX, kAddr); a.shiftRI(Sz::L, XReg::RCX, 5, 2); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 63);
    }
    // The host byte of the `size` bytes at kAddr into T12, from the page
    // table at `table` (stores_ or the CPU's pomReads030, whose entries are
    // laid out alike), else to `miss` (eax, ecx, edx)
    void pageLookup(Asm& a, unsigned size, uint64_t table, Label& miss) const {
        using P = CpuSeam::PomPage030;
        static_assert(sizeof(P) == 64 && kStores030 == 32 && CpuSeam::kPomPages030 == 32, "the emitted page lookup's layout");
        if (size > 1) a.leaRM(XReg::RCX, x64::mem(kAddr, int32_t(size - 1))); else a.movRR(Sz::L, XReg::RCX, kAddr);
        a.shiftRI(Sz::L, XReg::RCX, 5, 12);
        a.movRR(Sz::L, XReg::RDX, kAddr); a.shiftRI(Sz::L, XReg::RDX, 5, 6);
        a.aluRI(AOp::AND, Sz::L, XReg::RDX, 31 << 6);
        a.movRI64(XReg::RAX, table); a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, XReg::RDX);
        a.aluRM(AOp::CMP, Sz::L, XReg::RCX, x64::mem(XReg::RAX, 0)); a.jcc(Cc::NE, miss);   // over a page's end: another tag
        a.movRM(Sz::Q, XReg::RDX, x64::mem(XReg::RAX, offsetof(P, entry)));
        a.movRM(Sz::Q, XReg::RCX, x64::mem(XReg::RDX, 0));
        a.aluRM(AOp::CMP, Sz::Q, XReg::RCX, x64::mem(XReg::RAX, offsetof(P, pages))); a.jcc(Cc::NE, miss);
        a.movRM(Sz::Q, XReg::RCX, x64::mem(XReg::RDX, 8)); a.shiftRI(Sz::Q, XReg::RCX, 4, 8);
        a.aluRM(AOp::CMP, Sz::Q, XReg::RCX, x64::mem(XReg::RAX, offsetof(P, state))); a.jcc(Cc::NE, miss);
        a.movRM(Sz::Q, T12, x64::mem(XReg::RAX, offsetof(P, delta)));
        a.aluRR(AOp::ADD, Sz::Q, T12, kAddr);   // rsi's upper half is clear (a 32-bit result)
    }
    // The operand into T12 from the data cache (DCache::read()'s hit), or to
    // `miss` with nothing changed. The bits above its size are not cleared.
    void readHit(Asm& a, const Run& s, const Item& it, Label& miss) const {
        using D = CpuSeam::PomICache030;
        const int sz = it.d.size;
        readAddress(a, s, it);
        if (s.uncached()) {
            pageLookup(a, unsigned(sz), readPages_, miss);
            loadBE(a, T12, T12, 0, sz);
            return;
        }
        overLongword(a, unsigned(sz), miss);
        dataLine(a);
        tagOfAddr(a);
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RDX, D::kTags)); a.jcc(Cc::NE, miss);
        dataSlot(a);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 1, D::kValid);
        a.aluMI(AOp::CMP, Sz::B, x64::mem(XReg::RDX, 0), 0); a.jcc(Cc::E, miss);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0);
        a.movRM(Sz::L, T12, x64::mem(XReg::RDX, 0));
        if (sz == 4) return;
        // >> 8 * (4 - size - offset)
        a.movRR(Sz::L, XReg::RAX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RAX, 3);
        a.movRI(XReg::RCX, 4u - unsigned(sz)); a.aluRR(AOp::SUB, Sz::L, XReg::RCX, XReg::RAX);
        a.shiftRI(Sz::L, XReg::RCX, 4, 3);
        a.shiftRCl(Sz::L, T12, 5);
    }
    // The other reads (the AArch64 emitter's comment)
    template <class Stale>
    void readCold(Asm& a, const Run& s, const Item& it, Fetch f, Label& miss, Label& have, Label& refuseL, Stale stale) const {
        a.bind(miss);
        fetches(a, s, f, it.pc0 + 4, it.fetches, stale, true);
        readAddress(a, s, it);
        if ((s.mode & 5) == 1) {     // (neither off nor frozen: the shared routine)
            routineCall(a, rt_.read[std::countr_zero(unsigned(it.d.size))]);
            a.jcc(Cc::NE, have);
        }
        cpuArg(a);
        a.movRI(XReg::RDX, uint32_t(it.d.size));
        callAbs(a, reinterpret_cast<uint64_t>(&readHelper));
        a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, refuseL);
        a.movRR(Sz::L, T12, XReg::RAX);
        a.jmp(have);
    }

    // ── Data writes ─────────────────────────────────────────────────────
    // Out of line, after the run: a page not in stores_, a cache update over
    // two longwords, and a read (readCold()) with what the code knew before it
    struct Cold030 {
        enum Kind : uint8_t { Page, Cache, Read, Call, Movem } kind;
        Label* from; Label* back; Label* refuse = nullptr; Label* stale = nullptr;
        unsigned size = 0;
        XReg value = XReg::RAX;
        bool zero = false;
        const Item* it = nullptr;
        Fetch before{};
    };
    mutable std::vector<Cold030> cold030_;

    // The store of `size` bytes at kAddr: its host byte in T12, else to
    // `refuseL` with nothing changed (eax, ecx, edx)
    void storeProof(Asm& a, unsigned size, Label& refuseL) const {
        Label& miss = *a.fresh();
        Label& have = *a.fresh();
        pageLookup(a, size, reinterpret_cast<uint64_t>(stores_.data()), miss);
        Cold030 c{Cold030::Page, &miss, &have, &refuseL};
        c.size = size;
        cold030_.push_back(c);
        a.bind(have);
    }
    static void ownFetches(Asm& a, const Item& it, unsigned size, Label& refuseL) {
        uint32_t lo, hi;
        fetchRange(it, lo, hi);
        a.movRR(Sz::Q, XReg::RCX, T12); a.aluRR(AOp::SUB, Sz::Q, XReg::RCX, kHost);
        a.aluRI(AOp::ADD, Sz::Q, XReg::RCX, int32_t(size) - 1 - int32_t(lo));
        a.aluRI(AOp::CMP, Sz::Q, XReg::RCX, int32_t(hi - lo + size - 1));
        a.jcc(Cc::B, refuseL);
    }
    // The store of `v` (T9 or T11; `zero`: of 0) at T12, and the data cache's
    // part (DCache::write()), for the address in kAddr. The instruction's
    // last act (eax, ecx, edx, rdi, T10).
    void storeMake(Asm& a, const Run& s, unsigned size, XReg v, bool zero = false) const {
        using D = CpuSeam::PomICache030;
        auto put = [&](Sz z, const x64::Mem& m) { if (zero) a.movMI(z, m, 0); else a.movMR(z, m, v); };
        if (zero) a.movMI(szOf(int(size)), x64::mem(T12, 0), 0); else storeBE(a, v, T12, 0, int(size));
        if (s.uncached()) return;
        Label& over = *a.fresh();
        Label& done = *a.fresh();
        // Where one may allocate, an inhibited page's goes through storeCache(),
        // as one over two longwords does
        auto inhibited = [&] {
            a.movRR(Sz::L, XReg::RDX, kAddr); a.shiftRI(Sz::L, XReg::RDX, 5, 6);
            a.aluRI(AOp::AND, Sz::L, XReg::RDX, 31 << 6);
            a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(stores_.data())); a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, XReg::RDX);
            a.aluMI(AOp::CMP, Sz::L, x64::mem(XReg::RAX, offsetof(CpuSeam::PomPage030, inhibited)), 0); a.jcc(Cc::NE, over);
        };
        if (size == 4 && s.allocate()) inhibited();
        if (size > 1) overLongword(a, size, over);
        Cold030 c{Cold030::Cache, &over, &done};
        c.size = size; c.value = v; c.zero = zero;
        cold030_.push_back(c);
        dataLine(a);
        tagOfAddr(a);
        dataSlot(a);
        if (size == 4 && s.allocate()) {
            // held or not, it is there after: another tag's longwords go
            a.movRM(Sz::L, T10, x64::mem(XReg::RDX, D::kValid));
            a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RDX, D::kTags));
            a.movMR(Sz::L, x64::mem(XReg::RDX, D::kTags), XReg::RAX);
            movImmKeepFlags(a, XReg::RAX, 0);
            a.cmovccRR(Cc::NE, Sz::L, T10, XReg::RAX);
            a.movMR(Sz::L, x64::mem(XReg::RDX, D::kValid), T10);
            a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 1, D::kValid);
            a.movMI(Sz::B, x64::mem(XReg::RDX, 0), 1);
            a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0);
            put(Sz::L, x64::mem(XReg::RDX, 0));
            a.bind(done);
            return;
        }
        Label& absent = s.allocate() ? *a.fresh() : done;
        a.leaIdx(T10, XReg::RDI, XReg::RCX, 1, D::kValid);
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RDX, D::kTags)); a.jcc(Cc::NE, absent);
        a.aluMI(AOp::CMP, Sz::B, x64::mem(T10, 0), 0); a.jcc(Cc::E, absent);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0);
        if (size == 4) put(Sz::L, x64::mem(XReg::RDX, 0));
        else {
            // byte `offset` of the longword, whose host order is reversed
            a.movRR(Sz::L, XReg::RCX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 3);
            a.movRI(XReg::RAX, 4 - size); a.aluRR(AOp::SUB, Sz::L, XReg::RAX, XReg::RCX);
            a.aluRR(AOp::ADD, Sz::Q, XReg::RDX, XReg::RAX);
            put(szOf(int(size)), x64::mem(XReg::RDX, 0));
        }
        if (s.allocate()) {
            a.jmp(done);
            a.bind(absent);
            inhibited();
            a.movMI(Sz::B, x64::mem(T10, 0), 0);          // whatever its tag
        }
        a.bind(done);
    }
    // writeBuffer: the high word of a long, else the operand's (a byte's
    // upper bits are zero)
    void bufferOf(Asm& a, unsigned size, bool high, XReg v, XReg tmp) const {
        if (size == 1) a.movzxRR(Sz::B, tmp, v); else a.movRR(Sz::L, tmp, v);
        if (size == 4 && high) a.shiftRI(Sz::L, tmp, 5, 16);
        stF(a, tmp, L_.writeBuffer, 2);
    }

    // The instructions that write data, UNLK, and MOVEM both ways. Every
    // proof, then the fetches, then the effects. `pen`: fetches()'s answer.
    template <class Stale>
    bool data030(Asm& a, const Run& s, const Item& it, Fetch& f, Label& refuseL, Stale stale, bool& pen) const {
        const DirectInstr& d = it.d;
        const unsigned sz = d.size;
        const uint32_t step = readStep(d);
        auto fetch = [&] { pen = fetches(a, s, f, it.pc0 + 4, it.fetches, stale); };
        auto read = [&] {
            Cold030 c{Cold030::Read, a.fresh(), a.fresh(), &refuseL, &stale()};
            c.it = &it; c.before = f;
            readHit(a, s, it, *c.from);
            a.bind(*c.back);
            cold030_.push_back(c);
        };
        auto spill = [&] {
            a.movMR(Sz::Q, x64::mem(XReg::RSP, kXScratch), T12); a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), kAddr);
        };
        auto unspill = [&] {
            a.movRM(Sz::Q, T12, x64::mem(XReg::RSP, kXScratch)); a.movRM(Sz::L, kAddr, x64::mem(XReg::RSP, kXTarget));
        };
        switch (d.op) {
            case Op::StMove: case Op::ClrM:
                eaInto(a, s, it, step);
                storeProof(a, sz, refuseL);
                ownFetches(a, it, sz, refuseL);
                fetch();
                if (d.op == Op::ClrM) {
                    stepAn(a, d, step);
                    moveFlagsConst(a, int(sz), 0);
                    stFI(a, L_.writeBuffer, 2, 0);
                    storeMake(a, s, sz, T9, true);
                    return true;
                }
                ldR(a, T9, d.ry);
                bufferOf(a, sz, d.mode != 4, T9, T10);
                stepAn(a, d, step);
                moveFlags(a, int(sz), T9);
                storeMake(a, s, sz, T9);
                return true;
            case Op::Rmw:
                eaInto(a, s, it, step);
                storeProof(a, sz, refuseL);
                ownFetches(a, it, sz, refuseL);
                spill();
                read();
                fetch();
                stepAn(a, d, step);
                a.movRR(Sz::L, T10, T12);
                ldR(a, T9, d.rx);
                switch (d.sub) {
                    case 0: arith(a, int(sz), false, true, true); break;
                    case 1: arith(a, int(sz), true, true, true); break;
                    default:
                        a.movRR(Sz::L, T11, T9);
                        a.aluRR(d.sub == 2 ? AOp::AND : d.sub == 3 ? AOp::OR : AOp::XOR, Sz::L, T11, T10);
                        moveFlags(a, int(sz), T11);
                        bufferOf(a, sz, true, T11, T10);
                        break;
                }
                unspill();
                storeMake(a, s, sz, T11);
                return true;
            case Op::MoveMM: {
                const uint32_t dstep = (d.dr == 7 && sz == 1) ? 2u : uint32_t(sz);
                // from An as the source's (An)+ or -(An) leaves it
                formEa(a, s, d.dm, d.dr, it.firstExt + unsigned(eaExt(d.mode)), dstep, kAddr);
                if (d.dm >= 2 && d.dm <= 6 && d.dr == d.an && (d.mode == 3 || d.mode == 4))
                    a.aluRI(d.mode == 3 ? AOp::ADD : AOp::SUB, Sz::L, kAddr, int32_t(step));
                storeProof(a, sz, refuseL);
                ownFetches(a, it, sz, refuseL);
                spill();
                read();
                fetch();
                a.movRR(Sz::L, T9, T12);
                stepAn(a, d, step);
                if (d.dm != 8) bufferOf(a, sz, d.dm != 4, T9, T10);
                if (d.dm == 3 || d.dm == 4)
                    a.aluMI(d.dm == 3 ? AOp::ADD : AOp::SUB, Sz::L, regAt(8 + d.dr), int32_t(dstep));
                moveFlags(a, int(sz), T9);
                unspill();
                storeMake(a, s, sz, T9);
                return true;
            }
            case Op::Pea: case Op::LinkW:
                ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4);
                storeProof(a, 4, refuseL);
                ownFetches(a, it, 4, refuseL);
                fetch();
                if (d.op == Op::Pea) {
                    formEa(a, s, d.mode, d.an, it.firstExt, 4, T11);
                    stA(a, kAddr, 7);
                } else {
                    ldA(a, T11, d.ry);
                    stA(a, kAddr, d.ry);
                    a.movRR(Sz::L, T10, kAddr); a.aluRI(AOp::ADD, Sz::L, T10, int32_t(int16_t(word(s, it.firstExt))));
                    stA(a, T10, 7);
                }
                storeMake(a, s, 4, T11);
                return true;
            case Op::Unlk:
                read();
                fetch();
                ldA(a, T10, d.ry);
                if (d.ry != 7) a.aluRI(AOp::ADD, Sz::L, T10, 4);
                stA(a, T10, 7);
                stA(a, T12, d.ry);
                return true;
            case Op::MovemLoad: case Op::MovemStore: {
                const uint32_t list = word(s, it.firstExt), n = uint32_t(std::popcount(list));
                const bool load = d.op == Op::MovemLoad;
                if (sz != 4 || !n || (s.mode & 5) != 1) { movemAsk(a, s, it, refuseL, fetch); return true; }
                // Longwords at an aligned address in one page proved: here
                Cold030 c{Cold030::Movem, a.fresh(), a.fresh(), &refuseL, &stale()};
                c.it = &it; c.before = f;
                if (d.mode == 4) { ldA(a, kAddr, d.an); a.aluRI(AOp::SUB, Sz::L, kAddr, int32_t(n * 4)); } else eaInto(a, s, it, 4);
                a.testRI(Sz::L, kAddr, 3); a.jcc(Cc::NE, *c.from);
                pageLookup(a, n * 4, load ? readPages_ : reinterpret_cast<uint64_t>(stores_.data()), *c.from);
                if (!load) {
                    if (s.allocate()) { a.aluMI(AOp::CMP, Sz::L, x64::mem(XReg::RAX, offsetof(CpuSeam::PomPage030, inhibited)), 0); a.jcc(Cc::NE, *c.from); }
                    ownFetches(a, it, n * 4, *c.from);
                }
                fetch();
                a.leaRM(XReg::RDI, cacheAt(dcData_, 0));
                a.movRR(Sz::L, T9, kAddr);
                a.movRI64(T10, reinterpret_cast<uint64_t>(load ? rt_.loadLong : rt_.storeLong[s.allocate()]));
                for (unsigned i = 0; i < 16; i++) {
                    if (!(list >> (d.mode == 4 ? 15 - i : i) & 1)) continue;   // -(An)'s list is reversed
                    if (load) { a.callR(T10); stR(a, T11, i); continue; }
                    ldR(a, T11, i);
                    if (d.mode == 4 && i == 8u + d.an) a.aluRI(AOp::SUB, Sz::L, T11, 4);
                    a.callR(T10);
                }
                if (d.mode == 3 || d.mode == 4) {
                    if (d.mode == 3) a.aluRI(AOp::ADD, Sz::L, T9, int32_t(n * 4));
                    stA(a, T9, d.an);
                }
                a.bind(*c.back);
                cold030_.push_back(c);
                return true;
            }
            default:
                return false;
        }
    }
    // MOVEM by movemProof() and movemMake(), `fetch` between the two
    template <class Fetched>
    void movemAsk(Asm& a, const Run& s, const Item& it, Label& refuseL, Fetched fetch) const {
        const DirectInstr& d = it.d;
        const uint32_t sz = d.size, list = word(s, it.firstExt), n = uint32_t(std::popcount(list));
        auto call = [&](uint64_t fn) {
            if (d.mode == 4) { ldA(a, kAddr, d.an); a.aluRI(AOp::SUB, Sz::L, kAddr, int32_t(n * sz)); }
            else eaInto(a, s, it, sz);
            cpuArg(a);
            a.movRI(XReg::RDX, list | sz << 16 | uint32_t(d.op == Op::MovemLoad) << 20 | uint32_t(d.mode) << 24 | uint32_t(d.an) << 28);
            uint32_t lo, hi;
            fetchRange(it, lo, hi);
            a.leaRM(XReg::RCX, x64::mem(kHost, int32_t(lo))); a.movRI(XReg::R8, hi - lo);
            callAbs(a, fn);
        };
        call(reinterpret_cast<uint64_t>(&movemProof));
        a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, refuseL);
        fetch();
        call(reinterpret_cast<uint64_t>(&movemMake));
    }

    // BSR, JSR, JMP and RTS end a run (the AArch64 emitter's comment)
    template <class Stale>
    void call030(Asm& a, const Run& s, const Item& it, Fetch& f, Label& refuseL, Stale stale) const {
        const DirectInstr& d = it.d;
        const bool ret = d.op == Op::Rts;
        const bool ext = d.op == Op::BsrL || ((d.op == Op::Jsr || d.op == Op::Jmp) && d.mode == 8);
        if (it.aux || ext || d.op == Op::Rtd || (ret && (s.mode & 5) != 1)) { callAsk(a, s, it, f, refuseL, stale); return; }
        // ... here when the pages are proved already (the shared routines)
        Cold030 c{Cold030::Call, a.fresh(), a.fresh(), &refuseL, &stale()};
        c.it = &it; c.before = f;
        const bool push = !ret && d.op != Op::Jmp;
        if (ret) { routineCall(a, rt_.back); a.jcc(Cc::E, *c.from); }
        else {
            jumpTarget(a, s, it);
            if (push) {
                a.movMR(Sz::L, x64::mem(XReg::RSP, kXIdx), kAddr);
                ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4);
                storeProof(a, 4, refuseL);
                a.movMR(Sz::Q, x64::mem(XReg::RSP, kXScratch), T12);
                a.movRM(Sz::L, kAddr, x64::mem(XReg::RSP, kXIdx));
            }
            routineCall(a, rt_.flow[push]);
            a.jcc(Cc::E, *c.from);
            if (push) {
                a.movRM(Sz::Q, T12, x64::mem(XReg::RSP, kXScratch));
                ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4); stA(a, kAddr, 7);
                a.movRI(T11, it.next);
                storeMake(a, s, 4, T11);
            }
        }
        a.bind(*c.back);
        cold030_.push_back(c);
    }
    void jumpTarget(Asm& a, const Run& s, const Item& it) const {
        const DirectInstr& d = it.d;
        if (d.op == Op::Jsr || d.op == Op::Jmp) { formEa(a, s, d.mode, d.an, it.firstExt, 4, kAddr); return; }
        a.movRI(kAddr, it.pc0 + 2 + (d.op == Op::BsrB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                   : d.op == Op::BsrW ? uint32_t(int32_t(int16_t(word(s, it.firstExt))))
                                   : uint32_t(word(s, it.firstExt)) << 16 | word(s, it.firstExt + 1)));
    }
    // The same by C++: target030() and the functions above it
    template <class Stale>
    void callAsk(Asm& a, const Run& s, const Item& it, Fetch& f, Label& refuseL, Stale stale) const {
        const DirectInstr& d = it.d;
        auto refused = [&] { a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, refuseL); };
        if (d.op == Op::Rts) {
            cpuArg(a);
            callAbs(a, reinterpret_cast<uint64_t>(&returnFlow));
            refused();
            a.leaRM(kPen, x64::mem(XReg::RAX, -1));
            return;
        }
        if (it.aux) {
            const Aux& x = *it.aux;
            auxCall(a, it, reinterpret_cast<uint64_t>(&auxProof));
            refused();
            if (x.trap) {
                a.movRI(kAddr, x.pc0);
                cpuArg(a);
                callAbs(a, reinterpret_cast<uint64_t>(&trapMake));
                a.movRR(Sz::L, kPen, XReg::RAX);
                return;
            }
            const bool pen = x.src.words && fetches(a, s, f, it.pc0 + 4, x.src.words, stale);
            if (x.src.ptr && !x.src.prog) auxCall(a, it, reinterpret_cast<uint64_t>(&auxMake));
            a.movRI(kAddr, x.next);
            cpuArg(a);
            callAbs(a, x.push ? reinterpret_cast<uint64_t>(&callMake) : reinterpret_cast<uint64_t>(&jumpMake));
            if (pen) a.aluRR(AOp::ADD, Sz::L, kPen, XReg::RAX); else a.movRR(Sz::L, kPen, XReg::RAX);
            if (it.extra) a.aluRI(AOp::ADD, Sz::L, kPen, it.extra);
            return;
        }
        const bool push = d.op != Op::Jmp;
        // (the words it fetches itself, before the push)
        const uint32_t ext = d.op == Op::BsrL || ((d.op == Op::Jsr || d.op == Op::Jmp) && d.mode == 8);
        jumpTarget(a, s, it);
        cpuArg(a);
        a.movRI(XReg::RDX, ext ? it.pc0 + 4 : 1u);
        callAbs(a, reinterpret_cast<uint64_t>(push ? &callProof : &jumpProof));
        refused();
        const bool pen = ext && fetches(a, s, f, it.pc0 + 4, ext, stale);
        a.movRI(kAddr, it.next);
        cpuArg(a);
        callAbs(a, reinterpret_cast<uint64_t>(push ? &callMake : &jumpMake));
        if (pen) a.aluRR(AOp::ADD, Sz::L, kPen, XReg::RAX); else a.movRR(Sz::L, kPen, XReg::RAX);
    }

    void emitCold030(Asm& a, const Run& s) const {
        for (size_t i = 0; i < cold030_.size(); i++) {
            const Cold030 c = cold030_[i];
            if (c.kind == Cold030::Read) {
                readCold(a, s, *c.it, c.before, *c.from, *c.back, *c.refuse, [&]() -> Label& { return *c.stale; });
                continue;
            }
            if (c.kind == Cold030::Call || c.kind == Cold030::Movem) {
                a.bind(*c.from);
                Fetch f = c.before;
                auto stale = [&]() -> Label& { return *c.stale; };
                if (c.kind == Cold030::Call) callAsk(a, s, *c.it, f, *c.refuse, stale);
                else movemAsk(a, s, *c.it, *c.refuse, [&] { fetches(a, s, f, c.it->pc0 + 4, c.it->fetches, stale); });
                a.jmp(*c.back);
                continue;
            }
            a.bind(*c.from);
            if (c.kind == Cold030::Cache && c.size > 1 && !s.uncached()) {
                // (the value, kept where C++ is asked)
                if (c.zero) a.movRI(T9, 0);
                else if (c.value != T9) a.movRR(Sz::L, T9, c.value);
                routineCall(a, rt_.cache[s.allocate()][c.size == 4]);
                a.jcc(Cc::NE, *c.back);
                if (c.zero) movImm(a, XReg::RCX, 0); else a.movRR(Sz::L, XReg::RCX, T9);
            } else if (c.kind == Cold030::Page) a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), kAddr);
            else if (c.zero) movImm(a, XReg::RCX, 0);
            else a.movRR(Sz::L, XReg::RCX, c.value);
            cpuArg(a);
            a.movRI(XReg::RDX, c.size);
            callAbs(a, c.kind == Cold030::Page ? reinterpret_cast<uint64_t>(&storePage)
                                               : reinterpret_cast<uint64_t>(&storeCache));
            if (c.kind == Cold030::Page) {
                a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, *c.refuse);
                a.movRR(Sz::Q, T12, XReg::RAX);
                a.movRM(Sz::L, kAddr, x64::mem(XReg::RSP, kXTarget));
            }
            a.jmp(*c.back);
        }
        cold030_.clear();
    }
