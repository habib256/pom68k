// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native040 — stage S5 of the JIT rebuild: AArch64 runs of direct040 ──
// Included by JitBackendDirect040.cpp, inside its anonymous namespace, on
// AArch64 hosts only: it reuses direct040's decoder and falls back on its
// step for every instruction it does not compile.
//
// A RUN is a straight line of instructions direct040 runs, compiled for one
// logical address once that address has been entered kHot times (or
// POM68K_JIT_HOT): the register instructions (MOVEQ, MOVE/MOVEA between
// registers, the ALU, ADDQ/SUBQ, the immediate forms on Dn, EXT, SWAP, CLR,
// NEG, NOT, EXG, Scc, LEA, the bit instructions on Dn, NOP), the data
// operands at (An), (An)+, -(An), (d16,An), abs.W and abs.L (MOVE to and
// from a register, TST, CMP, CMPA, CMPI, BTST, ADD/SUB/AND/OR, and the
// read-modify-write ADD/SUB/AND/OR/EOR and CLR), and Bcc, which goes on when
// not taken. It ends at the first other instruction, at BRA or DBcc, or at a
// branch back to its own start, which makes it a loop run again in place.
// Each instruction keeps the boundary contract direct040 gives it
// (jit::CpuSeam § Stage S4a): its registers and flags, its fetches through
// the core's window (an instruction-ATC counter step per word when the
// window's translation is an ATC hit, 4 cycles per word on a narrow port,
// the IPL sampled), its data accesses through CpuSeam::pomDirectProbe()
// (called out of line: on a hit, what read()/write() do before their bus
// cycles and the write guard's note; on a refusal the run returns before
// the instruction, which direct040 or Moira then runs), then its cycles
// through pomDirectCharge()'s arithmetic — so the clock,
// budget.accumulated and budget.stalled move as Moira's syncCyclePenalty()
// moves them, and the wrapper's deadline handler runs exactly where it runs
// under direct040.
//
// What a run may assume, and where each assumption is checked:
//   * the instruction words: the run is compiled from a snapshot of every
//     word it decodes or prefetches (its opcode and extension words, and
//     the two words after it), and is entered only while the window covers
//     all of them, they are byte for byte the snapshot, and the prefetch
//     queue holds the first two (tryRun). A store that lands on them ends
//     the run after its instruction; a store elsewhere cannot change them.
//   * the window (host, base, limit, epoch, supervisor bit, ATC, port
//     width) and the CPU flags: only a device changes them, and a device
//     runs only from the deadline handler (a data access the probe accepts
//     is plain memory), after which the run returns.
//   * the batched charge (CpuSeam::pomBatchDeadline set) and no trace (T0,
//     T1 clear): checked at entry.
//   * the instruction cache latch, which Moira's fetchFirstAt() flushes on
//     a taken branch: on a 68040 nothing ever sets it (readInstr() tracks
//     fetches below the 68040 only, MoiraDataflow_cpp.h), so it is
//     {~0, ~0} at every boundary and the flush is an identity.
// Every quantity that is constant over a run (the program counters, the
// prefetch queue's words, readBuffer, the function code, the penalty, the
// instruction ATC's counter) is stored only at its exit, the state there
// being exactly the one direct040 leaves after the same instruction.
// Gates: cmake/Pom68kJitNativeGates.cmake (the 68040 fuzz sets with every
// run compiled at its first visit, the Quadra 605, Quadra 700 and Duo 280
// locksteps).

#if POM68K_NATIVE040

using a64::Asm;

class Native040Backend final : public Direct040Backend {
public:
    const char* name() const override { return "native040"; }
    const char* description() const override {
        return "AArch64 — direct040, with its register runs and loops compiled to host code";
    }
    bool usable() const override { return CodeBuffer::supported(); }
    BackendCaps caps() const override {
        BackendCaps c = Direct040Backend::caps();
        // nativeCode would turn the engine's block cache on (JitConfig):
        // the runs live on the direct step's path, not in blocks
        c.nativeCode = false;
        c.autoFamilies = 0;   // not measured yet
        return c;
    }
    // One code buffer and one run table per CPU
    Backend* clone() const override { return new Native040Backend(); }
    DirectStep directStep() const override { return &nativeStep; }
    void flushAll() override { dropAll(); }

private:
    static constexpr int kMaxInstrs = 32;
    static constexpr int kMaxWords = 128;
    static constexpr int kSlots = 8192;
    static constexpr uint16_t kHot = 16;
    static constexpr size_t kMinItems = 2;
    // Development counters (an A/B switch, off: no cost)
    static constexpr bool kStats = false;
    static inline uint64_t opsLeft_[80] = {};
    struct Stats { uint64_t looked = 0, entered = 0, zero = 0, instrs = 0, compiled = 0, refused = 0, invalid = 0, notEnterable = 0; };
    Stats st_;
public:
    ~Native040Backend() override {
        if (kStats && st_.looked)
            std::fprintf(stderr, "[native040] looked %llu entered %llu zero %llu instrs %llu compiled %llu refused %llu invalid %llu notEnterable %llu\n",
                (unsigned long long)st_.looked, (unsigned long long)st_.entered, (unsigned long long)st_.zero,
                (unsigned long long)st_.instrs, (unsigned long long)st_.compiled, (unsigned long long)st_.refused,
                (unsigned long long)st_.invalid, (unsigned long long)st_.notEnterable);
        if (kStats && st_.looked) for (int i = 0; i < 80; i++) if (opsLeft_[i]) std::fprintf(stderr, "left op %d %llu\n", i, (unsigned long long)opsLeft_[i]);
    }
private:
    static constexpr size_t kCodeBytes = 16u << 20;

