// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The auxiliary instructions in host code, x86-64 ──
// Included by JitBackendNative040.inl inside NativeBackend's body, behind the
// two x86-64 emitters: JitBackendNativeAuxA64.inl's, member for member (what
// is emitted and what is left to auxProof() and auxMake() is auxEmits()'s).
// Every refusal comes before the first change, and on a 68030 the
// instruction's own fetches (`fetch`, which leaves r8 to r11 and rsi)
// between the two. An operand read is in T9, a store's host byte in rax
// (68040) or T12 (68030).

    // auxAddress() of a form without a pointer, into `to` alone
    void auxAddr(Asm& a, const EaForm& f, XReg to, uint8_t moved = 0xFF, int by = 0) const {
        const uint32_t disp = f.disp + (f.reg != 0xFF && f.reg == moved ? uint32_t(by) : 0u);
        const bool index = f.idx != 0xFF, base = f.reg != 0xFF;
        if (index) {
            if (f.idx == moved && by) {
                ldR(a, to, f.idx); a.aluRI(AOp::ADD, Sz::L, to, by);
                if (!f.longIdx) a.movsxRR(Sz::W, to, to);
            } else if (f.longIdx) ldR(a, to, f.idx);
            else a.movsx(Sz::W, to, regAt(f.idx));
            if (f.scale) a.shiftRI(Sz::L, to, 4, f.scale);
            if (base) a.aluRM(AOp::ADD, Sz::L, to, regAt(f.reg));
        } else if (base) ldR(a, to, f.reg);
        else { a.movRI(to, disp); return; }
        if (disp) a.aluRI(AOp::ADD, Sz::L, to, int32_t(disp));
    }
    void auxStep(Asm& a, const EaForm& f) const {
        if (f.step) a.aluMI(AOp::ADD, Sz::L, regAt(f.reg), f.step);
    }
    // auxRead() in program space: the host byte of the operand at esi into rax (ecx, edx)
    void auxProg(Asm& a, const Aux& x, unsigned size, Label& no) const {
        a.movRR(Sz::L, XReg::RCX, kAddr);
        if constexpr (G::kICache) {
            a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(CpuSeam::pomNative030NoPage()));
            a.aluRR(AOp::CMP, Sz::Q, kHost, XReg::RAX); a.jcc(Cc::E, no);
            a.aluRI(AOp::SUB, Sz::L, XReg::RCX, int32_t(x.pc0 & ~0xFFFu));
            a.aluRI(AOp::CMP, Sz::L, XReg::RCX, int32_t(4096 - size)); a.jcc(Cc::A, no);
            a.leaIdx(XReg::RAX, kHost, XReg::RCX, 1, 0);
        } else {
            a.aluRM(AOp::SUB, Sz::L, XReg::RCX, cpuAt(L_.fwBase));
            a.aluRM(AOp::CMP, Sz::L, XReg::RCX, cpuAt(L_.fwLimit)); a.jcc(Cc::A, no);
            if (size > 1) {
                a.leaRM(XReg::RDX, x64::mem(XReg::RCX, int32_t(size - 1)));
                a.aluRM(AOp::CMP, Sz::L, XReg::RDX, cpuAt(L_.fwLimit)); a.jcc(Cc::A, no);
            }
            a.movRM(Sz::Q, XReg::RAX, cpuAt(L_.fwHost)); a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, XReg::RCX);
        }
    }
    // ADDX, SUBX Dy,Dx: x86's ADC and SBB are the 68k's at each width, C the
    // borrow of a subtraction on both; Z is only ever cleared
    void auxExtend(Asm& a, const Aux& x) const {
        const Sz z = szOf(x.size);
        ldR(a, T9, x.sr); ldR(a, T11, x.rx);
        a.movzx(Sz::B, XReg::RAX, cpuAt(L_.srX)); a.aluRI(AOp::ADD, Sz::B, XReg::RAX, -1);   // CF = X
        a.aluRR(x.sub ? AOp::SBB : AOp::ADC, z, T11, T9);
        flagSet(a, L_.srN, Cc::S);
        flagSet(a, L_.srV, Cc::O);
        flagSet(a, L_.srC, Cc::B);
        flagSet(a, L_.srX, Cc::B);
        a.setccR(Cc::E, XReg::RAX);
        a.aluMR(AOp::AND, Sz::B, cpuAt(L_.srZ), XReg::RAX);
        writeD(a, x.rx, x.size, T11);
    }
    // calc(), the operand in T9; `ready` once nothing can refuse. A dividend
    // of -2^31 is refused with the overflows: by -1 it would trap the host.
    template <class Ready>
    void auxCalc(Asm& a, const Aux& x, Label& no, Ready ready) const {
        const bool sign = x.wide ? x.imm & 0x800 : x.signedOp;
        // edx:eax / T9, the dividend in eax: the quotient in eax, the remainder in edx
        auto divide = [&] {
            a.testRR(Sz::L, T9, T9); a.jcc(Cc::E, no);
            if (sign) { a.aluRI(AOp::CMP, Sz::L, XReg::RAX, INT32_MIN); a.jcc(Cc::E, no); a.cdq(); }
            else a.aluRR(AOp::XOR, Sz::L, XReg::RDX, XReg::RDX);
            a.divR(sign, T9);
        };
        if (!x.wide) {
            if (sign) a.movsxRR(Sz::W, T9, T9); else a.movzxRR(Sz::W, T9, T9);
            if (x.sub == 2) {
                if (sign) a.movsx(Sz::W, T11, regAt(x.rx)); else a.movzx(Sz::W, T11, regAt(x.rx));
                a.imulRR(T11, T9);
                ready();
                moveFlags(a, 4, T11); stR(a, T11, x.rx);
                return;
            }
            ldR(a, XReg::RAX, x.rx);
            divide();
            if (sign) { a.movsxRR(Sz::W, XReg::RCX, XReg::RAX); a.aluRR(AOp::CMP, Sz::L, XReg::RCX, XReg::RAX); }
            else a.testRI(Sz::L, XReg::RAX, int32_t(0xFFFF0000u));
            a.jcc(Cc::NE, no);
            a.movzxRR(Sz::W, T11, XReg::RAX);
            a.shiftRI(Sz::L, XReg::RDX, 4, 16); a.aluRR(AOp::OR, Sz::L, T11, XReg::RDX);
            ready();
            moveFlags(a, 2, T11); stR(a, T11, x.rx);
            return;
        }
        const unsigned dl = x.imm >> 12 & 7, dh = x.imm & 7;
        if (x.sub == 2) {
            ldR(a, T11, dl);
            if (sign) { a.movsxdRR(T11, T11); a.movsxdRR(T9, T9); } else a.movRR(Sz::L, T9, T9);
            a.imulRR64(T11, T9);
            ready();
            a.movRR(Sz::Q, T12, T11); a.shiftRI(Sz::Q, T12, 5, 32);
            if (x.imm & 0x400) {
                a.testRR(Sz::Q, T11, T11);
                flagSet(a, L_.srN, Cc::S); flagSet(a, L_.srZ, Cc::E);
                flagConst(a, L_.srV, false); flagConst(a, L_.srC, false);
                stR(a, T11, dl); stR(a, T12, dh);
                return;
            }
            moveFlags(a, 4, T11);
            if (sign) { a.movsxdRR(XReg::RCX, T11); a.aluRR(AOp::CMP, Sz::Q, XReg::RCX, T11); } else a.testRR(Sz::L, T12, T12);
            flagSet(a, L_.srV, Cc::NE);
            stR(a, T11, dl);
            return;
        }
        ldR(a, XReg::RAX, dl);
        divide();
        a.movRR(Sz::L, T11, XReg::RAX); a.movRR(Sz::L, T12, XReg::RDX);
        ready();
        moveFlags(a, 4, T11);
        stR(a, T12, dh); stR(a, T11, dl);
    }
    // The read-modify-write's operation: the operand in T10 (its bits above
    // the size clear), the result in T11, writeBuffer (rax is kept)
    void auxRmw(Asm& a, const Aux& x) const {
        const int size = x.size;
        if (x.kind == Aux::Kind::Bit) {
            if (x.from) a.movRI(T12, 1u << (x.imm & 7));
            else { ldR(a, XReg::RCX, x.rx); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 7); a.movRI(T12, 1); a.shiftRCl(Sz::L, T12, 4); }
            a.testRR(Sz::L, T10, T12);
            flagSet(a, L_.srZ, Cc::E); zStored();
            a.movRR(Sz::L, T11, T10);
            if (x.sub == 2) a.notR(Sz::L, T12);
            a.aluRR(x.sub == 1 ? AOp::XOR : x.sub == 2 ? AOp::AND : AOp::OR, Sz::L, T11, T12);
            return;
        }
        if (x.sub == 6) { a.movRR(Sz::L, T11, T10); a.notR(Sz::L, T11); moveFlags(a, size, T11); }
        else {
            if (x.sub != 5) { if (x.from) a.movRI(T9, x.imm); else ldR(a, T9, x.rx); }
            if (x.sub <= 1 || x.sub == 5) {
                // (a byte's carry or borrow stays in the buffer)
                const bool nine = x.wb && size == 1;
                if (x.sub == 5) { a.movRR(Sz::L, T9, T10); a.movRI(T10, 0); }
                if (nine) {
                    a.movRR(Sz::L, T12, T10); a.aluRR(x.sub ? AOp::SUB : AOp::ADD, Sz::L, T12, T9);
                    stF(a, T12, L_.writeBuffer, 2);
                }
                arith(a, size, x.sub != 0, true, true);
                if (nine) return;
            } else {
                a.movRR(Sz::L, T11, T9);
                a.aluRR(x.sub == 2 ? AOp::AND : x.sub == 3 ? AOp::OR : AOp::XOR, Sz::L, T11, T10);
                moveFlags(a, size, T11);
                if (size == 1) { if (x.wb) bufferOf(a, 1, true, T11, T12); return; }
            }
        }
        if (!x.wb) return;
        a.movRR(Sz::L, T12, T11);
        if (size == 4) a.shiftRI(Sz::L, T12, 5, 16);
        stF(a, T12, L_.writeBuffer, 2);
    }
    // MOVE's value, in T9, once its destination is proved: the steps,
    // writeBuffer, the flags (rax is kept)
    void auxMoved(Asm& a, const Aux& x) const {
        const unsigned size = x.size;
        if (x.from == 0) ldR(a, T9, x.rx); else if (x.from == 1) a.movRI(T9, x.imm);
        auxStep(a, x.src); auxStep(a, x.dst);
        if (x.dm != 8 || x.from != 2) bufferOf(a, size, x.dm != 4, T9, T10);
        if (x.from == 1) moveFlagsConst(a, int(size), x.imm); else moveFlags(a, int(size), T9);
    }
    // LOAD: what loadBody() does once the operand is in T9
    bool auxLoaded(Asm& a, const Run& s, const Item& it) const {
        const Aux& x = *it.aux;
        if (x.wide) {
            if (x.size == 2) a.movsxRR(Sz::W, T9, T9);
            auxStep(a, x.src);
            a.aluMR(x.load == Op::LdAdd ? AOp::ADD : AOp::SUB, Sz::L, regAt(8u + x.rx), T9);
            return true;
        }
        Item j = it;
        j.d.op = x.load; j.d.size = x.size; j.d.rx = x.rx; j.d.an = x.sr;
        j.d.mode = x.src.step > 0 ? 3 : x.src.step < 0 ? 4 : 2;
        return loadBody(a, s, j, uint32_t(x.src.step < 0 ? -x.src.step : x.src.step));
    }
    // `fetch`: the 68030's own fetches; `stale` as the reads'
    template <class Fetched, class Stale>
    bool auxInline(Asm& a, const Run& s, const Item& it, const Fetch& before, Label& no, Fetched fetch, Stale stale) const {
        using K = typename Aux::Kind;
        const Aux& x = *it.aux;
        const unsigned size = x.size;
        // The operand at its address, into T9
        auto read = [&] {
            if (x.src.prog || !G::kICache) auxAddr(a, x.src, kAddr);
            if (x.src.prog) { auxProg(a, x, size, no); loadBE(a, T9, XReg::RAX, 0, int(size)); return; }
            if constexpr (G::kICache) {
                Cold030 c{Cold030::Read, a.fresh(), a.fresh(), &no, &stale()};
                c.it = &it; c.before = before;
                readHit(a, s, it, *c.from);
                a.bind(*c.back);
                cold030_.push_back(c);
                if (size == 1) a.movzxRR(Sz::B, T9, T12); else a.movRR(Sz::L, T9, T12);
            } else {
                probeInto(a, size, false, 0, reinterpret_cast<uint64_t>(&spanProbe), no);
                loadBE(a, T9, XReg::RAX, 0, int(size));
            }
        };
        // The destination's proof, its address in esi
        auto proved = [&](unsigned n) {
            if constexpr (G::kICache) { storeProof(a, n, no); ownFetches(a, it, n, no); }
            else { probeInto(a, n, true, 0, reinterpret_cast<uint64_t>(&spanProbe), no); smcCheck(a, s, n, no); }
        };
        auto put = [&](unsigned n, XReg v) {
            if constexpr (G::kICache) storeMake(a, s, n, v); else storeBE(a, v, XReg::RAX, 0, int(n));
        };
        // 68030: the proof's answer across the operand's read
        auto spill = [&] { a.movMR(Sz::Q, x64::mem(XReg::RSP, kXScratch), T12); a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), kAddr); };
        auto unspill = [&] { a.movRM(Sz::Q, T12, x64::mem(XReg::RSP, kXScratch)); a.movRM(Sz::L, kAddr, x64::mem(XReg::RSP, kXTarget)); };
        switch (x.kind) {
            case K::Lea:
                fetch();
                auxAddr(a, x.src, T11); stA(a, T11, x.rx);
                return true;
            case K::Pea:
                ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4);
                proved(4);
                fetch();
                auxAddr(a, x.src, T11);
                a.aluMI(AOp::SUB, Sz::L, regAt(15), 4);
                put(4, T11);
                return true;
            case K::Load:
                read(); fetch();
                return auxLoaded(a, s, it);
            case K::Cmpm:
                read();
                a.movMR(Sz::L, x64::mem(XReg::RSP, kXScratch), T9);
                auxAddr(a, x.dst, kAddr, x.src.reg, x.src.step);
                probeInto(a, size, false, 0, reinterpret_cast<uint64_t>(&spanProbe), no);
                loadBE(a, T10, XReg::RAX, 0, int(size));
                a.movRM(Sz::L, T9, x64::mem(XReg::RSP, kXScratch));
                auxStep(a, x.src); auxStep(a, x.dst);
                arith(a, int(size), true, false, false);
                return true;
            case K::Calc:
                if (x.sub < 2) { fetch(); auxExtend(a, x); return true; }
                if (x.sub == 4) { fetch(); ldA(a, T9, x.sr); moveFlags(a, int(size), T9); return true; }
                if (x.sm != 0xFF) read();
                else if (x.from) a.movRI(T9, x.imm);
                else ldR(a, T9, x.sr);
                auxCalc(a, x, no, [&] { fetch(); auxStep(a, x.src); });
                return true;
            case K::Move:
                if (x.from == 2 && !G::kICache) { read(); a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), T9); }
                auxAddr(a, x.dst, kAddr, x.src.step ? x.src.reg : 0xFF, x.src.step);
                proved(size);
                if (x.from == 2 && G::kICache) { spill(); read(); }
                fetch();
                if (x.from == 2 && !G::kICache) a.movRM(Sz::L, T9, x64::mem(XReg::RSP, kXTarget));
                auxMoved(a, x);
                if (x.from == 2 && G::kICache) unspill();
                put(size, T9);
                return true;
            default:   // Bit, Rmw
                auxAddr(a, x.src, kAddr);
                proved(size);
                if constexpr (G::kICache) {
                    spill(); read(); fetch();
                    auxStep(a, x.src);
                    if (size == 2) a.movzxRR(Sz::W, T10, T9); else a.movRR(Sz::L, T10, T9);
                } else { auxStep(a, x.src); loadBE(a, T10, XReg::RAX, 0, int(size)); }
                auxRmw(a, x);
                if constexpr (G::kICache) unspill();
                put(size, T11);
                return true;
        }
    }
