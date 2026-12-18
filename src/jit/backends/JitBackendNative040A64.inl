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
// NEG, NOT, EXG, Scc, LEA in every mode, the bit instructions on Dn, NOP),
// the data operands at (An), (An)+, -(An), (d16,An), (d8,An,Xn) in the
// brief format, abs.W and abs.L (MOVE to and from a register and between
// two of them, MOVEM, TST, CMP, CMPA, CMPI, BTST, ADD/SUB/AND/OR, and the
// read-modify-write ADD/SUB/AND/OR/EOR and CLR), Bcc, which goes on when
// not taken, and BSR and RTS, which end it. It ends at the first other
// instruction, at BRA or DBcc, or at a branch back to its own start, which
// makes it a loop run again in place.
// Each instruction keeps the boundary contract direct040 gives it
// (jit::CpuSeam § Stage S4a): its registers and flags, its fetches through
// the core's window (an instruction-ATC counter step per word when the
// window's translation is an ATC hit, 4 cycles per word on a narrow port,
// the IPL sampled), its data accesses as pomDirectProbe() accepts them
// (through the run's data TLB inline, else the probe out of line, which
// fills the TLB; a refusal returns before the instruction, which direct040
// or Moira then runs; so does a store into the run's own words), each data
// cycle's step of the data ATC counter, then its cycles through
// pomDirectCharge()'s arithmetic — so the clock, budget.accumulated and
// budget.stalled move as Moira's syncCyclePenalty() moves them, and the
// wrapper's deadline handler runs exactly where it runs under direct040.
// Every refusal is decided before the instruction's first effect (an
// instruction with two accesses proves both, then makes their data cycles).

// What a run may assume, and where each assumption is checked:
//   * the instruction words: the run is compiled from a snapshot of every
//     word it decodes or prefetches (its opcode and extension words, and
//     the two words after it), and is entered only while the window covers
//     all of them, they are byte for byte the snapshot, and the prefetch
//     queue holds the first two (tryRun). A store that would land on them
//     is refused; a store elsewhere cannot change them.
//   * the window (host, base, limit, epoch, supervisor bit, ATC, port
//     width) and the CPU flags: only a device changes them, and a device
//     runs only from the deadline handler (a data access the probe accepts
//     is plain memory), after which the run returns.
//   * the batched charge (CpuSeam::pomBatchDeadline set) and no trace (T0,
//     T1 clear): checked at entry.
//   * the data TLB's key (CpuSeam::pomNativeDataKey(): the data
//     translation epoch, the supervisor bit, the map generation, the dtlb
//     flush epoch, the probe's preconditions): synchronised at entry; only
//     an instruction a run does not compile, or a device from the deadline
//     handler, moves it (a store to a page table changes no ATC entry).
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

// The instructions a run compiles, and the branches that end or loop it
constexpr bool nativeCompilable(Op o) {
    switch (o) {
        case Op::Moveq: case Op::MoveDD: case Op::MoveaR: case Op::AddqD: case Op::SubqD:
        case Op::AddqA: case Op::SubqA: case Op::TstD: case Op::AddR: case Op::SubR:
        case Op::CmpR: case Op::AndR: case Op::OrR: case Op::EorR: case Op::AddaR:
        case Op::SubaR: case Op::CmpaR: case Op::ExtW: case Op::ExtL: case Op::SwapD:
        case Op::ClrD: case Op::NegD: case Op::NotD: case Op::ExgDD: case Op::ExgAA:
        case Op::ExgDA: case Op::LeaAi: case Op::LeaDi: case Op::Nop: case Op::ImmD:
        case Op::SccD: case Op::BitImD: case Op::BitDD: case Op::MoveImm: case Op::LeaG: case Op::MoveSrD:
        case Op::Pea: case Op::LinkW: case Op::Unlk: case Op::ShiftD: case Op::BitFieldD: case Op::Move16:
        // a data operand at (An), (An)+, -(An), (d16,An), abs.W, abs.L
        case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp: case Op::LdAdd:
        case Op::LdSub: case Op::LdAnd: case Op::LdOr: case Op::CmpaM: case Op::StMove:
        case Op::Rmw: case Op::ClrM: case Op::BtstImM: case Op::BtstDnM: case Op::CmpiM:
        case Op::MoveMM: case Op::MovemLoad: case Op::MovemStore:
            return true;
        default:
            return false;
    }
}
constexpr bool nativeTerminator(Op o) { return o == Op::BccB || o == Op::BccW || o == Op::Dbcc; }
// BSR, JSR, JMP and RTS end a run (they never start one: a run is two items at least)
constexpr bool nativeCall(Op o) {
    return o == Op::BsrB || o == Op::BsrW || o == Op::BsrL || o == Op::Rts || o == Op::Rtd ||
           o == Op::Jsr || o == Op::Jmp;
}
constexpr size_t kNativeOps = size_t(Op::Move16) + 1;
constexpr std::array<bool, kNativeOps> nativeStartableTable() {
    std::array<bool, kNativeOps> t{};
    for (size_t i = 0; i < kNativeOps; i++) t[i] = nativeCompilable(Op(i)) || nativeTerminator(Op(i));
    return t;
}

constexpr std::array<bool, kNativeOps> kNativeStartable = nativeStartableTable();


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
    static constexpr int kMaxInstrs = 64;
    static constexpr int kMaxWords = 256;
    static constexpr int kSlots = 32768;
    static constexpr uint16_t kHot = 16;
    static constexpr size_t kMinItems = 2;
    // Development counters (an A/B switch, off: no cost)
    static constexpr bool kStats = false;
    static inline uint64_t opsLeft_[80] = {};
    static inline uint64_t opsZero_[80] = {};
    static inline std::unordered_map<uint32_t, uint64_t> zeroPc_;
    struct Stats { uint64_t looked = 0, entered = 0, zero = 0, instrs = 0, compiled = 0, refused = 0, invalid = 0, notEnterable = 0, evicted = 0, drops = 0, bytes = 0; };
    Stats st_;