    // The hot index (8 bytes a slot, looked up at every step) apart from
    // the cold data (the snapshot) of the same slot
    struct Slot {
        uint32_t pc0 = 1;            // odd: empty
        uint16_t heat = 0;
        bool refused = false;        // nothing worth a run starts here
        int (*code)(CpuSeam*) = nullptr;
    };
    struct Snap {
        uint16_t words = 0;          // snapshot length
        uint8_t bytes[2 * kMaxWords];
    };
    std::vector<Slot> slots_ = std::vector<Slot>(kSlots);
    std::vector<Snap> snaps_ = std::vector<Snap>(kSlots);
    CodeBuffer buf_;
    bool bufReady_ = false;
    bool layoutOk_ = false;
    bool layoutTried_ = false;
    CpuSeam::PomNativeLayout L_{};

    void dropAll() {
        for (Slot& s : slots_) { s.pc0 = 1; s.heat = 0; s.refused = false; s.code = nullptr; }
        if (bufReady_) buf_.reset();
    }

    // The engine's direct step: a run where one is compiled and its entry
    // conditions hold, else direct040's step.
    // A run starts only on an instruction it compiles: the others (a
    // memory operand, most of all) go straight to direct040's handler.
    static int nativeStep(CpuSeam& cpu) {
        const DirectInstr& d = decoded_[cpu.getIRD()];
        if (startable(d.op)) {
            auto* self = static_cast<Native040Backend*>(static_cast<Backend*>(cpu.pomDirectBackend));
            if (const int k = self->tryRun(cpu)) return k;
        }
        if constexpr (kStats) opsLeft_[size_t(d.op)]++;
        return d.run(cpu, d) ? 1 : 0;
    }
    static bool startable(Op o) { return compilable(o) || terminator(o); }

    int tryRun(CpuSeam& cpu) {
        const moira::Registers& r = cpu.pomReg();
        if (!cpu.pomBatchDeadline || r.sr.t0 || r.sr.t1) return 0;   // a run needs both
        const uint32_t pc0 = r.pc - 2;   // the opcode in ird (getPC() is pc0)
        if constexpr (kStats) st_.looked++;
        Slot& s = slots_[(pc0 >> 1) & (kSlots - 1)];
        if (s.pc0 != pc0) {
            s.pc0 = pc0; s.heat = 1; s.refused = false; s.code = nullptr;
            return 0;
        }
        if (!s.code) {
            if (s.refused || ++s.heat < (cpu.pomDirectHot > 0 ? cpu.pomDirectHot : kHot)) return 0;
            if (!compileRun(cpu, s, snaps_[(pc0 >> 1) & (kSlots - 1)])) { s.refused = true; if constexpr (kStats) st_.refused++; return 0; }
            if constexpr (kStats) st_.compiled++;
        }
        const Snap& sn = snaps_[(pc0 >> 1) & (kSlots - 1)];
        if (!enterable(cpu, pc0, sn)) {
            // The words changed under the run: compile again once hot
            if (!sameWords(cpu, pc0, sn)) { s.code = nullptr; s.heat = 0; if constexpr (kStats) st_.invalid++; }
            if constexpr (kStats) st_.notEnterable++;
            return 0;
        }
        const int k = s.code(&cpu);
        if constexpr (kStats) { st_.entered++; st_.instrs += unsigned(k); if (!k) st_.zero++; }
        return k;
    }

    static bool sameWords(CpuSeam& cpu, uint32_t pc0, const Snap& s) {
        if (!cpu.pomDirectCoversSpan(pc0, s.words)) return true;   // not provable here: keep
        if (cpu.getIRD() != uint16_t(s.bytes[0] << 8 | s.bytes[1])) return true;
        return std::memcmp(cpu.pomDirectHostAt(pc0), s.bytes, 2u * s.words) == 0;
    }
    static bool enterable(CpuSeam& cpu, uint32_t pc0, const Snap& s) {
        if (!cpu.pomDirectCoversSpan(pc0, s.words)) return false;
        if (cpu.getIRD() != uint16_t(s.bytes[0] << 8 | s.bytes[1]) ||
            cpu.getIRC() != uint16_t(s.bytes[2] << 8 | s.bytes[3])) return false;
        return std::memcmp(cpu.pomDirectHostAt(pc0), s.bytes, 2u * s.words) == 0;
    }

    // ── Compilation ─────────────────────────────────────────────────────
    struct Item {
        DirectInstr d;
        uint16_t op = 0;
        uint32_t pc0 = 0;      // address of the opcode
        uint32_t next = 0;     // address of the next opcode
        unsigned fetches = 0;  // words fetched when it falls through
        unsigned cumF = 0;     // fetches of items 0..this (falling through)
        unsigned firstExt = 0; // word index of its first extension word
        bool fclData = false;  // its last bus cycle is a data write (-(An) store)
    };
    // What the CPU holds after an instruction: the exit stubs store it
    struct Post {
        uint32_t pc = 0;           // reg.pc
        uint16_t ird = 0, irc = 0; // when !runtime
        bool runtime = false;      // words read from the window at `target`
        uint32_t target = 0;
        uint32_t pc0Done = 0;      // the instruction just completed
        int prevIdx = -1;          // its predecessor (for the deadline handler), -1: memory
        unsigned f = 0;            // its fetches (its narrow-port penalty)
        unsigned cumF = 0;         // fetches since the iteration began
        unsigned count = 0;        // instructions since the iteration began
        bool fclData = false;      // FC pins left at user data, not user program
    };
    enum class StubKind : uint8_t { Exit, Due, Slow, Refuse0 };
    struct Stub { int label; StubKind kind; Post post; int cont = -1, exitL = -1, dueL = -1; };

