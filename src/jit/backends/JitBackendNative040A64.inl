// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native040's AArch64 emitter ──
// Included by JitBackendNative040.inl inside NativeBackend's body, on
// AArch64 hosts: the members that turn a run's items into host code. The
// run's contract, its compilation and its tables are that file's. The
// charge, the counted data cycles and the out-of-line probe are the x86-64
// emitter's forms (JitBackendNative040X64.inl, CHANGELOG 2026-12-22), ported
// on 2026-12-24.

    using Asm = a64::Asm;

    // Assembles a run into `out`
    bool assemble(const Run& s, const std::vector<Item>& items, bool loop, std::vector<PostRec>& posts,
                  std::vector<uint8_t>& out) const {
        Asm a;
        if (!emit(a, s, items, loop, posts)) return false;
        if (!a.finish()) return false;
        out.assign(a.bytes(), a.bytes() + a.byteSize());
        return true;
    }

    // No code shared between runs here (the x86-64 emitter's commons()):
    // a run is a function with its own prologue and tails
    void commonsDropped() {}
    bool commons() { return true; }
    static POM_DIRECT_INLINE int enterRun(CpuSeam& cpu, const RunRec& r) { return r.code(&cpu); }

    // ── Emission ────────────────────────────────────────────────────────
    // x19 the CpuSeam, x20 its clock field (the hot fields follow it),
    // w21 completed loop iterations, x22 the narrow-port penalty per word
    // (0 or 4), x24 the limit of x28, x26 the data TLB, x27 the host byte of the run's first word,
    // x28 the clock plus budget.accumulated (charge()). Temporaries w9-w14,
    // w16, w17. Never x15 (the encoder's far-offset scratch) nor x18.
    // On a 68030 w22, w25, x26 and x27 hold the instruction cache's side of
    // the run (JitBackendNative030A64.inl). The clock and x28 at entry are in
    // the frame; the fast copy has x22, x23 and more for the guest's registers
    // (kHostRegs).

    // ── Two copies of a run ──
    // The exact copy charges, tests the limit and writes the guest's state
    // after every instruction. The fast one (pass(true) in emit()) tests the
    // limit once for a segment, on what it may cost at most, and holds in
    // host registers, between its exits, some guest registers and the
    // flags; on a 68030, it runs only where the instruction cache already
    // holds its words, so that it fetches nothing. Whatever it cannot do
    // (the limit within the segment, a word not in the cache) it leaves to
    // the exact copy, at the same instruction; the exact copy's loop comes
    // back to it. Live is what the state at a point of the code still owes
    // memory: an exit pays it out of line (settle()).
    struct Live {
        bool on = false;
        int owed = 0;                 // cycles not yet in x28
        uint16_t valid = 0, dirty = 0;   // by guest register, of those with a host register
        int8_t host[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
        // The flags: N Z V C as the host's NZCV in a register (0: memory),
        // X as the carry of one; the 68k's borrow is the host's carry reversed
        enum Kind : uint8_t { Logic, Add, Sub };   // (Logic: V and C clear)
        uint8_t nz = 0, x = 0;
        Kind kind = Logic;
        bool xInv = false;
        unsigned hostAt = ~0u;        // the host's own flags still are they (Asm::flagSerial())
        bool sameFlags(const Live& o) const {
            return nz == o.nz && x == o.x && (!nz || kind == o.kind) && (!x || xInv == o.xInv);
        }
    };
    mutable Live v_;
    mutable unsigned uses_[16] = {};
    mutable uint16_t written_ = 0;
    // The flag registers: the last operation that set X, the last other
    static constexpr unsigned kFlagsX = G::kICache ? 14 : 16, kFlags = G::kICache ? 16 : 17;
    // Who set each, dropped if nothing reads it before the next (needed_)
    static constexpr size_t kNone = ~size_t(0);
    mutable size_t setAt_[2] = {kNone, kNone};
    mutable bool needed_[2] = {};
    static unsigned flagIdx(unsigned f) { return f == kFlagsX ? 0 : 1; }
    void need(unsigned f) const { if (f) needed_[flagIdx(f)] = true; }
    // Host registers for the guest's: what the emitted code leaves alone
    // outside the prologue, the tails and the calls
    static constexpr std::array<uint8_t, G::kICache ? 5 : 8> kHostRegs = [] {
        if constexpr (G::kICache) return std::array<uint8_t, 5>{23, 22, 0, 2, 7};
        else return std::array<uint8_t, 8>{23, 25, 22, 2, 6, 7, 8, 14};
    }();
    static constexpr uint32_t kSumIn = 120, kClock0 = 128, kSave = 136;
    static constexpr int kFrame = 192;
    static_assert(kSave + 8 * 7 <= uint32_t(kFrame));
    bool cached(unsigned n) const { return v_.host[n] >= 0; }
    unsigned hostOf(Asm& a, unsigned n) const {
        const unsigned h = unsigned(v_.host[n]);
        if (!(v_.valid >> n & 1)) { ldrHot(a, L_, h, L_.r + 4 * n, 4); v_.valid |= uint16_t(1u << n); }
        return h;
    }
    Live snap() const { need(v_.nz); need(v_.x); return v_; }
    // A call out of the fast copy keeps what the caller saves
    void keepLive(Asm& a, const Live& l, bool save) const {
        if (!l.on) return;
        uint32_t at = kSave;
        auto one = [&](unsigned h) { if (save) a.strX(h, 31, at); else a.ldrX(h, 31, at); at += 8; };
        for (unsigned n = 0; n < 16; n++) if (l.host[n] >= 0 && l.host[n] < 18 && (l.valid >> n & 1)) one(unsigned(l.host[n]));
        if (l.nz) one(l.nz);
        if (l.x && l.x != l.nz) one(l.x);
    }
    void flushFlags(Asm& a, Live& l) const {
        auto bit = [&](unsigned f, unsigned b, bool inv, uint32_t off) {
            if (inv) { a.mvnW(13, f); a.ubfxW(13, 13, b, 1); } else a.ubfxW(13, f, b, 1);
            strHot(a, L_, 13, off, 1);
        };
        need(l.nz); need(l.x);
        if (l.nz) {
            bit(l.nz, 31, false, L_.srN);
            bit(l.nz, 30, false, L_.srZ);
            if (l.kind == Live::Logic) { strHot(a, L_, 31, L_.srV, 1); strHot(a, L_, 31, L_.srC, 1); }
            else { bit(l.nz, 28, false, L_.srV); bit(l.nz, 29, l.kind == Live::Sub, L_.srC); }
        }
        if (l.x) bit(l.x, 29, l.xInv, L_.srX);
        l.nz = l.x = 0;
    }
    void flushState(Asm& a, Live& l) const {
        for (unsigned n = 0; n < 16; n++)
            if (l.dirty >> n & 1) strHot(a, L_, unsigned(l.host[n]), L_.r + 4 * n, 4);
        l.dirty = 0;
        flushFlags(a, l);
    }
    // Memory and the run's own registers as the exact copy has them
    void settle(Asm& a, Live& l) const {
        if (!l.on) return;
        flushState(a, l);
        if (l.owed) a.addImmX(28, 28, unsigned(l.owed));
        if constexpr (!G::kICache) a.movW(22, narrow_);
        l = Live{};
        l.on = true;
    }
    // A new pack of flags in `f`: whoever set one nothing read is gone
    void packing(Asm& a, unsigned f, bool setsX) const {
        for (const unsigned r : {kFlagsX, kFlags}) {
            const unsigned k = flagIdx(r);
            if (r != f && v_.x == r && !setsX) continue;
            if (setAt_[k] != kNone && !needed_[k]) a.makeNop(setAt_[k]);
            setAt_[k] = kNone;
            needed_[k] = false;
        }
    }
    void capture(Asm& a, typename Live::Kind kind, bool setsX) const {
        const unsigned f = setsX ? kFlagsX : kFlags, k = flagIdx(f);
        packing(a, f, setsX);
        setAt_[k] = a.here();
        a.mrsNzcv(f);
        v_.nz = uint8_t(f); v_.kind = kind;
        if (setsX) { v_.x = uint8_t(f); v_.xInv = kind == Live::Sub; }
        v_.hostAt = a.flagSerial();
    }
    void ldX(Asm& a, unsigned w) const {
        if (!v_.x) { ldrHot(a, L_, w, L_.srX, 1); return; }
        need(v_.x);
        if (v_.xInv) { a.mvnW(w, v_.x); a.ubfxW(w, w, 29, 1); } else a.ubfxW(w, v_.x, 29, 1);
    }
    // Z alone, from w`w` (0 or 1)
    void flagZ(Asm& a, unsigned w) const {
        if (!v_.nz) { strHot(a, L_, w, L_.srZ, 1); return; }
        need(v_.nz);
        if (v_.nz != kFlags) { a.movRegW(kFlags, v_.nz); setAt_[1] = kNone; v_.nz = kFlags; }
        a.bfiW(kFlags, w, 30, 1);
        v_.hostAt = ~0u;
    }
    bool condHot(Asm& a, int cc, int yes) const {
        if (!v_.nz || cc < 2) return false;
        static constexpr uint8_t kSame[16] = {14, 15, 8, 9, 2, 3, 1, 0, 7, 6, 5, 4, 10, 11, 12, 13};
        unsigned c = kSame[cc];
        if (v_.kind != Live::Sub) {
            if (cc == 4 || cc == 5) c ^= 1;
            if (cc == 2 || cc == 3) {
                if (v_.kind == Live::Logic) c = cc == 2 ? 1 : 0;
                else {
                    need(v_.nz);
                    a.ubfxW(9, v_.nz, 29, 2);
                    if (cc == 2) a.cbzW(9, yes); else a.cbnzW(9, yes);
                    return true;
                }
            }
        }
        if (v_.hostAt != a.flagSerial()) { need(v_.nz); a.msrNzcv(v_.nz); v_.hostAt = a.flagSerial(); }
        a.bCond(typename Asm::Cond(c), yes);
        return true;
    }

    // A stub: the label a branch takes, what it does there, and its post
    // (`cross`: the instruction of the exact copy it goes to instead)
    struct Stub { int label; StubKind kind; Post post; int resume = -1; Live live{}; int cross = -1; };
    static void ldrHot(Asm& a, const CpuSeam::PomNativeLayout& L, unsigned rt, uint32_t off, int bytes) {
        const uint32_t o = off - L.clock;
        if (bytes == 1) a.ldrB(rt, 20, o); else if (bytes == 2) a.ldrH(rt, 20, o);
        else if (bytes == 4) a.ldrW(rt, 20, o); else a.ldrX(rt, 20, o);
    }
    static void strHot(Asm& a, const CpuSeam::PomNativeLayout& L, unsigned rt, uint32_t off, int bytes) {
        const uint32_t o = off - L.clock;
        if (bytes == 1) a.strB(rt, 20, o); else if (bytes == 2) a.strH(rt, 20, o);
        else if (bytes == 4) a.strW(rt, 20, o); else a.strX(rt, 20, o);
    }
    // x19-relative (fields before the clock, or past the hot block)
    static void ldrFar(Asm& a, unsigned rt, uint32_t off, int bytes) {
        if (bytes == 1) a.ldrB(rt, 19, off); else if (bytes == 2) a.ldrH(rt, 19, off); else if (bytes == 4) a.ldrW(rt, 19, off); else a.ldrX(rt, 19, off);
    }
    static void strFar(Asm& a, unsigned rt, uint32_t off, int bytes) {
        if (bytes == 1) a.strB(rt, 19, off); else if (bytes == 4) a.strW(rt, 19, off); else a.strX(rt, 19, off);
    }

    // The register file
    void ldR(Asm& a, unsigned wt, unsigned n) const {
        uses_[n]++;
        if (cached(n)) a.movRegW(wt, hostOf(a, n)); else ldrHot(a, L_, wt, L_.r + 4 * n, 4);
    }
    void stR(Asm& a, unsigned wt, unsigned n) const {
        uses_[n]++; written_ |= uint16_t(1u << n);
        if (!cached(n)) { strHot(a, L_, wt, L_.r + 4 * n, 4); return; }
        a.movRegW(unsigned(v_.host[n]), wt);
        v_.valid |= uint16_t(1u << n); v_.dirty |= uint16_t(1u << n);
    }
    // ... to read: where it is, else in w`wt`
    unsigned rd(Asm& a, unsigned wt, unsigned n) const {
        if (cached(n)) { uses_[n]++; return hostOf(a, n); }
        ldR(a, wt, n);
        return wt;
    }
    void ldD(Asm& a, unsigned wt, unsigned n) const { ldR(a, wt, n); }
    void ldA(Asm& a, unsigned wt, unsigned n) const { ldR(a, wt, 8 + n); }
    void stA(Asm& a, unsigned wt, unsigned n) const { stR(a, wt, 8 + n); }
    // writeD<S>: the operand's bytes, the rest kept
    void writeD(Asm& a, unsigned n, int size, unsigned wv) const {
        if (size == 4) { stR(a, wv, n); return; }
        if (cached(n)) {
            uses_[n]++; written_ |= uint16_t(1u << n);
            a.bfiW(hostOf(a, n), wv, 0, unsigned(8 * size));
            v_.dirty |= uint16_t(1u << n);
            return;
        }
        ldR(a, 12, n);
        a.bfiW(12, wv, 0, unsigned(8 * size));
        stR(a, 12, n);
    }
    void flag(Asm& a, uint32_t off, unsigned w) const { strHot(a, L_, w, off, 1); }
    void flagCond(Asm& a, uint32_t off, Asm::Cond c) const { a.csetW(13, c); flag(a, off, 13); }
    void flagConst(Asm& a, uint32_t off, bool v) const {
        if (v) { a.movW(13, 1); flag(a, off, 13); } else flag(a, off, 31);
    }
    // setMoveFlags<S>(v), v in wv
    void moveFlags(Asm& a, int size, unsigned wv) const {
        if (size == 4) a.andsW(31, wv, wv);
        else { a.lslW(13, wv, unsigned(32 - 8 * size)); a.andsW(31, 13, 13); }
        if (v_.on) { capture(a, Live::Logic, false); return; }
        flagCond(a, L_.srN, Asm::MI);
        flagCond(a, L_.srZ, Asm::EQ);
        flag(a, L_.srV, 31);
        flag(a, L_.srC, 31);
    }
    void moveFlagsConst(Asm& a, int size, uint32_t v) const {
        const uint32_t m = size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu;
        const uint32_t msb = size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u;
        if (v_.on) {
            packing(a, kFlags, false);
            setAt_[1] = a.here();
            a.movHighW(kFlags, ((v & msb) ? 0x8000u : 0u) | ((v & m) ? 0u : 0x4000u));
            v_.nz = kFlags; v_.kind = Live::Logic; v_.hostAt = ~0u;
            return;
        }
        flagConst(a, L_.srN, (v & msb) != 0);
        flagConst(a, L_.srZ, (v & m) == 0);
        flag(a, L_.srV, 31);
        flag(a, L_.srC, 31);
    }
    // addsub<S> (x: also X) or cmp<S>: src w9, dst w10 (or where said); the result in w11
    void arith(Asm& a, int size, bool sub, bool x, bool keep, unsigned src = 9, unsigned dst = 10) const {
        const unsigned sh = unsigned(32 - 8 * size);
        if (sh) { a.lslW(9, src, sh); a.lslW(10, dst, sh); src = 9; dst = 10; }
        if (sub) a.subsW(11, dst, src); else a.addsW(11, dst, src);
        if (v_.on) {
            capture(a, sub ? Live::Sub : Live::Add, x);
            if (keep && sh) a.lsrW(11, 11, sh);
            return;
        }
        flagCond(a, L_.srN, Asm::MI);
        flagCond(a, L_.srZ, Asm::EQ);
        flagCond(a, L_.srV, Asm::VS);
        a.csetW(13, sub ? Asm::CC : Asm::CS);
        flag(a, L_.srC, 13);
        if (x) flag(a, L_.srX, 13);
        if (keep && sh) a.lsrW(11, 11, sh);
    }
    // evalCond: branch to `yes` when condition cc holds
    void cond(Asm& a, int cc, int yes) const {
        if (v_.on && condHot(a, cc, yes)) return;
        auto ld = [&](unsigned w, uint32_t off) { ldrHot(a, L_, w, off, 1); };
        switch (cc) {
            case 0: a.b(yes); return;
            case 1: return;
            case 2: ld(9, L_.srC); ld(10, L_.srZ); a.orrW(9, 9, 10); a.cbzW(9, yes); return;
            case 3: ld(9, L_.srC); ld(10, L_.srZ); a.orrW(9, 9, 10); a.cbnzW(9, yes); return;
            case 4: ld(9, L_.srC); a.cbzW(9, yes); return;
            case 5: ld(9, L_.srC); a.cbnzW(9, yes); return;
            case 6: ld(9, L_.srZ); a.cbzW(9, yes); return;
            case 7: ld(9, L_.srZ); a.cbnzW(9, yes); return;
            case 8: ld(9, L_.srV); a.cbzW(9, yes); return;
            case 9: ld(9, L_.srV); a.cbnzW(9, yes); return;
            case 10: ld(9, L_.srN); a.cbzW(9, yes); return;
            case 11: ld(9, L_.srN); a.cbnzW(9, yes); return;
            case 12: ld(9, L_.srN); ld(10, L_.srV); a.eorW(9, 9, 10); a.cbzW(9, yes); return;
            case 13: ld(9, L_.srN); ld(10, L_.srV); a.eorW(9, 9, 10); a.cbnzW(9, yes); return;
            case 14: ld(9, L_.srN); ld(10, L_.srV); a.eorW(9, 9, 10); ld(10, L_.srZ);
                     a.orrW(9, 9, 10); a.cbzW(9, yes); return;
            default: ld(9, L_.srN); ld(10, L_.srV); a.eorW(9, 9, 10); ld(10, L_.srZ);
                     a.orrW(9, 9, 10); a.cbnzW(9, yes); return;
        }
    }

    // ADDA/SUBA/CMPA #imm: the immediate, sign-extended from a word
    static uint32_t immA(const Run& s, const Item& it) {
        const uint16_t w = word(s, it.firstExt);
        return it.d.size == 4 ? uint32_t(w) << 16 | word(s, it.firstExt + 1) : uint32_t(int32_t(int16_t(w)));
    }
    // shiftD() in host code, its cycles into x28: a count in the opcode, and
    // one in Dx but for ROXL and ROXR (false: not emitted). The operand is
    // left-aligned in 64 bits for a shift left (the bits past it are the
    // zeros shiftD() brings in), extended for one right, repeated to fill 32
    // bits for a rotation. Result w11, last bit out w12, ASL's overflow w13.
    bool shiftInline(Asm& a, const Item& it) const {
        const uint16_t op = it.op;
        const int size = 1 << (op >> 6 & 3);
        const unsigned bits = 8u * unsigned(size), type = op >> 3 & 3, dn = op & 7;   // 0 AS, 1 LS, 2 ROX, 3 RO
        const bool left = op & 0x100, byReg = op & 0x20;
        const unsigned cnt = (op >> 9 & 7) ? (op >> 9 & 7) : 8u;
        if (byReg && type == 2) return false;
        const bool rol = type == 3 || (type == 0 && left);
        const unsigned cycles = byReg ? (rol ? 8 : 6) : type == 1 ? 4 : rol ? 8 : type == 2 ? 12 : 6;
        bool v = false;
        if (byReg) a.ubfxW(9, rd(a, 9, op >> 9 & 7), 0, 6);
        ldD(a, 10, dn);
        if (type == 3) {
            if (size == 1) { a.bfiW(10, 10, 8, 8); }
            if (size <= 2) a.bfiW(10, 10, 16, 16);
            if (byReg) {
                if (left) { a.subW(13, 31, 9); a.rorVarW(11, 10, 13); } else a.rorVarW(11, 10, 9);
                a.ubfxW(12, 11, left ? 0 : 31, 1);
                a.cmpImmW(9, 0); a.cselW(12, 12, 31, Asm::NE);
            } else {
                a.rorW(11, 10, left ? 32 - cnt : cnt);
                a.ubfxW(12, 11, left ? 0 : 31, 1);
            }
        } else if (type == 2) {
            // X above the operand: a rotation of bits + 1
            if (size < 4) a.ubfxW(10, 10, 0, bits);
            ldX(a, 9);
            a.addXlsl(10, 10, 9, bits);
            if (left) { a.lslX(11, 10, cnt); a.lsrX(12, 10, bits + 1 - cnt); }
            else { a.lsrX(11, 10, cnt); a.lslX(12, 10, bits + 1 - cnt); }
            a.orrX(11, 11, 12);
            a.lsrX(12, 11, bits); a.ubfxW(12, 12, 0, 1);
        } else if (left) {
            a.lslX(10, 10, 64 - bits);
            if (byReg) { a.lslVarX(11, 10, 9); a.subImmW(12, 9, 1); a.lslVarX(12, 10, 12); a.lsrX(12, 12, 63); }   // (by 0: bit 0, clear)
            else { a.lslX(11, 10, cnt); a.lsrX(12, 10, 64 - cnt); a.ubfxW(12, 12, 0, 1); }
            if ((v = type == 0)) {
                if (byReg) a.asrVarX(13, 11, 9); else { a.movW(13, cnt); a.asrVarX(13, 11, 13); }
                a.cmpX(13, 10); a.csetW(13, Asm::NE);
            }
            a.lsrX(11, 11, 64 - bits);
        } else {
            if (type == 1) { if (size < 4) a.ubfxW(10, 10, 0, bits); }
            else { if (size == 1) a.sxtB(10, 10); else if (size == 2) a.sxtH(10, 10); a.sxtW(10, 10); }
            if (byReg) {
                a.lslX(12, 10, 1);
                if (type == 1) { a.lsrVarX(12, 12, 9); a.lsrVarX(11, 10, 9); }
                else { a.asrVarX(12, 12, 9); a.asrVarX(11, 10, 9); }
                a.ubfxW(12, 12, 0, 1);
            } else {
                a.ubfxW(12, 10, cnt - 1, 1);
                if (type == 1) a.lsrW(11, 10, cnt); else a.asrW(11, 10, cnt);
            }
        }
        if (byReg) a.addXuxtw(28, 28, 9);
        if (v_.on) {
            v_.owed += int(cycles);
            const bool setsX = type == 2 || (type < 2 && !byReg);
            if (type < 2 && byReg) {
                ldX(a, 10);
                a.cmpImmW(9, 0); a.cselW(10, 12, 10, Asm::NE);
                flag(a, L_.srX, 10);
                v_.x = 0;
            }
            if (size == 4) a.andsW(31, 11, 11); else { a.lslW(10, 11, 32 - bits); a.andsW(31, 10, 10); }
            capture(a, Live::Add, setsX);
            need(v_.nz);
            a.bfiW(v_.nz, 12, 29, 1);
            if (v) a.bfiW(v_.nz, 13, 28, 1);
            v_.hostAt = ~0u;
            writeD(a, dn, size, 11);
            return true;
        }
        a.addImmX(28, 28, cycles);
        if (v) flag(a, L_.srV, 13); else flag(a, L_.srV, 31);
        flag(a, L_.srC, 12);
        if (type == 2 || (type < 2 && !byReg)) flag(a, L_.srX, 12);
        else if (type < 2) {   // a count of zero keeps X
            ldrHot(a, L_, 10, L_.srX, 1);
            a.cmpImmW(9, 0); a.cselW(10, 12, 10, Asm::NE);
            flag(a, L_.srX, 10);
        }
        if (size == 4) a.andsW(31, 11, 11); else { a.lslW(10, 11, 32 - bits); a.andsW(31, 10, 10); }
        flagCond(a, L_.srN, Asm::MI);
        flagCond(a, L_.srZ, Asm::EQ);
        writeD(a, dn, size, 11);
        return true;
    }
    // The operation of a register instruction (runReg's switch)
    bool body(Asm& a, const Run& s, const Item& it) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        switch (d.op) {
            case Op::Moveq:
                a.movW(9, uint32_t(d.imm)); stR(a, 9, d.rx);
                moveFlagsConst(a, 1, uint32_t(d.imm));
                return true;
            case Op::MoveDD:
                { const unsigned r = rd(a, 9, d.ry); moveFlags(a, sz, r); writeD(a, d.rx, sz, r); }
                return true;
            case Op::MoveaR:
                ldR(a, 9, d.ry); if (sz == 2) a.sxtH(9, 9); stA(a, 9, d.rx);
                return true;
            case Op::AddqD: case Op::SubqD:
                a.movW(9, uint32_t(d.imm));
                arith(a, sz, d.op == Op::SubqD, true, true, 9, rd(a, 10, d.ry)); writeD(a, d.ry, sz, 11);
                return true;
            case Op::AddqA: case Op::SubqA:
                bumpA(a, d.ry, d.op == Op::AddqA ? d.imm : -d.imm);
                return true;
            case Op::TstD:
                moveFlags(a, sz, rd(a, 9, d.ry));
                return true;
            case Op::AddR: case Op::SubR:
                arith(a, sz, d.op == Op::SubR, true, true, rd(a, 9, d.ry), rd(a, 10, d.rx)); writeD(a, d.rx, sz, 11);
                return true;
            case Op::CmpR:
                arith(a, sz, true, false, false, rd(a, 9, d.ry), rd(a, 10, d.rx));
                return true;
            case Op::AndR: case Op::OrR:
                if (const unsigned y = rd(a, 9, d.ry), x = rd(a, 10, d.rx); d.op == Op::AndR) a.andW(9, y, x); else a.orrW(9, y, x);
                moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9);
                return true;
            case Op::EorR:
                { const unsigned x = rd(a, 9, d.rx), y = rd(a, 10, d.ry); a.eorW(9, x, y); }
                moveFlags(a, sz, 9); writeD(a, d.ry, sz, 9);
                return true;
            case Op::AddaR: case Op::SubaR:
                {
                    const unsigned y = operandA(a, s, it);
                    const unsigned x = rd(a, 10, 8 + d.rx), to = cached(8 + d.rx) ? x : 10;
                    if (d.op == Op::AddaR) a.addW(to, x, y); else a.subW(to, x, y);
                    if (to == 10) stA(a, 10, d.rx); else madeA(d.rx);
                }
                return true;
            case Op::CmpaR:
                {
                    const unsigned y = operandA(a, s, it);
                    arith(a, 4, true, false, false, y, rd(a, 10, 8 + d.rx));
                }
                return true;
            case Op::ExtW:
                ldD(a, 9, d.ry); a.sxtB(9, 9); writeD(a, d.ry, 2, 9); moveFlags(a, 2, 9);
                return true;
            case Op::ExtL:
                ldD(a, 9, d.ry); a.sxtH(9, 9); stR(a, 9, d.ry); moveFlags(a, 4, 9);
                return true;
            case Op::SwapD:
                ldD(a, 9, d.ry); a.rorW(9, 9, 16); stR(a, 9, d.ry); moveFlags(a, 4, 9);
                return true;
            case Op::ClrD:
                moveFlagsConst(a, sz, 0); writeD(a, d.ry, sz, 31);
                return true;
            case Op::NegD:
                // 0 - dst: src = dst, dst = 0
                ldD(a, 9, d.ry); a.movW(10, 0);
                arith(a, sz, true, true, true); writeD(a, d.ry, sz, 11);
                return true;
            case Op::NotD:
                ldD(a, 9, d.ry); a.mvnW(9, 9); moveFlags(a, sz, 9); writeD(a, d.ry, sz, 9);
                return true;
            case Op::ExgDD: case Op::ExgAA: case Op::ExgDA: {
                const unsigned y = d.op == Op::ExgDD ? d.ry : 8u + d.ry;
                const unsigned x = d.op == Op::ExgAA ? 8u + d.rx : d.rx;
                ldR(a, 9, y); ldR(a, 10, x); stR(a, 10, y); stR(a, 9, x);
                return true;
            }
            case Op::LeaAi:
                ldA(a, 9, d.ry); stA(a, 9, d.rx);
                return true;
            case Op::LeaDi:
                ldA(a, 9, d.ry); a.movW(10, uint32_t(int32_t(int16_t(word(s, it.firstExt)))));
                a.addW(9, 9, 10); stA(a, 9, d.rx);
                return true;
            case Op::Nop:
                return true;
            case Op::MoveSrD: {
                // getSR(): T1 T0 (clear in a run) S M, the IPL mask, then the CCR
                auto orBit = [&](uint32_t off, unsigned sh) {
                    ldrHot(a, L_, 10, off, 1);
                    if (sh) a.lslW(10, 10, sh);
                    a.orrW(9, 9, 10);
                };
                ldrHot(a, L_, 9, L_.srC, 1);
                orBit(L_.srV, 1); orBit(L_.srZ, 2); orBit(L_.srN, 3); orBit(L_.srX, 4);
                orBit(L_.srIpl, 8); orBit(L_.srM, 12); orBit(L_.srS, 13);
                writeD(a, d.ry, 2, 9);
                return true;
            }
            case Op::ShiftD:
                if (shiftInline(a, it)) return true;
                // ROXL and ROXR by a count in Dx: shiftD(), direct040's own, out
                // of line; its cycles (dynamic) into budget.accumulated
                a.movRegX(0, 19);
                a.movW(1, it.op);
                a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&shiftHelper));
                a.blr(9);
                a.addXuxtw(28, 28, 0);
                return true;
            case Op::BitFieldD:
                // bitfieldD(), direct040's own, out of line (the extension
                // word from the snapshot); its cycles into budget.accumulated
                a.movRegX(0, 19);
                a.movW(1, uint32_t(it.op) << 16 | word(s, it.firstExt));
                a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&bitfieldHelper));
                a.blr(9);
                a.addXuxtw(28, 28, 0);
                if (G::kICache) return true;
                if (v_.on) v_.owed -= int(narrow_); else a.subX(28, 28, 22);   // its last prefetch's narrow-port penalty is not charged (runBitField)
                return true;
            case Op::LeaG:
                formEa(a, s, d.mode, d.an, it.firstExt, 4, 11);
                stA(a, 11, d.rx);
                return true;
            case Op::ImmD: {
                uint32_t imm = word(s, it.firstExt);
                if (sz == 4) imm = imm << 16 | word(s, it.firstExt + 1);
                ldD(a, 10, d.ry);
                a.movW(9, imm);
                switch (d.sub) {
                    case 0: a.orrW(9, 9, 10); moveFlags(a, sz, 9); writeD(a, d.ry, sz, 9); return true;
                    case 1: a.andW(9, 9, 10); moveFlags(a, sz, 9); writeD(a, d.ry, sz, 9); return true;
                    case 2: arith(a, sz, true, true, true); writeD(a, d.ry, sz, 11); return true;
                    case 3: arith(a, sz, false, true, true); writeD(a, d.ry, sz, 11); return true;
                    case 5: a.eorW(9, 9, 10); moveFlags(a, sz, 9); writeD(a, d.ry, sz, 9); return true;
                    case 6: arith(a, sz, true, false, false); return true;
                    default: return false;
                }
            }
            case Op::MoveImm: {
                uint32_t v = word(s, it.firstExt);
                if (sz == 4) v = v << 16 | word(s, it.firstExt + 1);
                v &= sz == 1 ? 0xFFu : sz == 2 ? 0xFFFFu : 0xFFFFFFFFu;
                if (d.sub == 1) {
                    a.movW(9, sz == 2 ? uint32_t(int32_t(int16_t(v))) : v); stA(a, 9, d.rx);
                } else {
                    moveFlagsConst(a, sz, v); a.movW(9, v); writeD(a, d.rx, sz, 9);
                }
                return true;
            }
            case Op::SccD: {
                const int yes = a.label(), done = a.label();
                cond(a, d.imm, yes);
                a.movW(9, 0); a.b(done);
                a.bind(yes); a.movW(9, 0xFF);
                a.bind(done); writeD(a, d.ry, 1, 9);
                return true;
            }
            case Op::BitImD: case Op::BitDD: {
                // bit &= 31; z = !(v >> bit & 1); CHG/CLR/SET write Dn
                if (d.op == Op::BitImD) a.movW(10, word(s, it.firstExt) & 31u);
                else { ldD(a, 10, d.rx); a.movW(11, 31); a.andW(10, 10, 11); }
                ldD(a, 9, d.ry);
                a.lsrVarW(11, 9, 10); a.movW(12, 1); a.andW(11, 11, 12);
                a.eorW(11, 11, 12);   // z
                flagZ(a, 11);
                if (d.sub) {
                    a.lslVarW(12, 12, 10);   // 1 << bit
                    if (d.sub == 1) a.eorW(9, 9, 12);
                    else if (d.sub == 2) { a.mvnW(12, 12); a.andW(9, 9, 12); }
                    else a.orrW(9, 9, 12);
                    stR(a, 9, d.ry);
                }
                return true;
            }
            default:
                return false;
        }
    }
    // The source of ADDA, SUBA and CMPA from a register or an immediate
    unsigned operandA(Asm& a, const Run& s, const Item& it) const {
        if (it.d.sub) { a.movW(9, immA(s, it)); return 9; }
        const unsigned r = rd(a, 9, it.d.ry);
        if (it.d.size == 4) return r;
        a.sxtH(9, r);
        return 9;
    }
    // An's host register was written in place
    void madeA(unsigned n) const {
        n += 8;
        uses_[n]++; written_ |= uint16_t(1u << n); v_.dirty |= uint16_t(1u << n);
    }
    void bumpA(Asm& a, unsigned n, int by) const {
        const unsigned r = rd(a, 10, 8 + n), to = cached(8 + n) ? r : 10;
        if (by >= 0) a.addImmW(to, r, unsigned(by)); else a.subImmW(to, r, unsigned(-by));
        if (to == 10) stA(a, 10, n); else madeA(n);
    }

    // The address a native mode forms (computeEA<C68020>), into w1; no
    // side effect. (An)+ and -(An) move the register after the probe.
    // Its extension words start after the immediate's (BTST #n, CMPI).
    void eaInto(Asm& a, const Run& s, const Item& it, uint32_t step) const {
        formEa(a, s, it.d.mode, it.d.an, it.firstExt + immWords(it.d), step, 1);
    }
    // computeEA<C68020> of ea code `mode` (register `an`, extension words
    // from word e of the run) into w`rd`; the PC-relative base is the
    // extension word's address. Indexed: the brief format (compileRun
    // proved it), base + d8 + Xn.size << scale. Temporaries w9, w10.
    void formEa(Asm& a, const Run& s, uint8_t mode, uint8_t an, unsigned e, uint32_t step, unsigned rd) const {
        const uint32_t extAt = s.base + 2u * e;
        switch (mode) {
            case 2: case 3: ldA(a, rd, an); break;
            case 4: a.subImmW(rd, this->rd(a, rd, 8 + an), step); break;
            case 5: {
                const int32_t by = int16_t(word(s, e));
                const unsigned r = this->rd(a, rd, 8 + an);
                if (by >= 0 && by < 4096) a.addImmW(rd, r, unsigned(by));
                else if (by < 0 && by > -4096) a.subImmW(rd, r, unsigned(-by));
                else { a.movW(9, uint32_t(by)); a.addW(rd, r, 9); }
                break;
            }
            case 7: a.movW(rd, uint32_t(int32_t(int16_t(word(s, e))))); break;
            case 8: a.movW(rd, uint32_t(word(s, e)) << 16 | word(s, e + 1)); break;
            case 9: a.movW(rd, extAt + uint32_t(int32_t(int16_t(word(s, e))))); break;
            default: {   // 6, 10
                const uint16_t ext = word(s, e);
                ldR(a, 9, ext >> 12);
                if (!(ext & 0x800)) a.sxtH(9, 9);
                if (const unsigned sc = (ext >> 9) & 3) a.lslW(9, 9, sc);
                const uint32_t d8 = uint32_t(int32_t(int8_t(ext & 0xFF)));
                if (mode == 6) { ldA(a, 10, an); a.addW(9, 9, 10); a.movW(10, d8); }
                else a.movW(10, extAt + d8);
                a.addW(rd, 9, 10);
                break;
            }
        }
    }
    static unsigned immWords(const DirectInstr& d) {
        if (d.op == Op::MovemLoad || d.op == Op::MovemStore) return 1u;   // the register mask
        return d.op == Op::BtstImM ? 1u : d.op == Op::CmpiM ? (d.size == 4 ? 2u : 1u) : 0u;
    }
    void stepAn(Asm& a, const DirectInstr& d, uint32_t step) const {
        if (d.mode == 3 || d.mode == 4) bumpA(a, d.an, d.mode == 3 ? int(step) : -int(step));
    }
    // The probe of [w1, w1 + span), x0 its host byte, else to refuseL with
    // nothing changed. The TLB, inline: an even address (above a byte) on
    // an entry of its page that is also its last byte's page (the entry of
    // a page holds that page alone, so an operand that crosses into the
    // next finds another tag). Else the out-of-line probe `helper` (x0 the
    // CpuSeam, w1 the address, w2 the span, w3 the write bit), which fills
    // the TLB. The access's `cycles` data cycles are counted for the exits
    // (dataCycles()). Clobbers x0-x17 (the call), keeps w1 on the inline
    // path only.
    void probeInto(Asm& a, unsigned span, bool write, unsigned cycles, uint64_t helper, int refuseL) const {
        const int miss = a.label(), hit = a.label();
        const uint32_t at = write ? uint32_t(offsetof(Tlb, w)) : 0u;
        if (span > 1) {
            a.ubfxW(3, 1, 0, 1); a.cbnzW(3, miss);
            a.addImmW(3, 1, span - 1); a.lsrW(3, 3, 12);   // the page of its last byte
        } else {
            a.lsrW(3, 1, 12);
        }
        a.ubfxW(4, 1, 12, unsigned(std::countr_zero(kTlb))); a.addXlsl(4, 26, 4, 4);   // its page's entry
        a.ldrW(5, 4, at); a.cmpW(5, 3); a.bCond(Asm::NE, miss);
        a.ldrX(5, 4, at + uint32_t(offsetof(TlbEntry, delta))); a.addXuxtw(0, 5, 1);
        // The out-of-line probe: after the run's stubs (emitCold()), off
        // the lines the hits run through
        cold_.push_back(ColdProbe{miss, hit, refuseL, span, write, helper, v_});
        a.bind(hit);
        dataCycles(a, cycles);
    }
    struct ColdProbe { int miss, hit, refuse; unsigned span; bool write; uint64_t helper; Live live; };
    mutable std::vector<ColdProbe> cold_;
    void emitCold(Asm& a, const ColdProbe& c) const {
        a.bind(c.miss);
        keepLive(a, c.live, true);
        a.movRegX(0, 19);
        a.movW(2, c.span);
        a.movW(3, c.write ? 1u : 0u);
        a.ldrLiteralX(9, c.helper);
        a.blr(9);
        keepLive(a, c.live, false);
        a.cbzX(0, c.refuse);
        a.b(c.hit);
    }
    // Both words at the target in w`w` come from the fetch window (its words
    // then the memory's), or the window goes to its page, out of line
    // (windowTo()); else to `refuse` with nothing changed but the window.
    // w14, w16 and w17; x0 and w`w` are kept
    struct ColdNear { int miss, hit, refuse; unsigned w; };
    mutable std::vector<ColdNear> coldNear_;
    void nearTo(Asm& a, unsigned w, int refuse) const {
        const int miss = a.label(), hit = a.label();
        ldrFar(a, 14, L_.fwBase, 4); ldrFar(a, 16, L_.fwLimit, 4);
        a.subW(17, w, 14); a.cmpW(17, 16); a.bCond(Asm::CS, miss);
        a.addImmW(17, 17, 2); a.cmpW(17, 16); a.bCond(Asm::CS, miss);
        a.bind(hit);
        coldNear_.push_back({miss, hit, refuse, w});
    }
    void emitNear(Asm& a) const {
        for (const ColdNear& c : coldNear_) {
            a.bind(c.miss);
            a.strX(0, 31, kDebtIdx); a.strW(c.w, 31, kTarget);
            a.movRegW(1, c.w); a.movRegX(0, 19);
            a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&windowTo));
            a.blr(9);
            a.movRegW(14, 0);
            a.ldrX(0, 31, kDebtIdx); a.ldrW(c.w, 31, kTarget);
            a.cbnzW(14, c.hit);
            a.b(c.refuse);
        }
        coldNear_.clear();
    }
    // `n` data cycles (pomDirectDataCycle()): each steps the data ATC's
    // replacement counter when the MMU is on, and nothing reads the
    // counter inside a run, so they are counted here and the exit adds
    // them (PostRec::cumD, as the instruction ATC's cumF). No code.
    mutable unsigned dcyc_ = 0;
    void dataCycles(Asm&, unsigned n) const { dcyc_ += n; }
    // A byte-swapped load of `size` bytes at [xn + off] into wt (w10 scratch for a store)
    static void loadBE(Asm& a, unsigned wt, unsigned xn, uint32_t off, int size) {
        if (size == 4) { a.ldrW(wt, xn, off); a.rev32W(wt, wt); }
        else if (size == 2) { a.ldrH(wt, xn, off); a.rev16W(wt, wt); }
        else a.ldrB(wt, xn, off);
    }
    static void storeBE(Asm& a, unsigned wv, unsigned xn, uint32_t off, int size) {
        if (size == 4) { a.rev32W(10, wv); a.strW(10, xn, off); }
        else if (size == 2) { a.rev16W(10, wv); a.strH(10, xn, off); }
        else a.strB(wv, xn, off);
    }
    // A store of [x0, x0 + span) into the run's own words goes to `to`
    // (the refusal: direct040 makes the store and the fetches after it):
    // x0 + span - 1 - x27 < 2 * words + span - 1
    static void smcCheck(Asm& a, const Run& s, unsigned span, int to) {
        a.subX(10, 0, 27);
        a.addImmX(10, 10, span - 1);
        const unsigned bytes = 2u * s.words + span - 1;
        if (bytes < 4096) a.cmpImmX(10, bytes); else { a.movW(11, bytes); a.cmpX(10, 11); }
        a.bCond(Asm::CC, to);
    }

    // MOVE <mem>,<mem> (runMoveMM's Plain path): both accesses proved
    // before any change, the source's host byte kept in the frame's
    // scratch slot across the destination's probe; then the source's An,
    // the read, the destination as execMove2..5, 7, 8 write it after a
    // memory source.
    bool moveMMBody(Asm& a, const Run& s, const Item& it, int refuseL) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        const uint32_t sstep = (d.an == 7 && sz == 1) ? 2u : uint32_t(sz);
        const uint32_t dstep = (d.dr == 7 && sz == 1) ? 2u : uint32_t(sz);
        // Both probes without their data cycle, which come once both are
        // proved: a destination refused after the source's step would
        // leave the counter moved by an instruction that did not run
        eaInto(a, s, it, sstep);
        probeInto(a, unsigned(sz), false, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        a.strX(0, 31, kScratch);
        // The destination's address: from An as the source's (An)+ or -(An) left it
        const unsigned e = it.firstExt + unsigned(eaExt(d.mode));
        formEa(a, s, d.dm, d.dr, e, dstep, 1);
        if (d.dm >= 2 && d.dm <= 6 && d.dr == d.an) {   // An + a constant (+ an index other than An)
            if (d.mode == 3) a.addImmW(1, 1, sstep);
            if (d.mode == 4) a.subImmW(1, 1, sstep);
        }
        probeInto(a, unsigned(sz), true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        smcCheck(a, s, unsigned(sz), refuseL);
        dataCycles(a, 2);
        a.ldrX(3, 31, kScratch);
        loadBE(a, 9, 3, 0, sz);
        stepAn(a, d, sstep);
        // writeBuffer: the operand's (its high word for a long), the low
        // word for -(An); abs.L's path sets none
        if (d.dm != 8) {
            if (sz == 4 && d.dm != 4) a.lsrW(10, 9, 16); else a.movRegW(10, 9);
            strHot(a, L_, 10, L_.writeBuffer, 2);
        }
        if (d.dm == 3 || d.dm == 4) {
            ldA(a, 10, d.dr);
            if (d.dm == 3) a.addImmW(10, 10, dstep); else a.subImmW(10, 10, dstep);
            stA(a, 10, d.dr);
        }
        storeBE(a, 9, 0, 0, sz);
        moveFlags(a, sz, 9);
        return true;
    }

    // MOVEM (runMovem): the whole span proved at once, inside one page;
    // a data cycle per register, and one more for a load (.L's
    // read-ahead, .W's word too many). Loads: (An)+ written after the
    // loop from the address formed before it; stores to -(An) go from A7
    // down to D0 (An itself stored as its initial value minus the size),
    // then An; the others go from D0 up.
    bool movemBody(Asm& a, const Run& s, const Item& it, int refuseL) const {
        const DirectInstr& d = it.d;
        const uint32_t size = d.size;
        const bool isLoad = d.op == Op::MovemLoad;
        const uint16_t mask = word(s, it.firstExt);
        const uint32_t n = uint32_t(std::popcount(mask));
        const uint32_t span = n * size + (isLoad && size == 2 ? 2 : 0);
        if (!span || span > 4096) return false;
        if (d.mode == 4) { ldA(a, 1, d.an); a.subImmW(1, 1, n * size); }
        else eaInto(a, s, it, size);
        probeInto(a, span < 2 ? 2 : span, !isLoad, isLoad ? n + 1 : 0,
                  reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        if (!isLoad) { smcCheck(a, s, span, refuseL); dataCycles(a, n); }
        if (isLoad) {
            if (d.mode == 3) { ldA(a, 11, d.an); a.addImmW(11, 11, n * size); }
            uint32_t off = 0;
            for (unsigned i = 0; i < 16; i++) {
                if (!(mask & (1u << i))) continue;
                loadBE(a, 9, 0, off, int(size));
                if (size == 2) a.sxtH(9, 9);
                stR(a, 9, i);
                off += size;
            }
            if (d.mode == 3) stA(a, 11, d.an);
            return true;
        }
        if (d.mode == 4) {
            uint32_t at = n * size;
            for (int i = 15; i >= 0; i--) {
                if (!(mask & (0x8000u >> i))) continue;
                at -= size;
                ldR(a, 9, unsigned(i));
                if (unsigned(i) == 8u + d.an) a.subImmW(9, 9, size);
                storeBE(a, 9, 0, at, int(size));
            }
            ldA(a, 9, d.an); a.subImmW(9, 9, n * size); stA(a, 9, d.an);
        } else {
            uint32_t off = 0;
            for (unsigned i = 0; i < 16; i++) {
                if (!(mask & (1u << i))) continue;
                ldR(a, 9, i);
                storeBE(a, 9, 0, off, int(size));
                off += size;
            }
        }
        return true;
    }

    // MOVE16 (Ax)+,(Ay)+ (runMove16): both lines proved without effect (the
    // source's host byte in the frame's scratch slot), a store into the
    // run's words refused, then the eight data cycles, the line, the
    // registers
    bool move16Body(Asm& a, const Run& s, const Item& it, int refuseL) const {
        const unsigned ax = it.d.ry, ay = (word(s, it.firstExt) >> 12) & 7;
        ldA(a, 1, ax); a.movW(9, ~15u); a.andW(1, 1, 9);
        probeInto(a, 16, false, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        a.strX(0, 31, kScratch);
        ldA(a, 1, ay); a.movW(9, ~15u); a.andW(1, 1, 9);
        probeInto(a, 16, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        smcCheck(a, s, 16, refuseL);
        dataCycles(a, 8);
        a.ldrX(3, 31, kScratch);
        a.ldpX(9, 10, 3, 0);
        a.stpX(9, 10, 0, 0);
        if (ax != ay) { ldA(a, 9, ax); a.addImmW(9, 9, 16); stA(a, 9, ax); }
        ldA(a, 9, ay); a.addImmW(9, 9, 16); stA(a, 9, ay);
        return true;
    }
    // PEA, LINK.W, UNLK (runControl's PEA, runStack's LINK and UNLK): the
    // one long word on the stack, proved before any change
    bool stackBody(Asm& a, const Run& s, const Item& it, int refuseL) const {
        const DirectInstr& d = it.d;
        if (d.op == Op::Unlk) {
            // sp = An, the read at it, An = the long word, sp += 4 unless An is A7
            ldA(a, 1, d.ry);
            probeInto(a, 4, false, 1, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
            loadBE(a, 9, 0, 0, 4);
            ldA(a, 10, d.ry);
            if (d.ry != 7) a.addImmW(10, 10, 4);
            stA(a, 10, 7);
            stA(a, 9, d.ry);
            return true;
        }
        ldA(a, 1, 7); a.subImmW(1, 1, 4);
        probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        smcCheck(a, s, 4, refuseL);
        dataCycles(a, 1);
        if (d.op == Op::Pea) {
            formEa(a, s, d.mode, d.an, it.firstExt, 4, 11);
            ldA(a, 10, 7); a.subImmW(10, 10, 4); stA(a, 10, 7);
            storeBE(a, 11, 0, 0, 4);
            return true;
        }
        // LINK.W An,#d: push An (A7 - 4 for A7 on the 68040), An = the new
        // sp, sp += d
        ldA(a, 11, d.ry);
        if (d.ry == 7) a.subImmW(11, 11, 4);
        storeBE(a, 11, 0, 0, 4);
        ldA(a, 9, 7); a.subImmW(9, 9, 4);
        stA(a, 9, d.ry);
        a.movW(10, uint32_t(int32_t(int16_t(word(s, it.firstExt)))));
        a.addW(9, 9, 10);
        stA(a, 9, 7);
        return true;
    }

    // runLoad and runStore on their window path (Plain), the probe a call.
    // Every refusal is decided before the first change.
    bool memBody(Asm& a, const Run& s, const Item& it, int refuseL) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        const uint32_t step = (d.an == 7 && sz == 1) ? 2u : uint32_t(sz);
        eaInto(a, s, it, step);
        const bool write = d.op == Op::StMove || d.op == Op::ClrM || d.op == Op::Rmw;
        if (write) {
            // A store into the run's own words is direct040's: refused
            // before the data cycles (an RMW has two)
            probeInto(a, unsigned(sz), true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
            smcCheck(a, s, unsigned(sz), refuseL);
            dataCycles(a, d.op == Op::Rmw ? 2u : 1u);
        } else {
            probeInto(a, unsigned(sz), false, 1, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        }
        auto put = [&](unsigned w) {
            if (sz == 4) { a.rev32W(10, w); a.strW(10, 0, 0); }
            else if (sz == 2) { a.rev16W(10, w); a.strH(10, 0, 0); }
            else a.strB(w, 0, 0);
        };
        if (d.op == Op::ClrM) {
            // An, the flags, writeBuffer = 0, the write
            stepAn(a, d, step);
            moveFlagsConst(a, sz, 0);
            strHot(a, L_, 31, L_.writeBuffer, 2);
            put(31);
            return true;
        }
        if (d.op == Op::Rmw) {
            // the read, An, the operation on the operand's bytes, writeBuffer
            // (the logical ones), the write
            stepAn(a, d, step);   // (w10, before the operand lands there)
            if (sz == 4) { a.ldrW(10, 0, 0); a.rev32W(10, 10); }
            else if (sz == 2) { a.ldrH(10, 0, 0); a.rev16W(10, 10); }
            else a.ldrB(10, 0, 0);
            ldD(a, 9, d.rx);
            unsigned x = 11;
            switch (d.sub) {
                case 0: arith(a, sz, false, true, true); break;
                case 1: arith(a, sz, true, true, true); break;
                case 2: a.andW(11, 9, 10); moveFlags(a, sz, 11); break;
                case 3: a.orrW(11, 9, 10); moveFlags(a, sz, 11); break;
                default: a.eorW(11, 9, 10); moveFlags(a, sz, 11); break;
            }
            if (d.sub >= 2) {
                if (sz == 4) a.lsrW(12, x, 16); else if (sz == 1) a.ubfxW(12, x, 0, 8); else a.movRegW(12, x);
                strHot(a, L_, 12, L_.writeBuffer, 2);
            }
            put(x);
            return true;
        }
        if (d.op == Op::StMove) {
            ldR(a, 9, d.ry);
            if (sz == 4) { a.rev32W(10, 9); a.strW(10, 0, 0); }
            else if (sz == 2) { a.rev16W(10, 9); a.strH(10, 0, 0); }
            else a.strB(9, 0, 0);
            // writeBuffer: the operand's word (-(An): its low word), the high one of a long
            // (of the operand: a byte's upper bits are zero)
            if (sz == 4 && d.mode != 4) a.lsrW(10, 9, 16);
            else if (sz == 1) a.ubfxW(10, 9, 0, 8);
            else a.movRegW(10, 9);
            strHot(a, L_, 10, L_.writeBuffer, 2);
            stepAn(a, d, step);
            moveFlags(a, sz, 9);
            return true;
        }
        if (sz == 4) { a.ldrW(9, 0, 0); a.rev32W(9, 9); }
        else if (sz == 2) { a.ldrH(9, 0, 0); a.rev16W(9, 9); }
        else a.ldrB(9, 0, 0);
        return loadBody(a, s, it, step);
    }
    // A read's register side, the operand in w9 (above its size, any bits)
    bool loadBody(Asm& a, const Run& s, const Item& it, uint32_t step) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        stepAn(a, d, step);
        switch (d.op) {
            case Op::LdMove: moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9); return true;
            case Op::LdMovea: if (sz == 2) a.sxtH(9, 9); stA(a, 9, d.rx); return true;
            case Op::LdTst: moveFlags(a, sz, 9); return true;
            case Op::LdCmp: arith(a, sz, true, false, false, 9, rd(a, 10, d.rx)); return true;
            case Op::LdAdd: case Op::LdSub:
                arith(a, sz, d.op == Op::LdSub, true, true, 9, rd(a, 10, d.rx)); writeD(a, d.rx, sz, 11);
                return true;
            case Op::LdAnd: case Op::LdOr:
                if (const unsigned x = rd(a, 10, d.rx); d.op == Op::LdAnd) a.andW(9, 9, x); else a.orrW(9, 9, x);
                moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9);
                return true;
            case Op::CmpaM:
                if (sz == 2) a.sxtH(9, 9);
                arith(a, 4, true, false, false, 9, rd(a, 10, 8 + d.rx));
                return true;
            case Op::CmpiM: {
                // cmp<S>(imm, operand): the operand minus the immediate
                uint32_t imm = word(s, it.firstExt);
                if (sz == 4) imm = imm << 16 | word(s, it.firstExt + 1);
                a.movRegW(10, 9); a.movW(9, imm);
                arith(a, sz, true, false, false);
                return true;
            }
            case Op::BtstImM: case Op::BtstDnM:
                // Z = !(operand >> (bit & 7) & 1); the other flags kept
                if (d.op == Op::BtstImM) a.movW(10, word(s, it.firstExt) & 7u);
                else { ldD(a, 10, d.rx); a.movW(11, 7); a.andW(10, 10, 11); }
                a.lsrVarW(11, 9, 10); a.movW(12, 1); a.andW(11, 11, 12); a.eorW(11, 11, 12);
                flagZ(a, 11);
                return true;
            default:
                return false;
        }
    }

    // The charge of `cycles` plus the narrow-port penalty of `f` words.
    // pomDirectCharge()'s fast path gives budget.accumulated's even part to
    // the clock, so with c0 the clock at entry and s = clock +
    // budget.accumulated, a fast charge is s += cycles and leaves
    //   budget.accumulated = (s ^ c0) & 1, clock = s - budget.accumulated
    // (the clock keeps its parity). x28 holds s; the exits store the two.
    // Every charge of a run is the fast path once budget.accumulated is 0
    // or 1 at entry, since an instruction costs 2 cycles at least (emit()
    // refuses to compile one that does not); an entry in debt (negative) is
    // the limit tail's. clock >= the lower of the deadline and the slice's
    // end is s >= x24, that limit raised to the clock's parity (the
    // prologue's): the tail finds which of the two was reached. (Without
    // the raise a run would only leave one instruction early at times: the
    // tail tests the clock itself.)
    // The fast copy's segment has passed the limit's test: counted, for the
    // segment's end.
    void charge(Asm& a, std::vector<Stub>& stubs, unsigned cycles, unsigned f, const Post& post) const {
        if (v_.on) {
            v_.owed += int(cycles + f * narrow_);
            if (post.pen && post.penConst) v_.owed += post.penK;
            else if (G::kICache && post.pen) a.addX(28, 28, 22);
            return;
        }
        if (cycles) a.addImmX(28, 28, cycles);
        if constexpr (G::kICache) {
            if (post.pen) a.addX(28, 28, 22);   // what its misses cost
        } else {
            for (unsigned sh = 0; f >> sh; sh++)
                if (f >> sh & 1) a.addXlsl(28, 28, 22, sh);
        }
        Stub limitS{a.label(), StubKind::Limit, post};
        a.cmpX(28, 24);
        a.bCond(Asm::GE, limitS.label);
        if constexpr (kChain) a.bind(limitS.resume = a.label());
        stubs.push_back(limitS);
    }

    // ── 68040: from run to run (kChain) ──
    // Entered from the exit of another run, whose state is still in the
    // registers and in `chain_` (pend). What enterable() asks that a run can
    // change: the words, compared in the window (which no run moves). Else
    // to `no`, the exit of a run that retired nothing (exitNone()).
    void linkIn040(Asm& a, const Run& s, int body, int no) const {
        const int in = a.label();
        a.bind(in);
        entryAt_ = a.offsetOf(in);
        ldrFar(a, 9, L_.fwHost, 8); ldrFar(a, 10, L_.fwBase, 4); ldrFar(a, 12, L_.fwLimit, 4);
        a.movW(11, s.base); a.subW(11, 11, 10);
        a.cmpW(11, 12); a.bCond(Asm::CS, no);
        a.addImmW(14, 11, 2 * (unsigned(s.words) - 1)); a.cmpW(14, 12); a.bCond(Asm::CS, no);
        a.addXuxtw(13, 9, 11);
        const unsigned size = 2 * unsigned(s.words);
        unsigned o = 0;
        auto host = [&](unsigned bytes) { uint64_t v = 0; std::memcpy(&v, s.bytes + o, bytes); return v; };
        for (; o + 8 <= size; o += 8) { a.ldrX(10, 13, o); a.ldrLiteralX(11, host(8)); a.cmpX(10, 11); a.bCond(Asm::NE, no); }
        if (o + 4 <= size) { a.ldrW(10, 13, o); a.movW(11, uint32_t(host(4))); a.cmpW(10, 11); a.bCond(Asm::NE, no); o += 4; }
        if (o + 2 <= size) { a.ldrH(10, 13, o); a.movW(11, uint32_t(host(2))); a.cmpW(10, 11); a.bCond(Asm::NE, no); }
        a.movRegX(27, 13);
        a.movW(21, 0);
        a.b(body);
    }
    // The exit of post `idx` through its link, else past this code
    void follow040(Asm& a, const std::vector<PostRec>& posts, uint32_t idx) const {
        const PostRec& p = posts[idx];
        const int none = a.label();
        if (p.words == 2) {
            a.ldrW(11, 31, kTarget);
            a.ldrLiteralX(10, reinterpret_cast<uint64_t>(jumps_.data()));
            a.ubfxW(9, 11, 1, unsigned(std::countr_zero(kJumps))); a.addXlsl(10, 10, 9, 5);
            a.ldrW(9, 10, offsetof(Jump, pc)); a.cmpW(9, 11); a.bCond(Asm::NE, none);
            a.ldrX(9, 10, offsetof(Jump, target));   // (null: `pc` is odd)
        } else {
            a.ldrLiteralX(10, reinterpret_cast<uint64_t>(p.link));
            a.ldrX(9, 10, offsetof(Link, target));
            a.cbzX(9, none);
        }
        static_assert(offsetof(Chain, cumF) == offsetof(Chain, carry) + 4);
        a.ldrLiteralX(12, reinterpret_cast<uint64_t>(&chain_));
        if (p.words == 2) a.strX(10, 12, offsetof(Chain, jump));
        a.ldrX(10, 12, offsetof(Chain, carry));
        a.movX(11, uint64_t(p.cumF) << 32 | p.count);
        a.addX(10, 10, 11);
        if (p.loopLen) { a.movX(11, uint64_t(p.loopF) << 32 | p.loopLen); a.mulX(11, 11, 21); a.addX(10, 10, 11); }
        a.strX(10, 12, offsetof(Chain, carry));
        if (p.cumD || p.loopD) {
            a.ldrW(10, 12, offsetof(Chain, cumD));
            a.addImmW(10, 10, p.cumD);
            if (p.loopD) { a.movW(11, p.loopD); a.mulW(11, 11, 21); a.addW(10, 10, 11); }
            a.strW(10, 12, offsetof(Chain, cumD));
        }
        a.ldrLiteralX(11, reinterpret_cast<uint64_t>(&p));
        a.strX(11, 12, offsetof(Chain, pend));
        a.movW(11, p.pc0Done);
        strHot(a, L_, 11, L_.prevPc0, 4);
        a.br(9);
        a.bind(none);
    }
    // An auxiliary instruction (JitBackendNativeAux.inl): the result in x0
    void auxCall(Asm& a, const Item& it, uint64_t fn) const {
        a.movRegX(0, 19);
        a.ldrLiteralX(1, reinterpret_cast<uint64_t>(it.aux));
        a.movRegX(2, 27);
        a.ldrLiteralX(9, fn);
        a.blr(9);
        v_.valid = 0;
    }
    // JitBackendNativeFpu.inl: what the FPU instructions of a run rest on, else to `refuse`
    void fpGuard(Asm& a, int refuse) const {
        ldrFar(a, 9, L_.fpcr, 4); a.ubfxW(9, 9, 8, 8);
        ldrFar(a, 10, L_.fpTrap, 2); a.orrW(9, 9, 10);
        ldrFar(a, 10, L_.fpReset, 1); a.orrW(9, 9, 10);
        ldrFar(a, 10, L_.fpUnimp, 1); a.orrW(9, 9, 10);
        a.cbnzW(9, refuse);
    }
    // FBcc's condition; one of the signaling half on a NaN posts BSUN: Moira's
    void fpCond(Asm& a, unsigned cc, int yes, int refuse) const {
        ldrFar(a, 9, L_.fpsr, 4);
        if (cc & 0x10) { a.ubfxW(10, 9, 24, 1); a.cbnzW(10, refuse); }
        a.ubfxW(9, 9, 24, 4);
        a.movW(10, fpTruth(cc)); a.lsrVarW(10, 10, 9); a.ubfxW(10, 10, 0, 1);
        a.cbnzW(10, yes);
    }
    bool emit(Asm& a, const Run& s, const std::vector<Item>& items, bool loop, std::vector<PostRec>& posts) const {
        const int n = int(items.size());
        unsigned loopF = 0;
        bool fpKnown = false;   // fpGuard() holds here
        std::vector<Stub> stubs;
        cold_.clear();
        coldNear_.clear();
        if constexpr (G::kICache) cold030_.clear();
        dcyc_ = 0;
        // 68030: the instruction cache as the code knows it, and per item
        // whether its fetches (falling through) left a penalty in w22
        Fetch fetch{(s.pc0 + 2) & ~3u, {}};
        std::vector<bool> pens(static_cast<size_t>(n));
        std::vector<int> penK(static_cast<size_t>(n));   // ... the fast copy's, known here
        bool hot = false;        // the fast copy is being emitted
        std::vector<std::function<void()>> late;   // its ways out, after it
        const int hotIn = a.label(), hotTop = a.label();
        bool hasHot = false;
        Live head{};             // the fast loop's state at its top
        Post backPost;   // 68030: after the loop's back edge
        std::vector<int> bodyL(static_cast<size_t>(n));
        for (int i = 0; i < n; i++) bodyL[size_t(i)] = a.label();
        const int ret0 = a.label();

        // Prologue
        a.stpPreX(29, 30, 31, -kFrame);   // above the registers: the slots (kScratch ... kSave)
        a.stpX(19, 20, 31, 16); a.stpX(21, 22, 31, 32); a.stpX(23, 24, 31, 48);
        a.stpX(25, 26, 31, 64); a.stpX(27, 28, 31, 80);
        a.movRegX(19, 0);
        a.address(20, 19, L_.clock);
        if constexpr (G::kICache) {
            prologue030(a);
        } else {
            a.movW(21, 0);
            ldrFar(a, 22, L_.fwNarrow, 1); a.lslW(22, 22, 2);
            a.ldrLiteralX(26, reinterpret_cast<uint64_t>(&tlb_));
        }
        // x28 = clock + budget.accumulated, x24 the limit (charge()). The
        // deadline and the slice's end do not move inside a run (a device
        // runs only from the deadline's exit). In debt, a limit every sum
        // reaches: the first charge goes to its stub.
        auto budgetIn = [&] {
            ldrHot(a, L_, 23, L_.clock, 8);
            ldrFar(a, 9, L_.batchDeadline, 8); a.ldrX(9, 9, 0);
            ldrFar(a, 10, L_.target, 8);
            a.cmpX(9, 10); a.cselX(24, 9, 10, Asm::LT);
            a.eorW(9, 24, 23); a.ubfxW(9, 9, 0, 1); a.addX(24, 24, 9);
            ldrHot(a, L_, 9, L_.accumulated, 4); a.addXsxtw(28, 23, 9);
            a.strX(28, 31, kSumIn); a.strX(23, 31, kClock0);
            const int ok = a.label();
            a.cmpX(28, 23); a.bCond(Asm::GE, ok);
            a.movX(24, 0x8000000000000000ull);
            a.bind(ok);
        };
        budgetIn();
        if constexpr (G::kICache) {
            const int in = a.label();
            a.bind(in);
            entryAt_ = a.offsetOf(in);
            entry030(a, s);
        }
        // x27 = the host byte of the run's first word (68030: of its page)
        if constexpr (!G::kICache) {
            ldrFar(a, 9, L_.fwHost, 8); ldrFar(a, 10, L_.fwBase, 4);
            a.movW(11, s.base); a.subW(11, 11, 10); a.addXuxtw(27, 9, 11);
        }

        // The state after item i, asked for once its code is emitted (or,
        // by a refusal before the next item, before that one's): the data
        // cycles counted so far are the ones made up to there
        auto linearPost = [&](int i) {
            const Item& it = items[size_t(i)];
            Post p;
            p.pen = pens[size_t(i)]; p.penConst = hot; p.penK = penK[size_t(i)];
            if (it.follow) {
                // a followed BRA: the state after it is the taken branch's
                const uint32_t t = it.pc0 + 2 + (it.d.op == Op::BccB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                                    : uint32_t(int32_t(int16_t(word(s, it.firstExt)))));
                const unsigned k = (t - s.base) / 2;
                p.pc = t + 2; p.ird = word(s, k); p.irc = word(s, k + 1);
                p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = 2; p.cumF = it.cumF; p.count = unsigned(i) + 1;
                p.cumD = dcyc_;
                return p;
            }
            const unsigned k = (it.next - s.base) / 2;
            p.links = i == n - 1 && (!G::kICache || (s.inPage(it.next) && s.inPage(it.next + 2)));
            p.pc = it.next + 2; p.ird = word(s, k); p.irc = word(s, k + 1);
            p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = it.fetches; p.cumF = it.cumF; p.count = unsigned(i) + 1;
            p.fclData = it.fclData;
            p.srSet = it.srSet; p.extra = it.extra;
            p.cumD = dcyc_;
            return p;
        };
        // A refusal before item i: the state after item i - 1
        auto refuse = [&](int i, bool stale = false) {
            if (i > 0) {
                Stub st{a.label(), StubKind::Exit, linearPost(i - 1), -1, snap()};
                st.post.stale = stale;
                stubs.push_back(st);
                return st.label;
            }
            Stub st{a.label(), StubKind::Refuse0, Post{}, -1, snap()};
            st.post.pen = st.post.penConst = hot;
            st.post.stale = stale;
            stubs.push_back(st);
            return st.label;
        };

        // 68030: the reads the emitted lookup does not serve, after the run
        struct ColdRead { int i, miss, have; Fetch before; Live live{}; };
        std::vector<ColdRead> coldReads;
        auto exitTo = [&](const Post& p) {
            Stub st{a.label(), StubKind::Exit, p, -1, snap()};
            a.b(st.label);
            stubs.push_back(st);
        };

        // ── The fast copy's side of pass() ──
        // What item i may cost at most (0: it tests the limit itself)
        auto bound = [&](int i) -> unsigned {
            const Item& it = items[size_t(i)];
            const unsigned fetch = it.fetches * narrow_;
            if (callOp(it.d.op)) return 0;
            if (it.aux && fpAux(*it.aux) && it.d.op == Op::Aux) return 0;
            if (terminator(it.d.op)) return 10u + 3 * narrow_ + (G::kICache ? 2 * s.cost : 0u);
            if (it.d.op == Op::ShiftD) return 12u + 63u + fetch;
            if (it.d.op == Op::BitFieldD) return 18u + fetch;
            return fetch + cyclesOf(s, it) + unsigned(it.extra > 0 ? it.extra : 0);
        };
        unsigned room = 0;
        // 68030: the longwords of the run's straight line, by cache line, the
        // fast copy's first need of one proving all of its line's
        struct Line { uint32_t block = 1; uint8_t valid = 0; };
        std::array<Line, 16> lines{};
        // The fetches of item i falling through, as the exact copy makes
        // them: what is left to look up
        auto fetchesOf = [&](Fetch& f, int i, auto&& want) {
            const Item& it = items[size_t(i)];
            Need need[3];
            auto one = [&](uint32_t addr, unsigned words) { const unsigned k = plan(s, f, addr, words, need); want(need, k); };
            if (callOp(it.d.op)) return;
            if (it.follow) { f.latch = ~0u; one(items[size_t(i) + 1].pc0, 2); }
            else if (terminator(it.d.op) && i == n - 1 && loop) { f.latch = ~0u; one(s.pc0, 2); }
            else if (it.d.op == Op::Dbcc || (terminator(it.d.op) && it.d.imm == 0 && !it.aux)) return;
            else if (it.srSet && it.aux && !it.aux->sub) { f.latch = ~0u; one(it.next, 2); }
            else one(it.pc0 + 4, it.fetches);
        };
        // False where two longwords of the run share a place in the cache: it would never settle
        auto steady = [&](Fetch& f) {
            bool ok = true;
            auto note = [&](const Need* need, unsigned k) {
                for (unsigned j = 0; j < k; j++) {
                    Line& l = lines[need[j].at >> 4 & 15];
                    const uint32_t block = need[j].at & ~0xFFu;
                    if (l.valid && l.block != block) ok = false;
                    l.block = block; l.valid |= uint8_t(1u << (need[j].at >> 2 & 3));
                }
            };
            for (int i = 0; i < n; i++) fetchesOf(f, i, note);
            if (loop) for (int i = 0; i < n; i++) fetchesOf(f, i, [&](const Need*, unsigned k) { ok = ok && !k; });
            return ok;
        };
        // The cache holds the longwords of line `k`, else to `no`
        auto proveLine = [&](unsigned k, int no) {
            if constexpr (G::kICache) {
                const Line& l = lines[k];
                uint32_t mask = 0;
                for (unsigned j = 0; j < 4; j++) if (l.valid >> j & 1) mask |= 1u << 8 * j;
                a.ldrW(9, 26, CpuSeam::PomICache030::kValid + 4 * k);
                a.ldrW(10, 26, CpuSeam::PomICache030::kTags + 4 * k);
                const int32_t delta = int32_t(l.block - (s.pc0 & ~0xFFu));
                if (delta > 0) a.addImmW(11, 25, unsigned(delta)); else if (delta < 0) a.subImmW(11, 25, unsigned(-delta));
                a.eorW(10, 10, delta ? 11 : 25);
                a.movW(12, mask);
                if (l.valid != 15) a.andW(9, 9, 12);
                a.eorW(9, 9, 12); a.orrW(9, 9, 10);
                for (unsigned j = 0; j < 4; j++) {
                    if (!(l.valid >> j & 1)) continue;
                    const uint32_t at = l.block + 16 * k + 4 * j;
                    if (!(j & 1) && (l.valid >> j & 2)) {
                        a.ldrX(10, 26, 16 * k + 4 * j);
                        a.ldrLiteralX(11, uint64_t(longAt(s, at + 4)) << 32 | longAt(s, at));
                        a.eorX(10, 10, 11); a.orrX(9, 9, 10);
                        j++;
                    } else {
                        a.ldrW(10, 26, 16 * k + 4 * j); a.movW(11, longAt(s, at));
                        a.eorW(10, 10, 11); a.orrX(9, 9, 10);
                    }
                }
                a.cbnzX(9, no);
            } else (void)k, (void)no;
        };
        auto proved = [&](unsigned k) {
            if constexpr (G::kICache) {
                auto& l = fetch.line[k];
                if (l.block != lines[k].block) l = {lines[k].block, 0};
                l.valid |= lines[k].valid;
            } else (void)k;
        };
        // To the same instruction of the exact copy
        auto crossing = [&](int i) {
            Stub st{a.label(), StubKind::Exit, i ? linearPost(i - 1) : Post{}, -1, snap(), bodyL[size_t(i)]};
            if (!i || !st.post.pen) { st.post.pen = st.post.penConst = true; st.post.penK = 0; }
            stubs.push_back(st);
            return st.label;
        };
        // What an exit owes is paid here, in line
        auto leaving = [&] { settle(a, v_); };
        // The loop's way back: the state its top expects
        auto backEdge = [&](unsigned cycles) {
            v_.owed += int(cycles);
            a.addImmX(28, 28, unsigned(v_.owed) + (cycles ? 2 * narrow_ : 0)); v_.owed = 0;
            a.addImmW(21, 21, 1);
            for (unsigned r = 0; r < 16; r++) if (head.host[r] >= 0) hostOf(a, r);
            if (v_.kind == Live::Logic) v_.kind = Live::Add;   // (on the way in, V and C are any)
            if (v_.nz && v_.nz == v_.x) { need(v_.x); a.movRegW(kFlags, v_.nz); setAt_[1] = kNone; v_.nz = kFlags; }
            need(v_.nz); need(v_.x);
            a.b(hotTop);
        };

        auto pass = [&]() -> bool {
        dcyc_ = 0; fpKnown = false; room = 0;
        for (int i = 0; i < n; i++) {
            const Item& it = items[size_t(i)];
            const DirectInstr& d = it.d;
            bool outside = false;
            // charge()'s premise: 2 cycles at least (a shift's and a bit
            // field's come from their helpers: 6 and more)
            const bool fp = it.aux && fpAux(*it.aux);   // (no cycle, no charge())
            if (d.op != Op::ShiftD && d.op != Op::BitFieldD && !terminator(d.op) && !fp && cyclesOf(s, it) < 2) return false;
            if (hot) {
                if (i == 0) a.bind(hotTop);
                if (v_.owed > 1500) { a.addImmX(28, 28, unsigned(v_.owed)); v_.owed = 0; }
                if (const unsigned most = bound(i); most > room) {
                    for (int j = i; j < n && (j == i || room < 200); j++) {
                        const unsigned b = bound(j);
                        if (!b && callOp(items[size_t(j)].d.op)) break;
                        room = j == i ? b : room + b;
                    }
                    a.addImmX(11, 28, unsigned(v_.owed) + room);
                    a.cmpX(11, 24);
                    a.bCond(Asm::GE, crossing(i));
                }
                room -= bound(i);
                if constexpr (G::kICache) {
                    if (!loop) {
                        Fetch f = fetch;
                        uint32_t want = 0;
                        fetchesOf(f, i, [&](const Need* need, unsigned k) { for (unsigned j = 0; j < k; j++) want |= 1u << (need[j].at >> 4 & 15); });
                        if (want) {
                            const int no = crossing(i);
                            for (unsigned k = 0; k < 16; k++) if (want >> k & 1) { proveLine(k, no); proved(k); }
                        }
                    }
                }
                // What C++ makes, it makes on the guest's own registers; a
                // call is the exact copy's
                if (callOp(d.op)) { leaving(); v_ = Live{}; }
                else if ((d.op == Op::Aux && (fp || !auxEmits(*it.aux))) || d.op == Op::BitFieldD || (d.op == Op::ShiftD && (it.op & 0x38) == 0x30) ||
                         (G::kICache && (d.op == Op::MovemLoad || d.op == Op::MovemStore))) { flushState(a, v_); outside = true; }
                else if (d.op == Op::MoveSrD) flushFlags(a, v_);
            } else a.bind(bodyL[size_t(i)]);
            // (after it: nothing of the guest's is in a register)
            struct After { const bool& on; Live& l; ~After() { if (on) l.valid = 0; } } after{outside, v_};
            if (fp && !fpKnown) { fpGuard(a, refuse(i)); fpKnown = true; }
            if (d.op == Op::Aux) {
                // 68030: its fetches, and the cycles of its own that go with them
                auto fetched = [&] {
                    if constexpr (G::kICache) {
                        // MOVE to SR fetches again from the next instruction, the latch flushed
                        const bool refill = it.srSet && !it.aux->sub;
                        if (refill) fetch.latch = ~0u;
                        bool pen = fetches(a, s, fetch, refill ? it.next : it.pc0 + 4, refill ? 2 : it.fetches,
                                           [&] { return refuse(i, true); });
                        if (it.extra && hot) { penK[size_t(i)] = it.extra; pen = true; }
                        else if (it.extra) {
                            if (!pen) a.movX(22, uint64_t(int64_t(it.extra)));
                            else if (it.extra > 0) a.addImmX(22, 22, unsigned(it.extra));
                            else a.subImmX(22, 22, unsigned(-it.extra));
                            pen = true;
                        }
                        pens[size_t(i)] = pen;
                    }
                };
                if (!fp && auxEmits(*it.aux)) {
                    const Fetch before = fetch;
                    const int no = refuse(i);
                    if (!auxInline(a, s, it, before, no, fetched, [&] { return refuse(i, true); })) return false;
                    dataCycles(a, it.dcyc);
                    Post p = linearPost(i);
                    charge(a, stubs, d.cycles + (G::kICache ? 0u : unsigned(it.extra)), it.fetches, p);
                    if (i == n - 1) exitTo(p);
                    continue;
                }
                const uint64_t proof = fp ? reinterpret_cast<uint64_t>(&fpProof) : reinterpret_cast<uint64_t>(&auxProof);
                if (!certain(*it.aux)) {
                    const int refuseL = refuse(i);
                    auxCall(a, it, proof);
                    a.cbzX(0, refuseL);
                }
                fetched();
                dataCycles(a, it.dcyc);
                if (it.aux->kind != Aux::Kind::FpNop) auxCall(a, it, fp ? fpMake(*it.aux) : reinterpret_cast<uint64_t>(&auxMake));
                if (it.aux->kind == Aux::Kind::FpCtrl) fpKnown = false;
                Post p = linearPost(i);
                if (!fp) charge(a, stubs, d.cycles + (G::kICache ? 0u : unsigned(it.extra)), it.fetches, p);
                if (i == n - 1) exitTo(p);
                continue;
            }
            // 68030: every fetch of an instruction is proved, then made,
            // before its first effect. A branch's come once it is decided.
            if constexpr (G::kICache) {
                const auto staleL = [&] { return refuse(i, true); };
                if (callOp(d.op)) {
                    Post p;
                    p.pc0Done = it.pc0; p.prevIdx = i - 1; p.count = unsigned(i) + 1;
                    p.pen = p.dynamic = true;
                    call030(a, s, it, fetch, refuse(i), staleL);
                    charge(a, stubs, it.aux ? d.cycles : cycles030(d), 2, p);
                    exitTo(p);
                    continue;
                }
                if (storeOp(d.op) || d.op == Op::Unlk || d.op == Op::MovemLoad) {
                    bool pen = false;
                    if (!data030(a, s, it, fetch, refuse(i), staleL, pen)) return false;
                    pens[size_t(i)] = pen;
                    Post p = linearPost(i);
                    charge(a, stubs, cyclesOf(s, it), it.fetches, p);
                    if (i == n - 1) exitTo(p);
                    continue;
                }
                // privileged: the trap is Moira's
                if (d.op == Op::MoveSrD) { ldrHot(a, L_, 9, L_.srS, 1); a.cbzW(9, refuse(i)); }
            }
            if constexpr (G::kICache)
                if (memoryOp(d.op)) {
                    // The operand first, nothing changed yet (in w17, which
                    // fetches() leaves alone), then the fetches
                    ColdRead c{i, a.label(), a.label(), fetch};
                    readHit(a, s, it, c.miss);
                    c.live = v_;
                    a.bind(c.have);
                    coldReads.push_back(c);
                }
            bool charged = true;   // BFxxx Dn
            if (d.op == Op::BitFieldD && !hot) {
                const unsigned reach = bitfieldReach(s, fetch, it, charged);
                if (reach) { a.addImmX(11, 28, reach); a.cmpX(11, 24); a.bCond(Asm::GE, refuse(i)); }
                else a.b(refuse(i));
            }
            if constexpr (G::kICache)
                if (!terminator(d.op)) pens[size_t(i)] = fetches(a, s, fetch, it.pc0 + 4, it.fetches, [&] { return refuse(i, true); });
            if (d.op == Op::Pea || d.op == Op::LinkW || d.op == Op::Unlk || d.op == Op::Move16) {
                if (!(d.op == Op::Move16 ? move16Body(a, s, it, refuse(i)) : stackBody(a, s, it, refuse(i)))) return false;
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) exitTo(p);
                continue;
            }
            if (G::kICache && memoryOp(d.op)) {
                // Moira::cmpEaAdjustment030(): a cycle less, in the penalty
                if (compareLess(d) && hot) { penK[size_t(i)] = -1; pens[size_t(i)] = true; }
                else if (compareLess(d)) {
                    if (pens[size_t(i)]) a.subImmX(22, 22, 1); else a.movX(22, ~0ull);
                    pens[size_t(i)] = true;
                }
                a.movRegW(9, 17);
                if (!loadBody(a, s, it, readStep(d))) return false;
                Post p = linearPost(i);
                charge(a, stubs, cyclesOf(s, it), it.fetches, p);
                if (i == n - 1) exitTo(p);
                continue;
            }
            if (memoryOp(d.op)) {
                const int refuseL = refuse(i);
                const bool ok = d.op == Op::MoveMM ? moveMMBody(a, s, it, refuseL)
                              : (d.op == Op::MovemLoad || d.op == Op::MovemStore) ? movemBody(a, s, it, refuseL)
                              : memBody(a, s, it, refuseL);
                if (!ok) return false;
                Post p = linearPost(i);
                charge(a, stubs, cyclesOf(s, it), it.fetches, p);
                if (i == n - 1) exitTo(p);
                continue;
            }
            if (callOp(d.op)) {
                // BSR (runStack): the push proved, the target near, then
                // sp -= 4, the return address stored, fullPrefetch at the
                // target. RTS: the return address read and proved even and
                // near, then the data cycle, sp += 4, fullPrefetch there.
                // Both end the run.
                const int refuseL = refuse(i);
                Post p;
                p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = 2; p.cumF = it.cumF - it.fetches + 2;
                p.count = unsigned(i) + 1;
                auto nearReg = [&](unsigned w) { nearTo(a, w, refuseL); };
                if (d.op == Op::Jsr || d.op == Op::Jmp) {
                    // execJsr / execJmp: computeEA<SKIP_LAST_RD> (abs.L reads
                    // one word), JSR's push of the next instruction's
                    // address, fullPrefetch at the target
                    p.f = d.mode == 8 ? 3u : 2u;
                    p.cumF = it.cumF - it.fetches + p.f;
                    if (it.aux) { p.f = 2u + it.aux->src.words; p.cumF = it.cumF - it.fetches + p.f; p.extra = it.extra; }
                    const bool dyn = it.aux || d.mode == 2 || d.mode == 5 || d.mode == 6 || d.mode == 10;
                    uint32_t target = 0;
                    bool inSnap = false;
                    if (d.op == Op::Jsr) {
                        ldA(a, 1, 7); a.subImmW(1, 1, 4);
                        probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                        smcCheck(a, s, 4, refuseL);
                        a.strX(0, 31, kScratch);
                    }
                    if (dyn) {
                        if (it.aux) {
                            auxCall(a, it, reinterpret_cast<uint64_t>(&auxProof));
                            a.cbzX(0, refuseL);
                            a.movRegW(12, 0);
                        } else formEa(a, s, d.mode, d.an, it.firstExt, 4, 12);
                        a.ubfxW(3, 12, 0, 1); a.cbnzW(3, refuseL);
                        nearReg(12);
                        a.strW(12, 31, kTarget);
                        p.dynamic = true;
                        if (it.aux && it.aux->trap) {
                            // (the handler's first word is a data path's read: counted, not charged)
                            p.f = 1;
                            auxCall(a, it, reinterpret_cast<uint64_t>(&auxMake));
                        }
                    } else {
                        const uint16_t e0 = word(s, it.firstExt);
                        target = d.mode == 7 ? uint32_t(int32_t(int16_t(e0)))
                               : d.mode == 8 ? uint32_t(e0) << 16 | word(s, it.firstExt + 1)
                               : it.pc0 + 2 + uint32_t(int32_t(int16_t(e0)));
                        inSnap = target >= s.base && target + 4 <= s.base + 2u * s.words;
                        if (!inSnap) { a.movW(9, target); nearReg(9); }
                        p.pc = target + 2; p.target = target; p.runtime = !inSnap;
                        if (inSnap) { const unsigned k = (target - s.base) / 2; p.ird = word(s, k); p.irc = word(s, k + 1); }
                    }
                    dataCycles(a, it.dcyc);   // its pointer's
                    if (d.op == Op::Jsr) {
                        dataCycles(a, 1);
                        ldA(a, 10, 7); a.subImmW(10, 10, 4); stA(a, 10, 7);
                        a.ldrX(0, 31, kScratch);
                        a.movW(9, it.next); storeBE(a, 9, 0, 0, 4);
                    }
                } else if (d.op == Op::Rts || d.op == Op::Rtd) {
                    ldA(a, 1, 7);
                    probeInto(a, 4, false, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                    loadBE(a, 9, 0, 0, 4);
                    a.ubfxW(3, 9, 0, 1); a.cbnzW(3, refuseL);
                    nearReg(9);
                    a.strW(9, 31, kTarget);
                    dataCycles(a, 1);
                    if (d.op == Op::Rtd) {
                        // sp += 4 + d, d the queue's irc (no read)
                        ldA(a, 10, 7);
                        a.movW(11, 4u + uint32_t(int32_t(int16_t(word(s, it.firstExt)))));
                        a.addW(10, 10, 11);
                        stA(a, 10, 7);
                    } else {
                        ldA(a, 10, 7); a.addImmW(10, 10, 4); stA(a, 10, 7);
                    }
                    p.dynamic = true;
                } else {
                    const uint32_t target = it.pc0 + 2 + (d.op == Op::BsrB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                        : d.op == Op::BsrW ? uint32_t(int32_t(int16_t(word(s, it.firstExt))))
                                                        : uint32_t(word(s, it.firstExt)) << 16 | word(s, it.firstExt + 1));
                    const uint32_t ret = it.pc0 + (d.op == Op::BsrW ? 4u : d.op == Op::BsrL ? 6u : 2u);
                    if (d.op == Op::BsrL) { p.f = 3; p.cumF = it.cumF - it.fetches + 3; }   // its readExt
                    ldA(a, 1, 7); a.subImmW(1, 1, 4);
                    probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                    smcCheck(a, s, 4, refuseL);
                    const bool inSnap = target >= s.base && target + 4 <= s.base + 2u * s.words;
                    if (!inSnap) { a.movW(9, target); nearReg(9); }
                    dataCycles(a, 1);
                    ldA(a, 10, 7); a.subImmW(10, 10, 4); stA(a, 10, 7);
                    a.movW(9, ret); storeBE(a, 9, 0, 0, 4);
                    p.pc = target + 2; p.target = target; p.runtime = !inSnap;
                    if (inSnap) { const unsigned k = (target - s.base) / 2; p.ird = word(s, k); p.irc = word(s, k + 1); }
                }
                p.cumD = dcyc_;
                p.links = true;
                charge(a, stubs, d.cycles + unsigned(it.extra), p.f, p);
                exitTo(p);
                continue;
            }
            if (!G::kICache && d.op == Op::MoveSrD) {
                // MOVE SR,Dn is privileged: in user mode, Moira's (the trap)
                ldrHot(a, L_, 9, L_.srS, 1);
                a.cbzW(9, refuse(i));
            }
            if (!terminator(d.op)) {
                if (!body(a, s, it)) return false;
                if constexpr (G::kICache)
                    if (d.op == Op::BitFieldD && pens[size_t(i)] && !charged) a.subX(28, 28, 22);   // (charge() adds it)
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) exitTo(p);
                continue;
            }
            if (it.follow) {
                // A BRA the run follows: taken (10 cycles, two fetches at
                // the target, which the snapshot holds), then the next item
                if constexpr (G::kICache) {
                    fetch.latch = ~0u;
                    pens[size_t(i)] = fetches(a, s, fetch, items[size_t(i) + 1].pc0, 2, [&] { return refuse(i, true); });
                }
                charge(a, stubs, 10, 2, linearPost(i));
                continue;
            }
            // Bcc, BRA, DBcc: taken, the run's loop when it is the last item
            // and goes back to the start, else an exit; Bcc not taken goes on
            const bool last = i == n - 1, back = last && loop;
            pens[size_t(i)] = hot ? false : bool(pens[size_t(i)]);
            const uint32_t target = d.op == Op::BccB ? it.pc0 + 2 + uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                     : it.pc0 + 2 + uint32_t(int32_t(int16_t(word(s, it.firstExt))));
            const unsigned cumBefore = it.cumF - it.fetches;
            const bool inSnap = G::kICache || (target >= s.base && target + 4 <= s.base + 2u * s.words);
            Post taken;
            taken.pc = target + 2; taken.target = target;
            taken.runtime = !inSnap;
            // (68030: the run stays in its page, which the compilation reads)
            const bool targetNear = !(target & 1) && s.inPage(target) && s.inPage(target + 2);
            if constexpr (G::kICache) {
                if (targetNear) { taken.ird = pageWord(s, target); taken.irc = pageWord(s, target + 2); }
            } else if (inSnap) { const unsigned k = (target - s.base) / 2; taken.ird = word(s, k); taken.irc = word(s, k + 1); }
            taken.links = (G::kICache ? targetNear : !(target & 1)) && !back;
            taken.pc0Done = it.pc0; taken.prevIdx = i - 1; taken.f = 2; taken.cumF = cumBefore + 2;
            taken.count = unsigned(i) + 1;
            taken.cumD = dcyc_;
            const int refuseL = refuse(i);
            auto nearCheck = [&] {
                // (it takes w9, where DBcc holds Dn)
                if (!inSnap) { a.movW(9, target); nearTo(a, 9, refuseL); }
            };
            // 68030: a taken branch flushes the latch and fetches both words
            // at its target; what the cache holds is what it held before
            // the branch (`f`), not after the path not taken
            auto takenFetch = [&](Fetch f) {
                f.latch = ~0u;
                taken.pen = fetches(a, s, f, target, 2, [&] { return refuse(i, true); });
                if (back) { backPost = taken; }
            };
            auto takenEnd = [&](unsigned cycles) {
                if (!fp) charge(a, stubs, cycles, 2, taken);
                if (back) {
                    a.addImmW(21, 21, 1);
                    // (w22, a miss at the back edge, is the next refusal's)
                    if (hasHot && G::kICache && taken.pen) a.cbnzW(22, bodyL[0]);
                    a.b(hasHot ? hotIn : bodyL[0]);
                } else exitTo(taken);
            };
            if (back) loopF = taken.cumF;
            if (hot) {
                // The ways out come after the fast copy's straight line, from
                // the state (and the count of data cycles) here
                auto later = [&](int from, std::function<void()> f) {
                    late.push_back([&a, this, from, f = std::move(f), live = snap(), dcyc = dcyc_] {
                        const unsigned keep = dcyc_;
                        dcyc_ = dcyc;
                        v_ = live;
                        a.bind(from);
                        f();
                        dcyc_ = keep;
                    });
                };
                const Fetch before = fetch;
                // (what the lambdas below hold of this item, by value)
                auto takenOut = [&, i, target, here = inSnap, targetNear, taken, before, fp, dbcc = d.op == Op::Dbcc, dn = d.ry]
                                (unsigned cycles) mutable {
                    (void)before;
                    if ((target & 1) || (G::kICache && !targetNear)) { a.b(refuse(i)); return; }
                    leaving();
                    const int no = refuse(i);
                    if (!here) { a.movW(9, target); nearTo(a, 9, no); }
                    if constexpr (G::kICache) {
                        Fetch f = before;
                        f.latch = ~0u;
                        taken.pen = fetches(a, s, f, target, 2, [&] { return refuse(i, true); });
                    }
                    if (dbcc) { ldD(a, 9, dn); a.subImmW(10, 9, 1); a.bfiW(9, 10, 0, 16); stR(a, 9, dn); }
                    if (!fp) charge(a, stubs, cycles, 2, taken);
                    exitTo(taken);
                };
                if (d.op == Op::Dbcc) {
                    if (target & 1) return false;
                    const int metL = a.label(), zeroL = a.label();
                    for (const bool zero : {false, true}) {
                        if (zero) {
                            if (d.imm != 1) cond(a, d.imm, metL);
                            a.ubfxW(10, rd(a, 9, d.ry), 0, 16);
                            a.cbzW(10, zeroL);
                        }
                        later(zero ? zeroL : metL, [&, i, zero, before, cumBefore] {
                            (void)before;
                            leaving();
                            if constexpr (G::kICache) {
                                Fetch f = before;
                                f.latch = ~0u;
                                pens[size_t(i)] = fetches(a, s, f, items[size_t(i)].next, 2, [&] { return refuse(i, true); });
                            }
                            a.addImmX(28, 28, zero ? 10 + narrow_ : 6);
                            const unsigned dn = items[size_t(i)].d.ry;
                            if (zero) { ldD(a, 9, dn); a.subImmW(10, 9, 1); a.bfiW(9, 10, 0, 16); stR(a, 9, dn); }
                            Post p = linearPost(i);
                            p.penConst = false;
                            p.f = zero && !G::kICache ? 3 : 2;
                            p.cumF = cumBefore + p.f;
                            exitTo(p);
                        });
                    }
                    if (back) { a.subImmW(10, 10, 1); writeD(a, d.ry, 2, 10); backEdge(6); }
                    else takenOut(6);
                    continue;
                }
                const unsigned cost = fp ? 0 : d.imm == 0 ? 10 : 6, past = fp ? 0 : d.op == Op::BccB ? 4 : 6;
                if (d.imm == 0 && !fp) { if (back) backEdge(cost); else takenOut(cost); continue; }
                const int out = a.label();
                const int refuseL = fp ? refuse(i) : -1;
                if (back) {
                    if (fp) { const int on = a.label(); fpCond(a, it.aux->sub, on, refuseL); a.b(out); a.bind(on); }
                    else cond(a, d.imm ^ 1, out);
                    later(out, [&, i, past, before] {
                        (void)before;
                        if constexpr (G::kICache) {
                            leaving();
                            Fetch f = before;
                            const Item& it = items[size_t(i)];
                            pens[size_t(i)] = fetches(a, s, f, it.pc0 + 4, it.fetches, [&] { return refuse(i, true); });
                        }
                        Post p = linearPost(i);
                        p.penConst = false;
                        charge(a, stubs, past, fp ? 0 : items[size_t(i)].fetches, p);
                        exitTo(p);
                    });
                    backEdge(cost);
                    continue;
                }
                if (fp) fpCond(a, it.aux->sub, out, refuseL); else cond(a, d.imm, out);
                later(out, [takenOut, cost]() mutable { takenOut(cost); });
                if constexpr (G::kICache) fetches(a, s, fetch, it.pc0 + 4, it.fetches, [&] { return refuse(i, true); });
                const Post p = linearPost(i);
                charge(a, stubs, past, fp ? 0 : it.fetches, p);
                if (last) exitTo(p);
                continue;
            }
            if (d.op == Op::Dbcc) {
                if (target & 1) return false;
                const int metL = a.label(), zeroL = a.label();
                cond(a, d.imm, metL);
                ldD(a, 9, d.ry);
                a.movW(10, 0xFFFF); a.andW(10, 9, 10); a.cbzW(10, zeroL);
                nearCheck();
                if constexpr (G::kICache) takenFetch(fetch);
                ldD(a, 9, d.ry);
                // Dn.w -= 1
                a.subImmW(10, 9, 1); a.bfiW(9, 10, 0, 16); stR(a, 9, d.ry);
                takenEnd(6);
                // Its two ways on: the condition met (6 cycles), the counter
                // at zero (10, and a word read and dropped, which the 68040
                // alone charges). Both charge before they fetch the next two
                // words, the latch flushed: a deadline between is Moira's.
                for (const bool zero : {false, true}) {
                    a.bind(zero ? zeroL : metL);
                    a.addImmX(11, 28, zero ? 10 : 6);
                    if (!G::kICache && zero) a.addX(11, 11, 22);
                    a.cmpX(11, 24); a.bCond(Asm::GE, refuseL);
                    if constexpr (G::kICache) {
                        Fetch f = fetch;
                        f.latch = ~0u;
                        pens[size_t(i)] = fetches(a, s, f, it.next, 2, [&] { return refuse(i, true); });
                        a.addImmX(28, 28, zero ? 10 : 6);
                    } else a.movRegX(28, 11);
                    if (zero) { ldD(a, 9, d.ry); a.subImmW(10, 9, 1); a.bfiW(9, 10, 0, 16); stR(a, 9, d.ry); }
                    Post p = linearPost(i);
                    p.f = zero && !G::kICache ? 3 : 2;
                    p.cumF = cumBefore + p.f;
                    exitTo(p);
                }
                continue;
            }
            // Bcc/BRA
            const int takenL = a.label();
            if (fp) fpCond(a, it.aux->sub, takenL, refuseL); else cond(a, d.imm, takenL);
            const Fetch before = fetch;
            if (!G::kICache || d.imm != 0) {
                if constexpr (G::kICache) pens[size_t(i)] = fetches(a, s, fetch, it.pc0 + 4, it.fetches, [&] { return refuse(i, true); });
                // not taken: .B prefetch (4), .W readExt + prefetch (6)
                Post p = linearPost(i);
                if (!fp) charge(a, stubs, d.op == Op::BccB ? 4 : 6, it.fetches, p);
                if (last) { exitTo(p); }
                else a.b(bodyL[size_t(i) + 1]);
            }
            a.bind(takenL);
            if ((target & 1) || (G::kICache && !targetNear)) { a.b(refuseL); continue; }
            nearCheck();
            if constexpr (G::kICache) takenFetch(before);
            takenEnd(d.imm == 0 ? 10 : 6);
        }

        const Live end = v_;
        if constexpr (G::kICache) {
            for (const ColdRead& c : coldReads) {
                v_ = c.live;
                const int no = refuse(c.i);
                readCold(a, s, items[size_t(c.i)], c.before, c.miss, c.have, no,
                         [&] { return refuse(c.i, true); });
            }
            coldReads.clear();
        }
        // (by index: one may ask for a stub, none for another way out)
        for (size_t k = 0; k < late.size(); k++) late[k]();
        late.clear();
        v_ = end;
        return true;
        };

        // The fast copy, emitted twice: the first, kept nowhere, tells what
        // uses which register and how the loop leaves the flags
        const Fetch first = fetch;
        if (Fetch f = fetch; (n > 1 || loop) && (!G::kICache || steady(f))) {
            const auto at = a.mark();
            const size_t stubs0 = stubs.size();
            auto undo = [&] {
                a.rewind(at);
                stubs.resize(stubs0);
                cold_.clear(); coldNear_.clear(); coldReads.clear(); late.clear();
                if constexpr (G::kICache) cold030_.clear();
                fetch = first;
            };
            auto fast = [&] {
                setAt_[0] = setAt_[1] = kNone; needed_[0] = needed_[1] = false;
                if (loop) { if constexpr (G::kICache) { fetch = f; for (unsigned k = 0; k < 16; k++) if (lines[k].valid) proved(k); } }
                std::fill(penK.begin(), penK.end(), 0);
                v_ = head;
                return pass();
            };
            hot = true;
            head = Live{}; head.on = true;
            std::fill(std::begin(uses_), std::end(uses_), 0u); written_ = 0;
            bool ok = fast();
            const Live end = v_;
            undo();
            if (ok) {
                // Its registers, the most used first
                std::array<uint8_t, 16> by{};
                for (unsigned r = 0; r < 16; r++) by[r] = uint8_t(r);
                std::stable_sort(by.begin(), by.end(), [&](uint8_t x, uint8_t y) { return uses_[x] > uses_[y]; });
                for (size_t k = 0; k < kHostRegs.size() && uses_[by[k]] > (loop ? 0u : 1u); k++) head.host[by[k]] = int8_t(kHostRegs[k]);
                if constexpr (G::kICache) {
                    if (loop) for (unsigned k = 0; k < 16; k++) if (lines[k].valid) proveLine(k, bodyL[0]);
                }
                a.bind(hotIn);
                if constexpr (!G::kICache) { a.cmpImmW(22, narrow_); a.bCond(Asm::NE, bodyL[0]); }
                if (loop) {
                    head.nz = end.nz; head.kind = end.kind; head.x = end.x; head.xInv = end.xInv;
                    unsigned most = 0;
                    for (int j = 0; j < n && (j == 0 || most < 200); j++) most += bound(j);
                    a.addImmX(11, 28, most); a.cmpX(11, 24); a.bCond(Asm::GE, bodyL[0]);
                    for (unsigned r = 0; r < 16; r++) {
                        if (head.host[r] < 0) continue;
                        ldrHot(a, L_, unsigned(head.host[r]), L_.r + 4 * r, 4);
                        head.valid |= uint16_t(1u << r);
                        if (written_ >> r & 1) head.dirty |= uint16_t(1u << r);
                    }
                    if (head.nz) {
                        const unsigned f2 = head.nz;
                        ldrHot(a, L_, f2, L_.srV, 1);
                        ldrHot(a, L_, 9, L_.srC, 1);
                        if (head.kind == Live::Sub) { a.movW(10, 1); a.eorW(9, 9, 10); }
                        a.bfiW(f2, 9, 1, 1);
                        ldrHot(a, L_, 9, L_.srZ, 1); a.bfiW(f2, 9, 2, 1);
                        ldrHot(a, L_, 9, L_.srN, 1); a.bfiW(f2, 9, 3, 1);
                        a.lslW(f2, f2, 28);
                    }
                    if (head.x) {
                        ldrHot(a, L_, head.x, L_.srX, 1);
                        if (head.xInv) { a.movW(10, 1); a.eorW(head.x, head.x, 10); }
                        a.lslW(head.x, head.x, 29);
                    }
                }
                ok = fast() && (!loop || v_.sameFlags(head));
                if (!ok) undo();
            }
            hasHot = ok;
            hot = false;
            v_ = Live{};
            fetch = first;
            std::fill(pens.begin(), pens.end(), false);
        }
        if (!pass()) return false;

        if constexpr (G::kICache) emitCold030(a, s);

        // Stubs: the index of their post, then a common tail
        const unsigned loopLen = unsigned(n);
        auto record = [&](const Post& p) {
            PostRec r;
            r.pc = p.pc; r.ird = p.ird; r.irc = p.irc; r.target = p.target;
            r.words = p.dynamic ? 2 : p.runtime ? 1 : 0;
            r.pc0Done = p.pc0Done;
            if (p.prevIdx >= 0) { r.prev = 0; r.prevPc0 = items[size_t(p.prevIdx)].pc0; }
            else { r.prev = loop ? 2 : 1; r.lastPc0 = items.back().pc0; }
            r.f = p.f; r.cumF = p.cumF; r.count = p.count; r.fclData = p.fclData;
            r.cumD = p.cumD; if (loop) r.loopD = dcyc_;
            r.srSet = p.srSet; if constexpr (!G::kICache) r.extra = int8_t(p.extra);
            if constexpr (G::kICache) { r.pen = p.pen; r.stale = p.stale; r.latch = longAt(s, p.pc); r.run = s.pc0; }
            if (loop) { r.loopLen = loopLen; r.loopF = loopF; }
            posts.push_back(r);
            return uint32_t(posts.size() - 1);
        };
        const int exitTail = a.label(), limitTail = a.label();
        posts.reserve(stubs.size());   // (the links' code holds their addresses)
        for (size_t k = 0; k < stubs.size(); k++) {
            const Stub& st = stubs[k];
            a.bind(st.label);
            Live owes = st.live;
            settle(a, owes);
            if constexpr (G::kICache)
                if (st.post.pen && st.post.penConst) a.movX(22, uint64_t(int64_t(st.post.penK)));
            if (st.cross >= 0) { a.b(st.cross); continue; }
            if (st.kind == StubKind::Refuse0) {
                if (loop) {
                    // after a back edge: the state after the loop's branch
                    a.cbzW(21, ret0);
                    Post p;
                    p.pc = s.pc0 + 2; p.ird = word(s, (s.pc0 - s.base) / 2); p.irc = word(s, (s.pc0 - s.base) / 2 + 1);
                    p.pc0Done = items.back().pc0; p.prevIdx = n - 2; p.f = 2; p.cumF = 0; p.count = 0;
                    p.pen = backPost.pen; p.stale = st.post.stale;
                    a.movW(1, record(p));
                    a.b(exitTail);
                } else {
                    a.b(ret0);
                }
                continue;
            }
            const uint32_t idx = record(st.post);
            if constexpr (kChain && !G::kICache) {
                if (st.kind == StubKind::Exit && st.post.links) {
                    PostRec& p = posts[idx];
                    if (p.words != 2) {
                        links_.push_back({nullptr, p.pc - 2, uint32_t(p.ird) << 16 | p.irc, 0, 0, p.words, nullptr});
                        p.link = &links_.back();
                    }
                    follow040(a, posts, idx);
                }
                if (st.kind == StubKind::Limit) a.adr(5, st.resume);
            } else if constexpr (kChain) {
                if (st.kind == StubKind::Limit) a.adr(5, st.resume);
                else if (posts[idx].words) {
                    const int none = a.label();
                    a.movRegX(0, 19);
                    a.movRegW(1, 21);
                    a.movRegW(2, 22);
                    a.ldrLiteralX(3, reinterpret_cast<uint64_t>(&posts[idx]));
                    a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&hop));
                    a.blr(9);
                    a.cbzX(0, none);
                    a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&chain_));
                    a.ldrX(27, 9, offsetof(Chain, page));
                    a.br(0);
                    a.bind(none);
                }
                else if (st.post.links) {
                    PostRec& p = posts[idx];
                    links_.push_back({nullptr, p.pc - 2, uint32_t(p.ird) << 16 | p.irc, p.latch, s.cost, s.mode, nullptr});
                    p.link = &links_.back();
                    follow(a, posts, idx);
                }
            }
            a.movW(1, idx);
            a.b(st.kind == StubKind::Limit ? limitTail : exitTail);
        }
        for (const ColdProbe& c : cold_) emitCold(a, c);
        cold_.clear();
        emitNear(a);

        auto epilogue = [&](unsigned countReg) {
            a.movRegW(0, countReg);
            a.ldpX(19, 20, 31, 16); a.ldpX(21, 22, 31, 32); a.ldpX(23, 24, 31, 48);
            a.ldpX(25, 26, 31, 64); a.ldpX(27, 28, 31, 80);
            a.ldpPostX(29, 30, 31, kFrame);
            a.ret();
        };
        // The clock in x10 and budget.accumulated in w9, from x28 (charge())
        auto budgetOf = [&] { a.ldrX(9, 31, kClock0); a.eorW(9, 28, 9); a.ubfxW(9, 9, 0, 1); a.subX(10, 28, 9); };
        // They are stored, with budget.stalled as a fast charge leaves it
        // (0) when the run made one (the sum moved), then the common exit.
        // The posts' address is final once every stub has recorded its own.
        auto sumIn = [&](unsigned tmp) { a.ldrX(tmp, 31, kSumIn); return tmp; };   // x28 at entry
        const int goOn = a.label(), pendL = a.label();
        auto callExit = [&](uint64_t fn, int stored, bool resumes = G::kICache) {
            const int none = a.label();
            budgetOf();
            strHot(a, L_, 9, L_.accumulated, 4);
            strHot(a, L_, 10, L_.clock, 8);
            a.cmpX(28, sumIn(9)); a.bCond(Asm::EQ, none);
            strHot(a, L_, 31, L_.stalled, 4);
            a.bind(none);
            a.bind(stored);
            a.movRegX(0, 19);
            a.movRegW(2, 21);
            if constexpr (G::kICache) a.movRegW(3, 22); else a.ldrW(3, 31, kTarget);
            a.ldrLiteralX(4, reinterpret_cast<uint64_t>(posts.data()));
            a.ldrLiteralX(9, fn);
            a.blr(9);
            if (kChain && resumes) a.b(goOn); else epilogue(0);
        };
        const int dueTail = a.label(), debtTail = a.label(), exitStored = a.label(), dueStored = a.label();
        // The limit reached after a charge (w1 its post): an entry in debt
        // (the sum at entry below the clock) first; else the deadline, as
        // pomDirectCharge() tests it, else the slice's end
        a.bind(limitTail);
        a.ldrX(10, 31, kClock0); a.cmpX(sumIn(9), 10); a.bCond(Asm::LT, debtTail);
        budgetOf();
        ldrFar(a, 11, L_.batchDeadline, 8); a.ldrX(11, 11, 0);
        a.cmpX(10, 11); a.bCond(Asm::GE, dueTail);
        a.bind(exitTail);
        callExit(exitFn(false), exitStored);
        a.bind(dueTail);
        callExit(exitFn(true), dueStored, true);
        // In debt, the run's first charge: the CPU's clock and budget are
        // still the entry's, and pomDirectCharge() (chargeDebt()) charges
        // the cycles since; the run ends after this instruction whatever
        // the charge left (a run goes on only out of debt)
        a.bind(debtTail);
        a.strW(1, 31, kDebtIdx);
        a.movRegX(0, 19);
        a.subW(1, 28, sumIn(9));
        a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&chargeDebt));
        a.blr(9);
        a.ldrW(1, 31, kDebtIdx);
        if constexpr (kChain) a.movX(5, 0);   // (it ends here)
        a.cmpImmW(0, 2); a.bCond(Asm::EQ, dueStored);
        a.b(exitStored);

        if constexpr (kChain) {
            // Where the exit's function says: a run of the page it gives, or
            // this one again (the only way on of the 68040's); the deadline, the clock and the budget read anew
            const int home = a.label();
            a.bind(goOn);
            a.movRegX(16, 0);
            a.ldrLiteralX(11, reinterpret_cast<uint64_t>(&chain_));
            a.cbzX(16, home);
            a.ldrX(27, 11, offsetof(Chain, page));
            if constexpr (!G::kICache) { ldrFar(a, 22, L_.fwNarrow, 1); a.lslW(22, 22, 2); }
            budgetIn();
            a.br(16);
            a.bind(home);
            a.ldrW(0, 11, offsetof(Chain, total));
            epilogue(0);
        }
        if constexpr (kChain && G::kICache) {
            // Refused at the first instruction: what a run before it left
            a.bind(ret0);
            const int alone = a.label();
            a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&chain_));
            a.ldrW(9, 9, offsetof(Chain, carry));
            a.cbzW(9, alone);
            callExit(reinterpret_cast<uint64_t>(&leaveNone), pendL);
            a.bind(alone);
            epilogue(31);
            return true;
        }
        a.bind(ret0);
        if constexpr (kChain) {
            const int alone = a.label();
            a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&chain_));
            a.ldrW(9, 9, offsetof(Chain, carry));
            a.cbzW(9, alone);
            callExit(reinterpret_cast<uint64_t>(&exitNone), pendL);
            a.bind(alone);
        }
        epilogue(31);
        entryAt_ = kNoEntry;
        if (kChain) linkIn040(a, s, hasHot ? hotIn : bodyL[0], ret0);
        return true;
    }
