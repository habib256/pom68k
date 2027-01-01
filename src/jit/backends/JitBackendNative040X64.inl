// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native040's x86-64 emitter ──
// Included by JitBackendNative040.inl inside NativeBackend's body, on
// x86-64 hosts (written for System V's calls; Win64's are made of them at
// the two places where host code meets C++, callAbs() and commons()): the
// members that turn a run's items into host code. The run's contract, its
// compilation and its tables are that file's; this emitter follows the
// AArch64 one (JitBackendNative040A64.inl) member for member, so that a
// change to one is found in the other at the same place — except in
// commons(), named below.
//
// What differs from AArch64 is the flags: x86's ALU writes them as a side
// effect, so a guest flag is set (SETcc to its byte) right after the one
// operation that computes it, at the operand's own width (8, 16 or 32 bits,
// which the 68k's sizes are), with nothing that writes the flags between.
// MOV, MOVZX, MOVSX, LEA, SETcc and BSWAP write none.
//
// Three forms keep a run small, x86's instructions being bytes on the lines
// of a small instruction cache (CHANGELOG 2026-12-22; a run is 40 % smaller
// for them, 1 368 bytes instead of 2 296): the charge keeps clock +
// budget.accumulated in one register against one limit (charge()); the data
// cycles are counted for the exit instead of stepping the data ATC counter
// in line (dataCycles(), PostRec::cumD); the out-of-line probe's call sits
// after the stubs (emitCold()). The AArch64 emitter has the same three
// since 2026-12-24.
//
// And it shares, where the AArch64 emitter gives each run its own, the
// prologue and the exit tails (commons()): emitted once a code buffer, at
// its start, before the buffer's first run and again after every
// dropAll() (commonsDropped()), so that no run is placed in a buffer
// without them and no entry outlives the buffer it points into. The
// engine calls a run through enter_ (rdi the CpuSeam, rsi the run's code),
// which builds the frame, saves the six callee-saved registers and jumps
// to the run; the run leaves by an absolute jump to `limit`, `exit` (esi
// a post's index, r8 the run's posts) or `ret0`, each of which restores
// them once and returns to the engine: bytes that stay in the instruction
// cache whatever the run, where the late frames lose (CHANGELOG
// 2026-12-22).

    using Asm = x64::Asm;
    using XReg = x64::Reg;
    using Sz = x64::Sz;
    using Cc = x64::Cc;
    using Label = x64::Label;
    using AOp = x64::Asm::Op;

    // The encoder writes into a fixed buffer (a run longer than it fails
    // to assemble and stays with direct040)
    static constexpr size_t kAsmBytes = 512u << 10;
    mutable std::vector<uint8_t> asmBuf_;

    // Assembles a run into `out`
    bool assemble(const Run& s, const std::vector<Item>& items, bool loop, std::vector<PostRec>& posts,
                  std::vector<uint8_t>& out) const {
        if (asmBuf_.size() < kAsmBytes) asmBuf_.resize(kAsmBytes);
        auto a = std::make_unique<Asm>(asmBuf_.data(), asmBuf_.size());
        if (!emit(*a, s, items, loop, posts)) return false;
        if (!a->finish()) return false;
        out.assign(asmBuf_.data(), asmBuf_.data() + a->size());
        return true;
    }

    // ── Emission ────────────────────────────────────────────────────────
    // rbx the CpuSeam plus bias(), r12d completed loop iterations, r13 the
    // narrow-port penalty per word (0 or 4), r14 the limit of r15, rbp the
    // host byte of the run's first word, r15 the clock plus
    // budget.accumulated (charge(); the six callee-saved registers of
    // System V). The frame: rsp + 0 the scratch slot, + 8 the RTS/JSR
    // target, + 16 the clock at entry, + 24 r15 at entry, + 32 a post's
    // index and + 40 the run's posts across chargeDebt(), + 48 the fast
    // copy's iterations and + 52 what they were at its entry; the frame is
    // built by the common prologue (commons()). Temporaries: r8d-r11d (the
    // A64 emitter's w9-w12), eax, ecx, edx, edi; esi the address a probe
    // takes (w1), rax the host byte it gives (x0). Every call returns (no
    // return address is dropped).
    static constexpr XReg kCpu = XReg::RBX, kIters = XReg::R12, kPen = XReg::R13, kLimit = XReg::R14,
                          kHost = XReg::RBP, kSum = XReg::R15;
    static constexpr XReg T9 = XReg::R8, T10 = XReg::R9, T11 = XReg::R10, T12 = XReg::R11;
    static constexpr XReg kAddr = XReg::RSI, kRes = XReg::RAX;
    // [B] Microsoft, x64 calling convention: arguments in rcx, rdx, r8, r9, then
    // the stack above 32 bytes the callee may write; rdi and rsi are the
    // callee's to keep. Below the frame's slots, room for both (and no xmm
    // register is used here). POM68K_JIT_WIN64_PROBE makes the same calls
    // on a System V host, for a host that has no Windows to try them.
#if defined(_WIN32) || defined(POM68K_JIT_WIN64_PROBE)
    static constexpr bool kWin64 = true;
#else
    static constexpr bool kWin64 = false;