    static bool compilable(Op o) {
        switch (o) {
            case Op::Moveq: case Op::MoveDD: case Op::MoveaR: case Op::AddqD: case Op::SubqD:
            case Op::AddqA: case Op::SubqA: case Op::TstD: case Op::AddR: case Op::SubR:
            case Op::CmpR: case Op::AndR: case Op::OrR: case Op::EorR: case Op::AddaR:
            case Op::SubaR: case Op::CmpaR: case Op::ExtW: case Op::ExtL: case Op::SwapD:
            case Op::ClrD: case Op::NegD: case Op::NotD: case Op::ExgDD: case Op::ExgAA:
            case Op::ExgDA: case Op::LeaAi: case Op::LeaDi: case Op::Nop: case Op::ImmD:
            case Op::SccD: case Op::BitImD: case Op::BitDD: case Op::MoveImm:
            // a data operand at (An), (An)+, -(An), (d16,An), abs.W, abs.L
            case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp: case Op::LdAdd:
            case Op::LdSub: case Op::LdAnd: case Op::LdOr: case Op::CmpaM: case Op::StMove:
            case Op::Rmw: case Op::ClrM: case Op::BtstImM: case Op::BtstDnM: case Op::CmpiM:
                return true;
            default:
                return false;
        }
    }
    static bool terminator(Op o) { return o == Op::BccB || o == Op::BccW || o == Op::Dbcc; }
    static bool memoryOp(Op o) {
        switch (o) {
            case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp: case Op::LdAdd:
            case Op::LdSub: case Op::LdAnd: case Op::LdOr: case Op::CmpaM: case Op::StMove:
            case Op::Rmw: case Op::ClrM: case Op::BtstImM: case Op::BtstDnM: case Op::CmpiM:
                return true;
            default:
                return false;
        }
    }
    // The modes a run addresses itself; indexed and PC-relative stay with direct040
    static bool nativeMode(uint8_t m) { return m == 2 || m == 3 || m == 4 || m == 5 || m == 7 || m == 8; }

    // The probe of a native access, out of line: pomDirectProbe(), and on a
    // hit what read()/write() do before their bus cycles (the function
    // code, the data ATC's counter step) and, for a store, the write guard
    // the board's write16 notes. Null: nothing changed, the instruction is
    // direct040's (or Moira's).
    static uint8_t* loadProbe(CpuSeam* c, uint32_t ea, uint32_t size) {
        uint8_t* p = c->pomDirectProbe(ea, size, false);
        if (p) c->pomDirectDataCycle();
        return p;
    }
    // ADD/SUB/AND/OR/EOR Dx,<mem>: its read and its write; CLR <mem>: its write
    static uint8_t* rmwProbe(CpuSeam* c, uint32_t ea, uint32_t size) {
        uint32_t phys;
        uint8_t* p = c->pomDirectProbe(ea, size, true, phys);
        if (p) {
            c->pomDirectDataCycle();
            c->pomDirectDataCycle();
            for (uint32_t o = 0; o < size; o += 2) c->pomDirectNote(phys + o, size == 1 ? 1 : 2);
        }
        return p;
    }
    static uint8_t* storeProbe(CpuSeam* c, uint32_t ea, uint32_t size) {
        uint32_t phys;
        uint8_t* p = c->pomDirectProbe(ea, size, true, phys);
        if (p) {
            c->pomDirectDataCycle();
            for (uint32_t o = 0; o < size; o += 2) c->pomDirectNote(phys + o, size == 1 ? 1 : 2);
        }
        return p;
    }

    bool prepare(CpuSeam& cpu) {
        if (!layoutTried_) {
            layoutTried_ = true;
            L_ = cpu.pomNativeLayout();
            // The deadline handler takes the Moira the run was entered with
            layoutOk_ = static_cast<void*>(static_cast<moira::Moira*>(&cpu)) == static_cast<void*>(&cpu) &&
                        L_.r > L_.clock && L_.pc > L_.clock && L_.irc > L_.clock &&
                        L_.flags > L_.clock && L_.penalty > L_.clock;
            bufReady_ = layoutOk_ && buf_.reserve(kCodeBytes);
        }
        return layoutOk_ && bufReady_;
    }

    // What the emitter reads of a run: its address and its words
    struct Run { uint32_t pc0; uint16_t words; const uint8_t* bytes; };

