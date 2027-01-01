// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The FPU instructions a run makes, on both hosts and families ──
// Included by JitBackendNative040.inl inside NativeBackend's body, after
// JitBackendNativeAux.inl, whose records and addresses they use. The 68882's
// and the 68040's: arithmetic between registers and from every operand but
// packed decimal, FMOVE to memory or to Dn, FMOVEM of a fixed list and of the
// control registers, FMOVECR, FNOP, and FBcc.W, which the emitters write.
// Moira's handlers (MoiraExecFPU_cpp.h) charge them no cycle, so they reach no
// deadline: a run makes them without charge().
//
// A run takes them only while no arithmetic exception can be taken or posted
// (fpGuard(): none pending, none enabled in the FPCR), on an FPU neither in its
// reset state nor holding an unimplemented instruction's frame: what is left of
// each handler is its operand, its result and the FPSR. Moira makes the first
// instruction after a reset and everything with an exception enabled. The
// arithmetic is JitFpu.h's for ordinary numbers rounded to nearest, else
// Moira's own (extern/moira/Moira/FPU).

    using MFloat80 = moira::MFloat80;
    using RoundingMode = moira::RoundingMode;

    // What compileRun() found: 0 none, 1 a 68881/68882, 2 the 68040's
    int fpu_ = 0;

    static bool fpLine(uint16_t op) { return (op & 0xFFC0) == 0xF200 || (op & 0xFFE0) == 0xF280; }
    static bool fpAux(const Aux& x) { return x.kind >= Aux::Kind::FpCalc; }

    // The arithmetic operations: the command word's low bits, those of the
    // 68040's FSxxx and FDxxx brought to the plain one's (bits: their precision)
    enum FpCmd : uint8_t {
        kMove = 0x00, kInt = 0x01, kIntRz = 0x03, kSqrt = 0x04, kAbs = 0x18, kNeg = 0x1A, kDiv = 0x20, kAdd = 0x22,
        kMul = 0x23, kSglDiv = 0x24, kSglMul = 0x27, kSub = 0x28, kCmp = 0x38, kTst = 0x3A, kRom = 0x7F
    };
    static bool fpCommand(uint8_t cmd, bool on040, uint8_t& op, uint8_t& bits) {
        bits = 0;
        op = cmd;
        if (cmd & 0x40) {
            if (!on040) return false;
            bits = (cmd & 4) ? 53 : 24;
            op = (cmd & 0x3B) == 0x01 ? uint8_t(kSqrt) : uint8_t(cmd & 0x3B);
            switch (op) { case kMove: case kSqrt: case kAbs: case kNeg: case kDiv: case kAdd: case kMul: case kSub: return true; default: return false; }
        }
        switch (op) {
            case kMove: case kSqrt: case kAbs: case kNeg: case kDiv: case kAdd: case kMul: case kSglDiv: case kSglMul:
            case kSub: case kCmp: case kTst: return true;
            case kInt: case kIntRz:
            // FSINH FLOGNP1 FETOXM1 FTANH FATAN FASIN FATANH FSIN FTAN FETOX FTWOTOX FTENTOX FLOGN FLOG10 FLOG2 FCOSH FACOS FCOS
            case 0x02: case 0x06: case 0x08: case 0x09: case 0x0A: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x10:
            case 0x11: case 0x12: case 0x14: case 0x15: case 0x16: case 0x19: case 0x1C: case 0x1D: return !on040;
            default: return false;
        }
    }

    // The instruction at 'pc' (fpLine()), in its Item; false: Moira's
    bool fpPlan(const Words& mem, uint32_t pc, uint16_t op, Item& it) const {
        using K = typename Aux::Kind;
        if (!fpu_ || !mem.covers(pc + 2, 1)) return false;
        const bool on040 = fpu_ == 2;
        const uint16_t ext = mem.peek(pc + 2);
        Aux x;
        x.pc0 = pc; x.immWords = 1;
        x.fpiar = on040;
        unsigned words = 2, moves = 0;   // (moves: its data accesses)
        bool store = false;
        it.d = DirectInstr{};
        it.d.op = Op::Aux; it.d.cycles = 0;
        if (op & 0x80) {
            // FBcc.W; condition F at any distance goes on, as FNOP
            x.from = 0;                  // (no operand: nothing to prove)
            x.sub = op & 0x1F;
            x.kind = x.sub ? K::FpBranch : K::FpNop;
            if (x.sub) { it.d.op = Op::BccW; it.d.imm = 2; }
        } else {
            const uint8_t sm = eaCode(op >> 3 & 7, op & 7);
            const bool mem1 = eaMem(sm), dn = !(op & 0x38), an = (op & 0x38) == 0x08, imm = (op & 0x3F) == 0x3C;
            const unsigned fmt = ext >> 10 & 7, cmd = ext & 0x7F;
            static constexpr uint8_t kBytes[8] = {4, 4, 12, 0, 2, 8, 1, 0}, kReads[8] = {1, 1, 3, 0, 1, 2, 1, 0};
            unsigned span = 0;           // in memory
            x.sr = op & 7; x.fd = ext >> 7 & 7; x.fmt = uint8_t(fmt);
            auto immediate = [&](unsigned n) {   // its longword at word n
                return uint32_t(mem.peek(pc + 4 + 2 * n)) << 16 | mem.peek(pc + 6 + 2 * n);
            };
            switch (ext >> 13) {
                case 0:
                    if ((op & 0x3F) || !fpCommand(uint8_t(cmd), on040, x.sub, x.bits)) return false;
                    x.kind = K::FpCalc; x.from = 3; x.rx = uint8_t(fmt);
                    break;
                case 2: {
                    x.kind = K::FpCalc;
                    if (fmt == 7) {
                        if (on040 || (op & 0x3F)) return false;
                        x.sub = kRom; x.from = 1; x.imm = cmd;
                        break;
                    }
                    if (!kBytes[fmt] || !fpCommand(uint8_t(cmd), on040, x.sub, x.bits)) return false;
                    if (dn) {
                        if (kBytes[fmt] > 4) return false;
                        x.from = 0;
                    } else if (imm) {
                        const unsigned n = kBytes[fmt] == 1 ? 1 : kBytes[fmt] / 2;
                        if (!mem.covers(pc + 4, n)) return false;
                        x.from = 1;
                        moira::FpuEnv env;
                        if (fmt == 6) x.fk = MFloat80::fromInt(int8_t(mem.peek(pc + 4)));
                        else if (fmt == 4) x.fk = MFloat80::fromInt(int16_t(mem.peek(pc + 4)));
                        else if (fmt == 0) x.fk = MFloat80::fromInt(int32_t(immediate(0)));
                        else if (fmt == 1) x.fk = moira::FpuFormats::fromSingle(env, immediate(0));
                        else if (fmt == 5) x.fk = moira::FpuFormats::fromDouble(env, uint64_t(immediate(0)) << 32 | immediate(2));
                        else x.fk = MFloat80::fromBits(uint16_t(immediate(0) >> 16), uint64_t(immediate(2)) << 32 | immediate(4));
                        words += n;
                    } else {
                        if (!mem1 && sm != 9 && sm != 10) return false;
                        x.from = 2; x.sm = sm; span = kBytes[fmt]; moves = kReads[fmt];
                    }
                    break;
                }
                case 3:
                    if (!kBytes[fmt] || cmd || (dn ? kBytes[fmt] > 4 : !mem1)) return false;
                    x.kind = K::FpStore; x.sub = 1; x.from = dn ? 0 : 2;
                    if (!dn) { x.sm = sm; span = kBytes[fmt]; moves = kReads[fmt] + (fmt == 2); store = true; }
                    break;
                case 4: case 5: {
                    // FPCR, FPSR, FPIAR, in this order in memory
                    const unsigned n = unsigned(std::popcount(fmt));
                    x.sub = ext >> 13 == 5;      // from them
                    if ((ext & 0x3FF) || !n) return false;
                    if ((dn || an) && n > 1) return false;
                    if (!(dn || an || mem1 || (imm && !x.sub && n == 1))) return false;
                    x.kind = K::FpCtrl; x.from = (dn || an) ? 0 : imm ? 1 : 2; x.rx = op & 15;
                    if (imm) { if (!mem.covers(pc + 4, 2)) return false; x.imm = immediate(0); words += 2; }
                    if (mem1) { x.sm = sm; span = 4 * n; moves = n; store = x.sub; }
                    break;
                }
                default: {
                    // FMOVEM of a fixed list: -(An) stores FP0 lowest from bit
                    // 0, the other modes take FP0 from bit 7
                    const unsigned mode = ext >> 11 & 3, list = ext & 0xFF;
                    x.sub = ext >> 13 == 7;
                    if ((ext & 0x700) || (mode & 1) || !list || !mem1) return false;
                    if (x.sub ? sm == 3 || (sm == 4) != (mode == 0) : sm == 4 || mode == 0) return false;
                    x.kind = K::FpList;
                    for (unsigned i = 0; i < 8; i++) if (list >> i & 1) x.imm |= 1u << (sm == 4 ? i : 7 - i);
                    const unsigned n = unsigned(std::popcount(list));
                    x.sm = sm; span = 12 * n; moves = (x.sub ? 4 : 3) * n; store = x.sub;
                    break;
                }
            }
            x.size = uint8_t(span);
            if (span) {
                if (!eaForm(mem, pc, x.sm, x.sr, int(span), 1, x.src)) return false;
                words += x.src.words;
            }
        }
        // (68030: the prefetches of six words are three longwords, the
        // latch holding the first of them)
        if (words > (G::kICache ? 6u : 8u)) return false;
        x.next = pc + 2 * words;
        it.d.words = uint8_t(words);
        it.fetches = words;
        it.extra = x.src.penalty;
        it.stores = store;
        (x.src.prog ? it.prog : it.dcyc) = uint8_t(moves + x.src.ptr);
        if constexpr (G::kICache) fetchRange(it, x.lo, x.hi);
        auxes_.push_back(x);
        it.aux = &auxes_.back();
        return true;
    }

    // Nothing of it can be refused once fpGuard() has passed
    static bool fpCertain(const Aux& x) {
        using K = typename Aux::Kind;
        return x.from != 2 && x.kind != K::FpList && !(x.kind == K::FpStore && x.fpiar && fpInteger(x.fmt));
    }
    static bool fpInteger(unsigned fmt) { return fmt == 0 || fmt == 4 || fmt == 6; }
    // 'n' longwords at ea (68030, data space), proved or taken
    static bool fpLongs(CpuSeam* c, uint32_t ea, unsigned n) {
        for (; n; n--, ea += 4) if (!c->pomNative030Read(ea, 4, self(c)->ports_.data(), false)) return false;
        return true;
    }

    // Its operand's address and bytes: 0 refused, nothing changed
    static uint64_t fpProof(CpuSeam* c, const Aux* xp, const uint8_t* code) {
        using K = typename Aux::Kind;
        const Aux& x = *xp;
        AuxState& t = self(c)->aux_;
        t.p = nullptr; t.d = nullptr;
        if (x.kind == K::FpStore && x.fpiar && fpInteger(x.fmt)) {
            // [B] MC68040UM 9.7.2.2, 9.7.3.2: an integer that does not fit,
            // or a NaN, traps whatever the FPCR says
            uint32_t v;
            bool inexact;
            const moira::FPU& f = c->fpu;
            if (!jit::fpu::toInteger(f.getRoundingMode(), f.fpr[x.fd], x.fmt == 0 ? 4 : x.fmt == 4 ? 2 : 1, v, inexact)) return 0;
            if (x.from != 2) return 1;
        }
        if (!auxAddress(c, x, x.src, code, t.ea, t.ptr)) return 0;
        if (x.kind != K::FpCalc && x.sub) return (t.d = auxStore(c, x, t.ea, x.size, code)) != nullptr;
        if constexpr (G::kICache) {
            if (!x.src.prog) {
                if (x.size <= 4) { if (!c->pomNative030Read(t.ea, x.size, self(c)->ports_.data(), false)) return 0; }
                else {
                    if ((t.ea ^ (t.ea + x.size - 1)) >> 12) return 0;
                    // (an extended number's second word is not read, nor
                    // proved apart: its longword is the first's or the second's)
                    if (!(c->pomNative030DataReady() && c->pomNative030ReadsPage(t.ea)) && !fpLongs(c, t.ea, x.size / 4u)) return 0;
                }
                return !(x.src.ptr && auxClash(t.ptr, 4, t.ea, x.size));
            }
        }
        return auxRead(c, x, t.ea, x.size, x.src.prog, code, t.p, t.v);
    }

    // An operand of 'size' bytes 'at' bytes into the memory operand
    static uint32_t fpTake(CpuSeam* c, const AuxState& t, uint32_t at, uint32_t size) {
        return auxTake(c, t.ea + at, size, t.p ? t.p + at : nullptr);
    }
    static MFloat80 fpDouble(moira::FPU& f, uint64_t raw) {
        MFloat80 v;
        return jit::fpu::fromDouble(raw, v) ? v : moira::FpuFormats::fromDouble(f.env, raw);
    }
    static MFloat80 fpSingle(moira::FPU& f, uint32_t raw) {
        MFloat80 v;
        return jit::fpu::fromSingle(raw, v) ? v : moira::FpuFormats::fromSingle(f.env, raw);
    }
    static MFloat80 fpExtended(CpuSeam* c, const AuxState& t, uint32_t at) {
        const uint32_t w0 = fpTake(c, t, at, 2), w1 = fpTake(c, t, at + 4, 4), w2 = fpTake(c, t, at + 8, 4);
        return MFloat80::fromBits(uint16_t(w0), uint64_t(w1) << 32 | w2);
    }
    static void fpBegin(CpuSeam* c, const Aux& x, const AuxState& t) {
        if constexpr (G::kICache)
            if (x.src.ptr && !x.src.prog) c->pomNative030Read(t.ptr, 4, self(c)->ports_.data());
    }
    static void fpStep(moira::Registers& r, const Aux& x) { if (x.src.step) r.r[x.src.reg] += uint32_t(int32_t(x.src.step)); }

    // execFGeneric(), execFMove() to a register, execFMovecr()
    template <uint8_t op>
    static void fpCalc(CpuSeam* c, const Aux* xp, const uint8_t*) {
        const Aux& x = *xp;
        moira::FPU& f = c->fpu;
        moira::Registers& r = c->pomReg();
        MFloat80 v;
        if (x.from == 3) v = jit::fpu::fields(f.fpr[x.rx]);
        else if (x.from == 1) v = jit::fpu::fields(x.fk);
        else {
            uint32_t w = 0;
            if (x.from == 0) w = r.d[x.sr];
            else {
                const AuxState t = self(c)->aux_;
                fpBegin(c, x, t);
                if (x.fmt == 5) {
                    const uint32_t hi = fpTake(c, t, 0, 4);
                    v = fpDouble(f, uint64_t(hi) << 32 | fpTake(c, t, 4, 4));
                } else if (x.fmt == 2) v = fpExtended(c, t, 0);
                else w = fpTake(c, t, 0, x.size);
                fpStep(r, x);
            }
            switch (x.fmt) {
                case 0: v = MFloat80::fromInt(int32_t(w)); break;
                case 1: v = fpSingle(f, w); break;
                case 4: v = MFloat80::fromInt(int16_t(w)); break;
                case 6: v = MFloat80::fromInt(int8_t(w)); break;
                default: break;
            }
        }
        if (x.fpiar) f.fpiar = x.pc0;
        MFloat80& d = f.fpr[x.fd];
        static constexpr uint8_t kBits[4] = {64, 24, 53, 53};
        const MFloat80 a = jit::fpu::fields(d);
        const int bits = x.bits ? x.bits : kBits[f.fpcr >> 6 & 3];
        constexpr uint32_t kKept = moira::FPSR::QUOTIENT_MASK | moira::FPSR::AEXC_MASK;
        constexpr uint32_t kInexact = moira::FPEXP::INEX2 | 1u << 3;
        if constexpr (op == kCmp) {
            uint32_t cc;
            if (jit::fpu::compare(a, v, cc)) { f.fpsr = (f.fpsr & kKept) | cc; return; }
        } else if constexpr (op == kTst) {
            if (!v.isNaN()) { f.fpsr = (f.fpsr & kKept) | jit::fpu::codes(v); return; }
        } else if (!(f.fpcr & moira::FPCR::RND_MASK)) {
            MFloat80 to;
            bool took = false, inexact = false;
            if constexpr (op == kMove) took = jit::fpu::round(bits, v, to, inexact);
            else if constexpr (op == kAbs) took = jit::fpu::round(bits, v.abs(), to, inexact);
            else if constexpr (op == kNeg) took = jit::fpu::round(bits, -v, to, inexact);
            else if constexpr (op == kAdd) took = jit::fpu::add(bits, a, v, false, to, inexact);
            else if constexpr (op == kSub) took = jit::fpu::add(bits, a, v, true, to, inexact);
            else if constexpr (op == kMul) took = jit::fpu::mul(bits, a, v, to, inexact);
            else if constexpr (op == kDiv) took = jit::fpu::div(bits, a, v, to, inexact);
            else if constexpr (op == kSqrt) took = jit::fpu::sqrt(bits, v, to, inexact);
            else if constexpr (op == kInt) took = jit::fpu::toIntegral(RoundingMode::NEAREST, v, to, inexact);
            else if constexpr (op == kIntRz) took = jit::fpu::toIntegral(RoundingMode::ZERO, v, to, inexact);
            if (took) [[likely]] {
                d = to;
                f.fpsr = (f.fpsr & kKept) | jit::fpu::codes(to) | (inexact ? kInexact : 0u);
                return;
            }
        }
        fpMoira(f, x, v);
    }
    // The same through Moira's arithmetic (no exception is enabled: the result
    // is stored, nothing is posted)
    [[gnu::noinline]] static void fpMoira(moira::FPU& f, const Aux& x, const MFloat80& v) {
        f.clearExcStatusByte();
        const moira::Precision p = x.bits == 24 ? moira::Precision::SINGLE : x.bits == 53 ? moira::Precision::DOUBLE : f.getPrecision();
        moira::FPU::Scope scope(f, p);
        MFloat80& d = f.fpr[x.fd];
        MFloat80 to;
        switch (x.sub) {
            case kMove:   to = v; break;
            case kRom:    to = f.readCR(x.imm); break;
            case kInt:    d = f.fint(v); f.setConditionCodes(d); return;
            case kIntRz:  d = f.fintrz(v); f.setConditionCodes(d); return;
            case kSglDiv: d = f.fsgldiv(d, v); f.setConditionCodes(d); return;
            case kSglMul: d = f.fsglmul(d, v); f.setConditionCodes(d); return;
            case kCmp:    f.fcmp(d, v); return;
            case kTst:    f.ftst(v); return;
            case kSqrt:   to = f.fsqrt(v); break;
            case kAbs:    to = f.fabs(v); break;
            case kNeg:    to = f.fneg(v); break;
            case kDiv:    to = f.fdiv(d, v); break;
            case kAdd:    to = f.fadd(d, v); break;
            case kMul:    to = f.fmul(d, v); break;
            case kSub:    to = f.fsub(d, v); break;
            case 0x02:    to = f.fsinh(v); break;
            case 0x06:    to = f.flognp1(v); break;
            case 0x08:    to = f.fetoxm1(v); break;
            case 0x09:    to = f.ftanh(v); break;
            case 0x0A:    to = f.fatan(v); break;
            case 0x0C:    to = f.fasin(v); break;
            case 0x0D:    to = f.fatanh(v); break;
            case 0x0E:    to = f.fsin(v); break;
            case 0x0F:    to = f.ftan(v); break;
            case 0x10:    to = f.fetox(v); break;
            case 0x11:    to = f.ftwotox(v); break;
            case 0x12:    to = f.ftentox(v); break;
            case 0x14:    to = f.flogn(v); break;
            case 0x15:    to = f.flog10(v); break;
            case 0x16:    to = f.flog2(v); break;
            case 0x19:    to = f.fcosh(v); break;
            case 0x1C:    to = f.facos(v); break;
            default:      to = f.fcos(v); break;   // 0x1D
        }
        d = f.round(to);
        f.setConditionCodes(d);
    }

    // execFMove() to memory or Dn
    static void fpStore(CpuSeam* c, const Aux* xp, const uint8_t*) {
        const Aux& x = *xp;
        moira::FPU& f = c->fpu;
        moira::Registers& r = c->pomReg();
        const AuxState t = self(c)->aux_;
        const MFloat80 v = f.fpr[x.fd];
        if (x.from == 2) fpBegin(c, x, t);
        if (x.fpiar) f.fpiar = x.pc0;
        f.clearExcStatusByte();
        uint32_t w[3] = {};
        const int bytes = x.fmt == 4 ? 2 : x.fmt == 6 ? 1 : 4;
        const RoundingMode mode = f.getRoundingMode();
        bool inexact = false, took = false;
        uint64_t dbl = 0;
        if (x.fmt == 5) took = mode == RoundingMode::NEAREST && jit::fpu::toDouble(v, dbl, inexact);
        else if (x.fmt == 1) took = mode == RoundingMode::NEAREST && jit::fpu::toSingle(v, w[0], inexact);
        else if (x.fmt == 2) took = v.isNormal() || jit::fpu::isZero(v);
        else took = jit::fpu::toInteger(mode, v, bytes, w[0], inexact);
        if (took) {
            if (inexact) f.fpsr |= moira::FPEXP::INEX2 | 1u << 3;
            if (x.fmt == 2) moira::FpuFormats::toExtended(v, w);
        } else {
            moira::FPU::Scope scope(f);
            if (x.fmt == 5) dbl = moira::FpuFormats::toDouble(f.env, v);
            else if (x.fmt == 1) w[0] = moira::FpuFormats::toSingle(f.env, v);
            else if (x.fmt == 2) moira::FpuFormats::toExtended(f.moveOutExtended(v), w);
            else w[0] = uint32_t(moira::FpuFormats::toInteger(f.env, v, 8 * bytes, x.fpiar));
        }
        if (x.from != 2) { jit::writeD(r, x.sr, bytes, w[0]); return; }
        if (x.fmt == 5) {
            auxWrite(c, t.d, t.ea, 4, uint32_t(dbl >> 32));
            auxWrite(c, t.d + 4, t.ea + 4, 4, uint32_t(dbl));
        } else if (x.fmt == 2) fpPut(c, t, 0, w);
        else auxWrite(c, t.d, t.ea, x.size, w[0]);
        fpStep(r, x);
    }
    static void fpPut(CpuSeam* c, const AuxState& t, uint32_t at, const uint32_t (&w)[3]) {
        auxWrite(c, t.d + at, t.ea + at, 2, w[0] >> 16);
        auxWrite(c, t.d + at + 2, t.ea + at + 2, 2, 0);
        auxWrite(c, t.d + at + 4, t.ea + at + 4, 4, w[1]);
        auxWrite(c, t.d + at + 8, t.ea + at + 8, 4, w[2]);
    }
    // execFMovem(): the control registers, or the list (imm: bit n FPn)
    static void fpCtrl(CpuSeam* c, const Aux* xp, const uint8_t*) {
        const Aux& x = *xp;
        moira::FPU& f = c->fpu;
        moira::Registers& r = c->pomReg();
        const AuxState t = self(c)->aux_;
        if (x.from == 2) fpBegin(c, x, t);
        uint32_t at = 0;
        for (unsigned which = 4; which; which >>= 1) {
            if (!(x.fmt & which)) continue;
            if (x.sub) {
                const uint32_t v = which == 4 ? f.getFPCR() : which == 2 ? f.getFPSR() : f.getFPIAR();
                if (x.from == 0) r.r[x.rx] = v; else auxWrite(c, t.d + at, t.ea + at, 4, v);
            } else {
                const uint32_t v = x.from == 0 ? r.r[x.rx] : x.from == 1 ? x.imm : fpTake(c, t, at, 4);
                if (which == 4) f.setFPCR(v); else if (which == 2) f.setFPSR(v); else f.setFPIAR(v);
            }
            at += 4;
        }
        if (x.from == 2) fpStep(r, x);
    }
    static void fpList(CpuSeam* c, const Aux* xp, const uint8_t*) {
        const Aux& x = *xp;
        moira::FPU& f = c->fpu;
        const AuxState t = self(c)->aux_;
        fpBegin(c, x, t);
        uint32_t at = 0;
        for (unsigned i = 0; i < 8; i++) {
            if (!(x.imm >> i & 1)) continue;
            if (x.sub) {
                uint32_t w[3];
                moira::FpuFormats::toExtended(f.fpr[i], w);
                fpPut(c, t, at, w);
            } else f.fpr[i] = fpExtended(c, t, at);
            at += 12;
        }
        fpStep(c->pomReg(), x);
    }

    // The function that makes it
    static uint64_t fpMake(const Aux& x) {
        using K = typename Aux::Kind;
        using Fn = void (*)(CpuSeam*, const Aux*, const uint8_t*);
        Fn fn = nullptr;
        switch (x.kind) {
            case K::FpStore: fn = &fpStore; break;
            case K::FpCtrl: fn = &fpCtrl; break;
            case K::FpList: fn = &fpList; break;
            default:
                switch (x.sub) {
                    case kMove: fn = &fpCalc<kMove>; break;
                    case kInt: fn = &fpCalc<kInt>; break;
                    case kIntRz: fn = &fpCalc<kIntRz>; break;
                    case kSqrt: fn = &fpCalc<kSqrt>; break;
                    case kAbs: fn = &fpCalc<kAbs>; break;
                    case kNeg: fn = &fpCalc<kNeg>; break;
                    case kDiv: fn = &fpCalc<kDiv>; break;
                    case kAdd: fn = &fpCalc<kAdd>; break;
                    case kMul: fn = &fpCalc<kMul>; break;
                    case kSub: fn = &fpCalc<kSub>; break;
                    case kCmp: fn = &fpCalc<kCmp>; break;
                    case kTst: fn = &fpCalc<kTst>; break;
                    default: fn = &fpCalc<kRom>; break;   // Moira's own arithmetic
                }
        }
        return reinterpret_cast<uint64_t>(fn);
    }
    // FBcc: bit n of the answer is the condition's when the FPSR's condition
    // codes (N Z I NAN) are n (FPU::test())
    static uint32_t fpTruth(unsigned cc) {
        moira::FPU f;
        uint32_t t = 0;
        for (uint32_t n = 0; n < 16; n++) { f.fpsr = n << 24; t |= uint32_t(f.test(cc & 15)) << n; }
        return t;
    }
