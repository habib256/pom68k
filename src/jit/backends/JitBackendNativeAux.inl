// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The instructions a run makes through C++, on both hosts and families ──
// Included by JitBackendNative040.inl inside NativeBackend's body, before the
// host's emitter. What the emitters do not write themselves and a chain of
// runs meets often: writes to SR and MOVE SR,-(An), operands relative to the
// PC or indexed in the 68020's full format, CMPM, the bit instructions, the
// immediates and ADDQ/SUBQ on memory, ADDX and SUBX between registers, the
// products and quotients, PEA indexed. Each is a record (Aux) made when the
// run is compiled and two calls: auxProof(), which decides every refusal and
// changes nothing, then (68030: after the instruction's fetches) auxMake().
// A refusal leaves the instruction to direct040 or Moira, as any other.

    // An operand's address: a base (An or none; the PC is in `disp`), a
    // displacement, an index, and on the full format's memory-indirect forms
    // the pointer read there, then the outer displacement and, post-indexed,
    // the index. [B] MC68030UM 2.4.13 to 2.4.16; computeEAfull().
    struct EaForm {
        uint32_t disp = 0, od = 0;
        int8_t step = 0;             // (An)+: added after the access; -(An) is in `disp`, and here negative
        uint8_t reg = 0xFF, idx = 0xFF, scale = 0;   // reg, idx: into the register file
        bool longIdx = false, prog = false, ptr = false, post = false, full = false;
        uint8_t words = 0;           // its extension words
        uint8_t penalty = 0;         // penaltyCycles()
    };
    struct Aux {
        enum class Kind : uint8_t { None, Load, Move, Bit, Rmw, Cmpm, SrPush, SrSet, Lea, Jump, Calc, Pea,
                                    FpCalc, FpStore, FpCtrl, FpList, FpNop, FpBranch };   // JitBackendNativeFpu.inl
        Kind kind = Kind::None;
        Op load = Op::Replay;        // Load: the operation
        uint8_t size = 0, sub = 0, rx = 0;
        uint8_t from = 2;            // Move, SrSet: 0 a register (rx), 1 `imm`, 2 memory (src); Rmw, Bit: 0 or 1
        uint8_t sm = 0xFF, sr = 0, dm = 0xFF, dr = 0;   // ea codes and registers
        uint8_t immWords = 0, cycles = 0;
        bool wide = false;           // Load: ADDA, SUBA (no flags)
        bool wb = false;             // Rmw: the core's writeOp() (writeBuffer)
        bool last = false;           // Move: CLR, whose store comes after its prefetch
        bool signedOp = false;       // Calc, .W: MULS, DIVS
        bool push = false;           // Jump: JSR
        bool trap = false;           // Jump: an A-line opcode, to its handler
        uint32_t imm = 0;
        EaForm src, dst;
        uint32_t pc0 = 0, next = 0;
        uint32_t lo = 0, hi = 0;     // what a store may not touch, from the run's host pointer
        uint32_t between = 1;        // Jump, 68030: pomNative030Target()'s
        // The FPU's: FPn, the operand's format, FSxxx's and FDxxx's precision, the
        // FPIAR written (68040); its operand when it is a constant
        uint8_t fd = 0, fmt = 0, bits = 0;
        bool fpiar = false;
        moira::MFloat80 fk;
    };
    mutable std::deque<Aux> auxes_;  // the code holds their addresses, as links_
    struct AuxState {
        uint32_t ea = 0, ptr = 0, dea = 0, v = 0;
        const uint8_t* p = nullptr;  // the operand's host bytes (null: through the data cache)
        uint8_t* d = nullptr;        // the destination's
    } aux_;

    // The operation of an opcode, its extension words apart; false: not one of them
    static bool auxKind(uint16_t op, Aux& x) {
        using K = typename Aux::Kind;
        if (fpLine(op)) { x.kind = K::FpNop; return true; }   // (fpPlan() says which)
        const unsigned smode = (op >> 3) & 7, sreg = op & 7, dreg = (op >> 9) & 7, opmode = (op >> 6) & 7;
        const uint8_t sc = eaCode(smode, sreg);
        const bool mem = eaMem(sc), read = mem || sc == 9 || sc == 10;
        const uint8_t slow = uint8_t(eaSlow(sc));
        if (op >> 12 == 0xA) {
            x.kind = K::Jump; x.size = 4; x.trap = true; x.cycles = 20;
            return true;
        }
        x.sm = sc; x.sr = uint8_t(sreg); x.rx = uint8_t(dreg);
        if (const int sz = (op & 0xC000) == 0 ? moveSize(op) : 0) {
            const uint8_t dc = eaCode(opmode, dreg);
            x.size = uint8_t(sz);
            if (opmode <= 1) {
                if (!read || (opmode == 1 && sz == 1)) return false;
                x.kind = K::Load; x.load = opmode ? Op::LdMovea : Op::LdMove; x.cycles = uint8_t(6 + slow);
                return true;
            }
            if (!eaMem(dc)) return false;
            x.kind = K::Move; x.dm = dc; x.dr = uint8_t(dreg);
            const uint8_t base = uint8_t(dc == 8 ? 6 : dc == 6 ? 7 : (dc == 4 || dc == 5) ? 5 : 4);
            if (read) { x.from = 2; x.cycles = uint8_t(base + 4 + slow); return true; }
            x.sm = 0xFF;
            if (smode <= 1) {
                if (smode == 1 && sz == 1) return false;
                x.from = 0; x.rx = uint8_t(op & 15); x.cycles = base;
                return true;
            }
            if (smode != 7 || sreg != 4) return false;
            x.from = 1; x.immWords = sz == 4 ? 2 : 1; x.cycles = uint8_t(base + (sz == 4 ? 4 : 2));
            return true;
        }
        auto srSet = [&](uint8_t from, uint8_t cycles) {
            x.kind = K::SrSet; x.size = 2; x.from = from; x.cycles = cycles;
            x.immWords = from == 1; x.rx = uint8_t(sreg);
            if (from != 2) x.sm = 0xFF;
            return true;
        };
        if ((op & 0xFFF8) == 0x46C0) return srSet(0, 8);
        if ((op & 0xFFF8) == 0x46D8) return srSet(2, 12);
        if (op == 0x46FC) return srSet(1, 10);
        if (op == 0x007C || op == 0x027C || op == 0x0A7C) {
            x.sub = op == 0x007C ? 3 : op == 0x027C ? 2 : 4;
            return srSet(1, 12);
        }
        if ((op & 0xFFF8) == 0x40E0) {
            x.kind = K::SrPush; x.size = 2; x.dm = 4; x.dr = uint8_t(sreg); x.sm = 0xFF; x.cycles = 13;
            return true;
        }
        if (((op & 0xFFC0) == 0x4E80 || (op & 0xFFC0) == 0x4EC0) && (sc == 6 || sc == 10)) {
            x.kind = K::Jump; x.size = 4; x.push = (op & 0x40) == 0; x.cycles = 7;
            return true;
        }
        if ((op & 0xF1C0) == 0x41C0 && (sc == 6 || sc == 10)) {
            x.kind = K::Lea; x.size = 4; x.cycles = 9;
            return true;
        }
        if ((op & 0xFFC0) == 0x4840 && (sc == 6 || sc == 10)) {
            x.kind = K::Pea; x.size = 4; x.cycles = 12;
            return true;
        }
        // ADDX, SUBX Dy,Dx; MULU, MULS, DIVU, DIVS.W; MULx, DIVx.L (its extension
        // word is `imm`; not of an immediate)
        if ((op & 0xB130) == 0x9100 && !(op & 8) && stdSize(op)) {
            x.kind = K::Calc; x.sub = op >> 12 == 9; x.size = uint8_t(stdSize(op)); x.from = 0; x.sm = 0xFF; x.cycles = 2;
            return true;
        }
        const bool mulDivW = (op & 0xB0C0) == 0x80C0, mulDivL = (op & 0xFF80) == 0x4C00;
        if (mulDivW || mulDivL) {
            const bool div = mulDivW ? op >> 12 == 8 : (op & 0x40) != 0, sign = op & 0x100;
            const uint8_t base = mulDivL ? (div ? 84 : 43) : div ? (sign ? 56 : 44) : 27;
            x.kind = K::Calc; x.sub = uint8_t(div ? 3 : 2); x.size = mulDivW ? 2 : 4; x.wide = mulDivL; x.signedOp = sign;
            x.immWords = mulDivL;
            if (read) { x.from = 2; x.cycles = uint8_t(base + 4 + slow); return true; }
            x.sm = 0xFF;
            if (smode == 0) { x.from = 0; x.cycles = base; return true; }
            if (mulDivL || smode != 7 || sreg != 4) return false;
            x.from = 1; x.immWords = 1; x.cycles = uint8_t(base + 2);
            return true;
        }
        if ((op & 0xF138) == 0xB108 && (op & 0xC0) != 0xC0) {
            x.kind = K::Cmpm; x.size = uint8_t(stdSize(op)); x.sm = 3; x.dm = 3; x.dr = uint8_t(dreg); x.cycles = 9;
            return true;
        }
        // BTST, BCHG, BCLR, BSET, #n or Dn (mode 1 is MOVEP)
        if (((op & 0xFF00) == 0x0800 || (op & 0xF100) == 0x0100) && mem) {
            const bool fixed = !(op & 0x0100);
            x.size = 1; x.sub = uint8_t(opmode & 3); x.from = fixed; x.immWords = fixed; x.cycles = uint8_t(8 + slow);
            if (x.sub) x.kind = K::Bit;
            else { x.kind = K::Load; x.load = fixed ? Op::BtstImM : Op::BtstDnM; }
            return true;
        }
        if (const int sz = stdSize(op); sz && (op & 0xF000) == 0 && !(op & 0x0100)) {
            const unsigned which = op >> 9 & 7;
            x.size = uint8_t(sz); x.immWords = sz == 4 ? 2 : 1; x.from = 1;
            if (which == 6) {
                if (!mem) return false;
                x.kind = K::Load; x.load = Op::CmpiM; x.cycles = uint8_t(6 + slow);
                return true;
            }
            static constexpr uint8_t kSub[8] = {3, 2, 1, 0, 0xFF, 4, 0xFF, 0xFF};
            if (!mem || kSub[which] == 0xFF) return false;
            x.kind = K::Rmw; x.sub = kSub[which]; x.wb = true; x.cycles = uint8_t(8 + slow);
            return true;
        }
        if (const int sz = stdSize(op); sz && (op & 0xFF00) == 0x4A00 && read) {
            x.kind = K::Load; x.load = Op::LdTst; x.size = uint8_t(sz); x.cycles = uint8_t(6 + slow);
            return true;
        }
        // TST.W, TST.L An
        if (const int sz = stdSize(op); sz > 1 && (op & 0xFF38) == 0x4A08) {
            x.kind = K::Calc; x.sub = 4; x.size = uint8_t(sz); x.from = 0; x.sm = 0xFF; x.cycles = 2;
            return true;
        }
        // CLR (no read), NEG, NOT
        if (const int sz = stdSize(op); sz && mem && ((op & 0xFF00) == 0x4200 || (op & 0xFF00) == 0x4400 || (op & 0xFF00) == 0x4600)) {
            x.size = uint8_t(sz); x.from = 1; x.cycles = uint8_t(8 + slow);
            if ((op & 0xFF00) == 0x4200) { x.kind = K::Move; x.dm = sc; x.dr = uint8_t(sreg); x.sm = 0xFF; x.last = true; return true; }
            x.kind = K::Rmw; x.wb = true;
            x.sub = (op & 0xFF00) == 0x4400 ? 5 : 6;
            return true;
        }
        if (const int sz = stdSize(op); sz && (op & 0xF000) == 0x5000 && mem) {
            x.kind = K::Rmw; x.size = uint8_t(sz); x.sub = (op & 0x0100) ? 1 : 0; x.from = 1; x.wb = true;
            x.imm = dreg ? dreg : 8; x.cycles = uint8_t(8 + slow);
            return true;
        }
        const unsigned line = op >> 12;
        if (line != 0x8 && line != 0x9 && line != 0xB && line != 0xC && line != 0xD) return false;
        if (opmode <= 2) {
            if (!read) return false;
            x.kind = K::Load; x.size = uint8_t(1u << opmode); x.cycles = uint8_t(6 + slow);
            x.load = line == 0xD ? Op::LdAdd : line == 0x9 ? Op::LdSub : line == 0xC ? Op::LdAnd
                   : line == 0x8 ? Op::LdOr : Op::LdCmp;
            return true;
        }
        if (opmode == 3 || opmode == 7) {
            if (!read || line == 0x8 || line == 0xC) return false;
            x.kind = K::Load; x.size = opmode == 3 ? 2 : 4;
            if (line == 0xB) { x.load = Op::CmpaM; x.cycles = uint8_t(8 + slow); }
            else { x.wide = true; x.load = line == 0xD ? Op::LdAdd : Op::LdSub; x.cycles = uint8_t(6 + slow); }
            return true;
        }
        if (!mem) return false;
        x.kind = K::Rmw; x.size = uint8_t(1u << (opmode - 4)); x.from = 0; x.cycles = uint8_t(8 + slow);
        x.sub = line == 0xD ? 0 : line == 0x9 ? 1 : line == 0xC ? 2 : line == 0x8 ? 3 : 4;
        x.wb = x.sub >= 2;
        return true;
    }

    // The address of ea code `mode`, its extension words from word k after the
    // opcode; false for the forms the 68020 reserves
    static bool eaForm(const Words& mem, uint32_t pc, uint8_t mode, uint8_t an, int size, unsigned k, EaForm& f) {
        const uint32_t at = pc + 2 + 2 * k;
        if (mode >= 5 && !mem.covers(at, 1)) return false;
        auto ext = [&](unsigned i) { return mem.peek(at + 2 * i); };
        auto sext = [](uint16_t w) { return uint32_t(int32_t(int16_t(w))); };
        const uint32_t step = stepSize(an, size);
        if (mode >= 2 && mode <= 6) f.reg = uint8_t(8 + an);
        switch (mode) {
            case 2: return true;
            case 3: f.step = int8_t(step); return true;
            case 4: f.step = int8_t(-int(step)); f.disp = 0u - step; return true;
            case 5: f.disp = sext(ext(0)); f.words = 1; return true;
            case 7: f.disp = sext(ext(0)); f.words = 1; return true;
            case 8: if (!mem.covers(at, 2)) return false;
                    f.disp = uint32_t(ext(0)) << 16 | ext(1); f.words = 2; return true;
            case 9: f.disp = at + sext(ext(0)); f.words = 1; f.prog = true; return true;
            case 6: case 10: break;
            default: return false;
        }
        const uint16_t e = ext(0);
        if (mode == 10) { f.prog = true; f.disp = at; }
        f.idx = uint8_t(e >> 12); f.longIdx = e & 0x800; f.scale = uint8_t(e >> 9 & 3); f.words = 1;
        if (!(e & 0x100)) { f.disp += uint32_t(int32_t(int8_t(e & 0xFF))); return true; }
        const unsigned bd = e >> 4 & 3, iis = e & 7;
        if (!bd || (e & 8) || iis == 4 || ((e & 0x40) && iis > 4)) return false;
        f.full = true;
        if (e & 0x80) { f.reg = 0xFF; f.disp = 0; }
        const unsigned bw = bd - 1, ow = (iis & 3) > 1 ? (iis & 3) - 1 : 0;
        if (!mem.covers(at, 1 + bw + ow)) return false;
        auto disp = [&](unsigned i, unsigned n) { return n == 2 ? uint32_t(ext(i)) << 16 | ext(i + 1) : n ? sext(ext(i)) : 0u; };
        f.disp += disp(1, bw);
        f.od = disp(1 + bw, ow);
        if (e & 0x40) f.idx = 0xFF;
        f.ptr = iis != 0; f.post = iis & 4;
        f.words = uint8_t(1 + bw + ow);
        // penaltyCycles(): 0, 2, 6 by the base displacement; indirect 5, 7
        // with an outer displacement, and as much more
        static constexpr uint8_t kBase[3] = {0, 2, 6};
        f.penalty = uint8_t(kBase[bw] + (iis ? (ow ? 7 : 5) : 0));
        return true;
    }
    static uint32_t stepSize(uint8_t an, int size) { return (an == 7 && size == 1) ? 2u : uint32_t(size); }

    static uint32_t auxIndex(const moira::Registers& r, const EaForm& f, uint8_t moved, uint32_t by) {
        if (f.idx == 0xFF) return 0;
        const uint32_t x = r.r[f.idx] + (f.idx == moved ? by : 0);
        return (f.longIdx ? x : uint32_t(int32_t(int16_t(x)))) << f.scale;
    }
    // (`moved`, `by`: a register the source's (An)+ or -(An) has moved)
    static bool auxAddress(CpuSeam* c, const Aux& x, const EaForm& f, const uint8_t* code, uint32_t& ea, uint32_t& ptr,
                           uint8_t moved = 0xFF, uint32_t by = 0) {
        const auto& r = c->pomReg();
        const uint32_t xn = auxIndex(r, f, moved, by);
        const uint32_t at = f.disp + (f.reg != 0xFF ? r.r[f.reg] + (f.reg == moved ? by : 0) : 0);
        if (!f.ptr) { ea = at + xn; return true; }
        ptr = at + (f.post ? 0 : xn);
        const uint8_t* p;
        uint32_t v;
        if (!auxRead(c, x, ptr, 4, f.prog, code, p, v)) return false;
        ea = v + f.od + (f.post ? xn : 0);
        return true;
    }
    // An operand read, proved and nothing changed: its value, and its host
    // bytes when no cache stands between. Program space (relative to the PC)
    // is the run's own page, or the fetch window's.
    static bool auxRead(CpuSeam* c, const Aux& x, uint32_t ea, uint32_t size, bool prog, const uint8_t* code,
                        const uint8_t*& p, uint32_t& v) {
        if constexpr (G::kICache) {
            if (!prog) {
                const uint64_t got = c->pomNative030Read(ea, size, self(c)->ports_.data(), false);
                p = nullptr; v = uint32_t(got);
                return got != 0;
            }
            // Moira::readBus(): no cache, and the page's own translation
            if (((ea ^ x.pc0) | ((ea + size - 1) ^ x.pc0)) >> 12 || code == CpuSeam::pomNative030NoPage()) return false;
            p = code + (ea & 0xFFF);
        } else {
            p = prog ? c->pomDirectProgHost(ea, size) : spanProbe(c, ea, size, 0);
            if (!p) return false;
        }
        v = load(p, int(size));
        return true;
    }
    // The host bytes of a store, outside the words the run depends on
    static uint8_t* auxStore(CpuSeam* c, const Aux& x, uint32_t ea, uint32_t size, const uint8_t* code) {
        uint8_t* p;
        if constexpr (G::kICache) p = storePage(c, ea, size);
        else p = spanProbe(c, ea, size, 1);
        return p && (p >= code + x.hi || code + x.lo >= p + size) ? p : nullptr;
    }
    static void auxWrite(CpuSeam* c, uint8_t* p, uint32_t ea, uint32_t size, uint32_t v) {
        for (uint32_t i = 0; i < size; i++) p[i] = uint8_t(v >> 8 * (size - 1 - i));
        if constexpr (G::kICache) storeCache(c, ea, size, v);
    }
    // 68030: the first read's longword would take the place of one the second
    // was proved on (another tag in its line)
    static bool auxClash(uint32_t a, uint32_t as, uint32_t b, uint32_t bs) {
        if constexpr (!G::kICache) return false;
        for (const uint32_t la : {a, a + as - 1})
            for (const uint32_t lb : {b, b + bs - 1})
                if (!((la ^ lb) & 0xF0) && (la ^ lb) >> 8) return true;
        return false;
    }

    // 68040: an A-line trap in supervisor mode [B] MC68040UM 8.4.1: a
    // four-word frame, then the vector, read after it: apart from it
    static uint64_t trapProof040(CpuSeam* c) {
        AuxState& t = self(c)->aux_;
        const auto& r = c->pomReg();
        const uint32_t sp = r.sp - 8, vector = (r.vbr & ~1u) + 4 * 10;
        if (!r.sr.s || (sp & 1) || (vector & 3) || !c->pomNoTrapWatch()) return 0;
        const uint8_t* v = spanProbe(c, vector, 4, 0);
        if (!v) return 0;
        const uint32_t handler = load(v, 4);
        t.d = spanProbe(c, sp, 8, 1);
        return t.d && (t.d >= v + 4 || v >= t.d + 8) ? uint64_t(1) << 32 | handler : 0;
    }

    // Moira::addsub<ADDX|SUBX>(), the zero flag of the result alone
    static uint32_t addsubx(moira::Registers& r, bool sub, int size, uint32_t src, uint32_t dst, bool x) {
        const uint64_t m = mask(size), a = src & m, b = dst & m;
        const uint64_t res = sub ? b - a - x : a + b + x;
        const uint32_t s = uint32_t(m >> 1) + 1;
        r.sr.x = r.sr.c = (res & (m + 1)) != 0;
        r.sr.v = ((sub ? (a ^ b) & (b ^ res) : (a ^ res) & (b ^ res)) & s) != 0;
        r.sr.z = !(res & m);
        r.sr.n = (res & s) != 0;
        return uint32_t(res & m);
    }
    // MULx and DIVx [B] M68000PRM 4-93 to 4-142: the registers written (the
    // second last) and the flags. False: a division by zero or an overflow
    struct CalcOut { uint32_t v1 = 0, v2 = 0; uint8_t r1 = 0, r2 = 0; bool n = false, z = false, v = false; };
    static bool calc(const moira::Registers& r, const Aux& x, uint32_t v, CalcOut& o) {
        if (!x.wide) {
            const uint32_t d = r.d[x.rx];
            o.r1 = o.r2 = x.rx;
            if (x.sub == 2) {
                o.v1 = o.v2 = x.signedOp ? uint32_t(int32_t(int16_t(v)) * int32_t(int16_t(d))) : (v & 0xFFFF) * (d & 0xFFFF);
                o.n = o.v1 >> 31; o.z = !o.v1;
                return true;
            }
            if (!(v & 0xFFFF)) return false;
            uint32_t q, rem;
            if (x.signedOp) {
                const int64_t n = int32_t(d), by = int16_t(v), quot = n / by;
                if (quot != int16_t(quot)) return false;
                q = uint32_t(quot); rem = uint32_t(n % by);
            } else {
                q = d / (v & 0xFFFF); rem = d % (v & 0xFFFF);
                if (q > 0xFFFF) return false;
            }
            o.v1 = o.v2 = (q & 0xFFFF) | rem << 16;
            o.n = q >> 15 & 1; o.z = !(q & 0xFFFF);
            return true;
        }
        const unsigned dl = x.imm >> 12 & 7, dh = x.imm & 7;
        const bool sign = x.imm & 0x800, quad = x.imm & 0x400;
        const uint32_t lo = r.d[dl];
        o.r1 = uint8_t(dl); o.r2 = uint8_t(dh);
        if (x.sub == 2) {
            const uint64_t p = sign ? uint64_t(int64_t(int32_t(v)) * int32_t(lo)) : uint64_t(v) * lo;
            o.v1 = uint32_t(p); o.v2 = uint32_t(p >> 32);
            if (quad) { o.n = p >> 63; o.z = !p; return true; }
            o.r2 = o.r1; o.v2 = o.v1;
            o.n = o.v1 >> 31; o.z = !o.v1; o.v = sign ? p != uint64_t(int64_t(int32_t(p))) : p >> 32 != 0;
            return true;
        }
        if (!v) return false;
        uint32_t q, rem;
        const uint64_t n = quad ? uint64_t(r.d[dh]) << 32 | lo : sign ? uint64_t(int64_t(int32_t(lo))) : lo;
        if (sign) {
            const int64_t by = int32_t(v);
            if (n == 0x8000000000000000ull && by == -1) return false;
            const int64_t quot = int64_t(n) / by;
            if (quot != int32_t(quot)) return false;
            q = uint32_t(quot); rem = uint32_t(int64_t(n) % by);
        } else {
            const uint64_t quot = n / v;
            if (quot >> 32) return false;
            q = uint32_t(quot); rem = uint32_t(n % v);
        }
        // (the remainder first: a quotient alone takes the same register)
        o.r1 = uint8_t(dh); o.v1 = rem; o.r2 = uint8_t(dl); o.v2 = q;
        o.n = q >> 31; o.z = !q;
        return true;
    }

    // Registers alone, and nothing that can fail: no auxProof()
    static bool certain(const Aux& x) { return fpAux(x) ? fpCertain(x) : x.kind == Aux::Kind::Calc && x.sub != 3 && x.from != 2; }

    // What the emitters write out themselves (auxInline())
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

    // 0: refused, nothing changed. A jump: 1 << 32 | its target
    static uint64_t auxProof(CpuSeam* c, const Aux* xp, const uint8_t* code) {
        using K = typename Aux::Kind;
        const Aux& x = *xp;
        AuxState& t = self(c)->aux_;
        const auto& r = c->pomReg();
        const bool src = x.src.reg != 0xFF || x.src.words || x.kind == K::Lea || x.kind == K::Pea || x.kind == K::Jump || x.kind == K::SrSet;
        t.ptr = t.v = 0; t.p = nullptr; t.d = nullptr;
        if ((x.kind == K::SrSet || x.kind == K::SrPush) && !r.sr.s) return 0;
        const bool operand = src && x.kind != K::Lea && x.kind != K::Pea && x.kind != K::Jump && !(x.kind == K::SrSet && x.from != 2 && !x.sub);
        if (src && !auxAddress(c, x, x.src, code, t.ea, t.ptr)) return 0;
        if (operand) {
            if (!auxRead(c, x, t.ea, x.size, x.src.prog, code, t.p, t.v)) return 0;
            if (x.src.ptr && !x.src.prog && auxClash(t.ptr, 4, t.ea, x.size)) return 0;
        }
        switch (x.kind) {
            case K::Load: case K::Lea:
                return 1;
            case K::Pea:
                t.dea = r.sp - 4;
                return (t.d = auxStore(c, x, t.dea, 4, code)) != nullptr;
            case K::Calc: {
                // a divide by zero traps, an overflow leaves its own flags
                CalcOut out;
                return x.sub != 3 || calc(r, x, x.from == 2 ? t.v : x.from ? x.imm : r.d[x.sr], out);
            }
            case K::Jump:
                if (x.trap) {
                    if constexpr (G::kICache) return trapProof(c, x.pc0);
                    else return trapProof040(c);
                }
                if (t.ea & 1) return 0;
                if constexpr (G::kICache)
                    if (!(x.push ? callProof(c, t.ea, x.between) : jumpProof(c, t.ea, x.between))) return 0;
                return uint64_t(1) << 32 | t.ea;
            case K::SrSet:
                if (x.sub) {
                    const uint32_t sr = c->getSR();
                    t.v = x.sub == 3 ? sr | x.imm : x.sub == 2 ? sr & x.imm : sr ^ x.imm;
                } else if (x.from != 2) t.v = x.from ? x.imm : r.d[x.rx];
                return c->pomSrSettles(uint16_t(t.v));
            case K::Move: case K::SrPush: {
                uint32_t none = 0;
                if (!auxAddress(c, x, x.dst, code, t.dea, none, x.src.step ? x.src.reg : 0xFF, uint32_t(int32_t(x.src.step)))) return 0;
                return (t.d = auxStore(c, x, t.dea, x.size, code)) != nullptr;
            }
            case K::Cmpm: {
                const uint8_t* p;
                uint32_t v, none = 0;
                if (!auxAddress(c, x, x.dst, code, t.dea, none, x.src.reg, uint32_t(int32_t(x.src.step))) ||
                    !auxRead(c, x, t.dea, x.size, false, code, p, v) || auxClash(t.ea, x.size, t.dea, x.size)) return 0;
                t.d = const_cast<uint8_t*>(p);
                t.v = v;
                return 1;
            }
            default:   // Bit, Rmw
                t.dea = t.ea;
                return (t.d = auxStore(c, x, t.ea, x.size, code)) != nullptr;
        }
    }

    // (68030: a longword the cache does not hold goes in here)
    static uint32_t auxTake(CpuSeam* c, uint32_t ea, uint32_t size, const uint8_t* p) {
        if (p) return load(p, int(size));
        return uint32_t(c->pomNative030Read(ea, size, self(c)->ports_.data()));
    }
    static void auxMake(CpuSeam* c, const Aux* xp, const uint8_t*) {
        using K = typename Aux::Kind;
        const Aux& x = *xp;
        const AuxState t = self(c)->aux_;
        moira::Registers& r = c->pomReg();
        const int size = x.size;
        if constexpr (G::kICache)
            if (x.src.ptr && !x.src.prog) c->pomNative030Read(t.ptr, 4, self(c)->ports_.data());
        auto stepped = [&](const EaForm& f) { if (f.step) r.r[f.reg] += uint32_t(int32_t(f.step)); };
        auto sext = [&](uint32_t v) { return size == 2 ? uint32_t(int32_t(int16_t(v))) : v; };
        switch (x.kind) {
            case K::Lea: r.a[x.rx] = t.ea; return;
            case K::Pea:
                r.sp -= 4;
                auxWrite(c, t.d, t.dea, 4, t.ea);
                return;
            case K::Calc: {
                if (x.sub == 4) { jit::moveFlags(r, size, r.a[x.sr]); return; }
                uint32_t v = x.from ? x.imm : r.d[x.sr];
                if (x.from == 2) { v = auxTake(c, t.ea, x.size, t.p); stepped(x.src); }
                if (x.sub < 2) {
                    const bool z = r.sr.z;
                    jit::writeD(r, x.rx, size, addsubx(r, x.sub, size, v, r.d[x.rx], r.sr.x));
                    r.sr.z = r.sr.z && z;
                    return;
                }
                CalcOut out;
                calc(r, x, v, out);
                r.sr.n = out.n; r.sr.z = out.z; r.sr.v = out.v; r.sr.c = false;
                r.d[out.r1] = out.v1;
                r.d[out.r2] = out.v2;
                return;
            }
            case K::Jump:
                if constexpr (!G::kICache) if (x.trap) {
                    // (writeStackFrame0000(): the order matters to a fault alone)
                    const uint32_t sr = c->getSR();
                    r.sp -= 8;
                    for (const auto& [at, v] : {std::pair{0u, sr}, {2u, x.pc0 >> 16}, {4u, x.pc0}, {6u, 4u * 10}}) {
                        t.d[at] = uint8_t(v >> 8); t.d[at + 1] = uint8_t(v);
                    }
                }
                return;
            case K::Load: {
                const uint32_t v = auxTake(c, t.ea, x.size, t.p);
                stepped(x.src);
                uint32_t& dn = r.d[x.rx];
                if (x.wide) { if (x.load == Op::LdAdd) r.a[x.rx] += sext(v); else r.a[x.rx] -= sext(v); return; }
                switch (x.load) {
                    case Op::LdMove: jit::moveFlags(r, size, v); jit::writeD(r, x.rx, size, v); return;
                    case Op::LdMovea: r.a[x.rx] = sext(v); return;
                    case Op::LdTst: jit::moveFlags(r, size, v); return;
                    case Op::LdCmp: cmpFlags(r, size, v, dn); return;
                    case Op::LdAdd: case Op::LdSub: jit::writeD(r, x.rx, size, addsub(r, x.load == Op::LdSub, size, v, dn)); return;
                    case Op::LdAnd: { const uint32_t w = v & dn; jit::moveFlags(r, size, w); jit::writeD(r, x.rx, size, w); return; }
                    case Op::LdOr: { const uint32_t w = v | dn; jit::moveFlags(r, size, w); jit::writeD(r, x.rx, size, w); return; }
                    case Op::CmpaM: cmpFlags(r, 4, sext(v), r.a[x.rx]); return;
                    case Op::CmpiM: cmpFlags(r, size, x.imm, v); return;
                    default: r.sr.z = !(v >> ((x.from ? x.imm : dn) & 7) & 1); return;   // BTST
                }
            }
            case K::Move: {
                uint32_t v = x.from == 2 ? auxTake(c, t.ea, x.size, t.p) : x.from ? x.imm : r.r[x.rx];
                v &= mask(size);
                stepped(x.src);
                stepped(x.dst);
                if (x.dm != 8 || x.from != 2) c->pomDirectSetWriteBuffer(uint16_t(size == 4 && x.dm != 4 ? v >> 16 : v));
                jit::moveFlags(r, size, v);
                auxWrite(c, t.d, t.dea, x.size, v);
                return;
            }
            case K::SrPush: {
                const uint32_t v = c->getSR();
                stepped(x.dst);
                auxWrite(c, t.d, t.dea, 2, v);
                return;
            }
            case K::SrSet:
                if (x.from == 2 || x.sub) { auxTake(c, t.ea, 2, t.p); stepped(x.src); }
                c->pomSetSrSettled(uint16_t(t.v));
                return;
            case K::Cmpm: {
                const uint32_t a = auxTake(c, t.ea, x.size, t.p);
                const uint32_t b = auxTake(c, t.dea, x.size, t.d);
                stepped(x.src); stepped(x.dst);
                cmpFlags(r, size, a, b);
                return;
            }
            case K::Bit: {
                uint32_t v = auxTake(c, t.ea, 1, t.p);
                const uint32_t bit = 1u << ((x.from ? x.imm : r.d[x.rx]) & 7);
                stepped(x.src);
                r.sr.z = !(v & bit);
                v = x.sub == 1 ? v ^ bit : x.sub == 2 ? v & ~bit : v | bit;
                auxWrite(c, t.d, t.ea, 1, v);
                return;
            }
            default: {   // Rmw
                const uint32_t old = auxTake(c, t.ea, x.size, t.p);
                const uint32_t by = (x.from ? x.imm : r.d[x.rx]) & mask(size);
                stepped(x.src);
                uint32_t v;
                if (x.sub <= 1) v = addsub(r, x.sub == 1, size, by, old);
                else if (x.sub == 5) v = addsub(r, true, size, old, 0);   // NEG
                else if (x.sub == 6) jit::moveFlags(r, size, v = ~old);          // NOT, a byte's high bits in the buffer
                else { v = x.sub == 2 ? old & by : x.sub == 3 ? old | by : old ^ by; jit::moveFlags(r, size, v); }
                // (a byte's carry stays in the buffer, as Moira::addsub() returns it)
                if (x.wb) c->pomDirectSetWriteBuffer(uint16_t(size == 4 ? v >> 16 : v));
                auxWrite(c, t.d, t.ea, x.size, v);
                return;
            }
        }
    }

    // The whole instruction at `pc`, in its Item; false: not a run's
    bool auxPlan(const Words& mem, uint32_t pc, uint16_t op, Item& it) const {
        using K = typename Aux::Kind;
        if (fpLine(op)) return fpPlan(mem, pc, op, it);
        Aux x;
        if (!auxKind(op, x)) return false;
        x.pc0 = pc;
        if (x.trap) {
            x.next = pc + 2;
            it.d = DirectInstr{};
            it.d.op = Op::Jmp; it.d.mode = 8; it.d.words = 1; it.d.cycles = x.cycles;
            it.fetches = 1;
            it.stores = true;
            it.dcyc = 5;             // four words written, the vector read
            auxes_.push_back(x);
            it.aux = &auxes_.back();
            return true;
        }
        if (x.immWords) {
            if (!mem.covers(pc + 2, x.immWords)) return false;
            x.imm = x.immWords == 2 ? uint32_t(mem.peek(pc + 2)) << 16 | mem.peek(pc + 4) : mem.peek(pc + 2);
            x.imm &= mask(x.size);
        }
        if (x.sm != 0xFF && !eaForm(mem, pc, x.sm, x.sr, x.size, x.immWords, x.src)) return false;
        if (x.dm != 0xFF && !eaForm(mem, pc, x.dm, x.dr, x.size, x.immWords + x.src.words, x.dst)) return false;
        if (x.dst.ptr) return false;
        // ORI, ANDI, EORI to SR read the word after the next opcode, in data space
        if (x.kind == K::SrSet && x.sub) { x.src.disp = pc + 6; x.src.words = 0; }
        const unsigned words = 1u + x.immWords + x.src.words + x.dst.words;
        if (words > 5) return false;
        // 68030: MOVE #imm,SR fetches a word twice, on either side of the latch's flush
        if (G::kICache && x.kind == K::SrSet && x.from == 1 && !x.sub) return false;
        x.next = pc + 2 * words;
        it.d = DirectInstr{};
        it.d.op = Op::Aux; it.d.words = uint8_t(words); it.d.cycles = x.cycles; it.d.size = x.size;
        it.fetches = words;
        it.extra = x.src.penalty + x.dst.penalty;
        it.fclData = x.kind == K::Bit || x.kind == K::Rmw || x.kind == K::SrPush || x.kind == K::Pea || (x.kind == K::Move && (x.dm == 4 || x.last));
        const bool reads = x.kind != K::Lea && x.kind != K::Pea && x.kind != K::Jump && (x.sm != 0xFF || (x.kind == K::SrSet && x.sub));
        const bool stores = x.kind == K::Move || x.kind == K::SrPush || x.kind == K::Pea || x.kind == K::Bit || x.kind == K::Rmw;
        it.stores = stores || x.push;
        (x.src.prog ? it.prog : it.dcyc) = uint8_t(reads + x.src.ptr);
        it.dcyc = uint8_t(it.dcyc + stores + (x.kind == K::Cmpm));
        it.srSet = x.kind == K::SrSet;
        if constexpr (G::kICache) {
            fetchRange(it, x.lo, x.hi);
            // Moira::cmpEaAdjustment030()
            if (x.kind == K::Load && (x.load == Op::LdCmp || x.load == Op::CmpaM) && x.sm != 7 && x.sm != 8 && !x.src.full) it.extra--;
        } else if (it.srSet && !x.sub) it.fetches++;   // readStatusRefill()
        if (x.kind == K::Jump) {
            // (a brief index: the emitters')
            if (!x.src.full && x.push) return false;
            it.d.op = x.push ? Op::Jsr : Op::Jmp;
            it.d.mode = x.sm; it.d.an = x.sr;
            if (!x.src.full) return true;
            if constexpr (G::kICache) {
                // its own fetches, between the target's proof and the target's
                x.between = pc + 4;
                if (((pc + 4) ^ (pc + 2 * words)) & ~15u) return false;
            }
        }
        auxes_.push_back(x);
        it.aux = &auxes_.back();
        return true;
    }
    // 68030: a BRA to another page, which a run cannot follow: a jump to a
    // target known (nothing fetched before it)
    void auxFarBranch(Item& it, uint32_t target) const {
        Aux x;
        x.kind = Aux::Kind::Jump; x.size = 4; x.pc0 = it.pc0; x.next = it.next;
        x.src.disp = target;
        auxes_.push_back(x);
        it.aux = &auxes_.back();
        it.d.op = Op::Jmp; it.d.mode = 8; it.d.cycles = 10; it.d.words = 1;
        it.fetches = 1;
    }