    bool compileRun(CpuSeam& cpu, Slot& slot, Snap& sn) {
        if (!prepare(cpu)) return false;
        const uint32_t pc0 = slot.pc0;
        // Decode from the window, as far as the run goes
        std::vector<Item> items;
        uint32_t pc = pc0;
        unsigned cum = 0;
        bool loop = false;
        for (int i = 0; i < kMaxInstrs; i++) {
            if (!cpu.pomDirectCoversSpan(pc, 1)) break;
            const uint16_t op = cpu.pomDirectPeek(pc);
            DirectInstr d = decode(op);
            if (!compilable(d.op) && !terminator(d.op)) break;
            if (!cpu.pomDirectCoversSpan(pc, d.words + 2u)) break;   // its words and the two after
            if ((pc + 2u * d.words + 4 - pc0) / 2 > kMaxWords) break;
            if (d.op == Op::MoveSrD) break;
            if (memoryOp(d.op) && !nativeMode(d.mode)) break;
            Item it;
            it.d = d; it.op = op; it.pc0 = pc; it.next = pc + 2u * d.words;
            it.fetches = d.words; cum += d.words; it.cumF = cum;
            it.firstExt = (pc + 2 - pc0) / 2;
            it.fclData = (d.op == Op::StMove && d.mode == 4) || d.op == Op::Rmw || d.op == Op::ClrM;
            items.push_back(it);
            pc = it.next;
            if (terminator(d.op)) {
                // A branch back to the run's start is its loop; past a Bcc
                // not taken the run goes on; nothing follows BRA or DBcc
                if (branchTarget(cpu, it) == pc0) { loop = true; break; }
                if (d.op == Op::Dbcc || (it.op & 0x0F00) == 0) break;
            }
        }
        if (items.empty()) return false;
        if (items.size() < kMinItems && !loop) return false;   // a short run costs more to enter than it saves
        if (items[0].pc0 != pc0) return false;
        // The snapshot: every word from the first opcode to the two after the last
        sn.words = uint16_t((items.back().next + 4 - pc0) / 2);
        std::memcpy(sn.bytes, cpu.pomDirectHostAt(pc0), 2u * sn.words);
        if (cpu.getIRD() != items[0].op) return false;

        Asm a;
        if (!emit(a, Run{pc0, sn.words, sn.bytes}, items, loop)) return false;
        if (!a.finish()) return false;
        if (buf_.used() + a.byteSize() + 64 > buf_.capacity()) { dropAll(); return false; }
        if (!buf_.makeWritable()) return false;
        uint8_t* at = buf_.alloc(a.byteSize(), 16);
        if (!at) { buf_.makeExecutable(); return false; }
        std::memcpy(at, a.bytes(), a.byteSize());
        if (!buf_.makeExecutable()) return false;
        slot.code = reinterpret_cast<int (*)(CpuSeam*)>(at);
        return true;
    }

    static uint16_t word(const Run& s, unsigned i) { return uint16_t(s.bytes[2 * i] << 8 | s.bytes[2 * i + 1]); }

    static uint32_t branchTarget(CpuSeam& cpu, const Item& it) {
        if (it.d.op == Op::BccB) return it.pc0 + 2 + uint32_t(int32_t(int8_t(it.op & 0xFF)));
        return it.pc0 + 2 + uint32_t(int32_t(int16_t(cpu.pomDirectPeek(it.pc0 + 2))));
    }