#endif
    static constexpr int32_t kXCalls = kWin64 ? 48 : 0;
    static constexpr int kXPushes = kWin64 ? 8 : 6;
    static constexpr int32_t kXScratch = kXCalls, kXTarget = kXCalls + 8, kXClock0 = kXCalls + 16, kXSum0 = kXCalls + 24,
                             kXIdx = kXCalls + 32, kXPosts = kXCalls + 40, kXIters = kXCalls + 48, kXFrame = kXCalls + 56;
    // The common prologue's frame: rsp 0 mod 16 at every call out of a run
    // or a tail (the return address, the pushes, the frame), the slots in it
    static_assert((8 + kXPushes * 8 + kXFrame) % 16 == 0 && kXIdx + 4 <= kXPosts && kXIters + 8 <= kXFrame,
                  "native040's x86-64 frame");

    // rbx is the CpuSeam plus bias(): the data registers' middle, so that
    // the register file, the flags, the program counters, the queue and
    // the budget are a byte's displacement away (three bytes less per
    // access than from the object's address)
    int32_t bias() const { return int32_t(L_.r) + 32; }
    x64::Mem cpuAt(uint32_t off) const { return x64::mem(XReg::RBX, int32_t(off) - bias()); }
    // rdi = the CpuSeam, a helper's first argument
    void cpuArg(Asm& a) const {
        a.leaRM(XReg::RDI, x64::mem(kCpu, -bias()));
    }
    static Sz szOf(int bytes) { return bytes == 1 ? Sz::B : bytes == 2 ? Sz::W : bytes == 4 ? Sz::L : Sz::Q; }
    // A field of the CpuSeam into rt (zero-extended below 32 bits)
    void ldF(Asm& a, XReg rt, uint32_t off, int bytes) const {
        if (bytes == 1) a.movzx(Sz::B, rt, cpuAt(off));
        else if (bytes == 2) a.movzx(Sz::W, rt, cpuAt(off));
        else a.movRM(szOf(bytes), rt, cpuAt(off));
    }
    void stF(Asm& a, XReg rt, uint32_t off, int bytes) const { a.movMR(szOf(bytes), cpuAt(off), rt); }
    void stFI(Asm& a, uint32_t off, int bytes, int32_t v) const { a.movMI(szOf(bytes), cpuAt(off), v); }
    static void movImm(Asm& a, XReg r, uint32_t v) {
        if (v == 0) a.aluRR(AOp::XOR, Sz::L, r, r);   // (writes the flags: never between an op and its SETcc)
        else a.movRI(r, v);
    }
    static void movImmKeepFlags(Asm& a, XReg r, uint32_t v) { a.movRI(r, v); }
    // A C++ function, its arguments in rdi, rsi, rdx, rcx, r8, r9
    static void callAbs(Asm& a, uint64_t fn) {
        a.movRI64(XReg::RAX, fn);
        if constexpr (kWin64) {
            a.movMR(Sz::Q, x64::mem(XReg::RSP, 32), XReg::R8); a.movMR(Sz::Q, x64::mem(XReg::RSP, 40), XReg::R9);
            a.movRR(Sz::Q, XReg::R9, XReg::RCX); a.movRR(Sz::Q, XReg::R8, XReg::RDX);
            a.movRR(Sz::Q, XReg::RDX, XReg::RSI); a.movRR(Sz::Q, XReg::RCX, XReg::RDI);
        }
#if defined(POM68K_JIT_WIN64_PROBE)
        // Back to the host's own convention, the 32 bytes written as a
        // Win64 callee may
        Label& callee = *a.fresh();
        Label& back = *a.fresh();
        a.callL(callee); a.jmp(back);
        a.bind(callee);
        for (int i = 1; i <= 4; i++) a.movMI(Sz::Q, x64::mem(XReg::RSP, 8 * i), -1);
        a.movRR(Sz::Q, XReg::RDI, XReg::RCX); a.movRR(Sz::Q, XReg::RSI, XReg::RDX);
        a.movRR(Sz::Q, XReg::RDX, XReg::R8); a.movRR(Sz::Q, XReg::RCX, XReg::R9);
        a.movRM(Sz::Q, XReg::R8, x64::mem(XReg::RSP, 40)); a.movRM(Sz::Q, XReg::R9, x64::mem(XReg::RSP, 48));
        a.jmpR(XReg::RAX);
        a.bind(back);
#else
        a.callR(XReg::RAX);
#endif
    }

    // The register file
    x64::Mem regAt(unsigned n) const { return cpuAt(L_.r + 4 * n); }
    void ldR(Asm& a, XReg rt, unsigned n) const { a.movRM(Sz::L, rt, regAt(n)); }
    void stR(Asm& a, XReg rt, unsigned n) const { a.movMR(Sz::L, regAt(n), rt); }
    void ldA(Asm& a, XReg rt, unsigned n) const { ldR(a, rt, 8 + n); }
    void stA(Asm& a, XReg rt, unsigned n) const { stR(a, rt, 8 + n); }
    // writeD<S>: the operand's bytes, the rest kept (a store of the operand's width)
    void writeD(Asm& a, unsigned n, int size, XReg v) const { a.movMR(szOf(size), regAt(n), v); }
    void writeDI(Asm& a, unsigned n, int size, uint32_t v) const { a.movMI(szOf(size), regAt(n), int32_t(v)); }

    // ── Two copies of a run ──
    // As the AArch64 emitter's: the fast one tests the limit once a segment,
    // fetches nothing on a 68030, and leaves the exact one what it cannot do.
    // x86 has no register to spare for the guest's, and a store forwarded
    // costs little; what the fast copy saves is the flags. They are not
    // computed: the operands of the last operation that set them are kept
    // (r13, and r12 for a second one), and the operation made again by who
    // reads them, a branch at once, an exit out of line. X goes to memory.
    // r13 is otherwise a constant of the compilation, r12 in the frame.
    struct Live {
        bool on = false;
        int owed = 0;                 // cycles not yet in r15
        enum Kind : uint8_t { None, Const, Logic, Add, Sub } kind = None;   // (None: in memory)
        uint8_t size = 0;
        bool zMem = false;            // but for Z
        bool maybe = false;           // a loop's top: in memory if it has not turned yet
        uint32_t value = 0;           // Const
        unsigned hostAt = ~0u;        // the host's own flags are they (Asm::flagSerial())
        bool sameFlags(const Live& o) const { return kind == o.kind && (kind == None || (size == o.size && zMem == o.zMem && value == o.value)); }
    };
    static constexpr XReg kHeld = XReg::R13, kHeld2 = XReg::R12;
    mutable Live v_;
    mutable bool direct_ = false;     // this instruction writes its flags to memory itself
    mutable bool loops_ = false;      // the fast copy counts its turns
    bool lazy() const { return v_.on && !direct_; }
    void hold(typename Live::Kind kind, int size, uint32_t value = 0) const {
        v_.kind = kind; v_.size = uint8_t(size); v_.value = value;
        v_.zMem = v_.maybe = false; v_.hostAt = ~0u;
    }
    // The host's flags as the operation held leaves them (eax)
    static void again(Asm& a, const Live& l) {
        const Sz z = szOf(l.size);
        if (l.kind == Live::Logic) a.testRR(z, kHeld, kHeld);
        else if (l.kind == Live::Sub) a.aluRR(AOp::CMP, z, kHeld, kHeld2);
        else { a.movRR(Sz::L, XReg::RAX, kHeld); a.aluRR(AOp::ADD, z, XReg::RAX, kHeld2); }
    }
    static uint32_t signOf(int size) { return size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u; }
    static uint32_t maskOf(int size) { return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
    void flushFlags(Asm& a, Live& l) const {
        if (l.kind == Live::None) return;
        Label& done = *a.fresh();
        if (l.maybe) {
            a.movRM(Sz::L, XReg::RAX, x64::mem(XReg::RSP, kXIters));
            a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RSP, kXIters + 4)); a.jcc(Cc::E, done);
        }
        const bool clear = l.kind == Live::Const || l.kind == Live::Logic;
        if (l.kind == Live::Const) {
            flagConst(a, L_.srN, (l.value & signOf(l.size)) != 0);
            if (!l.zMem) flagConst(a, L_.srZ, (l.value & maskOf(l.size)) == 0);
        } else {
            again(a, l);
            flagSet(a, L_.srN, Cc::S);
            if (!l.zMem) flagSet(a, L_.srZ, Cc::E);
            if (!clear) { flagSet(a, L_.srV, Cc::O); flagSet(a, L_.srC, Cc::B); }
        }
        if (clear) { flagConst(a, L_.srV, false); flagConst(a, L_.srC, false); }
        a.bind(done);
        l.kind = Live::None; l.zMem = l.maybe = false;
    }
    // Memory and the run's own registers as the exact copy has them (eax)
    void settle(Asm& a, Live& l) const {
        if (!l.on) return;
        flushFlags(a, l);
        if (l.owed) a.aluRI(AOp::ADD, Sz::Q, kSum, l.owed);
        if constexpr (!G::kICache) a.movRI(kPen, narrow_);
        if (loops_) a.movRM(Sz::L, kIters, x64::mem(XReg::RSP, kXIters)); else a.aluRR(AOp::XOR, Sz::L, kIters, kIters);
        l = Live{};
        l.on = true;
    }
    // evalCond on the flags held: false, they are in memory
    bool condHot(Asm& a, int cc, Label& yes) const {
        if (v_.kind == Live::None || cc < 2) return false;
        if (v_.zMem || v_.maybe) {
            if (v_.zMem && (cc == 6 || cc == 7)) return false;   // (Z alone)
            flushFlags(a, v_);
            return false;
        }
        if (v_.kind == Live::Const) {
            const bool nf = v_.value & signOf(v_.size), zf = !(v_.value & maskOf(v_.size));
            const bool even[8] = {true, !zf, true, !zf, true, !nf, !nf, !nf && !zf};   // T HI CC NE VC PL GE GT
            if (even[cc >> 1] != bool(cc & 1)) a.jmp(yes);
            return true;
        }
        if (v_.hostAt != a.flagSerial()) { again(a, v_); v_.hostAt = a.flagSerial(); }
        static constexpr Cc kSame[16] = {Cc::O, Cc::O, Cc::A, Cc::BE, Cc::AE, Cc::B, Cc::NE, Cc::E,
                                         Cc::NO, Cc::O, Cc::NS, Cc::S, Cc::GE, Cc::L, Cc::G, Cc::LE};
        a.jcc(kSame[cc], yes);
        return true;
    }
    // Z alone, from a register (0 or 1) or the host's ZF
    void flagZ(Asm& a, XReg r) const { a.movMR(Sz::B, cpuAt(L_.srZ), r); zStored(); }
    void zStored() const { if (v_.on && v_.kind != Live::None) v_.zMem = true; }
    void flagSet(Asm& a, uint32_t off, Cc c) const { a.setccM(c, cpuAt(off)); }
    void flagConst(Asm& a, uint32_t off, bool v) const { a.movMI(Sz::B, cpuAt(off), v ? 1 : 0); }
    // setMoveFlags<S>(v), v in a register
    void moveFlags(Asm& a, int size, XReg v) const {
        if (lazy()) { a.movRR(Sz::L, kHeld, v); hold(Live::Logic, size); return; }
        a.testRR(szOf(size), v, v);
        flagSet(a, L_.srN, Cc::S);
        flagSet(a, L_.srZ, Cc::E);
        flagConst(a, L_.srV, false);
        flagConst(a, L_.srC, false);
    }
    void moveFlagsConst(Asm& a, int size, uint32_t v) const {
        const uint32_t m = size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu;
        const uint32_t msb = size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u;
        if (lazy()) { hold(Live::Const, size, v & m); return; }
        flagConst(a, L_.srN, (v & msb) != 0);
        flagConst(a, L_.srZ, (v & m) == 0);
        flagConst(a, L_.srV, false);
        flagConst(a, L_.srC, false);
    }
    // addsub<S> (x: also X) or cmp<S>: src T9, dst T10; the result in T11
    // (its operand bytes; the bytes above are dst's)
    void arith(Asm& a, int size, bool sub, bool x, bool keep) const {
        const Sz z = szOf(size);
        if (keep || x) {
            a.movRR(Sz::L, T11, T10);
            a.aluRR(sub ? AOp::SUB : AOp::ADD, z, T11, T9);
        } else if (!lazy()) {
            a.aluRR(AOp::CMP, z, T10, T9);
        }
        if (lazy()) {
            if (x) flagSet(a, L_.srX, Cc::B);
            a.movRR(Sz::L, kHeld, T10); a.movRR(Sz::L, kHeld2, T9);
            hold(sub ? Live::Sub : Live::Add, size);
            if (keep || x) v_.hostAt = a.flagSerial();
            return;
        }
        flagSet(a, L_.srN, Cc::S);
        flagSet(a, L_.srZ, Cc::E);
        flagSet(a, L_.srV, Cc::O);
        flagSet(a, L_.srC, Cc::B);   // x86's CF: the carry of an add, the borrow of a sub, as the 68k's C
        if (x) flagSet(a, L_.srX, Cc::B);
    }
    // evalCond: jump to `yes` when condition cc holds (eax, ecx)
    void cond(Asm& a, int cc, Label& yes) const {
        if (v_.on && condHot(a, cc, yes)) return;
        auto ld = [&](XReg r, uint32_t off) { a.movzx(Sz::B, r, cpuAt(off)); };
        auto orB = [&](XReg r, uint32_t off) { a.aluRM(AOp::OR, Sz::B, r, cpuAt(off)); };
        // the flag bytes are 0 or 1: test their combination
        auto nv = [&] { ld(XReg::RAX, L_.srN); a.movzx(Sz::B, XReg::RCX, cpuAt(L_.srV)); a.aluRR(AOp::XOR, Sz::L, XReg::RAX, XReg::RCX); };
        switch (cc) {
            case 0: a.jmp(yes); return;
            case 1: return;
            case 2: ld(XReg::RAX, L_.srC); orB(XReg::RAX, L_.srZ); a.jcc(Cc::E, yes); return;
            case 3: ld(XReg::RAX, L_.srC); orB(XReg::RAX, L_.srZ); a.jcc(Cc::NE, yes); return;
            case 4: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srC), 0); a.jcc(Cc::E, yes); return;
            case 5: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srC), 0); a.jcc(Cc::NE, yes); return;
            case 6: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srZ), 0); a.jcc(Cc::E, yes); return;
            case 7: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srZ), 0); a.jcc(Cc::NE, yes); return;
            case 8: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srV), 0); a.jcc(Cc::E, yes); return;
            case 9: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srV), 0); a.jcc(Cc::NE, yes); return;
            case 10: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srN), 0); a.jcc(Cc::E, yes); return;
            case 11: a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srN), 0); a.jcc(Cc::NE, yes); return;
            case 12: nv(); a.jcc(Cc::E, yes); return;
            case 13: nv(); a.jcc(Cc::NE, yes); return;
            case 14: nv(); orB(XReg::RAX, L_.srZ); a.jcc(Cc::E, yes); return;
            default: nv(); orB(XReg::RAX, L_.srZ); a.jcc(Cc::NE, yes); return;
        }
    }

    // ADDA/SUBA/CMPA #imm: the immediate, sign-extended from a word
    static uint32_t immA(const Run& s, const Item& it) {
        const uint16_t w = word(s, it.firstExt);
        return it.d.size == 4 ? uint32_t(w) << 16 | word(s, it.firstExt + 1) : uint32_t(int32_t(int16_t(w)));
    }
    // shiftD() in host code, its cycles into r15, as the AArch64 emitter has
    // it (false, a count in Dx for ROXL and ROXR: not emitted): the operand at
    // the top of 64 bits for a shift left, extended for one right, X above it
    // for ROX; x86 rotates at the operand's width. A count in rcx, the result
    // r10, the last bit out r11, ASL's overflow dl.
    bool shiftInline(Asm& a, const Item& it) const {
        const uint16_t op = it.op;
        const int size = 1 << (op >> 6 & 3);
        const Sz z = szOf(size);
        const unsigned bits = 8u * unsigned(size), type = op >> 3 & 3, dn = op & 7;   // 0 AS, 1 LS, 2 ROX, 3 RO
        const bool left = op & 0x100, byReg = op & 0x20;
        const unsigned cnt = (op >> 9 & 7) ? (op >> 9 & 7) : 8u;
        if (byReg && type == 2) return false;
        const bool rol = type == 3 || (type == 0 && left);
        const unsigned cycles = byReg ? (rol ? 8 : 6) : type == 1 ? 4 : rol ? 8 : type == 2 ? 12 : 6;
        constexpr int ROL = 0, ROR = 1, SHL = 4, SHR = 5, SAR = 7;
        auto by = [&](XReg r, int ext, unsigned k) { if (k) a.shiftRI(Sz::Q, r, ext, uint8_t(k)); };
        auto copy = [&](XReg to, XReg from) { a.movRR(Sz::Q, to, from); };
        auto zeroExtended = [&] { if (size == 4) ldR(a, T10, dn); else a.movzx(z, T10, regAt(dn)); };
        bool v = false;
        if (byReg) { ldR(a, XReg::RCX, op >> 9 & 7); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 63); }
        if (type == 3) {
            ldR(a, T11, dn);
            if (byReg) a.shiftRCl(z, T11, left ? ROL : ROR); else a.shiftRI(z, T11, left ? ROL : ROR, uint8_t(cnt));
            a.movRR(Sz::L, T12, T11);
            if (!left) a.shiftRI(Sz::L, T12, SHR, uint8_t(bits - 1));
            a.aluRI(AOp::AND, Sz::L, T12, 1);
            if (byReg) { movImm(a, XReg::RAX, 0); a.testRR(Sz::L, XReg::RCX, XReg::RCX); a.cmovccRR(Cc::E, Sz::L, T12, XReg::RAX); }
        } else if (type == 2) {
            zeroExtended();
            a.movzx(Sz::B, XReg::RAX, cpuAt(L_.srX));
            by(XReg::RAX, SHL, bits); a.aluRR(AOp::OR, Sz::Q, T10, XReg::RAX);
            copy(T11, T10);
            by(T11, left ? SHL : SHR, cnt); by(T10, left ? SHR : SHL, bits + 1 - cnt);
            a.aluRR(AOp::OR, Sz::Q, T11, T10);
            copy(T12, T11); by(T12, SHR, bits); a.aluRI(AOp::AND, Sz::L, T12, 1);
        } else if (left) {
            ldR(a, T10, dn); by(T10, SHL, 64 - bits);
            copy(T11, T10); copy(T12, T10);
            if (byReg) {
                a.shiftRCl(Sz::Q, T11, SHL);
                a.aluRI(AOp::SUB, Sz::L, XReg::RCX, 1); a.shiftRCl(Sz::Q, T12, SHL); a.aluRI(AOp::ADD, Sz::L, XReg::RCX, 1);
                by(T12, SHR, 63);   // (by 0: bit 0, clear)
            } else { by(T11, SHL, cnt); by(T12, SHR, 64 - cnt); a.aluRI(AOp::AND, Sz::L, T12, 1); }
            if ((v = type == 0)) {
                copy(XReg::RDX, T11);
                if (byReg) a.shiftRCl(Sz::Q, XReg::RDX, SAR); else by(XReg::RDX, SAR, cnt);
                a.aluRR(AOp::CMP, Sz::Q, XReg::RDX, T10); a.setccR(Cc::NE, XReg::RDX);
            }
            by(T11, SHR, 64 - bits);
        } else {
            const int ext = type == 1 ? SHR : SAR;
            if (type == 1) zeroExtended();
            else { if (size == 4) ldR(a, T10, dn); else a.movsx(z, T10, regAt(dn)); a.movsxdRR(T10, T10); }
            copy(T11, T10); copy(T12, T10);
            if (byReg) { a.shiftRCl(Sz::Q, T11, ext); by(T12, SHL, 1); a.shiftRCl(Sz::Q, T12, ext); }
            else { by(T11, ext, cnt); by(T12, ext, cnt - 1); }
            a.aluRI(AOp::AND, Sz::L, T12, 1);
        }
        if (byReg) a.aluRR(AOp::ADD, Sz::Q, kSum, XReg::RCX);
        a.aluRI(AOp::ADD, Sz::Q, kSum, int32_t(cycles));
        if (v) stF(a, XReg::RDX, L_.srV, 1); else flagConst(a, L_.srV, false);
        stF(a, T12, L_.srC, 1);
        if (type == 2 || (type < 2 && !byReg)) stF(a, T12, L_.srX, 1);
        else if (type < 2) {   // a count of zero keeps X
            a.movzx(Sz::B, XReg::RAX, cpuAt(L_.srX));
            a.testRR(Sz::L, XReg::RCX, XReg::RCX); a.cmovccRR(Cc::NE, Sz::L, XReg::RAX, T12);
            stF(a, XReg::RAX, L_.srX, 1);
        }
        a.testRR(z, T11, T11);
        flagSet(a, L_.srN, Cc::S);
        flagSet(a, L_.srZ, Cc::E);
        writeD(a, dn, size, T11);
        return true;
    }
    // The operation of a register instruction (runReg's switch)
    bool body(Asm& a, const Run& s, const Item& it) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        switch (d.op) {
            case Op::Moveq:
                a.movMI(Sz::L, regAt(d.rx), int32_t(d.imm));
                moveFlagsConst(a, 1, uint32_t(d.imm));
                return true;
            case Op::MoveDD:
                ldR(a, T9, d.ry); moveFlags(a, sz, T9); writeD(a, d.rx, sz, T9);
                return true;
            case Op::MoveaR:
                if (sz == 2) a.movsx(Sz::W, T9, regAt(d.ry)); else ldR(a, T9, d.ry);
                stA(a, T9, d.rx);
                return true;
            case Op::AddqD: case Op::SubqD:
                movImm(a, T9, uint32_t(d.imm)); ldR(a, T10, d.ry);
                arith(a, sz, d.op == Op::SubqD, true, true); writeD(a, d.ry, sz, T11);
                return true;
            case Op::AddqA: case Op::SubqA:
                a.aluMI(d.op == Op::AddqA ? AOp::ADD : AOp::SUB, Sz::L, regAt(8 + d.ry), int32_t(d.imm));
                return true;
            case Op::TstD:
                ldR(a, T9, d.ry); moveFlags(a, sz, T9);
                return true;
            case Op::AddR: case Op::SubR:
                ldR(a, T9, d.ry); ldR(a, T10, d.rx);
                arith(a, sz, d.op == Op::SubR, true, true); writeD(a, d.rx, sz, T11);
                return true;
            case Op::CmpR:
                ldR(a, T9, d.ry); ldR(a, T10, d.rx); arith(a, sz, true, false, false);
                return true;
            case Op::AndR: case Op::OrR:
                ldR(a, T9, d.ry);
                a.aluRM(d.op == Op::AndR ? AOp::AND : AOp::OR, Sz::L, T9, regAt(d.rx));
                moveFlags(a, sz, T9); writeD(a, d.rx, sz, T9);
                return true;
            case Op::EorR:
                ldR(a, T9, d.rx); a.aluRM(AOp::XOR, Sz::L, T9, regAt(d.ry));
                moveFlags(a, sz, T9); writeD(a, d.ry, sz, T9);
                return true;
            case Op::AddaR: case Op::SubaR:
                if (d.sub) movImm(a, T9, immA(s, it));
                else if (sz == 2) a.movsx(Sz::W, T9, regAt(d.ry));
                else ldR(a, T9, d.ry);
                a.aluMR(d.op == Op::AddaR ? AOp::ADD : AOp::SUB, Sz::L, regAt(8 + d.rx), T9);
                return true;
            case Op::CmpaR:
                if (d.sub) movImm(a, T9, immA(s, it));
                else if (sz == 2) a.movsx(Sz::W, T9, regAt(d.ry));
                else ldR(a, T9, d.ry);
                ldA(a, T10, d.rx);
                arith(a, 4, true, false, false);
                return true;
            case Op::ExtW:
                a.movsx(Sz::B, T9, regAt(d.ry)); writeD(a, d.ry, 2, T9); moveFlags(a, 2, T9);
                return true;
            case Op::ExtL:
                a.movsx(d.size == 1 ? Sz::B : Sz::W, T9, regAt(d.ry)); stR(a, T9, d.ry); moveFlags(a, 4, T9);
                return true;
            case Op::SwapD:
                ldR(a, T9, d.ry); a.shiftRI(Sz::L, T9, 1, 16); stR(a, T9, d.ry); moveFlags(a, 4, T9);
                return true;
            case Op::ClrD:
                moveFlagsConst(a, sz, 0); writeDI(a, d.ry, sz, 0);
                return true;
            case Op::NegD:
                // 0 - dst: src = dst, dst = 0
                ldR(a, T9, d.ry); movImm(a, T10, 0);
                arith(a, sz, true, true, true); writeD(a, d.ry, sz, T11);
                return true;
            case Op::NotD:
                ldR(a, T9, d.ry); a.notR(Sz::L, T9); moveFlags(a, sz, T9); writeD(a, d.ry, sz, T9);
                return true;
            case Op::ExgDD: case Op::ExgAA: case Op::ExgDA: {
                const unsigned y = d.op == Op::ExgDD ? d.ry : 8u + d.ry;
                const unsigned x = d.op == Op::ExgAA ? 8u + d.rx : d.rx;
                ldR(a, T9, y); ldR(a, T10, x); stR(a, T10, y); stR(a, T9, x);
                return true;
            }
            case Op::LeaAi:
                ldA(a, T9, d.ry); stA(a, T9, d.rx);
                return true;
            case Op::LeaDi:
                ldA(a, T9, d.ry); a.aluRI(AOp::ADD, Sz::L, T9, int32_t(int16_t(word(s, it.firstExt))));
                stA(a, T9, d.rx);
                return true;
            case Op::Nop:
                return true;
            case Op::MoveSrD: {
                // getSR(): T1 T0 (clear in a run) S M, the IPL mask, then the CCR
                auto orBit = [&](uint32_t off, unsigned sh) {
                    a.movzx(Sz::B, T10, cpuAt(off));
                    if (sh) a.shiftRI(Sz::L, T10, 4, uint8_t(sh));
                    a.aluRR(AOp::OR, Sz::L, T9, T10);
                };
                a.movzx(Sz::B, T9, cpuAt(L_.srC));
                orBit(L_.srV, 1); orBit(L_.srZ, 2); orBit(L_.srN, 3); orBit(L_.srX, 4);
                orBit(L_.srIpl, 8); orBit(L_.srM, 12); orBit(L_.srS, 13);
                writeD(a, d.ry, 2, T9);
                return true;
            }
            case Op::ShiftD:
                if (shiftInline(a, it)) return true;
                // ROXL and ROXR by a count in Dx: shiftD(), direct040's own, out
                // of line; its cycles (dynamic) into budget.accumulated
                cpuArg(a);
                a.movRI(XReg::RSI, it.op);
                callAbs(a, reinterpret_cast<uint64_t>(&shiftHelper));
                a.movRR(Sz::L, XReg::RAX, XReg::RAX);   // an int's upper half is not the callee's to clear
                a.aluRR(AOp::ADD, Sz::Q, kSum, XReg::RAX);
                return true;
            case Op::BitFieldD:
                // bitfieldD(), direct040's own, out of line (the extension
                // word from the snapshot); its cycles into budget.accumulated
                cpuArg(a);
                a.movRI(XReg::RSI, uint32_t(it.op) << 16 | word(s, it.firstExt));
                callAbs(a, reinterpret_cast<uint64_t>(&bitfieldHelper));
                a.movRR(Sz::L, XReg::RAX, XReg::RAX);
                a.aluRR(AOp::ADD, Sz::Q, kSum, XReg::RAX);
                if (v_.on) v_.owed -= int(narrow_);
                else if (!G::kICache) a.aluRR(AOp::SUB, Sz::Q, kSum, kPen);   // its last prefetch's narrow-port penalty is not charged (runBitField)
                return true;
            case Op::LeaG:
                formEa(a, s, d.mode, d.an, it.firstExt, 4, T11);
                stA(a, T11, d.rx);
                return true;
            case Op::ImmD: {
                uint32_t imm = word(s, it.firstExt);
                if (sz == 4) imm = imm << 16 | word(s, it.firstExt + 1);
                ldR(a, T10, d.ry);
                movImm(a, T9, imm);
                switch (d.sub) {
                    case 0: a.aluRR(AOp::OR, Sz::L, T9, T10); moveFlags(a, sz, T9); writeD(a, d.ry, sz, T9); return true;
                    case 1: a.aluRR(AOp::AND, Sz::L, T9, T10); moveFlags(a, sz, T9); writeD(a, d.ry, sz, T9); return true;
                    case 2: arith(a, sz, true, true, true); writeD(a, d.ry, sz, T11); return true;
                    case 3: arith(a, sz, false, true, true); writeD(a, d.ry, sz, T11); return true;
                    case 5: a.aluRR(AOp::XOR, Sz::L, T9, T10); moveFlags(a, sz, T9); writeD(a, d.ry, sz, T9); return true;
                    case 6: arith(a, sz, true, false, false); return true;
                    default: return false;
                }
            }
            case Op::MoveImm: {
                uint32_t v = word(s, it.firstExt);
                if (sz == 4) v = v << 16 | word(s, it.firstExt + 1);
                v &= sz == 1 ? 0xFFu : sz == 2 ? 0xFFFFu : 0xFFFFFFFFu;
                if (d.sub == 1) {
                    a.movMI(Sz::L, regAt(8 + d.rx), int32_t(sz == 2 ? uint32_t(int32_t(int16_t(v))) : v));
                } else {
                    moveFlagsConst(a, sz, v); writeDI(a, d.rx, sz, v);
                }
                return true;
            }
            case Op::SccD: {
                Label& yes = *a.fresh();
                Label& done = *a.fresh();
                cond(a, d.imm, yes);
                writeDI(a, d.ry, 1, 0); a.jmp(done);
                a.bind(yes); writeDI(a, d.ry, 1, 0xFF);
                a.bind(done);
                return true;
            }
            case Op::BitImD: case Op::BitDD: {
                // bit &= 31; z = !(v >> bit & 1); CHG/CLR/SET write Dn
                if (d.op == Op::BitImD) a.movRI(XReg::RCX, word(s, it.firstExt) & 31u);
                else { ldR(a, XReg::RCX, d.rx); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 31); }
                ldR(a, T9, d.ry);
                a.movRR(Sz::L, T11, T9); a.shiftRCl(Sz::L, T11, 5);
                a.aluRI(AOp::AND, Sz::L, T11, 1); a.aluRI(AOp::XOR, Sz::L, T11, 1);   // z
                flagZ(a, T11);
                if (d.sub) {
                    a.movRI(T12, 1); a.shiftRCl(Sz::L, T12, 4);   // 1 << bit
                    if (d.sub == 1) a.aluRR(AOp::XOR, Sz::L, T9, T12);
                    else if (d.sub == 2) { a.notR(Sz::L, T12); a.aluRR(AOp::AND, Sz::L, T9, T12); }
                    else a.aluRR(AOp::OR, Sz::L, T9, T12);
                    stR(a, T9, d.ry);
                }
                return true;
            }
            default:
                return false;
        }
    }

    // The address a native mode forms (computeEA<C68020>), into esi; no
    // side effect. (An)+ and -(An) move the register after the probe.
    // Its extension words start after the immediate's (BTST #n, CMPI).
    void eaInto(Asm& a, const Run& s, const Item& it, uint32_t step) const {
        formEa(a, s, it.d.mode, it.d.an, it.firstExt + immWords(it.d), step, kAddr);
    }
    // computeEA<C68020> of ea code `mode` (register `an`, extension words
    // from word e of the run) into rd; the PC-relative base is the
    // extension word's address. Indexed: the brief format (compileRun
    // proved it), base + d8 + Xn.size << scale. Temporaries r8d, r9d.
    void formEa(Asm& a, const Run& s, uint8_t mode, uint8_t an, unsigned e, uint32_t step, XReg rd) const {
        const uint32_t extAt = s.base + 2u * e;
        switch (mode) {
            case 2: case 3: ldA(a, rd, an); break;
            case 4: ldA(a, rd, an); a.aluRI(AOp::SUB, Sz::L, rd, int32_t(step)); break;
            case 5: ldA(a, rd, an); a.aluRI(AOp::ADD, Sz::L, rd, int32_t(int16_t(word(s, e)))); break;
            case 7: a.movRI(rd, uint32_t(int32_t(int16_t(word(s, e))))); break;
            case 8: a.movRI(rd, uint32_t(word(s, e)) << 16 | word(s, e + 1)); break;
            case 9: a.movRI(rd, extAt + uint32_t(int32_t(int16_t(word(s, e))))); break;
            default: {   // 6, 10
                const uint16_t ext = word(s, e);
                if (!(ext & 0x800)) a.movsx(Sz::W, T9, regAt(ext >> 12)); else ldR(a, T9, ext >> 12);
                if (const unsigned sc = (ext >> 9) & 3) a.shiftRI(Sz::L, T9, 4, uint8_t(sc));
                const uint32_t d8 = uint32_t(int32_t(int8_t(ext & 0xFF)));
                if (mode == 6) { a.aluRM(AOp::ADD, Sz::L, T9, regAt(8 + an)); a.aluRI(AOp::ADD, Sz::L, T9, int32_t(d8)); }
                else { a.movRI(T10, extAt + d8); a.aluRR(AOp::ADD, Sz::L, T9, T10); }
                a.movRR(Sz::L, rd, T9);
                break;
            }
        }
    }
    static unsigned immWords(const DirectInstr& d) {
        if (d.op == Op::MovemLoad || d.op == Op::MovemStore) return 1u;   // the register mask
        return d.op == Op::BtstImM ? 1u : d.op == Op::CmpiM ? (d.size == 4 ? 2u : 1u) : 0u;
    }
    void stepAn(Asm& a, const DirectInstr& d, uint32_t step) const {
        if (d.mode != 3 && d.mode != 4) return;
        a.aluMI(d.mode == 3 ? AOp::ADD : AOp::SUB, Sz::L, regAt(8 + d.an), int32_t(step));
    }
    // The probe of [esi, esi + span), rax its host byte, else to refuseL
    // with nothing changed. The TLB, inline: an even address (above a
    // byte) on an entry of its page that is also its last byte's page (the
    // entry of a page holds that page alone, so an operand that crosses
    // into the next finds another tag). Else the out-of-line probe `helper`
    // (rdi the CpuSeam, esi the address, edx the span, ecx the write bit),
    // which fills the TLB. The access's `cycles` data cycles are counted
    // for the exits (dataCycles()). Clobbers every caller-saved register
    // (the call), keeps esi on the inline path only.
    void probeInto(Asm& a, unsigned span, bool write, unsigned cycles, uint64_t helper, Label& refuseL) const {
        Label& miss = *a.fresh();
        Label& hit = *a.fresh();
        if (span > 1) {
            a.testRI(Sz::L, kAddr, 1); a.jcc(Cc::NE, miss);
            a.leaRM(XReg::RAX, x64::mem(kAddr, int32_t(span - 1)));
        } else {
            a.movRR(Sz::L, XReg::RAX, kAddr);
        }
        a.shiftRI(Sz::L, XReg::RAX, 5, 12);   // the page of its last byte
        a.movRR(Sz::L, XReg::RDX, kAddr); a.shiftRI(Sz::L, XReg::RDX, 5, 8);
        a.aluRI(AOp::AND, Sz::L, XReg::RDX, int32_t((kTlb - 1) << 4));   // its page's entry, times 16
        a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(write ? &tlb_.w[0] : &tlb_.r[0]));
        a.aluRR(AOp::ADD, Sz::Q, XReg::RCX, XReg::RDX);
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RCX, 0)); a.jcc(Cc::NE, miss);
        a.movRM(Sz::Q, XReg::RAX, x64::mem(XReg::RCX, 8));
        a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, kAddr);   // esi's upper half is clear (a 32-bit result)
        // The out-of-line probe: after the run's stubs (emitCold()), off
        // the lines the hits run through
        cold_.push_back(ColdProbe{&miss, &hit, &refuseL, span, write, helper});
        a.bind(hit);
        dataCycles(a, cycles);
    }
    struct ColdProbe { Label* miss; Label* hit; Label* refuse; unsigned span; bool write; uint64_t helper; };
    mutable std::vector<ColdProbe> cold_;
    void emitCold(Asm& a, const ColdProbe& c) const {
        a.bind(*c.miss);
        cpuArg(a);
        a.movRI(XReg::RDX, c.span);
        a.movRI(XReg::RCX, c.write ? 1u : 0u);
        callAbs(a, c.helper);
        a.testRR(Sz::Q, XReg::RAX, XReg::RAX);
        a.jcc(Cc::E, *c.refuse);
        a.jmp(*c.hit);
    }
    // Both words at the target in `w` come from the fetch window, or the
    // window goes there (the AArch64 emitter's comment). ecx, edx; rax and
    // `w` are kept
    struct ColdNear { Label* miss; Label* hit; Label* refuse; XReg w; };
    mutable std::vector<ColdNear> coldNear_;
    void nearTo(Asm& a, XReg w, Label& refuse) const {
        const ColdNear c{a.fresh(), a.fresh(), &refuse, w};
        a.movRR(Sz::L, XReg::RDX, w); a.aluRM(AOp::SUB, Sz::L, XReg::RDX, cpuAt(L_.fwBase));
        a.aluRM(AOp::CMP, Sz::L, XReg::RDX, cpuAt(L_.fwLimit)); a.jcc(Cc::AE, *c.miss);
        a.aluRI(AOp::ADD, Sz::L, XReg::RDX, 2);
        a.aluRM(AOp::CMP, Sz::L, XReg::RDX, cpuAt(L_.fwLimit)); a.jcc(Cc::AE, *c.miss);
        a.bind(*c.hit);
        coldNear_.push_back(c);
    }
    void emitNear(Asm& a) const {
        for (const ColdNear& c : coldNear_) {
            a.bind(*c.miss);
            a.movMR(Sz::Q, x64::mem(XReg::RSP, kXPosts), XReg::RAX);
            a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), c.w);
            a.movRR(Sz::L, XReg::RSI, c.w);
            cpuArg(a);
            callAbs(a, reinterpret_cast<uint64_t>(&windowTo));
            a.movRR(Sz::Q, XReg::RCX, XReg::RAX);
            a.movRM(Sz::Q, XReg::RAX, x64::mem(XReg::RSP, kXPosts));
            a.movRM(Sz::L, c.w, x64::mem(XReg::RSP, kXTarget));
            a.testRR(Sz::Q, XReg::RCX, XReg::RCX); a.jcc(Cc::NE, *c.hit);
            a.jmp(*c.refuse);
        }
        coldNear_.clear();
    }
    // `n` data cycles (pomDirectDataCycle()): each steps the data ATC's
    // replacement counter when the MMU is on, and nothing reads the
    // counter inside a run, so they are counted here and the exit adds
    // them (PostRec::cumD, as the instruction ATC's cumF). No code.
    mutable unsigned dcyc_ = 0;
    void dataCycles(Asm&, unsigned n) const { dcyc_ += n; }
    // A byte-swapped load of `size` bytes at [xn + off] into rt
    static void loadBE(Asm& a, XReg rt, XReg xn, int32_t off, int size) {
        if (size == 4) { a.movRM(Sz::L, rt, x64::mem(xn, off)); a.bswap(rt); }
        else if (size == 2) { a.movzx(Sz::W, rt, x64::mem(xn, off)); a.rolR16(rt, 8); }
        else a.movzx(Sz::B, rt, x64::mem(xn, off));
    }
    // A byte-swapped store of v's `size` bytes at [xn + off] (r9d scratch)
    static void storeBE(Asm& a, XReg v, XReg xn, int32_t off, int size) {
        if (size == 4) { a.movRR(Sz::L, T10, v); a.bswap(T10); a.movMR(Sz::L, x64::mem(xn, off), T10); }
        else if (size == 2) { a.movRR(Sz::L, T10, v); a.rolR16(T10, 8); a.movMR(Sz::W, x64::mem(xn, off), T10); }
        else a.movMR(Sz::B, x64::mem(xn, off), v);
    }
    // A store of [rax, rax + span) into the run's own words goes to `to`
    // (the refusal: direct040 makes the store and the fetches after it):
    // rax + span - 1 - rbp < 2 * words + span - 1, unsigned
    static void smcCheck(Asm& a, const Run& s, unsigned span, Label& to) {
        a.leaRM(XReg::RCX, x64::mem(XReg::RAX, int32_t(span - 1)));
        a.aluRR(AOp::SUB, Sz::Q, XReg::RCX, kHost);
        a.aluRI(AOp::CMP, Sz::Q, XReg::RCX, int32_t(2u * s.words + span - 1));
        a.jcc(Cc::B, to);
    }

    // MOVE <mem>,<mem> (runMoveMM's Plain path): both accesses proved
    // before any change, the source's host byte kept in the frame's
    // scratch slot across the destination's probe; then the source's An,
    // the read, the destination as execMove2..5, 7, 8 write it after a
    // memory source.
    bool moveMMBody(Asm& a, const Run& s, const Item& it, Label& refuseL) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        const uint32_t sstep = (d.an == 7 && sz == 1) ? 2u : uint32_t(sz);
        const uint32_t dstep = (d.dr == 7 && sz == 1) ? 2u : uint32_t(sz);
        // Both probes without their data cycle, which come once both are
        // proved: a destination refused after the source's step would
        // leave the counter moved by an instruction that did not run
        eaInto(a, s, it, sstep);
        probeInto(a, unsigned(sz), false, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        a.movMR(Sz::Q, x64::mem(XReg::RSP, kXScratch), XReg::RAX);
        // The destination's address: from An as the source's (An)+ or -(An) left it
        const unsigned e = it.firstExt + unsigned(eaExt(d.mode));
        formEa(a, s, d.dm, d.dr, e, dstep, kAddr);
        if (d.dm >= 2 && d.dm <= 6 && d.dr == d.an) {   // An + a constant (+ an index other than An)
            if (d.mode == 3) a.aluRI(AOp::ADD, Sz::L, kAddr, int32_t(sstep));
            if (d.mode == 4) a.aluRI(AOp::SUB, Sz::L, kAddr, int32_t(sstep));
        }
        probeInto(a, unsigned(sz), true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        smcCheck(a, s, unsigned(sz), refuseL);
        dataCycles(a, 2);
        a.movRM(Sz::Q, XReg::RDX, x64::mem(XReg::RSP, kXScratch));
        loadBE(a, T9, XReg::RDX, 0, sz);
        stepAn(a, d, sstep);
        // writeBuffer: the operand's (its high word for a long), the low
        // word for -(An); abs.L's path sets none
        if (d.dm != 8) {
            a.movRR(Sz::L, T10, T9);
            if (sz == 4 && d.dm != 4) a.shiftRI(Sz::L, T10, 5, 16);
            stF(a, T10, L_.writeBuffer, 2);
        }
        if (d.dm == 3 || d.dm == 4)
            a.aluMI(d.dm == 3 ? AOp::ADD : AOp::SUB, Sz::L, regAt(8 + d.dr), int32_t(dstep));
        storeBE(a, T9, XReg::RAX, 0, sz);
        moveFlags(a, sz, T9);
        return true;
    }

    // MOVEM (runMovem): the whole span proved at once, inside one page;
    // a data cycle per register, and one more for a load (.L's
    // read-ahead, .W's word too many). Loads: (An)+ written after the
    // loop from the address formed before it; stores to -(An) go from A7
    // down to D0 (An itself stored as its initial value minus the size),
    // then An; the others go from D0 up.
    bool movemBody(Asm& a, const Run& s, const Item& it, Label& refuseL) const {
        const DirectInstr& d = it.d;
        const uint32_t size = d.size;
        const bool isLoad = d.op == Op::MovemLoad;
        const uint16_t mask = word(s, it.firstExt);
        const uint32_t n = uint32_t(std::popcount(mask));
        const uint32_t span = n * size + (isLoad && size == 2 ? 2 : 0);
        if (!span || span > 4096) return false;
        if (d.mode == 4) { ldA(a, kAddr, d.an); a.aluRI(AOp::SUB, Sz::L, kAddr, int32_t(n * size)); }
        else eaInto(a, s, it, size);
        probeInto(a, span < 2 ? 2 : span, !isLoad, isLoad ? n + 1 : 0,
                  reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        if (!isLoad) { smcCheck(a, s, span, refuseL); dataCycles(a, n); }
        if (isLoad) {
            if (d.mode == 3) { ldA(a, T11, d.an); a.aluRI(AOp::ADD, Sz::L, T11, int32_t(n * size)); }
            int32_t off = 0;
            for (unsigned i = 0; i < 16; i++) {
                if (!(mask & (1u << i))) continue;
                loadBE(a, T9, XReg::RAX, off, int(size));
                if (size == 2) a.movsxRR(Sz::W, T9, T9);
                stR(a, T9, i);
                off += int32_t(size);
            }
            if (d.mode == 3) stA(a, T11, d.an);
            return true;
        }
        if (d.mode == 4) {
            int32_t at = int32_t(n * size);
            for (int i = 15; i >= 0; i--) {
                if (!(mask & (0x8000u >> i))) continue;
                at -= int32_t(size);
                ldR(a, T9, unsigned(i));
                if (unsigned(i) == 8u + d.an) a.aluRI(AOp::SUB, Sz::L, T9, int32_t(size));
                storeBE(a, T9, XReg::RAX, at, int(size));
            }
            a.aluMI(AOp::SUB, Sz::L, regAt(8 + d.an), int32_t(n * size));
        } else {
            int32_t off = 0;
            for (unsigned i = 0; i < 16; i++) {
                if (!(mask & (1u << i))) continue;
                ldR(a, T9, i);
                storeBE(a, T9, XReg::RAX, off, int(size));
                off += int32_t(size);
            }
        }
        return true;
    }

    // MOVE16 (Ax)+,(Ay)+ (runMove16): both lines proved without effect (the
    // source's host byte in the frame's scratch slot), a store into the
    // run's words refused, then the eight data cycles, the line, the
    // registers
    bool move16Body(Asm& a, const Run& s, const Item& it, Label& refuseL) const {
        const unsigned ax = it.d.ry, ay = (word(s, it.firstExt) >> 12) & 7;
        ldA(a, kAddr, ax); a.aluRI(AOp::AND, Sz::L, kAddr, ~15);
        probeInto(a, 16, false, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        a.movMR(Sz::Q, x64::mem(XReg::RSP, kXScratch), XReg::RAX);
        ldA(a, kAddr, ay); a.aluRI(AOp::AND, Sz::L, kAddr, ~15);
        probeInto(a, 16, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        smcCheck(a, s, 16, refuseL);
        dataCycles(a, 8);
        a.movRM(Sz::Q, XReg::RDX, x64::mem(XReg::RSP, kXScratch));
        a.movRM(Sz::Q, T9, x64::mem(XReg::RDX, 0)); a.movRM(Sz::Q, T10, x64::mem(XReg::RDX, 8));
        a.movMR(Sz::Q, x64::mem(XReg::RAX, 0), T9); a.movMR(Sz::Q, x64::mem(XReg::RAX, 8), T10);
        if (ax != ay) a.aluMI(AOp::ADD, Sz::L, regAt(8 + ax), 16);
        a.aluMI(AOp::ADD, Sz::L, regAt(8 + ay), 16);
        return true;
    }
    // PEA, LINK.W, UNLK (runControl's PEA, runStack's LINK and UNLK): the
    // one long word on the stack, proved before any change
    bool stackBody(Asm& a, const Run& s, const Item& it, Label& refuseL) const {
        const DirectInstr& d = it.d;
        if (d.op == Op::Unlk) {
            // sp = An, the read at it, An = the long word, sp += 4 unless An is A7
            ldA(a, kAddr, d.ry);
            probeInto(a, 4, false, 1, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
            loadBE(a, T9, XReg::RAX, 0, 4);
            ldA(a, T10, d.ry);
            if (d.ry != 7) a.aluRI(AOp::ADD, Sz::L, T10, 4);
            stA(a, T10, 7);
            stA(a, T9, d.ry);
            return true;
        }
        ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4);
        probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
        smcCheck(a, s, 4, refuseL);
        dataCycles(a, 1);
        if (d.op == Op::Pea) {
            formEa(a, s, d.mode, d.an, it.firstExt, 4, T11);
            a.aluMI(AOp::SUB, Sz::L, regAt(15), 4);
            storeBE(a, T11, XReg::RAX, 0, 4);
            return true;
        }
        // LINK.W An,#d: push An (A7 - 4 for A7 on the 68040), An = the new
        // sp, sp += d
        ldA(a, T11, d.ry);
        if (d.ry == 7) a.aluRI(AOp::SUB, Sz::L, T11, 4);
        storeBE(a, T11, XReg::RAX, 0, 4);
        ldA(a, T9, 7); a.aluRI(AOp::SUB, Sz::L, T9, 4);
        stA(a, T9, d.ry);
        a.aluRI(AOp::ADD, Sz::L, T9, int32_t(int16_t(word(s, it.firstExt))));
        stA(a, T9, 7);
        return true;
    }

    // runLoad and runStore on their window path (Plain), the probe a call.
    // Every refusal is decided before the first change.
    bool memBody(Asm& a, const Run& s, const Item& it, Label& refuseL) const {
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
        if (d.op == Op::ClrM) {
            // An, the flags, writeBuffer = 0, the write
            stepAn(a, d, step);
            moveFlagsConst(a, sz, 0);
            stFI(a, L_.writeBuffer, 2, 0);
            a.movMI(szOf(sz), x64::mem(XReg::RAX, 0), 0);
            return true;
        }
        if (d.op == Op::Rmw) {
            // the read, An, the operation on the operand's bytes, writeBuffer
            // (the logical ones), the write
            stepAn(a, d, step);
            loadBE(a, T10, XReg::RAX, 0, sz);
            ldR(a, T9, d.rx);
            switch (d.sub) {
                case 0: arith(a, sz, false, true, true); break;
                case 1: arith(a, sz, true, true, true); break;
                default:
                    a.movRR(Sz::L, T11, T9);
                    a.aluRR(d.sub == 2 ? AOp::AND : d.sub == 3 ? AOp::OR : AOp::XOR, Sz::L, T11, T10);
                    moveFlags(a, sz, T11);
                    break;
            }
            if (d.sub >= 2) {
                if (sz == 4) { a.movRR(Sz::L, T12, T11); a.shiftRI(Sz::L, T12, 5, 16); }
                else if (sz == 1) a.movzxRR(Sz::B, T12, T11);
                else a.movRR(Sz::L, T12, T11);
                stF(a, T12, L_.writeBuffer, 2);
            }
            storeBE(a, T11, XReg::RAX, 0, sz);
            return true;
        }
        if (d.op == Op::StMove) {
            ldR(a, T9, d.ry);
            storeBE(a, T9, XReg::RAX, 0, sz);
            // writeBuffer: the operand's word (-(An): its low word), the high one of a long
            // (of the operand: a byte's upper bits are zero)
            if (sz == 4 && d.mode != 4) { a.movRR(Sz::L, T10, T9); a.shiftRI(Sz::L, T10, 5, 16); }
            else if (sz == 1) a.movzxRR(Sz::B, T10, T9);
            else a.movRR(Sz::L, T10, T9);
            stF(a, T10, L_.writeBuffer, 2);
            stepAn(a, d, step);
            moveFlags(a, sz, T9);
            return true;
        }
        loadBE(a, T9, XReg::RAX, 0, sz);
        return loadBody(a, s, it, step);
    }
    // The operand in T9 (memBody(); 68030: from the data cache): its An, then
    // the operation
    bool loadBody(Asm& a, const Run& s, const Item& it, uint32_t step) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        stepAn(a, d, step);
        switch (d.op) {
            case Op::LdMove: moveFlags(a, sz, T9); writeD(a, d.rx, sz, T9); return true;
            case Op::LdMovea: if (sz == 2) a.movsxRR(Sz::W, T9, T9); stA(a, T9, d.rx); return true;
            case Op::LdTst: moveFlags(a, sz, T9); return true;
            case Op::LdCmp: ldR(a, T10, d.rx); arith(a, sz, true, false, false); return true;
            case Op::LdAdd: case Op::LdSub:
                ldR(a, T10, d.rx); arith(a, sz, d.op == Op::LdSub, true, true); writeD(a, d.rx, sz, T11);
                return true;
            case Op::LdAnd: case Op::LdOr:
                a.aluRM(d.op == Op::LdAnd ? AOp::AND : AOp::OR, Sz::L, T9, regAt(d.rx));
                moveFlags(a, sz, T9); writeD(a, d.rx, sz, T9);
                return true;
            case Op::CmpaM:
                if (sz == 2) a.movsxRR(Sz::W, T9, T9);
                ldA(a, T10, d.rx); arith(a, 4, true, false, false);
                return true;
            case Op::CmpiM: {
                // cmp<S>(imm, operand): the operand minus the immediate
                uint32_t imm = word(s, it.firstExt);
                if (sz == 4) imm = imm << 16 | word(s, it.firstExt + 1);
                a.movRR(Sz::L, T10, T9); a.movRI(T9, imm);
                arith(a, sz, true, false, false);
                return true;
            }
            case Op::BtstImM: case Op::BtstDnM:
                // Z = !(operand >> (bit & 7) & 1); the other flags kept
                if (d.op == Op::BtstImM) a.movRI(XReg::RCX, word(s, it.firstExt) & 7u);
                else { ldR(a, XReg::RCX, d.rx); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 7); }
                a.shiftRCl(Sz::L, T9, 5);
                a.aluRI(AOp::AND, Sz::L, T9, 1); a.aluRI(AOp::XOR, Sz::L, T9, 1);
                flagZ(a, T9);
                return true;
            default:
                return false;
        }
    }

    // A stub: the label a branch takes, what it does there, and its post
    // (`resume`: where the run goes on after the deadline handler)
    // (`live`: what it owes; `cross`: the instruction of the exact copy it
    // goes to instead)
    struct XStub { Label* label = nullptr; StubKind kind{}; Post post{}; Label* resume = nullptr; Live live{}; Label* cross = nullptr; };

    // The charge of `cycles` plus the narrow-port penalty of `f` words.
    // pomDirectCharge()'s fast path gives budget.accumulated's even part to
    // the clock, so with c0 the clock at entry and s = clock +
    // budget.accumulated, a fast charge is s += cycles and leaves
    //   budget.accumulated = (s ^ c0) & 1, clock = s - budget.accumulated
    // (the clock keeps its parity). r15 holds s; the exits store the two
    // (storeBudget()). Every charge of a run is the fast path once
    // budget.accumulated is 0 or 1 at entry, since an instruction costs 2
    // cycles at least (emit() refuses to compile one that does not); an
    // entry in debt (negative) is the limit stub's (debtTail).
    // clock >= the lower of the deadline and the slice's end is s >= r14,
    // that limit raised to the clock's parity (the prologue's): the stub
    // finds which of the two was reached.
    // The fast copy's segment has passed the limit's test: counted, for the
    // segment's end.
    void charge(Asm& a, std::vector<XStub>& stubs, unsigned cycles, unsigned f, const Post& post) const {
        if (v_.on) {
            if (direct_) { direct_ = false; v_.kind = Live::None; v_.zMem = v_.maybe = false; }   // (nothing held is left)
            v_.owed += int(cycles + f * narrow_);
            if (post.pen && post.penConst) v_.owed += post.penK;
            else if (G::kICache && post.pen) a.aluRR(AOp::ADD, Sz::Q, kSum, kPen);
            return;
        }
        if constexpr (G::kICache) f = post.pen ? 1 : 0;   // r13: what its misses cost
        const unsigned sc = f >= 4 ? 4 : f >= 2 ? 2 : f;
        if (sc) a.leaIdx(kSum, kSum, kPen, int(sc), int32_t(cycles));
        else if (cycles) a.aluRI(AOp::ADD, Sz::Q, kSum, int32_t(cycles));
        for (unsigned i = sc; i < f; i++) a.aluRR(AOp::ADD, Sz::Q, kSum, kPen);
        XStub limitS{a.fresh(), StubKind::Limit, post};
        a.aluRR(AOp::CMP, Sz::Q, kSum, kLimit);
        a.jcc(Cc::GE, *limitS.label);
        if constexpr (kChain) a.bind(*(limitS.resume = a.fresh()));
        stubs.push_back(limitS);
    }

    // ── 68040: from run to run (kChain; the AArch64 emitter's comments) ──
    void linkIn040(Asm& a, const Run& s, Label& body, Label& no) const {
        entryAt_ = a.size();
        a.movRI(XReg::RAX, s.base);
        a.aluRM(AOp::SUB, Sz::L, XReg::RAX, cpuAt(L_.fwBase));
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, cpuAt(L_.fwLimit)); a.jcc(Cc::AE, no);
        a.leaRM(XReg::RDX, x64::mem(XReg::RAX, int32_t(2 * (unsigned(s.words) - 1))));
        a.aluRM(AOp::CMP, Sz::L, XReg::RDX, cpuAt(L_.fwLimit)); a.jcc(Cc::AE, no);
        a.aluRM(AOp::ADD, Sz::Q, XReg::RAX, cpuAt(L_.fwHost));
        const unsigned size = 2 * unsigned(s.words);
        unsigned o = 0;
        auto host = [&](unsigned bytes) { uint64_t v = 0; std::memcpy(&v, s.bytes + o, bytes); return v; };
        for (; o + 8 <= size; o += 8) {
            a.movRI64(XReg::RDX, host(8));
            a.aluRM(AOp::CMP, Sz::Q, XReg::RDX, x64::mem(XReg::RAX, int32_t(o))); a.jcc(Cc::NE, no);
        }
        if (o + 4 <= size) {
            a.aluMI(AOp::CMP, Sz::L, x64::mem(XReg::RAX, int32_t(o)), int32_t(uint32_t(host(4)))); a.jcc(Cc::NE, no);
            o += 4;
        }
        if (o + 2 <= size) {
            a.movzx(Sz::W, XReg::RDX, x64::mem(XReg::RAX, int32_t(o)));
            a.aluRI(AOp::CMP, Sz::L, XReg::RDX, int32_t(uint32_t(host(2)))); a.jcc(Cc::NE, no);
        }
        a.movRR(Sz::Q, kHost, XReg::RAX);
        a.aluRR(AOp::XOR, Sz::L, kIters, kIters);
        a.jmp(body);
    }
    // The exit of post `p` through its link, else past this code
    void follow040(Asm& a, const PostRec& p) const {
        Label& none = *a.fresh();
        if (p.words == 2) {
            a.movRM(Sz::L, XReg::RAX, x64::mem(XReg::RSP, kXTarget));
            a.movRI64(T12, reinterpret_cast<uint64_t>(jumps_.data()));
            a.movRR(Sz::L, XReg::RCX, XReg::RAX);
            a.shiftRI(Sz::L, XReg::RCX, 4, 4); a.aluRI(AOp::AND, Sz::L, XReg::RCX, int32_t((kJumps - 1) << 5));
            a.aluRR(AOp::ADD, Sz::Q, T12, XReg::RCX);
            a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(T12, offsetof(Jump, pc))); a.jcc(Cc::NE, none);
            a.movRM(Sz::Q, XReg::RCX, x64::mem(T12, offsetof(Jump, target)));   // (null: `pc` is odd)
        } else {
            a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(p.link));
            a.movRM(Sz::Q, XReg::RCX, x64::mem(XReg::RCX, offsetof(Link, target)));
            a.testRR(Sz::Q, XReg::RCX, XReg::RCX); a.jcc(Cc::E, none);
        }
        static_assert(offsetof(Chain, cumF) == offsetof(Chain, carry) + 4);
        a.movRI64(T9, reinterpret_cast<uint64_t>(&chain_));
        if (p.words == 2) a.movMR(Sz::Q, x64::mem(T9, offsetof(Chain, jump)), T12);
        a.movRI64(XReg::RAX, uint64_t(p.cumF) << 32 | p.count);
        if (p.loopLen) {
            a.movRI64(XReg::RDX, uint64_t(p.loopF) << 32 | p.loopLen); a.imulRR64(XReg::RDX, kIters);
            a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, XReg::RDX);
        }
        a.aluMR(AOp::ADD, Sz::Q, x64::mem(T9, offsetof(Chain, carry)), XReg::RAX);
        if (p.cumD || p.loopD) {
            a.movRI(XReg::RAX, p.cumD);
            if (p.loopD) {
                a.movRI(XReg::RDX, p.loopD); a.imulRR(XReg::RDX, kIters);
                a.aluRR(AOp::ADD, Sz::L, XReg::RAX, XReg::RDX);
            }
            a.aluMR(AOp::ADD, Sz::L, x64::mem(T9, offsetof(Chain, cumD)), XReg::RAX);
        }
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(&p));
        a.movMR(Sz::Q, x64::mem(T9, offsetof(Chain, pend)), XReg::RAX);
        stFI(a, L_.prevPc0, 4, int32_t(p.pc0Done));
        a.jmpR(XReg::RCX);
        a.bind(none);
    }

    // ── What every run shares ───────────────────────────────────────────
    // The prologue and the exit tails are the same bytes whatever the run:
    // emitted once a code buffer (commons(), again after dropAll()), they
    // stay in the instruction cache while the runs go through it. A run is
    // entered through `enter` (rdi the CpuSeam, rsi the run's code) and
    // leaves through `limit` (a charge reached r14), `exit` (a plain exit)
    // — esi the post's index, r8 the run's posts — or `ret0` (nothing
    // retired).
    struct Commons { const uint8_t* enter = nullptr; const uint8_t* limit = nullptr; const uint8_t* exit = nullptr; const uint8_t* ret0 = nullptr; };
    Commons cm_;
    bool cmReady_ = false;
    // (`page`: the 68030's, the host bytes of the run's)