public:
    ~Native040Backend() override {
        if (kStats && st_.looked)
            std::fprintf(stderr, "[native040] looked %llu entered %llu zero %llu instrs %llu compiled %llu refused %llu invalid %llu notEnterable %llu\n",
                (unsigned long long)st_.looked, (unsigned long long)st_.entered, (unsigned long long)st_.zero,
                (unsigned long long)st_.instrs, (unsigned long long)st_.compiled, (unsigned long long)st_.refused,
                (unsigned long long)st_.invalid, (unsigned long long)st_.notEnterable);
        if (kStats && st_.looked) std::fprintf(stderr, "[native040] evicted %llu drops %llu bytes %llu\n", (unsigned long long)st_.evicted, (unsigned long long)st_.drops, (unsigned long long)st_.bytes);
        if (kStats && st_.looked) for (int i = 0; i < 80; i++) if (opsZero_[i]) std::fprintf(stderr, "zero op %d %llu\n", i, (unsigned long long)opsZero_[i]);
        if (kStats && st_.looked) for (auto& [pc, n] : zeroPc_) if (n > 100000) std::fprintf(stderr, "zero pc %08x %llu\n", pc, (unsigned long long)n);
        if (kStats && st_.looked) for (int i = 0; i < 80; i++) if (opsLeft_[i]) std::fprintf(stderr, "left op %d %llu\n", i, (unsigned long long)opsLeft_[i]);
    }