    // ── Emission ────────────────────────────────────────────────────────
    // x19 the CpuSeam, x20 its clock field (the hot fields follow it),
    // w21 completed loop iterations, w22 the narrow-port penalty per word
    // (0 or 4), w23 the ATC step per word (0 or 1), x24 the deadline's
    // address, x25 the slice's end, w26 budget.accumulated, x27 the host
    // byte of the run's first word, x28 the clock. Temporaries w9-w14,
    // w16, w17. Never x15 (the encoder's far-offset scratch) nor x18.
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
        if (bytes == 1) a.ldrB(rt, 19, off); else if (bytes == 4) a.ldrW(rt, 19, off); else a.ldrX(rt, 19, off);
    }
    static void strFar(Asm& a, unsigned rt, uint32_t off, int bytes) {
        if (bytes == 1) a.strB(rt, 19, off); else if (bytes == 4) a.strW(rt, 19, off); else a.strX(rt, 19, off);
    }

    // The register file
    void ldR(Asm& a, unsigned wt, unsigned n) const { ldrHot(a, L_, wt, L_.r + 4 * n, 4); }
    void stR(Asm& a, unsigned wt, unsigned n) const { strHot(a, L_, wt, L_.r + 4 * n, 4); }
    void ldD(Asm& a, unsigned wt, unsigned n) const { ldR(a, wt, n); }
    void ldA(Asm& a, unsigned wt, unsigned n) const { ldR(a, wt, 8 + n); }
    void stA(Asm& a, unsigned wt, unsigned n) const { stR(a, wt, 8 + n); }
    // writeD<S>: the operand's bytes, the rest kept
    void writeD(Asm& a, unsigned n, int size, unsigned wv) const {
        if (size == 4) { stR(a, wv, n); return; }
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
        flagCond(a, L_.srN, Asm::MI);
        flagCond(a, L_.srZ, Asm::EQ);
        flag(a, L_.srV, 31);
        flag(a, L_.srC, 31);
    }
    void moveFlagsConst(Asm& a, int size, uint32_t v) const {
        const uint32_t m = size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu;
        const uint32_t msb = size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u;
        flagConst(a, L_.srN, (v & msb) != 0);
        flagConst(a, L_.srZ, (v & m) == 0);
        flag(a, L_.srV, 31);
        flag(a, L_.srC, 31);
    }
    // addsub<S> (x: also X) or cmp<S>: src w9, dst w10; the result in w11
    void arith(Asm& a, int size, bool sub, bool x, bool keep) const {
        const unsigned sh = unsigned(32 - 8 * size);
        if (sh) { a.lslW(9, 9, sh); a.lslW(10, 10, sh); }
        if (sub) a.subsW(11, 10, 9); else a.addsW(11, 10, 9);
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
                ldR(a, 9, d.ry); moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9);
                return true;
            case Op::MoveaR:
                ldR(a, 9, d.ry); if (sz == 2) a.sxtH(9, 9); stA(a, 9, d.rx);
                return true;
            case Op::AddqD: case Op::SubqD:
                a.movW(9, uint32_t(d.imm)); ldD(a, 10, d.ry);
                arith(a, sz, d.op == Op::SubqD, true, true); writeD(a, d.ry, sz, 11);
                return true;
            case Op::AddqA: case Op::SubqA:
                ldA(a, 9, d.ry);
                if (d.op == Op::AddqA) a.addImmW(9, 9, unsigned(d.imm)); else a.subImmW(9, 9, unsigned(d.imm));
                stA(a, 9, d.ry);
                return true;
            case Op::TstD:
                ldD(a, 9, d.ry); moveFlags(a, sz, 9);
                return true;
            case Op::AddR: case Op::SubR:
                ldR(a, 9, d.ry); ldD(a, 10, d.rx);
                arith(a, sz, d.op == Op::SubR, true, true); writeD(a, d.rx, sz, 11);
                return true;
            case Op::CmpR:
                ldR(a, 9, d.ry); ldD(a, 10, d.rx); arith(a, sz, true, false, false);
                return true;
            case Op::AndR: case Op::OrR:
                ldD(a, 9, d.ry); ldD(a, 10, d.rx);
                if (d.op == Op::AndR) a.andW(9, 9, 10); else a.orrW(9, 9, 10);
                moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9);
                return true;
            case Op::EorR:
                ldD(a, 9, d.rx); ldD(a, 10, d.ry); a.eorW(9, 9, 10);
                moveFlags(a, sz, 9); writeD(a, d.ry, sz, 9);
                return true;
            case Op::AddaR: case Op::SubaR:
                ldR(a, 9, d.ry); if (sz == 2) a.sxtH(9, 9); ldA(a, 10, d.rx);
                if (d.op == Op::AddaR) a.addW(10, 10, 9); else a.subW(10, 10, 9);
                stA(a, 10, d.rx);
                return true;
            case Op::CmpaR:
                ldR(a, 9, d.ry); if (sz == 2) a.sxtH(9, 9); ldA(a, 10, d.rx);
                arith(a, 4, true, false, false);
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
                flag(a, L_.srZ, 11);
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

    // The address a native mode forms (computeEA<C68020>), into w1; no
    // side effect. (An)+ and -(An) move the register after the probe.
    // Its extension words start after the immediate's (BTST #n, CMPI).
    void eaInto(Asm& a, const Run& s, const Item& it, uint32_t step) const {
        const DirectInstr& d = it.d;
        const unsigned e = it.firstExt + immWords(d);
        switch (d.mode) {
            case 2: case 3: ldA(a, 1, d.an); break;
            case 4: ldA(a, 1, d.an); a.subImmW(1, 1, step); break;
            case 5: ldA(a, 1, d.an); a.movW(9, uint32_t(int32_t(int16_t(word(s, e))))); a.addW(1, 1, 9); break;
            case 7: a.movW(1, uint32_t(int32_t(int16_t(word(s, e))))); break;
            default: a.movW(1, uint32_t(word(s, e)) << 16 | word(s, e + 1)); break;
        }
    }
    static unsigned immWords(const DirectInstr& d) {
        return d.op == Op::BtstImM ? 1u : d.op == Op::CmpiM ? (d.size == 4 ? 2u : 1u) : 0u;
    }
    void stepAn(Asm& a, const DirectInstr& d, uint32_t step) const {
        if (d.mode != 3 && d.mode != 4) return;
        ldA(a, 10, d.an);
        if (d.mode == 3) a.addImmW(10, 10, step); else a.subImmW(10, 10, step);
        stA(a, 10, d.an);
    }
    // runLoad and runStore on their window path (Plain), the probe a call.
    // Every refusal is decided before the first change.
    bool memBody(Asm& a, const Run& s, const Item& it, int refuseL, int smcL) const {
        const DirectInstr& d = it.d;
        const int sz = d.size;
        const uint32_t step = (d.an == 7 && sz == 1) ? 2u : uint32_t(sz);
        eaInto(a, s, it, step);
        a.movRegX(0, 19);
        a.movW(2, uint32_t(sz));
        a.ldrLiteralX(9, reinterpret_cast<uint64_t>(
            d.op == Op::StMove || d.op == Op::ClrM ? &storeProbe : d.op == Op::Rmw ? &rmwProbe : &loadProbe));
        a.blr(9);
        a.cbzX(0, refuseL);
        auto put = [&](unsigned w) {
            if (sz == 4) { a.rev32W(10, w); a.strW(10, 0, 0); }
            else if (sz == 2) { a.rev16W(10, w); a.strH(10, 0, 0); }
            else a.strB(w, 0, 0);
        };
        auto smc = [&] {
            // the store's bytes against the run's words: x0 + size - 1 - x27 < 2 * words + size - 1
            a.addImmX(10, 0, unsigned(sz - 1));
            a.subX(10, 10, 27);
            a.movW(11, 2u * s.words + unsigned(sz - 1));
            a.cmpX(10, 11);
            a.bCond(Asm::CC, smcL);
        };
        if (d.op == Op::ClrM) {
            // An, the flags, writeBuffer = 0, the write
            stepAn(a, d, step);
            moveFlagsConst(a, sz, 0);
            strHot(a, L_, 31, L_.writeBuffer, 2);
            put(31);
            smc();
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
            smc();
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
            // the store's bytes against the run's words: x0 + size - 1 - x27 < 2 * words + size - 1
            a.addImmX(10, 0, unsigned(sz - 1));
            a.subX(10, 10, 27);
            a.movW(11, 2u * s.words + unsigned(sz - 1));
            a.cmpX(10, 11);
            a.bCond(Asm::CC, smcL);
            return true;
        }
        if (sz == 4) { a.ldrW(9, 0, 0); a.rev32W(9, 9); }
        else if (sz == 2) { a.ldrH(9, 0, 0); a.rev16W(9, 9); }
        else a.ldrB(9, 0, 0);
        stepAn(a, d, step);
        switch (d.op) {
            case Op::LdMove: moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9); return true;
            case Op::LdMovea: if (sz == 2) a.sxtH(9, 9); stA(a, 9, d.rx); return true;
            case Op::LdTst: moveFlags(a, sz, 9); return true;
            case Op::LdCmp: ldD(a, 10, d.rx); arith(a, sz, true, false, false); return true;
            case Op::LdAdd: case Op::LdSub:
                ldD(a, 10, d.rx); arith(a, sz, d.op == Op::LdSub, true, true); writeD(a, d.rx, sz, 11);
                return true;
            case Op::LdAnd: case Op::LdOr:
                ldD(a, 10, d.rx);
                if (d.op == Op::LdAnd) a.andW(9, 9, 10); else a.orrW(9, 9, 10);
                moveFlags(a, sz, 9); writeD(a, d.rx, sz, 9);
                return true;
            case Op::CmpaM:
                if (sz == 2) a.sxtH(9, 9);
                ldA(a, 10, d.rx); arith(a, 4, true, false, false);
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
                flag(a, L_.srZ, 11);
                return true;
            default:
                return false;
        }
    }

    // budget.accumulated += cycles + the narrow-port penalty of `f` words,
    // then pomDirectCharge()'s fast path inline; its stalled path, the
    // deadline handler and the slice's end go to stubs
    void charge(Asm& a, std::vector<Stub>& stubs, unsigned cycles, unsigned f, const Post& post) const {
        a.addImmW(26, 26, cycles);
        for (unsigned i = 0; i < f; i++) a.addW(26, 26, 22);
        Stub exitS{a.label(), StubKind::Exit, post};
        Stub dueS{a.label(), StubKind::Due, post};
        Stub slowS{a.label(), StubKind::Slow, post};
        const int cont = a.label();
        slowS.cont = cont; slowS.exitL = exitS.label; slowS.dueL = dueS.label;
        a.cmpImmW(26, 2);
        a.bCond(Asm::LT, slowS.label);
        // step = accumulated & ~1, accumulated -= step, stalled = 0, clock += step
        a.emit(0x12000000u | (31u << 16) | (30u << 10) | (26u << 5) | 9u);   // AND w9, w26, #~1
        a.subW(26, 26, 9);
        strHot(a, L_, 31, L_.stalled, 4);
        a.addXuxtw(28, 28, 9);
        a.ldrX(9, 24, 0);
        a.cmpX(28, 9);
        a.bCond(Asm::GE, dueS.label);
        a.bind(cont);
        a.cmpX(28, 25);
        a.bCond(Asm::GE, exitS.label);
        stubs.push_back(exitS); stubs.push_back(dueS); stubs.push_back(slowS);
    }

    // The stalled branch of pomDirectCharge(), out of line: accumulated has
    // the cycles added and is below 2. 0: go on, 1: the slice's end, 2: the
    // deadline (its handler is the stub's to call).
    static int chargeSlow(CpuSeam* cpu) { return cpu->pomDirectChargeStalled(); }

    bool emit(Asm& a, const Run& s, const std::vector<Item>& items, bool loop) const {
        const int n = int(items.size());
        unsigned loopF = 0;
        std::vector<Stub> stubs;
        std::vector<int> bodyL(static_cast<size_t>(n));
        for (int i = 0; i < n; i++) bodyL[size_t(i)] = a.label();
        const int ret0 = a.label();
        const int tail = a.label();
        const int tailDue = a.label();

        // Prologue
        a.stpPreX(29, 30, 31, -96);
        a.stpX(19, 20, 31, 16); a.stpX(21, 22, 31, 32); a.stpX(23, 24, 31, 48);
        a.stpX(25, 26, 31, 64); a.stpX(27, 28, 31, 80);
        a.movRegX(19, 0);
        a.address(20, 19, L_.clock);
        a.movW(21, 0);
        ldrFar(a, 22, L_.fwNarrow, 1); a.lslW(22, 22, 2);
        ldrFar(a, 23, L_.fwAtc, 1);
        ldrFar(a, 24, L_.batchDeadline, 8);
        ldrFar(a, 25, L_.target, 8);
        ldrHot(a, L_, 26, L_.accumulated, 4);
        ldrHot(a, L_, 28, L_.clock, 8);
        // x27 = the host byte of the run's first word
        ldrFar(a, 9, L_.fwHost, 8); ldrFar(a, 10, L_.fwBase, 4);
        a.movW(11, s.pc0); a.subW(11, 11, 10); a.addXuxtw(27, 9, 11);

        auto linearPost = [&](int i) {
            const Item& it = items[size_t(i)];
            Post p;
            const unsigned k = (it.next - s.pc0) / 2;
            p.pc = it.next + 2; p.ird = word(s, k); p.irc = word(s, k + 1);
            p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = it.fetches; p.cumF = it.cumF; p.count = unsigned(i) + 1;
            p.fclData = it.fclData;
            return p;
        };
        // A refusal before item i: the state after item i - 1
        auto refuse = [&](int i) {
            if (i > 0) {
                Stub st{a.label(), StubKind::Exit, linearPost(i - 1)};
                stubs.push_back(st);
                return st.label;
            }
            Stub st{a.label(), StubKind::Refuse0, Post{}};
            stubs.push_back(st);
            return st.label;
        };

        for (int i = 0; i < n; i++) {
            const Item& it = items[size_t(i)];
            const DirectInstr& d = it.d;
            a.bind(bodyL[size_t(i)]);
            if (memoryOp(d.op)) {
                const int smcL = a.label();
                if (!memBody(a, s, it, refuse(i), smcL)) return false;
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) { Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st); }
                if (d.op == Op::StMove || d.op == Op::Rmw || d.op == Op::ClrM) {
                    // A store into the run's own words: the instruction
                    // completes, then the run returns (its next entry
                    // compares its words again)
                    const int after = a.label();
                    if (i < n - 1) a.b(after);
                    a.bind(smcL);
                    charge(a, stubs, d.cycles, it.fetches, p);
                    Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st);
                    a.bind(after);
                }
                continue;
            }
            if (!terminator(d.op)) {
                if (!body(a, s, it)) return false;
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) { Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st); }
                continue;
            }
            // Bcc, BRA, DBcc: taken, the run's loop when it is the last item
            // and goes back to the start, else an exit; Bcc not taken goes on
            const bool last = i == n - 1, back = last && loop;
            const uint32_t target = d.op == Op::BccB ? it.pc0 + 2 + uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                     : it.pc0 + 2 + uint32_t(int32_t(int16_t(word(s, it.firstExt))));
            const unsigned cumBefore = it.cumF - it.fetches;
            const bool inSnap = target >= s.pc0 && target + 4 <= s.pc0 + 2u * s.words;
            Post taken;
            taken.pc = target + 2; taken.target = target;
            taken.runtime = !inSnap;
            if (inSnap) { const unsigned k = (target - s.pc0) / 2; taken.ird = word(s, k); taken.irc = word(s, k + 1); }
            taken.pc0Done = it.pc0; taken.prevIdx = i - 1; taken.f = 2; taken.cumF = cumBefore + 2;
            taken.count = unsigned(i) + 1;
            const int refuseL = refuse(i);
            auto nearCheck = [&] {
                // near(): the window covers both words at the target
                if (inSnap) return;
                // (w14, w16, w17: DBcc holds Dn in w9)
                ldrFar(a, 14, L_.fwBase, 4); ldrFar(a, 16, L_.fwLimit, 4);
                a.movW(17, target); a.subW(17, 17, 14); a.cmpW(17, 16); a.bCond(Asm::CS, refuseL);
                a.addImmW(17, 17, 2); a.cmpW(17, 16); a.bCond(Asm::CS, refuseL);
            };
            auto takenEnd = [&](unsigned cycles) {
                charge(a, stubs, cycles, 2, taken);
                if (back) {
                    a.addImmW(21, 21, 1);
                    a.b(bodyL[0]);
                } else {
                    Stub st{a.label(), StubKind::Exit, taken}; a.b(st.label); stubs.push_back(st);
                }
            };
            if (back) loopF = taken.cumF;
            if (d.op == Op::Dbcc) {
                if (target & 1) return false;
                // the condition true or the counter at zero: Moira's
                cond(a, d.imm, refuseL);
                ldD(a, 9, d.ry);
                a.movW(10, 0xFFFF); a.andW(10, 9, 10); a.cbzW(10, refuseL);
                nearCheck();
                // Dn.w -= 1
                a.subImmW(10, 9, 1); a.bfiW(9, 10, 0, 16); stR(a, 9, d.ry);
                takenEnd(6);
                continue;
            }
            // Bcc/BRA
            const int takenL = a.label();
            cond(a, d.imm, takenL);
            {   // not taken: .B prefetch (4), .W readExt + prefetch (6)
                Post p = linearPost(i);
                charge(a, stubs, d.op == Op::BccB ? 4 : 6, it.fetches, p);
                if (last) { Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st); }
                else a.b(bodyL[size_t(i) + 1]);
            }
            a.bind(takenL);
            if (target & 1) { a.b(refuseL); continue; }
            nearCheck();
            takenEnd(d.imm == 0 ? 10 : 6);
        }

        // Stubs: set the exit registers, then the common tail
        //   w9 pc, w10 ird, w11 irc, w12 pc0 of the completed instruction,
        //   w13 its predecessor's (Due), w14 its fetches, w16 fetches since
        //   entry, w17 instructions since entry
        const unsigned loopLen = unsigned(n);
        for (size_t k = 0; k < stubs.size(); k++) {
            const Stub st = stubs[k];
            a.bind(st.label);
            if (st.kind == StubKind::Slow) {
                strHot(a, L_, 26, L_.accumulated, 4);
                strHot(a, L_, 28, L_.clock, 8);
                a.movRegX(0, 19);
                a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&chargeSlow));
                a.blr(9);
                ldrHot(a, L_, 26, L_.accumulated, 4);
                ldrHot(a, L_, 28, L_.clock, 8);
                a.cbzW(0, st.cont);
                a.cmpImmW(0, 2);
                a.bCond(Asm::EQ, st.dueL);
                a.b(st.exitL);
                continue;
            }
            if (st.kind == StubKind::Refuse0) {
                if (loop) {
                    // after a back edge: the state after the loop's branch
                    a.cbzW(21, ret0);
                    Post p;
                    p.pc = s.pc0 + 2; p.ird = word(s, 0); p.irc = word(s, 1);
                    p.pc0Done = items.back().pc0; p.prevIdx = n - 2; p.f = 2; p.cumF = 0; p.count = 0;
                    emitPost(a, s, items, p, loop, loopLen, loopF);
                    a.b(tail);
                } else {
                    a.b(ret0);
                }
                continue;
            }
            emitPost(a, s, items, st.post, loop, loopLen, loopF);
            a.b(st.kind == StubKind::Due ? tailDue : tail);
        }

        // The common tail
        auto storeCommon = [&] {
            strHot(a, L_, 28, L_.clock, 8);
            strHot(a, L_, 26, L_.accumulated, 4);
            strHot(a, L_, 9, L_.pc, 4);
            strHot(a, L_, 10, L_.ird, 2);
            strHot(a, L_, 11, L_.irc, 2);
            strHot(a, L_, 11, L_.readBuffer, 2);
            a.mulW(9, 22, 14);
            strHot(a, L_, 9, L_.penalty, 4);
            ldrFar(a, 9, L_.icounter, 1);
            a.emit(0x1B000000u | (16u << 16) | (9u << 10) | (23u << 5) | 9u);   // MADD w9, w23, w16, w9
            a.movW(10, 3); a.andW(9, 9, 10);
            strFar(a, 9, L_.icounter, 1);
            ldrHot(a, L_, 9, L_.ipl, 1);
            strHot(a, L_, 9, L_.regIpl, 1);
        };
        auto epilogue = [&](unsigned countReg) {
            a.movRegW(0, countReg);
            a.ldpX(19, 20, 31, 16); a.ldpX(21, 22, 31, 32); a.ldpX(23, 24, 31, 48);
            a.ldpX(25, 26, 31, 64); a.ldpX(27, 28, 31, 80);
            a.ldpPostX(29, 30, 31, 96);
            a.ret();
        };
        a.bind(tail);
        storeCommon();
        // pomDirectEnd: prev_pc0 = pc0 (the completed instruction), pc0 = pc - 2
        strHot(a, L_, 12, L_.prevPc0, 4);
        ldrHot(a, L_, 9, L_.pc, 4); a.subImmW(9, 9, 2); strHot(a, L_, 9, L_.pc0, 4);
        epilogue(17);

        a.bind(tailDue);
        storeCommon();
        // the handler runs inside pomDirectEnd's charge, before pc0 moves
        strHot(a, L_, 12, L_.pc0, 4);
        strHot(a, L_, 13, L_.prevPc0, 4);
        a.movRegW(21, 17);
        a.movRegX(0, 19);
        ldrFar(a, 9, L_.batchDue, 8);
        a.blr(9);
        ldrHot(a, L_, 12, L_.pc0, 4);
        strHot(a, L_, 12, L_.prevPc0, 4);
        ldrHot(a, L_, 9, L_.pc, 4); a.subImmW(9, 9, 2); strHot(a, L_, 9, L_.pc0, 4);
        epilogue(21);

        a.bind(ret0);
        a.movW(17, 0);
        epilogue(17);
        return true;
    }

    // Exit registers for a Post (see emit)
    void emitPost(Asm& a, const Run& s, const std::vector<Item>& items, const Post& p, bool loop,
                  unsigned loopLen, unsigned loopF) const {
        // The function code pins of the last bus cycle
        if constexpr (MOIRA_EMULATE_FC) {
            a.movW(9, p.fclData ? moira::FC::USER_DATA : moira::FC::USER_PROG);
            strHot(a, L_, 9, L_.fcl, 1);
        }
        a.movW(17, p.count);
        a.movW(16, p.cumF);
        if (loop) {
            a.movW(9, loopLen);
            a.emit(0x1B000000u | (9u << 16) | (17u << 10) | (21u << 5) | 17u);   // MADD w17, w21, w9, w17
            a.movW(9, loopF);
            a.emit(0x1B000000u | (9u << 16) | (16u << 10) | (21u << 5) | 16u);   // MADD w16, w21, w9, w16
        }
        a.movW(9, p.pc);
        if (p.runtime) {
            a.movW(10, p.target - s.pc0);
            a.addXsxtw(10, 27, 10);
            a.ldrH(11, 10, 2);
            a.ldrH(10, 10, 0);
            a.rev16W(10, 10);
            a.rev16W(11, 11);
        } else {
            a.movW(10, p.ird);
            a.movW(11, p.irc);
        }
        a.movW(12, p.pc0Done);
        if (p.prevIdx >= 0) a.movW(13, items[size_t(p.prevIdx)].pc0);
        else if (loop) {
            // the first item: after a back edge its predecessor is the branch
            const int keep = a.label(), done = a.label();
            a.cbzW(21, keep);
            a.movW(13, items.back().pc0);
            a.b(done);
            a.bind(keep);
            ldrHot(a, L_, 13, L_.prevPc0, 4);
            a.bind(done);
        } else {
            ldrHot(a, L_, 13, L_.prevPc0, 4);
        }
        a.movW(14, p.f);
    }
};

#endif  // POM68K_NATIVE040