#if defined(POM68K_JIT_WIN64_PROBE)
    using Enter = int (__attribute__((ms_abi)) *)(CpuSeam*, void*, const uint8_t* page);
#else
    using Enter = int (*)(CpuSeam*, void*, const uint8_t* page);
#endif
    Enter enter_ = nullptr;
    void commonsDropped() { cmReady_ = false; enter_ = nullptr; cm_ = {}; }
    // A run's code exists only in a buffer whose commons are placed (the
    // two are dropped together, dropAll()): enter_ is never null where a
    // run is entered, and a run is never called without it (no frame)
    POM_DIRECT_INLINE int enterRun(CpuSeam& cpu, const RunRec& r) const {
        return enter_(&cpu, reinterpret_cast<void*>(r.code), nullptr);
    }
    bool commons() {
        if (cmReady_) return true;
        if (asmBuf_.size() < kAsmBytes) asmBuf_.resize(kAsmBytes);
        auto ap = std::make_unique<Asm>(asmBuf_.data(), asmBuf_.size());
        Asm& a = *ap;
        Label& limitL = *a.fresh();
        Label& exitL = *a.fresh();
        Label& dueL = *a.fresh();
        Label& debtL = *a.fresh();
        Label& exitStored = *a.fresh();
        Label& dueStored = *a.fresh();
        Label& ret0L = *a.fresh();
        // enter: called, rsp is 8 mod 16; the pushes and the frame leave it
        // 0 mod 16 at every call the run and the tails make (the
        // jumps between them push nothing). rsi is not touched before the jump.
        a.push(XReg::RBX); a.push(XReg::RBP); a.push(XReg::R12); a.push(XReg::R13);
        a.push(XReg::R14); a.push(XReg::R15);
        if constexpr (kWin64) {
            a.push(XReg::RDI); a.push(XReg::RSI);
            a.movRR(Sz::Q, XReg::RDI, XReg::RCX); a.movRR(Sz::Q, XReg::RSI, XReg::RDX); a.movRR(Sz::Q, XReg::RDX, XReg::R8);
        }
        a.aluRI(AOp::SUB, Sz::Q, XReg::RSP, kXFrame);
        a.leaRM(kCpu, x64::mem(XReg::RDI, bias()));
        Label& budgetL = *a.fresh();
        if constexpr (G::kICache) {
            a.movRR(Sz::Q, kHost, XReg::RDX);
        } else {
            a.aluRR(AOp::XOR, Sz::L, kIters, kIters);
            a.movzx(Sz::B, kPen, cpuAt(L_.fwNarrow)); a.shiftRI(Sz::L, kPen, 4, 2);
        }
        // r15 = clock + budget.accumulated, r14 the limit (charge()). The
        // deadline and the slice's end do not move inside a run (a device
        // runs only from the deadline's exit). In debt, a limit every sum
        // reaches: the first charge goes to its stub. (68030: read again
        // when the code goes on after an exit.)
        a.bind(budgetL);
        ldF(a, kSum, L_.clock, 8);
        a.movMR(Sz::Q, x64::mem(XReg::RSP, kXClock0), kSum);
        ldF(a, XReg::RAX, L_.batchDeadline, 8);
        a.movRM(Sz::Q, kLimit, x64::mem(XReg::RAX, 0));
        a.aluRM(AOp::CMP, Sz::Q, kLimit, cpuAt(L_.target));
        a.cmovccRM(Cc::G, Sz::Q, kLimit, cpuAt(L_.target));
        a.movRR(Sz::L, XReg::RAX, kLimit); a.aluRR(AOp::XOR, Sz::L, XReg::RAX, kSum);
        a.aluRI(AOp::AND, Sz::L, XReg::RAX, 1);
        a.aluRR(AOp::ADD, Sz::Q, kLimit, XReg::RAX);
        ldF(a, XReg::RAX, L_.accumulated, 4); a.movsxd(XReg::RAX, XReg::RAX);
        a.aluRR(AOp::ADD, Sz::Q, kSum, XReg::RAX);
        a.movMR(Sz::Q, x64::mem(XReg::RSP, kXSum0), kSum);
        {
            Label& ok = *a.fresh();
            a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::NS, ok);
            a.movRI64(kLimit, 0x8000000000000000ull);
            a.bind(ok);
        }
        a.jmpR(XReg::RSI);

        auto epilogue = [&] {
            a.aluRI(AOp::ADD, Sz::Q, XReg::RSP, kXFrame);
            if constexpr (kWin64) { a.pop(XReg::RSI); a.pop(XReg::RDI); }
            a.pop(XReg::R15); a.pop(XReg::R14); a.pop(XReg::R13); a.pop(XReg::R12);
            a.pop(XReg::RBP); a.pop(XReg::RBX);
            a.ret();
        };
        // The clock in rcx and budget.accumulated in eax, from r15 (charge())
        auto budgetOf = [&] {
            a.movRR(Sz::L, XReg::RAX, kSum);
            a.aluRM(AOp::XOR, Sz::L, XReg::RAX, x64::mem(XReg::RSP, kXClock0));
            a.aluRI(AOp::AND, Sz::L, XReg::RAX, 1);
            a.movRR(Sz::Q, XReg::RCX, kSum); a.aluRR(AOp::SUB, Sz::Q, XReg::RCX, XReg::RAX);
        };
        // ...stored, with budget.stalled as a fast charge leaves it (0)
        // when the run made one (the sum moved)
        auto storeBudget = [&] {
            Label& none = *a.fresh();
            budgetOf();
            stF(a, XReg::RAX, L_.accumulated, 4);
            stF(a, XReg::RCX, L_.clock, 8);
            a.aluRM(AOp::CMP, Sz::Q, kSum, x64::mem(XReg::RSP, kXSum0));
            a.jcc(Cc::E, none);
            stFI(a, L_.stalled, 4, 0);
            a.bind(none);
        };
        Label& goOnL = *a.fresh();
        auto callExit = [&](uint64_t fn, Label& stored, bool resumes) {
            storeBudget();
            a.bind(stored);
            cpuArg(a);
            a.movRR(Sz::L, XReg::RDX, kIters);
            if constexpr (G::kICache) a.movRR(Sz::L, XReg::RCX, kPen);
            else a.movRM(Sz::L, XReg::RCX, x64::mem(XReg::RSP, kXTarget));
            callAbs(a, fn);
            if (kChain && resumes) a.jmp(goOnL); else epilogue();
        };
        // The limit reached after a charge (esi its post): an entry in debt
        // (the sum at entry below the clock) first; else the deadline, as
        // pomDirectCharge() tests it, else the slice's end
        a.bind(limitL);
        a.movRM(Sz::Q, XReg::RAX, x64::mem(XReg::RSP, kXSum0));
        a.aluRM(AOp::CMP, Sz::Q, XReg::RAX, x64::mem(XReg::RSP, kXClock0));
        a.jcc(Cc::L, debtL);
        budgetOf();
        ldF(a, XReg::RAX, L_.batchDeadline, 8);
        a.aluRM(AOp::CMP, Sz::Q, XReg::RCX, x64::mem(XReg::RAX, 0));
        a.jcc(Cc::GE, dueL);
        a.bind(exitL);
        callExit(exitFn(false), exitStored, G::kICache);
        a.bind(dueL);
        callExit(exitFn(true), dueStored, true);
        // In debt, the run's first charge: the CPU's clock and budget are
        // still the entry's, and pomDirectCharge() (chargeDebt()) charges
        // the cycles since; the run ends after this instruction whatever
        // the charge left (a run goes on only out of debt)
        a.bind(debtL);
        a.movMR(Sz::L, x64::mem(XReg::RSP, kXIdx), XReg::RSI);
        a.movMR(Sz::Q, x64::mem(XReg::RSP, kXPosts), XReg::R8);
        cpuArg(a);
        a.movRR(Sz::Q, XReg::RSI, kSum);
        a.aluRM(AOp::SUB, Sz::Q, XReg::RSI, x64::mem(XReg::RSP, kXSum0));
        callAbs(a, reinterpret_cast<uint64_t>(&chargeDebt));
        a.movRM(Sz::L, XReg::RSI, x64::mem(XReg::RSP, kXIdx));
        a.movRM(Sz::Q, XReg::R8, x64::mem(XReg::RSP, kXPosts));
        if constexpr (kChain) movImm(a, XReg::R9, 0);   // (it ends here)
        a.aluRI(AOp::CMP, Sz::L, XReg::RAX, 2); a.jcc(Cc::E, dueStored);
        a.jmp(exitStored);
        if constexpr (kChain) {
            // Where the exit's function says: a run of the page it gives, or
            // the same one again (the only way on of the 68040's); the deadline, the clock and the budget read anew
            Label& home = *a.fresh();
            a.bind(goOnL);
            a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(&chain_));
            a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, home);
            a.movRR(Sz::Q, XReg::RSI, XReg::RAX);
            a.movRM(Sz::Q, kHost, x64::mem(XReg::RCX, offsetof(Chain, page)));
            if constexpr (!G::kICache) { a.movzx(Sz::B, kPen, cpuAt(L_.fwNarrow)); a.shiftRI(Sz::L, kPen, 4, 2); }
            a.jmp(budgetL);
            a.bind(home);
            a.movRM(Sz::L, XReg::RAX, x64::mem(XReg::RCX, offsetof(Chain, total)));
            epilogue();
        }
        // Nothing retired: what a run before it left, if there was one
        a.bind(ret0L);
        if constexpr (kChain) {
            Label& alone = *a.fresh();
            Label& pendL = *a.fresh();
            a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(&chain_));
            a.aluMI(AOp::CMP, Sz::L, x64::mem(XReg::RAX, offsetof(Chain, carry)), 0); a.jcc(Cc::E, alone);
            if constexpr (G::kICache) callExit(reinterpret_cast<uint64_t>(&leaveNone), pendL, true);
            else callExit(reinterpret_cast<uint64_t>(&exitNone), pendL, false);
            a.bind(alone);
        }
        a.aluRR(AOp::XOR, Sz::L, XReg::RAX, XReg::RAX);
        epilogue();
        if (!a.finish()) return false;
        if (buf_.used() + a.size() + 64 > codeBytes_ || !buf_.makeWritable()) return false;
        uint8_t* at = buf_.alloc(a.size(), 64);
        if (!at) { buf_.makeExecutable(); return false; }
        std::memcpy(at, asmBuf_.data(), a.size());
        if (!buf_.makeExecutable()) return false;
        cm_ = {at, at + limitL.bound, at + exitL.bound, at + ret0L.bound};
        enter_ = reinterpret_cast<Enter>(at);
        cmReady_ = true;
        cc_.commons++;
        if (afterDrop_) { cc_.commonsAfterDrop++; afterDrop_ = false; }
        return true;
    }

    // An auxiliary instruction (JitBackendNativeAux.inl): the result in rax
    void auxCall(Asm& a, const Item& it, uint64_t fn) const {
        cpuArg(a);
        a.movRI64(XReg::RSI, reinterpret_cast<uint64_t>(it.aux));
        a.movRR(Sz::Q, XReg::RDX, kHost);
        callAbs(a, fn);
    }
    static void auxRefused(Asm& a, Label& to) { a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, to); }
    // The AArch64 emitter's
    void fpGuard(Asm& a, Label& refuse) const {
        a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.fpcr + 1), 0); a.jcc(Cc::NE, refuse);
        a.aluMI(AOp::CMP, Sz::W, cpuAt(L_.fpTrap), 0); a.jcc(Cc::NE, refuse);
        a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.fpReset), 0); a.jcc(Cc::NE, refuse);
        a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.fpUnimp), 0); a.jcc(Cc::NE, refuse);
    }
    void fpCond(Asm& a, unsigned cc, Label& yes, Label& refuse) const {
        a.movzx(Sz::B, XReg::RCX, cpuAt(L_.fpsr + 3));   // (bits 31 to 28 are clear)
        if (cc & 0x10) { a.testRI(Sz::L, XReg::RCX, 1); a.jcc(Cc::NE, refuse); }
        a.movRI(XReg::RAX, fpTruth(cc)); a.shiftRCl(Sz::L, XReg::RAX, 5);
        a.testRI(Sz::L, XReg::RAX, 1); a.jcc(Cc::NE, yes);
    }
    bool emit(Asm& a, const Run& s, const std::vector<Item>& items, bool loop, std::vector<PostRec>& posts) const {
        const int n = int(items.size());
        unsigned loopF = 0;
        bool fpKnown = false;   // fpGuard() holds here
        v_ = Live{}; direct_ = false; loops_ = loop;
        std::vector<XStub> stubs;
        cold_.clear();
        coldNear_.clear();
        dcyc_ = 0;
        // 68030: as the AArch64 emitter's
        if constexpr (G::kICache) {
            if (!cachesNear()) return false;
            cold030_.clear();
        }
        Fetch fetch{(s.pc0 + 2) & ~3u, {}};
        std::vector<bool> pens(static_cast<size_t>(n));
        std::vector<int> penK(static_cast<size_t>(n));   // ... the fast copy's, known here
        bool hot = false;        // the fast copy is being emitted
        std::vector<std::function<void()>> late;   // its ways out, after it
        Label &hotIn = *a.fresh(), &hotTop = *a.fresh();
        bool hasHot = false;
        Live head{};             // the fast loop's state at its top
        Post backPost;
        std::vector<Label*> bodyL(static_cast<size_t>(n));
        for (int i = 0; i < n; i++) bodyL[size_t(i)] = a.fresh();
        Label& ret0 = *a.fresh();

        // Entered from the common prologue (commons(): the frame, rbx, r12 to
        // r15)
        // rbp = the host byte of the run's first word
        // (68030: of its page, the common prologue's)
        if constexpr (!G::kICache) {
            ldF(a, XReg::RAX, L_.fwHost, 8); ldF(a, XReg::RCX, L_.fwBase, 4);
            a.movRI(XReg::RDX, s.base); a.aluRR(AOp::SUB, Sz::L, XReg::RDX, XReg::RCX);
            a.leaIdx(kHost, XReg::RAX, XReg::RDX, 1, 0);
        } else {
            entryAt_ = a.size();
            entry030(a);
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
        auto refuse = [&](int i, bool stale = false) -> Label& {
            if (i > 0) {
                XStub st{a.fresh(), StubKind::Exit, linearPost(i - 1), nullptr, v_};
                st.post.stale = stale;
                stubs.push_back(st);
                return *st.label;
            }
            XStub st{a.fresh(), StubKind::Refuse0, Post{}, nullptr, v_};
            st.post.pen = st.post.penConst = hot;
            st.post.stale = stale;
            stubs.push_back(st);
            return *st.label;
        };
        auto exitStub = [&](const Post& p) {
            XStub st{a.fresh(), StubKind::Exit, p, nullptr, v_}; a.jmp(*st.label); stubs.push_back(st);
        };

        // ── The fast copy's side of pass() (the AArch64 emitter's comments) ──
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
        // The cache holds the longwords of line `k`, else to `no` (eax)
        auto proveLine = [&](unsigned k, Label& no) {
            if constexpr (G::kICache) {
                using D = CpuSeam::PomICache030;
                const Line& l = lines[k];
                uint32_t mask = 0;
                for (unsigned j = 0; j < 4; j++) if (l.valid >> j & 1) mask |= 1u << 8 * j;
                if (l.valid == 15) a.aluMI(AOp::CMP, Sz::L, icAt(D::kValid + 4 * k), int32_t(mask));
                else {
                    a.movRM(Sz::L, XReg::RAX, icAt(D::kValid + 4 * k));
                    a.aluRI(AOp::AND, Sz::L, XReg::RAX, int32_t(mask)); a.aluRI(AOp::CMP, Sz::L, XReg::RAX, int32_t(mask));
                }
                a.jcc(Cc::NE, no);
                tagOf(a, XReg::RAX, l.block);
                a.aluRM(AOp::CMP, Sz::L, XReg::RAX, icAt(D::kTags + 4 * k)); a.jcc(Cc::NE, no);
                for (unsigned j = 0; j < 4; j++) {
                    if (!(l.valid >> j & 1)) continue;
                    a.aluMI(AOp::CMP, Sz::L, icAt(16 * k + 4 * j), int32_t(longAt(s, l.block + 16 * k + 4 * j)));
                    a.jcc(Cc::NE, no);
                }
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
        auto crossing = [&](int i) -> Label& {
            XStub st{a.fresh(), StubKind::Exit, i ? linearPost(i - 1) : Post{}, nullptr, v_, bodyL[size_t(i)]};
            if (!i || !st.post.pen) { st.post.pen = st.post.penConst = true; st.post.penK = 0; }
            stubs.push_back(st);
            return *st.label;
        };
        auto leaving = [&] { settle(a, v_); };
        // The loop's way back: the state its top expects
        auto backEdge = [&](unsigned cycles) {
            const int32_t add = v_.owed + int(cycles) + int(cycles ? 2 * narrow_ : 0);
            if (add) a.aluRI(AOp::ADD, Sz::Q, kSum, add);
            v_.owed = 0;
            a.incM(Sz::L, x64::mem(XReg::RSP, kXIters));
            a.jmp(hotTop);
        };

        auto pass = [&]() -> bool {
        dcyc_ = 0; fpKnown = false; room = 0;
        for (int i = 0; i < n; i++) {
            const Item& it = items[size_t(i)];
            const DirectInstr& d = it.d;
            // charge()'s premise: 2 cycles at least (a shift's and a bit
            // field's come from their helpers: 6 and more)
            const bool fp = it.aux && fpAux(*it.aux);   // (no cycle, no charge())
            if (d.op != Op::ShiftD && d.op != Op::BitFieldD && !terminator(d.op) && !fp && cyclesOf(s, it) < 2) return false;
            direct_ = false;
            if (hot) {
                if (i == 0) a.bind(hotTop);
                if (v_.owed > 1500) { a.aluRI(AOp::ADD, Sz::Q, kSum, v_.owed); v_.owed = 0; }
                if (const unsigned most = bound(i); most > room) {
                    for (int j = i; j < n && (j == i || room < 200); j++) {
                        const unsigned b = bound(j);
                        if (!b && callOp(items[size_t(j)].d.op)) break;
                        room = j == i ? b : room + b;
                    }
                    a.leaRM(XReg::RAX, x64::mem(kSum, v_.owed + int32_t(room)));
                    a.aluRR(AOp::CMP, Sz::Q, XReg::RAX, kLimit);
                    a.jcc(Cc::GE, crossing(i));
                }
                room -= bound(i);
                if constexpr (G::kICache) {
                    if (!loop) {
                        Fetch f = fetch;
                        uint32_t want = 0;
                        fetchesOf(f, i, [&](const Need* need, unsigned k) { for (unsigned j = 0; j < k; j++) want |= 1u << (need[j].at >> 4 & 15); });
                        if (want) {
                            Label& no = crossing(i);
                            for (unsigned k = 0; k < 16; k++) if (want >> k & 1) { proveLine(k, no); proved(k); }
                        }
                    }
                }
                // What C++ makes, or reads the flags itself, finds them in
                // memory (the FPU's keep to their own); a call is the exact copy's
                const bool calc = d.op == Op::Aux && it.aux->kind == Aux::Kind::Calc, helper = d.op == Op::ShiftD && (it.op & 0x38) == 0x30;
                if (callOp(d.op)) { leaving(); v_ = Live{}; }
                else if ((d.op == Op::Aux && !fp && !auxEmits(*it.aux)) || (calc && it.aux->sub < 2) || d.op == Op::BitFieldD || helper || d.op == Op::MoveSrD)
                    flushFlags(a, v_);
                else if (d.op == Op::ShiftD || (calc && it.aux->sub < 4)) direct_ = true;
            } else a.bind(*bodyL[size_t(i)]);
            if (fp && !fpKnown) { fpGuard(a, refuse(i)); fpKnown = true; }
            if (d.op == Op::Aux) {
                // 68030: its fetches, and the cycles of its own that go with them
                auto fetched = [&] {
                    if constexpr (G::kICache) {
                        // MOVE to SR fetches again from the next instruction, the latch flushed
                        const bool refill = it.srSet && !it.aux->sub;
                        if (refill) fetch.latch = ~0u;
                        bool pen = fetches(a, s, fetch, refill ? it.next : it.pc0 + 4, refill ? 2 : it.fetches,
                                           [&]() -> Label& { return refuse(i, true); });
                        if (it.extra && hot) { penK[size_t(i)] = it.extra; pen = true; }
                        else if (it.extra) {
                            if (pen) a.aluRI(AOp::ADD, Sz::Q, kPen, it.extra); else a.movRI64(kPen, uint64_t(int64_t(it.extra)));
                            pen = true;
                        }
                        pens[size_t(i)] = pen;
                    }
                };
                if (!fp && auxEmits(*it.aux)) {
                    const Fetch before = fetch;
                    Label& no = refuse(i);
                    if (!auxInline(a, s, it, before, no, fetched, [&]() -> Label& { return refuse(i, true); })) return false;
                    dataCycles(a, it.dcyc);
                    Post p = linearPost(i);
                    charge(a, stubs, d.cycles + (G::kICache ? 0u : unsigned(it.extra)), it.fetches, p);
                    if (i == n - 1) exitStub(p);
                    continue;
                }
                const uint64_t proof = fp ? reinterpret_cast<uint64_t>(&fpProof) : reinterpret_cast<uint64_t>(&auxProof);
                if (!certain(*it.aux)) {
                    Label& refuseL = refuse(i);
                    auxCall(a, it, proof);
                    auxRefused(a, refuseL);
                }
                fetched();
                dataCycles(a, it.dcyc);
                if (it.aux->kind != Aux::Kind::FpNop) auxCall(a, it, fp ? fpMake(*it.aux) : reinterpret_cast<uint64_t>(&auxMake));
                if (it.aux->kind == Aux::Kind::FpCtrl) fpKnown = false;
                Post p = linearPost(i);
                if (!fp) charge(a, stubs, d.cycles + (G::kICache ? 0u : unsigned(it.extra)), it.fetches, p);
                if (i == n - 1) exitStub(p);
                continue;
            }
            bool charged = true;   // BFxxx Dn
            if (d.op == Op::BitFieldD && !hot) {
                if (const unsigned reach = bitfieldReach(s, fetch, it, charged)) {
                    a.leaRM(XReg::RAX, x64::mem(kSum, int32_t(reach)));
                    a.aluRR(AOp::CMP, Sz::Q, XReg::RAX, kLimit); a.jcc(Cc::GE, refuse(i));
                } else a.jmp(refuse(i));
            }
            // 68030: every fetch of an instruction is proved, then made,
            // before its first effect. A branch's come once it is decided.
            if constexpr (G::kICache) {
                const auto staleL = [&]() -> Label& { return refuse(i, true); };
                if (callOp(d.op)) {
                    Post p;
                    p.pc0Done = it.pc0; p.prevIdx = i - 1; p.count = unsigned(i) + 1;
                    p.pen = p.dynamic = true;
                    call030(a, s, it, fetch, refuse(i), staleL);
                    charge(a, stubs, it.aux ? d.cycles : cycles030(d), 2, p);
                    exitStub(p);
                    continue;
                }
                bool pen = false;
                if (storeOp(d.op) || d.op == Op::Unlk || d.op == Op::MovemLoad) {
                    if (!data030(a, s, it, fetch, refuse(i), staleL, pen)) return false;
                    pens[size_t(i)] = pen;
                    Post p = linearPost(i);
                    charge(a, stubs, cyclesOf(s, it), it.fetches, p);
                    if (i == n - 1) exitStub(p);
                    continue;
                }
                // privileged: the trap is Moira's
                if (d.op == Op::MoveSrD) { a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srS), 0); a.jcc(Cc::E, refuse(i)); }
                if (memoryOp(d.op)) {
                    // The operand first, nothing changed yet (in T12, which
                    // fetches() leaves alone), then the fetches
                    Cold030 c{Cold030::Read, a.fresh(), a.fresh(), &refuse(i), &refuse(i, true)};
                    c.it = &it; c.before = fetch;
                    readHit(a, s, it, *c.from);
                    a.bind(*c.back);
                    cold030_.push_back(c);
                }
                if (!terminator(d.op)) pens[size_t(i)] = fetches(a, s, fetch, it.pc0 + 4, it.fetches, staleL);
                if (memoryOp(d.op)) {
                    // Moira::cmpEaAdjustment030(): a cycle less, in the penalty
                    if (compareLess(d) && hot) { penK[size_t(i)] = -1; pens[size_t(i)] = true; }
                    else if (compareLess(d)) {
                        if (pens[size_t(i)]) a.aluRI(AOp::SUB, Sz::Q, kPen, 1); else a.movRI64(kPen, ~0ull);
                        pens[size_t(i)] = true;
                    }
                    a.movRR(Sz::L, T9, T12);
                    if (d.size == 1) a.movzxRR(Sz::B, T9, T9);
                    if (!loadBody(a, s, it, readStep(d))) return false;
                    Post p = linearPost(i);
                    charge(a, stubs, cyclesOf(s, it), it.fetches, p);
                    if (i == n - 1) exitStub(p);
                    continue;
                }
            }
            if (d.op == Op::Pea || d.op == Op::LinkW || d.op == Op::Unlk || d.op == Op::Move16) {
                Label& refuseL = refuse(i);
                if (!(d.op == Op::Move16 ? move16Body(a, s, it, refuseL) : stackBody(a, s, it, refuseL))) return false;
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) exitStub(p);
                continue;
            }
            if (memoryOp(d.op)) {
                Label& refuseL = refuse(i);
                const bool ok = d.op == Op::MoveMM ? moveMMBody(a, s, it, refuseL)
                              : (d.op == Op::MovemLoad || d.op == Op::MovemStore) ? movemBody(a, s, it, refuseL)
                              : memBody(a, s, it, refuseL);
                if (!ok) return false;
                Post p = linearPost(i);
                charge(a, stubs, cyclesOf(s, it), it.fetches, p);
                if (i == n - 1) exitStub(p);
                continue;
            }
            if (callOp(d.op)) {
                // BSR (runStack): the push proved, the target near, then
                // sp -= 4, the return address stored, fullPrefetch at the
                // target. RTS: the return address read and proved even and
                // near, then the data cycle, sp += 4, fullPrefetch there.
                // Both end the run.
                Label& refuseL = refuse(i);
                Post p;
                p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = 2; p.cumF = it.cumF - it.fetches + 2;
                p.count = unsigned(i) + 1;
                auto nearReg = [&](XReg w) { nearTo(a, w, refuseL); };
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
                        ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4);
                        probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                        smcCheck(a, s, 4, refuseL);
                        a.movMR(Sz::Q, x64::mem(XReg::RSP, kXScratch), XReg::RAX);
                    }
                    if (dyn) {
                        if (it.aux) {
                            auxCall(a, it, reinterpret_cast<uint64_t>(&auxProof));
                            auxRefused(a, refuseL);
                            a.movRR(Sz::L, T12, XReg::RAX);
                        } else formEa(a, s, d.mode, d.an, it.firstExt, 4, T12);
                        a.testRI(Sz::L, T12, 1); a.jcc(Cc::NE, refuseL);
                        nearReg(T12);
                        a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), T12);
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
                        if (!inSnap) { a.movRI(T9, target); nearReg(T9); }
                        p.pc = target + 2; p.target = target; p.runtime = !inSnap;
                        if (inSnap) { const unsigned k = (target - s.base) / 2; p.ird = word(s, k); p.irc = word(s, k + 1); }
                    }
                    dataCycles(a, it.dcyc);   // its pointer's
                    if (d.op == Op::Jsr) {
                        dataCycles(a, 1);
                        a.aluMI(AOp::SUB, Sz::L, regAt(15), 4);
                        a.movRM(Sz::Q, XReg::RAX, x64::mem(XReg::RSP, kXScratch));
                        a.movRI(T9, it.next); storeBE(a, T9, XReg::RAX, 0, 4);
                    }
                } else if (d.op == Op::Rts || d.op == Op::Rtd) {
                    ldA(a, kAddr, 7);
                    probeInto(a, 4, false, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                    loadBE(a, T9, XReg::RAX, 0, 4);
                    a.testRI(Sz::L, T9, 1); a.jcc(Cc::NE, refuseL);
                    nearReg(T9);
                    a.movMR(Sz::L, x64::mem(XReg::RSP, kXTarget), T9);
                    dataCycles(a, 1);
                    if (d.op == Op::Rtd) {
                        // sp += 4 + d, d the queue's irc (no read)
                        a.aluMI(AOp::ADD, Sz::L, regAt(15), int32_t(4u + uint32_t(int32_t(int16_t(word(s, it.firstExt))))));
                    } else {
                        a.aluMI(AOp::ADD, Sz::L, regAt(15), 4);
                    }
                    p.dynamic = true;
                } else {
                    const uint32_t target = it.pc0 + 2 + (d.op == Op::BsrB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                        : d.op == Op::BsrW ? uint32_t(int32_t(int16_t(word(s, it.firstExt))))
                                                        : uint32_t(word(s, it.firstExt)) << 16 | word(s, it.firstExt + 1));
                    const uint32_t ret = it.pc0 + (d.op == Op::BsrW ? 4u : d.op == Op::BsrL ? 6u : 2u);
                    if (d.op == Op::BsrL) { p.f = 3; p.cumF = it.cumF - it.fetches + 3; }   // its readExt
                    ldA(a, kAddr, 7); a.aluRI(AOp::SUB, Sz::L, kAddr, 4);
                    probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                    smcCheck(a, s, 4, refuseL);
                    const bool inSnap = target >= s.base && target + 4 <= s.base + 2u * s.words;
                    if (!inSnap) { a.movRI(T9, target); nearReg(T9); }
                    dataCycles(a, 1);
                    a.aluMI(AOp::SUB, Sz::L, regAt(15), 4);
                    a.movRI(T9, ret); storeBE(a, T9, XReg::RAX, 0, 4);
                    p.pc = target + 2; p.target = target; p.runtime = !inSnap;
                    if (inSnap) { const unsigned k = (target - s.base) / 2; p.ird = word(s, k); p.irc = word(s, k + 1); }
                }
                p.cumD = dcyc_;
                p.links = true;
                charge(a, stubs, d.cycles + unsigned(it.extra), p.f, p);
                exitStub(p);
                continue;
            }
            if (!G::kICache && d.op == Op::MoveSrD) {
                // MOVE SR,Dn is privileged: in user mode, Moira's (the trap)
                a.aluMI(AOp::CMP, Sz::B, cpuAt(L_.srS), 0);
                a.jcc(Cc::E, refuse(i));
            }
            if (!terminator(d.op)) {
                if (!body(a, s, it)) return false;
                if constexpr (G::kICache)
                    if (d.op == Op::BitFieldD && pens[size_t(i)] && !charged) a.aluRR(AOp::SUB, Sz::Q, kSum, kPen);   // (charge() adds it)
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) exitStub(p);
                continue;
            }
            if (it.follow) {
                // A BRA the run follows: taken (10 cycles, two fetches at
                // the target, which the snapshot holds), then the next item
                if constexpr (G::kICache) {
                    fetch.latch = ~0u;
                    pens[size_t(i)] = fetches(a, s, fetch, items[size_t(i) + 1].pc0, 2, [&]() -> Label& { return refuse(i, true); });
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
            // (68030: the run stays in its page, which the compilation reads)
            const bool targetNear = !(target & 1) && s.inPage(target) && s.inPage(target + 2);
            Post taken;
            taken.pc = target + 2; taken.target = target;
            taken.runtime = !inSnap;
            taken.links = (G::kICache ? targetNear : !(target & 1)) && !back;
            if constexpr (G::kICache) {
                if (targetNear) { taken.ird = pageWord(s, target); taken.irc = pageWord(s, target + 2); }
            } else if (inSnap) { const unsigned k = (target - s.base) / 2; taken.ird = word(s, k); taken.irc = word(s, k + 1); }
            taken.pc0Done = it.pc0; taken.prevIdx = i - 1; taken.f = 2; taken.cumF = cumBefore + 2;
            taken.count = unsigned(i) + 1;
            taken.cumD = dcyc_;
            Label& refuseL = refuse(i);
            auto nearCheck = [&] {
                if (!inSnap) { a.movRI(T9, target); nearTo(a, T9, refuseL); }
            };
            // 68030: a taken branch flushes the latch and fetches both words
            // at its target; the cache as before the branch (`f`), not after
            // the path not taken
            auto takenFetch = [&](Fetch f) {
                f.latch = ~0u;
                taken.pen = fetches(a, s, f, target, 2, [&]() -> Label& { return refuse(i, true); });
                if (back) backPost = taken;
            };
            auto takenEnd = [&](unsigned cycles) {
                if (!fp) charge(a, stubs, cycles, 2, taken);
                if (back) {
                    a.aluRI(AOp::ADD, Sz::L, kIters, 1);
                    // (r13, a miss at the back edge, is the next refusal's)
                    if (hasHot && G::kICache && taken.pen) { a.testRR(Sz::L, kPen, kPen); a.jcc(Cc::NE, *bodyL[0]); }
                    a.jmp(hasHot ? hotIn : *bodyL[0]);
                } else {
                    exitStub(taken);
                }
            };
            if (back) loopF = taken.cumF;
            if (hot) {
                // The ways out come after the fast copy's straight line, from
                // the state (and the count of data cycles) here
                auto later = [&](Label& from, std::function<void()> f) {
                    late.push_back([&a, this, from = &from, f = std::move(f), live = v_, dcyc = dcyc_] {
                        const unsigned keep = dcyc_;
                        dcyc_ = dcyc;
                        v_ = live;
                        a.bind(*from);
                        f();
                        dcyc_ = keep;
                    });
                };
                const Fetch before = fetch;
                // (what the lambdas below hold of this item, by value)
                auto takenOut = [&, i, target, here = inSnap, targetNear, taken, before, fp, dbcc = d.op == Op::Dbcc, dn = d.ry]
                                (unsigned cycles) mutable {
                    (void)before;
                    if ((target & 1) || (G::kICache && !targetNear)) { a.jmp(refuse(i)); return; }
                    leaving();
                    Label& no = refuse(i);
                    if (!here) { a.movRI(T9, target); nearTo(a, T9, no); }
                    if constexpr (G::kICache) {
                        Fetch f = before;
                        f.latch = ~0u;
                        taken.pen = fetches(a, s, f, target, 2, [&]() -> Label& { return refuse(i, true); });
                    }
                    if (dbcc) a.aluMI(AOp::SUB, Sz::W, regAt(dn), 1);
                    if (!fp) charge(a, stubs, cycles, 2, taken);
                    exitStub(taken);
                };
                if (d.op == Op::Dbcc) {
                    if (target & 1) return false;
                    Label &metL = *a.fresh(), &zeroL = *a.fresh();
                    for (const bool zero : {false, true}) {
                        if (zero) {
                            if (d.imm != 1) cond(a, d.imm, metL);
                            a.aluMI(AOp::CMP, Sz::W, regAt(d.ry), 0); a.jcc(Cc::E, zeroL);
                        }
                        later(zero ? zeroL : metL, [&, i, zero, before, cumBefore] {
                            (void)before;
                            leaving();
                            if constexpr (G::kICache) {
                                Fetch f = before;
                                f.latch = ~0u;
                                pens[size_t(i)] = fetches(a, s, f, items[size_t(i)].next, 2, [&]() -> Label& { return refuse(i, true); });
                            }
                            a.aluRI(AOp::ADD, Sz::Q, kSum, int32_t(zero ? 10 + narrow_ : 6));
                            if (zero) a.aluMI(AOp::SUB, Sz::W, regAt(items[size_t(i)].d.ry), 1);
                            Post p = linearPost(i);
                            p.penConst = false;
                            p.f = zero && !G::kICache ? 3 : 2;
                            p.cumF = cumBefore + p.f;
                            exitStub(p);
                        });
                    }
                    if (back) { a.aluMI(AOp::SUB, Sz::W, regAt(d.ry), 1); backEdge(6); }
                    else takenOut(6);
                    continue;
                }
                const unsigned cost = fp ? 0 : d.imm == 0 ? 10 : 6, past = fp ? 0 : d.op == Op::BccB ? 4 : 6;
                if (d.imm == 0 && !fp) { if (back) backEdge(cost); else takenOut(cost); continue; }
                Label& out = *a.fresh();
                if (back) {
                    if (fp) { Label& on = *a.fresh(); fpCond(a, it.aux->sub, on, refuseL); a.jmp(out); a.bind(on); }
                    else cond(a, d.imm ^ 1, out);
                    later(out, [&, i, past, before, fp] {
                        (void)before;
                        if constexpr (G::kICache) {
                            leaving();
                            Fetch f = before;
                            const Item& it = items[size_t(i)];
                            pens[size_t(i)] = fetches(a, s, f, it.pc0 + 4, it.fetches, [&]() -> Label& { return refuse(i, true); });
                        }
                        Post p = linearPost(i);
                        p.penConst = false;
                        charge(a, stubs, past, fp ? 0 : items[size_t(i)].fetches, p);
                        exitStub(p);
                    });
                    backEdge(cost);
                    continue;
                }
                if (fp) fpCond(a, it.aux->sub, out, refuseL); else cond(a, d.imm, out);
                later(out, [takenOut, cost]() mutable { takenOut(cost); });
                if constexpr (G::kICache) fetches(a, s, fetch, it.pc0 + 4, it.fetches, [&]() -> Label& { return refuse(i, true); });
                const Post p = linearPost(i);
                charge(a, stubs, past, fp ? 0 : it.fetches, p);
                if (last) exitStub(p);
                continue;
            }
            if (d.op == Op::Dbcc) {
                if (target & 1) return false;
                Label &metL = *a.fresh(), &zeroL = *a.fresh();
                cond(a, d.imm, metL);
                a.testMI(Sz::W, regAt(d.ry), 0xFFFF); a.jcc(Cc::E, zeroL);
                nearCheck();
                if constexpr (G::kICache) takenFetch(fetch);
                // Dn.w -= 1
                a.aluMI(AOp::SUB, Sz::W, regAt(d.ry), 1);
                takenEnd(6);
                // its two ways on (the AArch64 emitter's comment)
                for (const bool zero : {false, true}) {
                    a.bind(zero ? zeroL : metL);
                    const int32_t cycles = zero ? 10 : 6;
                    if (!G::kICache && zero) a.leaIdx(XReg::RAX, kSum, kPen, 1, cycles);
                    else a.leaRM(XReg::RAX, x64::mem(kSum, cycles));
                    a.aluRR(AOp::CMP, Sz::Q, XReg::RAX, kLimit); a.jcc(Cc::GE, refuseL);
                    if constexpr (G::kICache) {
                        Fetch f = fetch;
                        f.latch = ~0u;
                        pens[size_t(i)] = fetches(a, s, f, it.next, 2, [&]() -> Label& { return refuse(i, true); });
                        a.aluRI(AOp::ADD, Sz::Q, kSum, cycles);
                    } else a.movRR(Sz::Q, kSum, XReg::RAX);
                    if (zero) a.aluMI(AOp::SUB, Sz::W, regAt(d.ry), 1);
                    Post p = linearPost(i);
                    p.f = zero && !G::kICache ? 3 : 2;
                    p.cumF = cumBefore + p.f;
                    exitStub(p);
                }
                continue;
            }
            // Bcc/BRA
            Label& takenL = *a.fresh();
            if (fp) fpCond(a, it.aux->sub, takenL, refuseL); else cond(a, d.imm, takenL);
            const Fetch before = fetch;
            if (!G::kICache || d.imm != 0) {
                if constexpr (G::kICache) pens[size_t(i)] = fetches(a, s, fetch, it.pc0 + 4, it.fetches, [&]() -> Label& { return refuse(i, true); });
                // not taken: .B prefetch (4), .W readExt + prefetch (6)
                Post p = linearPost(i);
                if (!fp) charge(a, stubs, d.op == Op::BccB ? 4 : 6, it.fetches, p);
                if (last) exitStub(p);
                else a.jmp(*bodyL[size_t(i) + 1]);
            }
            a.bind(takenL);
            if ((target & 1) || (G::kICache && !targetNear)) { a.jmp(refuseL); continue; }
            nearCheck();
            if constexpr (G::kICache) takenFetch(before);
            takenEnd(d.imm == 0 ? 10 : 6);
        }

        const Live end = v_;
        // (by index: one may ask for a stub, none for another way out)
        for (size_t k = 0; k < late.size(); k++) late[k]();
        late.clear();
        v_ = end;
        return true;
        };

        // The fast copy; a loop's is emitted twice, the first, kept nowhere,
        // to tell how it leaves the flags at its end
        const Fetch first = fetch;
        if (Fetch f = fetch; (n > 1 || loop) && (!G::kICache || steady(f))) {
            const auto at = a.mark();
            const size_t stubs0 = stubs.size();
            auto undo = [&] {
                a.rewind(at);
                stubs.resize(stubs0);
                cold_.clear(); coldNear_.clear(); late.clear();
                if constexpr (G::kICache) cold030_.clear();
                fetch = first;
            };
            auto fast = [&] {
                if (loop) { if constexpr (G::kICache) { fetch = f; for (unsigned k = 0; k < 16; k++) if (lines[k].valid) proved(k); } }
                std::fill(penK.begin(), penK.end(), 0);
                v_ = head;
                return pass();
            };
            hot = true;
            head = Live{}; head.on = true;
            bool ok = true;
            if (loop) {
                ok = fast();
                head.kind = v_.kind; head.size = v_.size; head.value = v_.value; head.zMem = v_.zMem;
                head.maybe = head.kind != Live::None;
                undo();
            }
            if (ok) {
                if constexpr (G::kICache) {
                    if (loop) for (unsigned k = 0; k < 16; k++) if (lines[k].valid) proveLine(k, *bodyL[0]);
                }
                a.bind(hotIn);
                if constexpr (!G::kICache) { a.aluRI(AOp::CMP, Sz::L, kPen, int32_t(narrow_)); a.jcc(Cc::NE, *bodyL[0]); }
                if (loop) {
                    a.movMR(Sz::L, x64::mem(XReg::RSP, kXIters), kIters);
                    if (head.maybe) a.movMR(Sz::L, x64::mem(XReg::RSP, kXIters + 4), kIters);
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
        Label& exitTail = *a.fresh();
        Label& limitTail = *a.fresh();
        posts.reserve(stubs.size());   // (the links' code holds their addresses)
        for (size_t k = 0; k < stubs.size(); k++) {
            const XStub st = stubs[k];
            a.bind(*st.label);
            Live owes = st.live;
            settle(a, owes);
            if constexpr (G::kICache)
                if (st.post.pen && st.post.penConst) a.movRI64(kPen, uint64_t(int64_t(st.post.penK)));
            if (st.cross) { a.jmp(*st.cross); continue; }
            if (st.kind == StubKind::Refuse0) {
                if (loop) {
                    // after a back edge: the state after the loop's branch
                    a.testRR(Sz::L, kIters, kIters); a.jcc(Cc::E, ret0);
                    Post p;
                    p.pc = s.pc0 + 2; p.ird = word(s, (s.pc0 - s.base) / 2); p.irc = word(s, (s.pc0 - s.base) / 2 + 1);
                    p.pc0Done = items.back().pc0; p.prevIdx = n - 2; p.f = 2; p.cumF = 0; p.count = 0;
                    p.pen = backPost.pen; p.stale = st.post.stale;
                    a.movRI(XReg::RSI, record(p));
                    a.jmp(exitTail);
                } else {
                    a.jmp(ret0);
                }
                continue;
            }
            const uint32_t idx = record(st.post);
            if (st.kind == StubKind::Limit) {
                if constexpr (kChain) a.leaL(XReg::R9, *st.resume);
            } else if (kChain && st.post.links) {
                PostRec& p = posts[idx];
                if constexpr (G::kICache) {
                    links_.push_back({nullptr, p.pc - 2, uint32_t(p.ird) << 16 | p.irc, p.latch, s.cost, s.mode, nullptr});
                    p.link = &links_.back();
                    follow(a, p);
                } else {
                    if (p.words != 2) {
                        links_.push_back({nullptr, p.pc - 2, uint32_t(p.ird) << 16 | p.irc, 0, 0, p.words, nullptr});
                        p.link = &links_.back();
                    }
                    follow040(a, p);
                }
            } else if constexpr (kChain && G::kICache) {
                if (posts[idx].words) {
                    Label& none = *a.fresh();
                    cpuArg(a);
                    a.movRR(Sz::L, XReg::RSI, kIters);
                    a.movRR(Sz::L, XReg::RDX, kPen);
                    a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(&posts[idx]));
                    callAbs(a, reinterpret_cast<uint64_t>(&hop));
                    a.testRR(Sz::Q, XReg::RAX, XReg::RAX); a.jcc(Cc::E, none);
                    a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(&chain_));
                    a.movRM(Sz::Q, kHost, x64::mem(XReg::RCX, offsetof(Chain, page)));
                    a.jmpR(XReg::RAX);
                    a.bind(none);
                }
            }
            a.movRI(XReg::RSI, idx);
            a.jmp(st.kind == StubKind::Limit ? limitTail : exitTail);
        }

        for (const ColdProbe& c : cold_) emitCold(a, c);
        cold_.clear();
        emitNear(a);
        // The run's way to the common tails: its posts (their address is
        // final once every stub has recorded its own), then a jump to code
        // of the buffer whose distance is not known until the run is placed
        auto tail = [&](Label& l, bool withPosts, const uint8_t* to) {
            a.bind(l);
            if (withPosts) a.movRI64(XReg::R8, reinterpret_cast<uint64_t>(posts.data()));
            a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(to));
            a.jmpR(XReg::RAX);
        };
        tail(limitTail, true, cm_.limit);
        tail(exitTail, true, cm_.exit);
        tail(ret0, false, cm_.ret0);
        if constexpr (!G::kICache) {
            entryAt_ = kNoEntry;
            if (kChain) linkIn040(a, s, hasHot ? hotIn : *bodyL[0], ret0);
        }
        return true;
    }
