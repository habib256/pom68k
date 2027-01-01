// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The auxiliary instructions in host code, AArch64 ──
// Included by JitBackendNative040.inl inside NativeBackend's body, behind the
// two AArch64 emitters: the kinds of JitBackendNativeAux.inl whose operand
// takes no pointer from memory, written out instead of called (auxProof(),
// auxMake(), whose results these have bit for bit; what is left to them:
// the writes to SR, the traps and jumps, the memory-indirect forms, a 64-bit
// dividend, and the 68030's CMPM, whose two reads are proved together).
// Every refusal comes before the first change, and on a 68030 the
// instruction's own fetches (`fetch`) between the two.

    static bool auxEmits(const Aux& x) {
        using K = typename Aux::Kind;
        if (x.src.ptr || x.dst.ptr) return false;
        switch (x.kind) {
            case K::Lea: case K::Pea: case K::Load: case K::Move: case K::Bit: case K::Rmw: return true;
            case K::Cmpm: return !G::kICache;
            case K::Calc: return !(x.sub == 3 && x.wide && (x.imm & 0x400));
            default: return false;
        }
    }
    // auxAddress() of a form without a pointer, into w`to` (w9, w10)
    void auxAddr(Asm& a, const EaForm& f, unsigned to, uint8_t moved = 0xFF, int by = 0) const {
        uint32_t disp = f.disp + (f.reg != 0xFF && f.reg == moved ? uint32_t(by) : 0u);
        unsigned at = 31;
        if (f.idx != 0xFF) {
            unsigned x = rd(a, 9, f.idx);
            if (f.idx == moved && by) { if (by > 0) a.addImmW(9, x, unsigned(by)); else a.subImmW(9, x, unsigned(-by)); x = 9; }
            if (!f.longIdx) { a.sxtH(9, x); x = 9; }
            if (f.scale) { a.lslW(9, x, f.scale); x = 9; }
            at = x;
        }
        if (f.reg != 0xFF) {
            const unsigned b = rd(a, 10, f.reg);
            if (at == 31) at = b; else { a.addW(to, at, b); at = to; }
        }
        const int32_t d = int32_t(disp);
        if (at == 31) { a.movW(to, disp); return; }
        if (!d) { if (at != to) a.movRegW(to, at); }
        else if (d > 0 && d < 4096) a.addImmW(to, at, unsigned(d));
        else if (d < 0 && d > -4096) a.subImmW(to, at, unsigned(-d));
        else { const unsigned t = at == 10 ? 9 : 10; a.movW(t, disp); a.addW(to, at, t); }
    }
    void auxStep(Asm& a, const EaForm& f) const { if (f.step) bumpA(a, f.reg - 8u, f.step); }
    static constexpr unsigned kHostAt = G::kICache ? 17 : 0;
    static constexpr unsigned kValue = G::kICache ? 17 : 9;   // an operand read, kept across the fetches
    // auxRead() in program space: the host byte of the operand at w1
    void auxProg(Asm& a, const Aux& x, unsigned size, int no) const {
        if constexpr (G::kICache) {
            a.ldrLiteralX(9, reinterpret_cast<uint64_t>(CpuSeam::pomNative030NoPage()));
            a.cmpX(27, 9); a.bCond(Asm::EQ, no);
            a.movW(9, x.pc0 & ~0xFFFu); a.subW(9, 1, 9);
            a.movW(10, 4096 - size); a.cmpW(9, 10); a.bCond(Asm::HI, no);
            a.addXuxtw(17, 27, 9);
        } else {
            ldrFar(a, 9, L_.fwBase, 4); ldrFar(a, 10, L_.fwLimit, 4);
            a.subW(9, 1, 9); a.cmpW(9, 10); a.bCond(Asm::HI, no);
            if (size > 1) { a.addImmW(11, 9, size - 1); a.cmpW(11, 10); a.bCond(Asm::HI, no); }
            ldrFar(a, 10, L_.fwHost, 8); a.addXuxtw(0, 10, 9);
        }
    }
    // V beside N and Z just set by moveFlags(), from w`w`
    void flagV(Asm& a, unsigned w) const {
        if (!v_.on) { flag(a, L_.srV, w); return; }
        need(v_.nz);
        a.bfiW(v_.nz, w, 28, 1);
        v_.kind = Live::Add;      // (C is clear)
        v_.hostAt = ~0u;
    }
    // ADDX, SUBX Dy,Dx: the operands at the top of 32 bits, ones below an
    // addend so that the carry crosses them; Z is only ever cleared
    void auxExtend(Asm& a, const Aux& x) const {
        const bool sub = x.sub;
        const int size = x.size;
        const unsigned sh = unsigned(32 - 8 * size);
        unsigned src = rd(a, 9, x.sr), dst = rd(a, 10, x.rx);
        if (sh) {
            a.lslW(9, src, sh); a.lslW(10, dst, sh); src = 9; dst = 10;
            if (!sub) { a.movW(11, (1u << sh) - 1); a.orrW(9, 9, 11); }
        }
        ldX(a, 13);
        if (v_.nz) { need(v_.nz); a.ubfxW(12, v_.nz, 30, 1); } else ldrHot(a, L_, 12, L_.srZ, 1);
        if (sub) { a.cmpW(31, 13); a.sbcsW(11, dst, src); } else { a.cmpImmW(13, 1); a.adcsW(11, dst, src); }
        if (v_.on) {
            capture(a, sub ? Live::Sub : Live::Add, true);
            need(v_.nz);
        } else {
            flagCond(a, L_.srN, Asm::MI);
            flagCond(a, L_.srV, Asm::VS);
            a.csetW(13, sub ? Asm::CC : Asm::CS);
            flag(a, L_.srC, 13); flag(a, L_.srX, 13);
        }
        if (sh) a.lsrW(11, 11, sh);
        a.cmpImmW(11, 0); a.cselW(12, 12, 31, Asm::EQ);
        if (v_.on) { a.bfiW(v_.nz, 12, 30, 1); v_.hostAt = ~0u; } else flag(a, L_.srZ, 12);
        writeD(a, x.rx, size, 11);
    }
    // `ready` with x11 (and x12) kept: the exact copy's fetches take every temporary
    template <class Ready>
    void across(Asm& a, bool two, Ready ready) const {
        const bool keep = G::kICache && !v_.on;
        if (keep) { a.strX(11, 31, kScratch); if (two) a.strX(12, 31, kScratch + 8); }
        ready();
        if (keep) { a.ldrX(11, 31, kScratch); if (two) a.ldrX(12, 31, kScratch + 8); }
    }
    // calc(), the operand in w9; `ready` once nothing can refuse
    template <class Ready>
    void auxCalc(Asm& a, const Aux& x, int no, Ready ready) const {
        const bool sign = x.wide ? x.imm & 0x800 : x.signedOp;
        if (!x.wide) {
            const unsigned d = rd(a, 10, x.rx);
            if (sign) a.sxtH(9, 9); else a.ubfxW(9, 9, 0, 16);
            if (x.sub == 2) {
                if (sign) a.sxtH(10, d); else a.ubfxW(10, d, 0, 16);
                a.mulW(11, 9, 10);
                across(a, false, ready);
                moveFlags(a, 4, 11); stR(a, 11, x.rx);
                return;
            }
            a.cbzW(9, no);
            if (sign) { a.sdivW(11, d, 9); a.sxtH(12, 11); a.cmpW(12, 11); a.bCond(Asm::NE, no); }
            else { a.udivW(11, d, 9); a.lsrW(12, 11, 16); a.cbnzW(12, no); }
            a.msubW(12, 11, 9, d);
            a.bfiW(11, 12, 16, 16);
            across(a, false, ready);
            moveFlags(a, 2, 11); stR(a, 11, x.rx);
            return;
        }
        const unsigned dl = x.imm >> 12 & 7, dh = x.imm & 7;
        const unsigned lo = rd(a, 10, dl);
        if (x.sub == 2) {
            if (sign) a.smullX(11, 9, lo); else a.umullX(11, 9, lo);
            across(a, false, ready);
            a.lsrX(12, 11, 32);
            if (x.imm & 0x400) {
                if (v_.on) { a.andsX(31, 11, 11); capture(a, Live::Logic, false); }
                else {
                    a.andsX(31, 11, 11);
                    flagCond(a, L_.srN, Asm::MI); flagCond(a, L_.srZ, Asm::EQ);
                    flag(a, L_.srV, 31); flag(a, L_.srC, 31);
                }
                a.movRegW(11, 11);
                stR(a, 11, dl); stR(a, 12, dh);
                return;
            }
            moveFlags(a, 4, 11);
            if (sign) { a.sxtW(10, 11); a.cmpX(10, 11); } else a.cmpImmW(12, 0);
            a.csetW(10, Asm::NE);
            flagV(a, 10);
            a.movRegW(11, 11);
            stR(a, 11, dl);
            return;
        }
        a.cbzW(9, no);
        if (sign) {
            a.sxtW(9, 9); a.sxtW(10, lo);
            a.sdivX(11, 10, 9); a.sxtW(12, 11); a.cmpX(12, 11); a.bCond(Asm::NE, no);
            a.msubX(12, 11, 9, 10);
        } else { a.udivW(11, lo, 9); a.msubW(12, 11, 9, lo); }
        across(a, true, ready);
        a.movRegW(11, 11); a.movRegW(12, 12);
        moveFlags(a, 4, 11);
        stR(a, 12, dh); stR(a, 11, dl);
    }
    // The read-modify-write's operation: the operand in w10 (its bits
    // above the size clear), the result in w11, writeBuffer
    void auxRmw(Asm& a, const Aux& x) const {
        const int size = x.size;
        if (x.kind == Aux::Kind::Bit) {
            if (x.from) a.movW(9, x.imm & 7); else a.ubfxW(9, rd(a, 9, x.rx), 0, 3);
            a.movW(12, 1);
            a.lsrVarW(11, 10, 9); a.andW(11, 11, 12); a.eorW(11, 11, 12);
            flagZ(a, 11);
            a.lslVarW(12, 12, 9);
            if (x.sub == 1) a.eorW(11, 10, 12);
            else if (x.sub == 2) { a.mvnW(12, 12); a.andW(11, 10, 12); }
            else a.orrW(11, 10, 12);
            return;
        }
        if (x.sub == 6) { a.mvnW(11, 10); moveFlags(a, size, 11); }
        else {
            unsigned by = 9;
            if (x.sub != 5) { if (x.from) a.movW(9, x.imm); else by = rd(a, 9, x.rx); }
            if (x.sub <= 1 || x.sub == 5) {
                // (a byte's carry or borrow stays in the buffer)
                const bool nine = x.wb && size == 1;
                if (x.sub == 5) {
                    if (nine) a.subW(12, 31, 10);
                    a.movRegW(9, 10); a.movW(10, 0);
                } else if (nine) { if (x.sub) a.subW(12, 10, by); else a.addW(12, 10, by); }
                if (nine) strHot(a, L_, 12, L_.writeBuffer, 2);
                arith(a, size, x.sub != 0, true, true, by, 10);
                if (nine) return;
            } else {
                if (x.sub == 2) a.andW(11, by, 10); else if (x.sub == 3) a.orrW(11, by, 10); else a.eorW(11, by, 10);
                moveFlags(a, size, 11);
                if (size == 1) { if (x.wb) { a.ubfxW(12, 11, 0, 8); strHot(a, L_, 12, L_.writeBuffer, 2); } return; }
            }
        }
        if (!x.wb) return;
        if (size == 4) a.lsrW(12, 11, 16); else a.movRegW(12, 11);
        strHot(a, L_, 12, L_.writeBuffer, 2);
    }
    // MOVE's value, in w9 (from memory: its bits above the size clear),
    // once its destination is proved: the steps, writeBuffer, the flags
    void auxMoved(Asm& a, const Aux& x) const {
        const int size = x.size;
        if (x.from == 0) ldR(a, 9, x.rx); else if (x.from == 1) a.movW(9, x.imm);
        auxStep(a, x.src); auxStep(a, x.dst);
        if (x.dm != 8 || x.from != 2) {
            if (size == 4 && x.dm != 4) a.lsrW(10, 9, 16); else if (size == 1) a.ubfxW(10, 9, 0, 8); else a.movRegW(10, 9);
            strHot(a, L_, 10, L_.writeBuffer, 2);
        }
        if (x.from == 1) moveFlagsConst(a, size, x.imm); else moveFlags(a, size, 9);
    }
    // LOAD: what JitBackendNative040A64.inl's loadBody() does once the operand is in w9
    bool auxLoaded(Asm& a, const Run& s, const Item& it) const {
        const Aux& x = *it.aux;
        if (x.wide) {
            if (x.size == 2) a.sxtH(9, 9);
            auxStep(a, x.src);
            const unsigned r = rd(a, 10, 8u + x.rx), to = cached(8u + x.rx) ? r : 10;
            if (x.load == Op::LdAdd) a.addW(to, r, 9); else a.subW(to, r, 9);
            if (to == 10) stA(a, 10, x.rx); else madeA(x.rx);
            return true;
        }
        Item j = it;
        j.d.op = x.load; j.d.size = x.size; j.d.rx = x.rx; j.d.an = x.sr;
        j.d.mode = x.src.step > 0 ? 3 : x.src.step < 0 ? 4 : 2;
        return loadBody(a, s, j, uint32_t(x.src.step < 0 ? -x.src.step : x.src.step));
    }
    // `fetch`: the 68030's own fetches; `stale` as the reads'
    template <class Fetched, class Stale>
    bool auxInline(Asm& a, const Run& s, const Item& it, const Fetch& before, int no, Fetched fetch, Stale stale) const {
        using K = typename Aux::Kind;
        const Aux& x = *it.aux;
        const unsigned size = x.size;
        // The operand at its address, into w9
        auto read = [&](unsigned to) {
            if (x.src.prog || !G::kICache) auxAddr(a, x.src, 1);
            if (x.src.prog) { auxProg(a, x, size, no); loadBE(a, to, kHostAt, 0, int(size)); return; }
            if constexpr (G::kICache) {
                Cold030 c{Cold030::Read, a.label(), a.label(), no, stale()};
                c.it = &it; c.before = before;
                readHit(a, s, it, c.from);
                c.live = v_;
                a.bind(c.back);
                cold030_.push_back(c);
                if (to != 17) a.movRegW(to, 17);
            } else {
                probeInto(a, size, false, 0, reinterpret_cast<uint64_t>(&spanProbe), no);
                loadBE(a, to, 0, 0, int(size));
            }
        };
        // The destination's proof, its address in w1
        auto proved = [&](unsigned n) {
            if constexpr (G::kICache) { storeProof(a, n, no); ownFetches(a, it, n, no); }
            else { probeInto(a, n, true, 0, reinterpret_cast<uint64_t>(&spanProbe), no); smcCheck(a, s, n, no); }
        };
        auto put = [&](unsigned n, unsigned v) {
            if constexpr (G::kICache) storeMake(a, s, n, v); else storeBE(a, v, 0, 0, int(n));
        };
        auto spill = [&] { if constexpr (G::kICache) { a.strX(17, 31, kScratch); a.strW(8, 31, kTarget); } else a.strX(0, 31, kScratch); };
        auto unspill = [&] { if constexpr (G::kICache) { a.ldrX(17, 31, kScratch); a.ldrW(8, 31, kTarget); } else a.ldrX(0, 31, kScratch); };
        const bool mem = x.sm != 0xFF;
        switch (x.kind) {
            case K::Lea:
                fetch();
                auxAddr(a, x.src, 11); stA(a, 11, x.rx);
                return true;
            case K::Pea:
                a.subImmW(1, rd(a, 1, 15), 4);
                proved(4);
                fetch();
                auxAddr(a, x.src, 11);
                bumpA(a, 7, -4);
                put(4, 11);
                return true;
            case K::Load:
                read(kValue); fetch();
                if (kValue != 9) a.movRegW(9, kValue);
                return auxLoaded(a, s, it);
            case K::Cmpm:
                read(9);
                a.strW(9, 31, kScratch);
                auxAddr(a, x.dst, 1, x.src.reg, x.src.step);
                probeInto(a, size, false, 0, reinterpret_cast<uint64_t>(&spanProbe), no);
                loadBE(a, 10, 0, 0, int(size));
                a.strW(10, 31, kScratch + 4);
                auxStep(a, x.src); auxStep(a, x.dst);
                a.ldrW(9, 31, kScratch); a.ldrW(10, 31, kScratch + 4);
                arith(a, int(size), true, false, false);
                return true;
            case K::Calc:
                if (x.sub < 2) { fetch(); auxExtend(a, x); return true; }
                if (x.sub == 4) { fetch(); moveFlags(a, int(size), rd(a, 9, 8u + x.sr)); return true; }
                if (mem) { read(kValue); if (kValue != 9) a.movRegW(9, kValue); }
                else if (x.from) a.movW(9, x.imm);
                else ldR(a, 9, x.sr);
                auxCalc(a, x, no, [&] { fetch(); auxStep(a, x.src); });
                return true;
            case K::Move:
                if (x.from == 2 && !G::kICache) { read(9); a.strW(9, 31, kTarget); }
                auxAddr(a, x.dst, 1, x.src.step ? x.src.reg : 0xFF, x.src.step);
                proved(size);
                if (x.from == 2 && G::kICache) { spill(); read(17); }
                fetch();
                if (x.from == 2) { if constexpr (G::kICache) a.movRegW(9, 17); else a.ldrW(9, 31, kTarget); }
                auxMoved(a, x);
                if (x.from == 2 && G::kICache) unspill();
                put(size, 9);
                return true;
            default:   // Bit, Rmw
                auxAddr(a, x.src, 1);
                proved(size);
                if constexpr (G::kICache) {
                    spill(); read(17); fetch();
                    auxStep(a, x.src);
                    if (size == 4) a.movRegW(10, 17); else a.ubfxW(10, 17, 0, 8 * size);
                } else { auxStep(a, x.src); loadBE(a, 10, 0, 0, int(size)); }
                auxRmw(a, x);
                if constexpr (G::kICache) unspill();
                put(size, 11);
                return true;
        }
    }