private:
    static constexpr size_t kCodeBytes = 32u << 20;

    // A compiled run (or a refusal) of one logical address: kept for the
    // life of the code buffer, so that a run the hot index evicts is found
    // again without compiling it again
    struct Snap {
        uint32_t base = 0;           // the snapshot's lowest address (a followed BRA may go below pc0)
        uint16_t words = 0;          // snapshot length
        uint8_t bytes[2 * kMaxWords];
    };
    // What an exit stub hands the common exit: the state after the
    // instruction just completed, as compiled (emit's Post)
    struct PostRec {
        uint32_t pc = 0, target = 0, pc0Done = 0, prevPc0 = 0, lastPc0 = 0;
        uint32_t f = 0, cumF = 0, count = 0, loopLen = 0, loopF = 0;
        uint16_t ird = 0, irc = 0;
        uint8_t words = 0;           // 0 the static ird/irc, 1 read at target, 2 read at the RTS/JSR target
        uint8_t prev = 0;            // 0 prevPc0, 1 the CPU's, 2 lastPc0 after a back edge else the CPU's
        bool fclData = false;
        bool iplAfterCharge = false; // the instruction samples the IPL after its charge (BFxxx Dn)
    };
    struct RunRec {
        int (*code)(CpuSeam*) = nullptr;
        bool refused = false;        // nothing worth a run starts here
        Snap snap;
        std::vector<PostRec> posts;  // the exits of its code
    };
    // The hot index, looked up at every step: direct-mapped, backed by runs_
    struct Slot {
        uint32_t pc0 = 1;            // odd: empty
        uint16_t heat = 0;
        RunRec* rec = nullptr;
    };
    std::vector<Slot> slots_ = std::vector<Slot>(kSlots);
    std::unordered_map<uint32_t, std::unique_ptr<RunRec>> runs_;
    CodeBuffer buf_;
    bool bufReady_ = false;
    bool layoutOk_ = false;
    bool layoutTried_ = false;
    CpuSeam::PomNativeLayout L_{};

    // The data TLB the runs read inline: per direction, 64 logical 4 KB
    // pages whose accesses pomDirectProbe() accepts and whose host bytes
    // are contiguous (the board's dataSpan() covers the page), each with the
    // data ATC counter's step of an access (1 with the MMU on) and the host
    // address of the page's byte 0 minus its logical address. Filled by the
    // out-of-line probes after a hit; valid while the key it was filled
    // under holds (tlbSync(), at every entry). A write entry is filled only
    // for a page with no translated code in it (CodeGuard): a page that
    // gains some flushes the dtlb epoch, so the inline store owes no note.
    struct TlbEntry { uint32_t page = ~0u; uint32_t step = 0; uintptr_t delta = 0; };
    static constexpr unsigned kTlb = 64;
    struct Tlb { TlbEntry r[kTlb]; TlbEntry w[kTlb]; };
    static_assert(sizeof(TlbEntry) == 16 && offsetof(Tlb, w) == 16 * kTlb, "the emitted TLB lookup's layout");
    Tlb tlb_;
    CpuSeam::PomNativeDataKey tlbKey_{};

    POM_DIRECT_INLINE void tlbSync(const CpuSeam& cpu) {
        const CpuSeam::PomNativeDataKey k = cpu.pomNativeDataKey();
        if (k == tlbKey_) [[likely]] return;
        tlbReset(k);
    }
    void tlbReset(const CpuSeam::PomNativeDataKey& k) {
        tlbKey_ = k;
        tlb_ = Tlb{};
    }
    // After a probe that accepted [ea, ea + size) at host p (physical phys)
    void tlbFill(CpuSeam& cpu, uint32_t ea, bool write, const uint8_t* p, uint32_t phys) {
        tlbSync(cpu);
        if (!tlbKey_.open) return;
        const uint32_t lo = phys & ~0xFFFu;
        uint32_t len = 0;
        uint8_t* q = cpu.pomDataSpanFn ? cpu.pomDataSpanFn(cpu.pomDataSpanSelf, lo, len, write) : nullptr;
        if (!q || len < 4096 || q + (phys - lo) != p) return;
        if (write) {
            if (const CodeGuard* g = cpu.pomGuard; g && g->pageMap) {
                const uint32_t first = lo >> CodeGuard::kShift, count = 4096u >> CodeGuard::kShift;
                for (uint32_t i = first; i < first + count && i < g->pages; i++)
                    if (g->pageMap[i]) return;
            }
        }
        const uint32_t page = ea >> 12;
        TlbEntry& e = (write ? tlb_.w : tlb_.r)[page & (kTlb - 1)];
        e.page = page;
        e.step = tlbKey_.mmu ? 1u : 0u;
        e.delta = reinterpret_cast<uintptr_t>(q) - (uintptr_t(page) << 12);
    }
    static Native040Backend* self(CpuSeam* c) {
        return static_cast<Native040Backend*>(static_cast<Backend*>(c->pomDirectBackend));
    }

    void dropAll() {
        for (Slot& s : slots_) s = Slot{};
        runs_.clear();
        if (bufReady_) buf_.reset();
    }

    // The engine's direct step: a run where one is compiled and its entry
    // conditions hold, else direct040's step.
    // A run starts only on an instruction it compiles: the others (a
    // memory operand, most of all) go straight to direct040's handler.
    // One call goes on from step to step while the engine's loop would
    // (Engine::runDirectWindow: the clock below the slice's end, the CPU
    // flags idle), so that the steps between two runs cost no return to it;
    // it returns what it retired at the first instruction neither a run nor
    // direct040 takes (the engine's execute()), or at the loop's own exit.
    // (The engine's opcode histogram, a diagnostic, sees the first step of
    // each call, as it already saw a run as one step.)
    static int nativeStep(CpuSeam& cpu) {
        int done = 0;
        auto* self = static_cast<Native040Backend*>(static_cast<Backend*>(cpu.pomDirectBackend));
        for (;;) {
            const DirectInstr& d = decoded_[cpu.getIRD()];
            int k = 0;
            if (kNativeStartable[size_t(d.op)]) k = self->tryRun(cpu);
            if (!k) {
                if constexpr (kStats) opsLeft_[size_t(d.op)]++;
                if (!d.run(cpu, d)) return done;
                k = 1;
            }
            done += k;
            if (cpu.getClock() >= cpu.pomDirectTarget || !cpu.pomJitIdle()) return done;
        }
    }

    int tryRun(CpuSeam& cpu) {
        const moira::Registers& r = cpu.pomReg();
        if (!cpu.pomBatchDeadline || r.sr.t0 || r.sr.t1) return 0;   // a run needs both
        const uint32_t pc0 = r.pc - 2;   // the opcode in ird (getPC() is pc0)
        if constexpr (kStats) st_.looked++;
        Slot& s = slots_[(pc0 >> 1) & (kSlots - 1)];
        if (s.pc0 != pc0) {
            if constexpr (kStats) st_.evicted++;
            auto it = runs_.find(pc0);
            s.pc0 = pc0; s.heat = 1; s.rec = it == runs_.end() ? nullptr : it->second.get();
            if (!s.rec || !s.rec->code) return 0;
        }
        RunRec* rec = s.rec;
        if (!rec || !rec->code) {
            if ((rec && rec->refused) || ++s.heat < (cpu.pomDirectHot > 0 ? cpu.pomDirectHot : kHot)) return 0;
            if (!rec) {
                auto& slot = runs_[pc0];
                if (!slot) slot = std::make_unique<RunRec>();
                rec = s.rec = slot.get();
            }
            if (!compileRun(cpu, pc0, *rec)) {
                if (!s.rec) return 0;   // the buffer was dropped
                rec->refused = true; if constexpr (kStats) st_.refused++; return 0;
            }
            if constexpr (kStats) st_.compiled++;
        }
        const Snap& sn = rec->snap;
        tlbSync(cpu);
        if (!enterable(cpu, pc0, sn)) {
    // The words changed under the run: compile again once hot
            if (!sameWords(cpu, pc0, sn)) { rec->code = nullptr; s.heat = 0; if constexpr (kStats) st_.invalid++; }
            if constexpr (kStats) st_.notEnterable++;
            return 0;
        }
        const int k = rec->code(&cpu);
        if constexpr (kStats) { st_.entered++; st_.instrs += unsigned(k); if (!k) { st_.zero++; opsZero_[size_t(decoded_[cpu.getIRD()].op)]++; zeroPc_[pc0]++; } }
        return k;
    }

    static uint16_t snapWord(const Snap& s, uint32_t addr) {
        const uint32_t o = addr - s.base;
        return uint16_t(s.bytes[o] << 8 | s.bytes[o + 1]);
    }
    static bool sameWords(CpuSeam& cpu, uint32_t pc0, const Snap& s) {
        if (!cpu.pomDirectCoversSpan(s.base, s.words)) return true;   // not provable here: keep
        if (cpu.getIRD() != snapWord(s, pc0)) return true;
        return std::memcmp(cpu.pomDirectHostAt(s.base), s.bytes, 2u * s.words) == 0;
    }
    static bool enterable(CpuSeam& cpu, uint32_t pc0, const Snap& s) {
        if (!cpu.pomDirectCoversSpan(s.base, s.words)) return false;
        if (cpu.getIRD() != snapWord(s, pc0) || cpu.getIRC() != snapWord(s, pc0 + 2)) return false;
        return std::memcmp(cpu.pomDirectHostAt(s.base), s.bytes, 2u * s.words) == 0;
    }

    // ── Compilation ─────────────────────────────────────────────────────
    struct Item {
        DirectInstr d;
        uint16_t op = 0;
        uint32_t pc0 = 0;      // address of the opcode
        uint32_t next = 0;     // address of the next opcode
        unsigned fetches = 0;  // words fetched when it falls through
        unsigned cumF = 0;     // fetches of items 0..this (falling through)
        unsigned firstExt = 0; // word index of its first extension word (from the snapshot's base)
        bool follow = false;   // a BRA the run follows to its target, the next item
        bool fclData = false;  // its last bus cycle is a data write (-(An) store)
    };
    // What the CPU holds after an instruction: the exit stubs store it
    struct Post {
        uint32_t pc = 0;           // reg.pc
        uint16_t ird = 0, irc = 0; // when !runtime
        bool runtime = false;      // words read from the window at `target`
        uint32_t target = 0;
        bool dynamic = false;      // the target at [sp, #kTarget] (RTS), words read from the window
        uint32_t pc0Done = 0;      // the instruction just completed
        int prevIdx = -1;          // its predecessor (for the deadline handler), -1: memory
        unsigned f = 0;            // its fetches (its narrow-port penalty)
        unsigned cumF = 0;         // fetches since the iteration began
        unsigned count = 0;        // instructions since the iteration began
        bool fclData = false;      // FC pins left at user data, not user program
        bool iplAfterCharge = false; // BFxxx Dn: its charge precedes its last prefetch
    };
    enum class StubKind : uint8_t { Exit, Due, Slow, Refuse0 };
    struct Stub { int label; StubKind kind; Post post; int cont = -1; uint32_t idx = 0; };

    static bool compilable(Op o) { return nativeCompilable(o); }
    static bool terminator(Op o) { return nativeTerminator(o); }
    static bool callOp(Op o) { return nativeCall(o); }
    static bool memoryOp(Op o) {
        switch (o) {
            case Op::LdMove: case Op::LdMovea: case Op::LdTst: case Op::LdCmp: case Op::LdAdd:
            case Op::LdSub: case Op::LdAnd: case Op::LdOr: case Op::CmpaM: case Op::StMove:
            case Op::Rmw: case Op::ClrM: case Op::BtstImM: case Op::BtstDnM: case Op::CmpiM:
            case Op::MoveMM: case Op::MovemLoad: case Op::MovemStore:
                return true;
            default:
                return false;
        }
    }
    // The frame's scratch slot (sp + kScratch)
    static constexpr uint32_t kScratch = 96;
    static constexpr uint32_t kTarget = 104;   // RTS, JSR (An): the target
    static constexpr uint32_t kSlowIdx = 112;  // the stalled charge: its post's index
    static constexpr uint32_t kSlowRet = 120;  // and its continuation
    // The modes a run addresses itself; indexed and PC-relative stay with direct040
    static bool nativeMode(uint8_t m) { return m == 2 || m == 3 || m == 4 || m == 5 || m == 6 || m == 7 || m == 8; }

    // The probe of a span (MOVE <mem>,<mem>'s each side, MOVEM's whole
    // list): `flags` >> 8 data cycles, bit 0 a write (the guard noted per
    // word: a note for a store then refused asks the guard about a store
    // direct040 or Moira makes next, and under native040 no block is cached)
    static uint8_t* spanProbe(CpuSeam* c, uint32_t ea, uint32_t span, uint32_t flags) {
        const bool write = flags & 1;
        uint32_t phys;
        uint8_t* p = c->pomDirectProbe(ea, span, write, phys);
        if (p) {
            for (uint32_t i = 0; i < (flags >> 8); i++) c->pomDirectDataCycle();
            if (write)
                for (uint32_t o = 0; o < span; o += 2) c->pomDirectNote(phys + o, span == 1 ? 1 : 2);
            self(c)->tlbFill(*c, ea, write, p, phys);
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
    struct Run { uint32_t pc0; uint32_t base; uint16_t words; const uint8_t* bytes; };

    // An indexed operand in the 68020's full format stays with direct040
    // (and Moira), and so does a MOVE whose destination is indexed by the
    // register its source's (An)+ or -(An) moves (direct040's own refusals)
    static bool extOk(CpuSeam& cpu, uint32_t pc, const DirectInstr& d) {
        auto ext = [&](unsigned k) { return cpu.pomDirectPeek(pc + 2 + 2 * k); };
        auto brief = [&](uint8_t mode, unsigned k) { return (mode != 6 && mode != 10) || !(ext(k) & 0x100); };
        if (d.op == Op::LeaG || d.op == Op::Jsr || d.op == Op::Jmp) return brief(d.mode, 0);
        if (!memoryOp(d.op)) return true;
        const unsigned k = immWords(d);
        if (!brief(d.mode, k)) return false;
        if (d.op == Op::MoveMM) {
            const unsigned dk = unsigned(eaExt(d.mode));
            if (!brief(d.dm, dk)) return false;
            if ((d.mode == 3 || d.mode == 4) && d.dm == 6 && (ext(dk) >> 12) == 8u + d.an) return false;
        }
        return true;
    }
    static uint32_t callTarget(CpuSeam& cpu, uint32_t pc, Op o, uint16_t op) {
        auto ext = [&](unsigned k) { return cpu.pomDirectPeek(pc + 2 + 2 * k); };
        if (o == Op::BsrB) return pc + 2 + uint32_t(int32_t(int8_t(op & 0xFF)));
        if (o == Op::BsrW) return pc + 2 + uint32_t(int32_t(int16_t(ext(0))));
        if (o == Op::BsrL) return pc + 2 + (uint32_t(ext(0)) << 16 | ext(1));
        if (o == Op::Jsr || o == Op::Jmp) {
            switch (decode(op).mode) {
                case 7: return uint32_t(int32_t(int16_t(ext(0))));
                case 8: return uint32_t(ext(0)) << 16 | ext(1);
                case 9: return pc + 2 + uint32_t(int32_t(int16_t(ext(0))));
                default: return 0;   // (An), (d16,An): at run time
            }
        }
        return 0;
    }

    bool compileRun(CpuSeam& cpu, uint32_t pc0, RunRec& rec) {
        if (!prepare(cpu)) return false;
        Snap& sn = rec.snap;
        // Decode from the window, as far as the run goes
        std::vector<Item> items;
        uint32_t pc = pc0;
        unsigned cum = 0;
        bool loop = false;
        // The snapshot's span [lo, hi): every item's words and the two after
        uint32_t lo = pc0, hi = pc0;
        for (int i = 0; i < kMaxInstrs; i++) {
            if (!cpu.pomDirectCoversSpan(pc, 1)) break;
            const uint16_t op = cpu.pomDirectPeek(pc);
            DirectInstr d = decode(op);
            if (!compilable(d.op) && !terminator(d.op) && !(callOp(d.op) && i > 0)) break;
            if (!cpu.pomDirectCoversSpan(pc, d.words + 2u)) break;   // its words and the two after
            const uint32_t nlo = pc < lo ? pc : lo;
            const uint32_t nhi = pc + 2u * d.words + 4 > hi ? pc + 2u * d.words + 4 : hi;
            if ((nhi - nlo) / 2 > kMaxWords || !cpu.pomDirectCoversSpan(nlo, (nhi - nlo) / 2)) break;
            if (memoryOp(d.op) && !nativeMode(d.mode)) break;
            if (d.op == Op::MoveMM && !nativeMode(d.dm)) break;
            if (!extOk(cpu, pc, d)) break;
            if ((d.op == Op::BsrB || d.op == Op::BsrW || d.op == Op::BsrL || d.op == Op::Jsr || d.op == Op::Jmp) &&
                (callTarget(cpu, pc, d.op, op) & 1)) break;
            lo = nlo; hi = nhi;
            Item it;
            it.d = d; it.op = op; it.pc0 = pc; it.next = pc + 2u * d.words;
            it.fetches = d.words;
            it.fclData = (d.op == Op::StMove && d.mode == 4) || d.op == Op::Rmw || d.op == Op::ClrM ||
                         (d.op == Op::MoveMM && d.dm == 4) || (d.op == Op::Pea && d.mode != 7 && d.mode != 8);
            pc = it.next;
            bool stop = callOp(d.op);
            if (terminator(d.op)) {
                // A branch back to the run's start is its loop; past a Bcc
                // not taken the run goes on; after DBcc it ends; BRA to an
                // even address no item of the run holds yet is followed
                // (its words joining the snapshot), else it ends the run
                const uint32_t t = branchTarget(cpu, it);
                if (t == pc0) loop = true;
                else if (d.op != Op::Dbcc && (it.op & 0x0F00) == 0) {
                    bool seen = (t & 1) != 0;
                    for (const Item& o : items) seen |= o.pc0 == t;
                    if (!seen && i + 1 < kMaxInstrs) { it.follow = true; it.fetches = 2; pc = t; }
                }
                stop = loop || d.op == Op::Dbcc || ((it.op & 0x0F00) == 0 && !it.follow);
            }
            cum += it.fetches; it.cumF = cum;
            items.push_back(it);
            if (stop) break;
        }
        // A BRA whose target the run could not take in ends it instead
        if (!items.empty() && items.back().follow) {
            Item& b = items.back();
            b.follow = false; b.fetches = b.d.words; b.cumF = b.cumF - 2 + b.d.words;
        }
        if (items.empty()) return false;
        if (items.size() < kMinItems && !loop) return false;   // a short run costs more to enter than it saves
        if (items[0].pc0 != pc0) return false;
        // The snapshot: from the lowest item to the two words after the highest
        lo = pc0; hi = pc0;
        for (const Item& o : items) { lo = o.pc0 < lo ? o.pc0 : lo; hi = o.next + 4 > hi ? o.next + 4 : hi; }
        sn.base = lo;
        sn.words = uint16_t((hi - lo) / 2);
        std::memcpy(sn.bytes, cpu.pomDirectHostAt(lo), 2u * sn.words);
        for (Item& o : items) o.firstExt = (o.pc0 + 2 - lo) / 2;
        if (cpu.getIRD() != items[0].op) return false;

        Asm a;
        rec.posts.clear();
        if (!emit(a, Run{pc0, lo, sn.words, sn.bytes}, items, loop, rec.posts)) return false;
        if (!a.finish()) return false;
        if (buf_.used() + a.byteSize() + 64 > buf_.capacity()) { if constexpr (kStats) st_.drops++; dropAll(); return false; }
        if (!buf_.makeWritable()) return false;
        uint8_t* at = buf_.alloc(a.byteSize(), 16);
        if (!at) { buf_.makeExecutable(); return false; }
        std::memcpy(at, a.bytes(), a.byteSize());
        if constexpr (kStats) st_.bytes += a.byteSize();
        if (!buf_.makeExecutable()) return false;
        rec.code = reinterpret_cast<int (*)(CpuSeam*)>(at);
        return true;
    }

    static uint16_t word(const Run& s, unsigned i) { return uint16_t(s.bytes[2 * i] << 8 | s.bytes[2 * i + 1]); }
    // The cycles pomDirectEnd() charges (MOVEM: 4 more per register)
    static unsigned cyclesOf(const Run& s, const Item& it) {
        if (it.d.op == Op::MovemLoad || it.d.op == Op::MovemStore)
            return it.d.cycles + 4u * unsigned(std::popcount(word(s, it.firstExt)));
        return it.d.cycles;
    }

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

    // ADDA/SUBA/CMPA #imm: the immediate, sign-extended from a word
    static uint32_t immA(const Run& s, const Item& it) {
        const uint16_t w = word(s, it.firstExt);
        return it.d.size == 4 ? uint32_t(w) << 16 | word(s, it.firstExt + 1) : uint32_t(int32_t(int16_t(w)));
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
                if (d.sub) a.movW(9, immA(s, it)); else { ldR(a, 9, d.ry); if (sz == 2) a.sxtH(9, 9); }
                ldA(a, 10, d.rx);
                if (d.op == Op::AddaR) a.addW(10, 10, 9); else a.subW(10, 10, 9);
                stA(a, 10, d.rx);
                return true;
            case Op::CmpaR:
                if (d.sub) a.movW(9, immA(s, it)); else { ldR(a, 9, d.ry); if (sz == 2) a.sxtH(9, 9); }
                ldA(a, 10, d.rx);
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
                // shiftD(), direct040's own, out of line; its cycles (a count
                // in Dx makes them dynamic) into budget.accumulated
                a.movRegX(0, 19);
                a.movW(1, it.op);
                a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&shiftHelper));
                a.blr(9);
                a.addW(26, 26, 0);
                return true;
            case Op::BitFieldD:
                // bitfieldD(), direct040's own, out of line (the extension
                // word from the snapshot); its cycles into budget.accumulated
                a.movRegX(0, 19);
                a.movW(1, uint32_t(it.op) << 16 | word(s, it.firstExt));
                a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&bitfieldHelper));
                a.blr(9);
                a.addW(26, 26, 0);
                a.subW(26, 26, 22);   // its last prefetch's narrow-port penalty is not charged (runBitField)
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
            case 4: ldA(a, rd, an); a.subImmW(rd, rd, step); break;
            case 5: ldA(a, rd, an); a.movW(9, uint32_t(int32_t(int16_t(word(s, e))))); a.addW(rd, rd, 9); break;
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
        if (d.mode != 3 && d.mode != 4) return;
        ldA(a, 10, d.an);
        if (d.mode == 3) a.addImmW(10, 10, step); else a.subImmW(10, 10, step);
        stA(a, 10, d.an);
    }
    // The probe of [w1, w1 + span), x0 its host byte, else to refuseL with
    // nothing changed. The TLB, inline: an even address (above a byte),
    // inside its 4 KB page, on an entry of its page; its effects are the
    // probe's: the data ATC counter's step per data cycle (`cycles` of
    // them), the function code being the exit's. Else the out-of-line
    // probe `helper` (x0 the CpuSeam, w1 the address, w2 the span, w3
    // `cycles` << 8 | write), which has the same effects and fills the TLB.
    // Clobbers x0-x17 (the call), keeps w1 on the inline path only.
    void probeInto(Asm& a, unsigned span, bool write, unsigned cycles, uint64_t helper, int refuseL) const {
        const int miss = a.label(), hit = a.label();
        if (span > 1) {
            a.ubfxW(3, 1, 0, 1); a.cbnzW(3, miss);
            a.ubfxW(3, 1, 0, 12); a.cmpImmW(3, 4096u - span); a.bCond(Asm::HI, miss);
        }
        a.ldrLiteralX(4, reinterpret_cast<uint64_t>(write ? &tlb_.w[0] : &tlb_.r[0]));
        a.ubfxW(3, 1, 12, 6); a.lslW(3, 3, 4); a.addX(4, 4, 3);
        a.ldrW(5, 4, 0); a.lsrW(6, 1, 12); a.cmpW(5, 6); a.bCond(Asm::NE, miss);
        a.ldrX(5, 4, 8); a.addXuxtw(0, 5, 1);
        if (cycles) {
            a.ldrW(6, 4, 4);
            if (cycles > 1) { a.movW(8, cycles); a.mulW(6, 6, 8); }
            ldrFar(a, 7, L_.dcounter, 1);
            a.addW(7, 7, 6);
            a.movW(8, 3); a.andW(7, 7, 8);
            strFar(a, 7, L_.dcounter, 1);
        }
        a.b(hit);
        a.bind(miss);
        a.movRegX(0, 19);
        a.movW(2, span);
        a.movW(3, cycles << 8 | (write ? 1u : 0u));
        a.ldrLiteralX(9, helper);
        a.blr(9);
        a.cbzX(0, refuseL);
        a.bind(hit);
    }
    // `n` data cycles' steps of the data ATC counter (pomDirectDataCycle()),
    // the MMU's state being the TLB key's (synchronised at entry). Keeps x0-x2.
    void dataCycles(Asm& a, unsigned n) const {
        a.ldrLiteralX(4, reinterpret_cast<uint64_t>(&tlbKey_.mmu));
        a.ldrB(6, 4, 0);
        if (n > 1) { a.movW(8, n); a.mulW(6, 6, 8); }
        ldrFar(a, 7, L_.dcounter, 1);
        a.addW(7, 7, 6);
        a.movW(8, 3); a.andW(7, 7, 8);
        strFar(a, 7, L_.dcounter, 1);
    }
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
        a.addImmX(10, 0, span - 1);
        a.subX(10, 10, 27);
        a.movW(11, 2u * s.words + span - 1);
        a.cmpX(10, 11);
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
        a.ldrX(2, 31, kScratch);
        loadBE(a, 9, 2, 0, sz);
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
        a.ldrX(2, 31, kScratch);
        a.ldpX(9, 10, 2, 0);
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
        slowS.cont = cont;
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
    static int shiftHelper(CpuSeam* cpu, uint32_t op) { return shiftD(cpu->pomReg(), uint16_t(op)); }
    static int bitfieldHelper(CpuSeam* cpu, uint32_t opExt) {
        return bitfieldD(cpu->pomReg(), uint16_t(opExt >> 16), uint16_t(opExt));
    }

    // The common exit (x0 the CpuSeam, w1 the post's index, w2 the loop's
    // completed iterations, w3 the RTS/JSR target kept in the frame, x4 the
    // run's posts): the state after the instruction, then pomDirectEnd()'s
    // program counters or the deadline handler between them. The clock and
    // budget.accumulated are stored. Returns the instructions retired.
    static int exitAt(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t dyn, const PostRec* posts, bool due) {
        const PostRec& p = posts[idx];
        uint32_t pc = p.pc;
        uint16_t ird = p.ird, irc = p.irc;
        if (p.words) {
            const uint32_t t = p.words == 2 ? dyn : p.target;
            pc = t + 2; ird = c->pomDirectPeek(t); irc = c->pomDirectPeek(t + 2);
        }
        const uint32_t prev = p.prev == 0 ? p.prevPc0
                            : (p.prev == 2 && iters) ? p.lastPc0 : c->pomReg().prev_pc0;
        c->pomNativeExit(pc, ird, irc, p.pc0Done, prev, p.f, p.cumF + iters * p.loopF, p.fclData, due,
                         p.iplAfterCharge);
        return int(p.count + iters * p.loopLen);
    }
    static int exitPlain(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t dyn, const PostRec* posts) {
        return exitAt(c, idx, iters, dyn, posts, false);
    }
    static int exitDue(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t dyn, const PostRec* posts) {
        return exitAt(c, idx, iters, dyn, posts, true);
    }

    bool emit(Asm& a, const Run& s, const std::vector<Item>& items, bool loop, std::vector<PostRec>& posts) const {
        const int n = int(items.size());
        unsigned loopF = 0;
        std::vector<Stub> stubs;
        std::vector<int> bodyL(static_cast<size_t>(n));
        for (int i = 0; i < n; i++) bodyL[size_t(i)] = a.label();
        const int ret0 = a.label();

        // Prologue
        a.stpPreX(29, 30, 31, -128);   // [sp, #96..127]: the scratch, target, slow index and slow return slots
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
        a.movW(11, s.base); a.subW(11, 11, 10); a.addXuxtw(27, 9, 11);

        auto linearPost = [&](int i) {
            const Item& it = items[size_t(i)];
            Post p;
            if (it.follow) {
                // a followed BRA: the state after it is the taken branch's
                const uint32_t t = it.pc0 + 2 + (it.d.op == Op::BccB ? uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                                    : uint32_t(int32_t(int16_t(word(s, it.firstExt)))));
                const unsigned k = (t - s.base) / 2;
                p.pc = t + 2; p.ird = word(s, k); p.irc = word(s, k + 1);
                p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = 2; p.cumF = it.cumF; p.count = unsigned(i) + 1;
                return p;
            }
            const unsigned k = (it.next - s.base) / 2;
            p.pc = it.next + 2; p.ird = word(s, k); p.irc = word(s, k + 1);
            p.pc0Done = it.pc0; p.prevIdx = i - 1; p.f = it.fetches; p.cumF = it.cumF; p.count = unsigned(i) + 1;
            p.fclData = it.fclData;
            p.iplAfterCharge = it.d.op == Op::BitFieldD;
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
            if (d.op == Op::Pea || d.op == Op::LinkW || d.op == Op::Unlk || d.op == Op::Move16) {
                if (!(d.op == Op::Move16 ? move16Body(a, s, it, refuse(i)) : stackBody(a, s, it, refuse(i)))) return false;
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) { Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st); }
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
                if (i == n - 1) { Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st); }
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
                auto nearReg = [&](unsigned w) {
                    ldrFar(a, 14, L_.fwBase, 4); ldrFar(a, 16, L_.fwLimit, 4);
                    a.subW(17, w, 14); a.cmpW(17, 16); a.bCond(Asm::CS, refuseL);
                    a.addImmW(17, 17, 2); a.cmpW(17, 16); a.bCond(Asm::CS, refuseL);
                };
                if (d.op == Op::Jsr || d.op == Op::Jmp) {
                    // execJsr / execJmp: computeEA<SKIP_LAST_RD> (abs.L reads
                    // one word), JSR's push of the next instruction's
                    // address, fullPrefetch at the target
                    p.f = d.mode == 8 ? 3u : 2u;
                    p.cumF = it.cumF - it.fetches + p.f;
                    const bool dyn = d.mode == 2 || d.mode == 5 || d.mode == 6 || d.mode == 10;
                    uint32_t target = 0;
                    bool inSnap = false;
                    if (d.op == Op::Jsr) {
                        ldA(a, 1, 7); a.subImmW(1, 1, 4);
                        probeInto(a, 4, true, 0, reinterpret_cast<uint64_t>(&spanProbe), refuseL);
                        smcCheck(a, s, 4, refuseL);
                        a.strX(0, 31, kScratch);
                    }
                    if (dyn) {
                        formEa(a, s, d.mode, d.an, it.firstExt, 4, 12);
                        a.ubfxW(3, 12, 0, 1); a.cbnzW(3, refuseL);
                        nearReg(12);
                        a.strW(12, 31, kTarget);
                        p.dynamic = true;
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
                charge(a, stubs, d.cycles, p.f, p);
                Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st);
                continue;
            }
            if (d.op == Op::MoveSrD) {
                // MOVE SR,Dn is privileged: in user mode, Moira's (the trap)
                ldrHot(a, L_, 9, L_.srS, 1);
                a.cbzW(9, refuse(i));
            }
            if (!terminator(d.op)) {
                if (!body(a, s, it)) return false;
                Post p = linearPost(i);
                charge(a, stubs, d.cycles, it.fetches, p);
                if (i == n - 1) { Stub st{a.label(), StubKind::Exit, p}; a.b(st.label); stubs.push_back(st); }
                continue;
            }
            if (it.follow) {
                // A BRA the run follows: taken (10 cycles, two fetches at
                // the target, which the snapshot holds), then the next item
                charge(a, stubs, 10, 2, linearPost(i));
                continue;
            }
            // Bcc, BRA, DBcc: taken, the run's loop when it is the last item
            // and goes back to the start, else an exit; Bcc not taken goes on
            const bool last = i == n - 1, back = last && loop;
            const uint32_t target = d.op == Op::BccB ? it.pc0 + 2 + uint32_t(int32_t(int8_t(it.op & 0xFF)))
                                                     : it.pc0 + 2 + uint32_t(int32_t(int16_t(word(s, it.firstExt))));
            const unsigned cumBefore = it.cumF - it.fetches;
            const bool inSnap = target >= s.base && target + 4 <= s.base + 2u * s.words;
            Post taken;
            taken.pc = target + 2; taken.target = target;
            taken.runtime = !inSnap;
            if (inSnap) { const unsigned k = (target - s.base) / 2; taken.ird = word(s, k); taken.irc = word(s, k + 1); }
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
            r.iplAfterCharge = p.iplAfterCharge;
            if (loop) { r.loopLen = loopLen; r.loopF = loopF; }
            posts.push_back(r);
            return uint32_t(posts.size() - 1);
        };
        const int exitTail = a.label(), dueTail = a.label(), slowTail = a.label();
        for (size_t k = 0; k < stubs.size(); k++) {
            const Stub st = stubs[k];
            a.bind(st.label);
            if (st.kind == StubKind::Refuse0) {
                if (loop) {
                    // after a back edge: the state after the loop's branch
                    a.cbzW(21, ret0);
                    Post p;
                    p.pc = s.pc0 + 2; p.ird = word(s, (s.pc0 - s.base) / 2); p.irc = word(s, (s.pc0 - s.base) / 2 + 1);
                    p.pc0Done = items.back().pc0; p.prevIdx = n - 2; p.f = 2; p.cumF = 0; p.count = 0;
                    a.movW(1, record(p));
                    a.b(exitTail);
                } else {
                    a.b(ret0);
                }
                continue;
            }
            // one post for the three stubs of a charge (Exit, Due, Slow in that order)
            if (st.kind == StubKind::Exit && k + 2 < stubs.size() && stubs[k + 1].kind == StubKind::Due &&
                stubs[k + 2].kind == StubKind::Slow) {
                const uint32_t idx = record(st.post);
                stubs[k + 1].idx = idx; stubs[k + 2].idx = idx;
                a.movW(1, idx); a.b(exitTail);
                continue;
            }
            if (st.kind == StubKind::Due) { a.movW(1, st.idx); a.b(dueTail); continue; }
            if (st.kind == StubKind::Slow) { a.movW(1, st.idx); a.bl(slowTail); a.b(st.cont); continue; }
            a.movW(1, record(st.post)); a.b(exitTail);
        }

        auto epilogue = [&](unsigned countReg) {
            a.movRegW(0, countReg);
            a.ldpX(19, 20, 31, 16); a.ldpX(21, 22, 31, 32); a.ldpX(23, 24, 31, 48);
            a.ldpX(25, 26, 31, 64); a.ldpX(27, 28, 31, 80);
            a.ldpPostX(29, 30, 31, 128);
            a.ret();
        };
        // The posts' address is final once every stub has recorded its own
        auto callExit = [&](uint64_t fn) {
            strHot(a, L_, 28, L_.clock, 8);
            strHot(a, L_, 26, L_.accumulated, 4);
            a.movRegX(0, 19);
            a.movRegW(2, 21);
            a.ldrW(3, 31, kTarget);
            a.ldrLiteralX(4, reinterpret_cast<uint64_t>(posts.data()));
            a.ldrLiteralX(9, fn);
            a.blr(9);
            epilogue(0);
        };
        a.bind(exitTail);
        callExit(reinterpret_cast<uint64_t>(&exitPlain));
        a.bind(dueTail);
        callExit(reinterpret_cast<uint64_t>(&exitDue));
        // The stalled charge: pomDirectChargeStalled(); 0 returns to the
        // charge's continuation, 1 is the slice's end, 2 the deadline
        {
            const int stalled = a.label();
            a.bind(slowTail);
            a.strW(1, 31, kSlowIdx);
            a.strX(30, 31, kSlowRet);
            strHot(a, L_, 26, L_.accumulated, 4);
            strHot(a, L_, 28, L_.clock, 8);
            a.movRegX(0, 19);
            a.ldrLiteralX(9, reinterpret_cast<uint64_t>(&chargeSlow));
            a.blr(9);
            ldrHot(a, L_, 26, L_.accumulated, 4);
            ldrHot(a, L_, 28, L_.clock, 8);
            a.ldrX(30, 31, kSlowRet);
            a.cbnzW(0, stalled);
            a.ret();
            a.bind(stalled);
            a.ldrW(1, 31, kSlowIdx);
            a.cmpImmW(0, 2);
            a.bCond(Asm::EQ, dueTail);
            a.b(exitTail);
        }

        a.bind(ret0);
        epilogue(31);
        return true;
    }

};

#endif  // POM68K_NATIVE040
