// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native040 — stage S5 of the JIT rebuild: native runs of direct040 ──
// Included by JitBackendDirect040.cpp, inside its anonymous namespace, on
// AArch64 and x86-64 hosts: it reuses direct040's decoder and falls back on
// its step for every instruction it does not compile. This file holds the
// run's contract, its compilation and its tables; the host code is one
// emitter per host, included in the class's body below
// (JitBackendNative040A64.inl, JitBackendNative040X64.inl).
//
// The class is a template on what the guest family decides (NativeBackend's
// G): Guest040 below, whose contract is the rest of this comment, and
// Guest030 (JitBackendNative030.inl).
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
// not taken, and the calls, jumps, returns (RTS, RTD) and A-line traps, which
// end it; MOVE16 (Ax)+,(Ay)+. It ends at the first other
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
//     is plain memory), after which the run goes on only if exitDue() finds
//     them, the words and the data TLB's key as they were.
//   * the batched charge (CpuSeam::pomBatchDeadline set) and no trace (T0,
//     T1 clear): checked at entry.
//   * the data TLB's key (CpuSeam::pomNativeDataKey(): the data
//     translation epoch, the supervisor bit, the map generation, the dtlb
//     flush epoch, the probe's preconditions): synchronised at entry and
//     after a device; only
//     an instruction a run does not compile, or a device from the deadline
//     handler, moves it (a store to a page table changes no ATC entry).
//   * the instruction cache latch, which Moira's fetchFirstAt() flushes on
//     a taken branch: on a 68040 nothing ever sets it (readInstr() tracks
//     fetches below the 68040 only, MoiraDataflow_cpp.h), so it is
//     {~0, ~0} at every boundary and the flush is an identity.
//   * another run (kChain): its words compared by the entered run itself
//     (linkIn040()), its window that of the exit's target, moved in host code
//     among the windows proved before (CpuSeam::pomDirectWindowTo()).
//   * what JitBackendNativeAux.inl makes through C++: its own proof, before
//     anything of the instruction is changed.
// (These are the 68040's; the 68030's are JitBackendNative030.inl's.)
// Every quantity that is constant over a run (the program counters, the
// prefetch queue's words, readBuffer, the function code, the penalty, the
// instruction ATC's counter) is stored only at its exit, the state there
// being exactly the one direct040 leaves after the same instruction.
// Gates: cmake/Pom68kJitNativeGates.cmake (the 68040 fuzz sets with every
// run compiled at its first visit, among them tinybuf's full code buffer,
// each set after jit_program_fuzz's flush-in-run preflight; the Quadra 605,
// Quadra 700 and Duo 280 locksteps).

#if POM68K_NATIVE040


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
// BSR, JSR, JMP and RTS end a run
constexpr bool nativeCall(Op o) {
    return o == Op::BsrB || o == Op::BsrW || o == Op::BsrL || o == Op::Rts || o == Op::Rtd ||
           o == Op::Jsr || o == Op::Jmp;
}
constexpr size_t kNativeOps = size_t(Op::MulW) + 1;   // every Op: nativeStep indexes the table by any


// native040's guest: direct040's
struct Guest040 {
    static constexpr const char* kName = "native040";
#if defined(__aarch64__)
    static constexpr const char* kDescription =
        "AArch64 — direct040, with its register runs and loops compiled to host code";
#else
    static constexpr const char* kDescription =
        "x86-64 — direct040, with its register runs and loops compiled to host code";
#endif
    static constexpr uint32_t kFamilies = kGuest68040;
    // Measured faster than direct040 on both hosts, its tiers green there
    // (CHANGELOG 2026-12-22, 2026-12-24, 2026-12-25)
    static constexpr uint32_t kAutoFamilies = kGuest68040;
    // An instruction outside the runs takes direct040's step (its handlers
    // are written against the 68040's boundary); without it, Moira's handler
    static constexpr bool kDirectSteps = true;
    // The runs make data accesses, through the data TLB
    static constexpr bool kHasData = true;
    // Their fetches come from the core's fetch window; on a 68030 they go
    // through the instruction cache (JitBackendNative030.inl)
    static constexpr bool kICache = false;
    // One instruction pays its entry since a run is entered from another's
    // exit (CHANGELOG 2026-12-29); an RTS or a JSR is often alone at its address
    static constexpr size_t kMinItems = 1;
    static constexpr bool kCallStarts = true;
    // The words a compilation reads
    struct Words {
        CpuSeam& cpu;
        bool covers(uint32_t addr, uint32_t words) const { return cpu.pomDirectCoversSpan(addr, words); }
        uint16_t peek(uint32_t addr) const { return cpu.pomDirectPeek(addr); }
        const uint8_t* hostAt(uint32_t addr) const { return cpu.pomDirectHostAt(addr); }
    };
    static constexpr bool compilable(Op o) { return nativeCompilable(o); }
    static constexpr bool terminator(Op o) { return nativeTerminator(o); }
    static constexpr bool call(Op o) { return nativeCall(o); }
};

template <class G>
class NativeBackend final : public Direct040Backend {
public:
    NativeBackend() {
        {
            static const std::vector<uint8_t> table = [] {
                std::vector<uint8_t> t(65536);
                for (uint32_t o = 0; o < 65536; o++) {
                    Aux x;
                    t[o] = G::compilable(decoded_[o].op) || G::terminator(decoded_[o].op) ||
                           (G::kCallStarts && G::call(decoded_[o].op)) || auxKind(uint16_t(o), x);
                }
                return t;
            }();
            startable_ = table.data();
        }
    }
    const char* name() const override { return G::kName; }
    const char* description() const override { return G::kDescription; }
    bool usable() const override { return CodeBuffer::supported(); }
    BackendCaps caps() const override {
        BackendCaps c = Direct040Backend::caps();
        // nativeCode would turn the engine's block cache on (JitConfig):
        // the runs live on the direct step's path, not in blocks
        c.nativeCode = false;
        c.guestFamilies = G::kFamilies;
        c.autoFamilies = G::kAutoFamilies;
        return c;
    }
    // One code buffer and one run table per CPU
    Backend* clone() const override {
        auto* b = new NativeBackend();
        b->codeBytes_ = codeBytes_;
        return b;
    }
    DirectStep directStep() const override {
        if constexpr (G::kDirectSteps) return &nativeStep;
        else return &runStep;
    }
    // A flush asked while a run is on the host stack (inRun_: the only
    // callout that reaches a device is its exit at the deadline, exitAt()
    // → pomNativeExit() → the handler) is carried out when the run returns
    // (tryRun): the exit still reads the run's posts, tryRun its record,
    // and the run's tail still executes in the buffer. No guest instruction
    // runs between the handler and that return, so the drop is the same
    // as an immediate one. Gate: jit_program_fuzz's flush-in-run preflight
    // (every native040 set).
    void flushAll() override {
        if (inRun_) [[unlikely]] { cc_.deferred++; dropPending_ = true; return; }
        cc_.flushes++;
        dropAll();
    }
    CodeCounters codeCounters() const override { return cc_; }
    // Gate: jit_program_fuzz_040_native040_tinybuf_test (a buffer of a few
    // runs, so that compileRun drops it and the shared code is placed again)
    void setCodeBytes(size_t n) override { if (!layoutTried_) codeBytes_ = n ? n : kCodeBytes; }

private:
    static constexpr int kMaxInstrs = 64;
    static constexpr int kMaxWords = 256;
    static constexpr int kSlots = 32768;
    static constexpr uint16_t kHot = 16;
    static constexpr uint16_t kZeroLimit = 64;
    static constexpr uint32_t kZeroSkip = 256;
    static constexpr uint8_t kZeroLevels = 6;
    // Development counters (-DPOM68K_NATIVE_STATS; off: no cost)
#if defined(POM68K_NATIVE_STATS)
    static constexpr bool kStats = true;
#else
    static constexpr bool kStats = false;
#endif
    static inline uint64_t opsLeft_[80] = {};
    static inline uint64_t opsZero_[80] = {};
    static inline std::unordered_map<uint16_t, uint64_t> codesLeft_;
    static inline std::unordered_map<uint32_t, uint64_t> zeroPc_;
    struct Stats { uint64_t looked = 0, entered = 0, zero = 0, instrs = 0, compiled = 0, refused = 0, invalid = 0, notEnterable = 0, evicted = 0, drops = 0, bytes = 0; };
    Stats st_;
    CodeCounters cc_;            // always counted (Backend::codeCounters)
    bool inRun_ = false;         // a run is on the host stack (tryRun)
    bool dropPending_ = false;   // a flushAll() arrived then
public:
    ~NativeBackend() override {
        if (kStats && st_.looked)
            std::fprintf(stderr, "[%s] looked %llu entered %llu zero %llu instrs %llu compiled %llu refused %llu invalid %llu notEnterable %llu\n", G::kName,
                (unsigned long long)st_.looked, (unsigned long long)st_.entered, (unsigned long long)st_.zero,
                (unsigned long long)st_.instrs, (unsigned long long)st_.compiled, (unsigned long long)st_.refused,
                (unsigned long long)st_.invalid, (unsigned long long)st_.notEnterable);
        if (kStats && st_.looked) std::fprintf(stderr, "[%s] evicted %llu drops %llu bytes %llu\n", G::kName, (unsigned long long)st_.evicted, (unsigned long long)st_.drops, (unsigned long long)st_.bytes);
        if (kStats && st_.looked) for (int i = 0; i < 80; i++) if (opsZero_[i]) std::fprintf(stderr, "zero op %d %llu\n", i, (unsigned long long)opsZero_[i]);
        if (kStats && st_.looked) for (auto& [pc, n] : zeroPc_) if (n > 100000) std::fprintf(stderr, "zero pc %08x %llu\n", pc, (unsigned long long)n);
        if (kStats && st_.looked) for (int i = 0; i < 80; i++) if (opsLeft_[i]) std::fprintf(stderr, "left op %d %llu\n", i, (unsigned long long)opsLeft_[i]);
        if (kStats && st_.looked) {
            std::vector<std::pair<uint64_t, uint16_t>> most;
            for (const auto& [op, n] : codesLeft_) most.push_back({n, op});
            std::sort(most.rbegin(), most.rend());
            for (size_t i = 0; i < most.size() && i < 24; i++) std::fprintf(stderr, "left opcode %04x %llu\n", most[i].second, (unsigned long long)most[i].first);
        }
    }
private:
    static constexpr size_t kCodeBytes = 32u << 20;
    // The buffer's size, compared with in place of its capacity (rounded
    // up to a page): setCodeBytes()
    size_t codeBytes_ = kCodeBytes;
    bool bufHasRuns_ = false;    // a run is placed in the buffer (a drop would free room)
    bool afterDrop_ = false;     // the buffer was dropped full: the shared code is due again

    // A compiled run (or a refusal) of one logical address: kept for the
    // life of the code buffer, so that a run the hot index evicts is found
    // again without compiling it again
    struct Long { uint32_t off, value; };   // offset in its 4 KB page
    struct Snap {
        uint32_t base = 0;           // the snapshot's lowest address (a followed BRA may go below pc0)
        uint16_t words = 0;          // snapshot length
        uint8_t bytes[2 * kMaxWords];
        // 68030: every longword the run fetches, or was queued at its entry
        std::vector<Long> longs;
    };
    // What an exit stub hands the common exit: the state after the
    // instruction just completed, as compiled (emit's Post)
    struct Link;
    struct RunRec;
    struct PostRec {
        uint32_t pc = 0, target = 0, pc0Done = 0, prevPc0 = 0, lastPc0 = 0;
        uint32_t f = 0, cumF = 0, count = 0, loopLen = 0, loopF = 0;
        uint32_t cumD = 0, loopD = 0;   // data cycles an exit owes the data ATC counter
        uint16_t ird = 0, irc = 0;
        uint8_t words = 0;           // 0 the static ird/irc, 1 read at target, 2 read at the RTS/JSR target
        uint8_t prev = 0;            // 0 prevPc0, 1 the CPU's, 2 lastPc0 after a back edge else the CPU's
        bool fclData = false;
        bool srSet = false;          // it wrote SR: the interrupt check it asked for is due
        int8_t extra = 0;            // 68040: what its indexed operand adds to the penalty
        // 68030 (exit030()):
        bool pen = false;            // the instruction looked a longword up: its penalty is in w22
        bool stale = false;          // left on a word that is not the snapshot's
        uint32_t latch = 0;          // the longword at pc, the last fetched
        uint32_t run = 0;            // the run's address (kChain)
        const RunRec* rec = nullptr; // 68040: the run (exitDue())
        Link* link = nullptr;        // where it goes on (kChain)
    };
    // ── From run to run (kChain) ──
    // An exit at an address of its page the compilation knows is a link: the
    // run that starts there, once tryRun() has entered it from here, is
    // jumped to directly. Both were compiled from the same words, the same
    // cost of a miss and the same data cache mode, and nothing in a run
    // changes what enterPage() asked, so the entry's proof holds for both.
    // Emptied when that run is dropped; they live as long as the buffer.
    struct Link {
        const void* target = nullptr;
        uint32_t pc = 0, queue = 0, latch = 0, cost = 0;
        uint8_t mode = 0;
        RunRec* to = nullptr;
    };
    // 68040, a target known at run time (RTS, JMP (An)): the runs by address,
    // whatever exit goes there. The entry proves its words, as a link's does.
    struct Jump {
        uint32_t pc = 1, unused = 0;   // odd: empty
        const void* target = nullptr;
        RunRec* to = nullptr;
        uint64_t pad = 0;
    };
    static constexpr uint32_t kJumps = 8192;
    static_assert(sizeof(Jump) == 32, "the emitted lookup's layout");
    static uint32_t jumpIndex(uint32_t pc) { return pc >> 1 & (kJumps - 1); }
    std::vector<Jump> jumps_ = std::vector<Jump>(G::kICache ? 0 : kJumps);
    // What emitted code reads of a run (the 68030's hop)
    struct RunKey {
        const void* entry = nullptr; // where a link or leave030() enters it (kChain)
        int (*code)(CpuSeam*) = nullptr;
        uint32_t queue = 0;          // 68030: ird << 16 | irc at its entry
        uint32_t latch = 0;          // 68030: ... and the latch's longword
        uint32_t cost = 0;           // 68030: the cycles a miss costs, compiled in
        uint32_t skip = 0;           // (RunRec::level)
        bool stores = false;         // 68030: it writes data (pomNative030WriteReady())
        uint8_t mode = 0;            // 68030: ... compiled for this data cache (pomNative030Mode())
    };
    struct RunRec : RunKey {
        std::vector<Link*> in;       // the links that lead here
        bool wantPage = false;       // 68030: search for its page (enterPage())
        bool loads = false;          // 68030: it accesses data
        bool pageless = false;       // 68030: it may be entered without its page (pomNative030NoPage())
        bool refused = false;        // nothing worth a run starts here
        // A run whose entries keep retiring nothing (its first instruction
        // refused every time, a device register's address): after kZeroLimit
        // such entries in a row it is stepped through without entering for
        // kZeroSkip visits, doubled up to kZeroLevels times; one entry that
        // retires an instruction resets both. Not entering is always exact:
        // direct040 steps that instruction as it does after the exit.
        uint8_t level = 0;
        uint16_t zeros = 0;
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
    std::vector<uint8_t> code_;   // the run being assembled

    // The data TLB the runs read inline: per direction, 64 logical 4 KB
    // pages whose accesses pomDirectProbe() accepts and whose host bytes
    // are contiguous (the board's dataSpan() covers the page), each with the
    // host address of the page's byte 0 minus its logical address. Filled by the
    // out-of-line probes after a hit; valid while the key it was filled
    // under holds (tlbSync(), at every entry). A write entry is filled only
    // for a page with no translated code in it (CodeGuard): a page that
    // gains some flushes the dtlb epoch, so the inline store owes no note.
    struct TlbEntry { uint32_t page = ~0u; uintptr_t delta = 0; };
    static constexpr unsigned kTlb = 64;
    struct Tlb { TlbEntry r[kTlb]; TlbEntry w[kTlb]; };
    static_assert(sizeof(TlbEntry) == 16 && offsetof(TlbEntry, delta) == 8 && offsetof(Tlb, w) == 16 * kTlb,
                  "the emitted TLB lookup's layout");
    Tlb tlb_;
    CpuSeam::PomNativeDataKey tlbKey_{};

    POM_DIRECT_INLINE void tlbSync(const CpuSeam& cpu) {
        // the key compared in place: building it costs a call (CpuSeam's
        // out of line) and a whole-struct compare at every run entry
        if (cpu.pomNativeDataKeyHolds(tlbKey_)) [[likely]] return;
        tlbReset(cpu.pomNativeDataKey());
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
        e.delta = reinterpret_cast<uintptr_t>(q) - (uintptr_t(page) << 12);
    }
    static NativeBackend* self(CpuSeam* c) {
        return static_cast<NativeBackend*>(static_cast<Backend*>(c->pomDirectBackend));
    }

    void dropAll() {
        for (Slot& s : slots_) s = Slot{};
        runs_.clear();
        links_.clear();
        auxes_.clear();
        for (Jump& j : jumps_) j = Jump{};
        want_ = nullptr;
        if (bufReady_) buf_.reset();
        bufHasRuns_ = false;
        commonsDropped();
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
        auto* self = static_cast<NativeBackend*>(static_cast<Backend*>(cpu.pomDirectBackend));
        for (;;) {
            const DirectInstr& d = decoded_[cpu.getIRD()];
            int k = 0;
            if (startable_[cpu.getIRD()]) k = self->tryRun(cpu);
            if (!k) {
                if constexpr (kStats) { opsLeft_[size_t(d.op)]++; codesLeft_[cpu.getIRD()]++; }
                if (!d.run(cpu, d)) return done;
                if (cpu.pomDeviceLoad) return done + 1;   // a wait loop's read? (JitPollSkip.h)
                k = 1;
            }
            done += k;
            if (cpu.getClock() >= cpu.pomDirectTarget || !cpu.pomJitIdle()) return done;
        }
    }

    // The opcodes a run may start on, one byte each
    static inline const uint8_t* startable_ = nullptr;
    // The same loop where the guest has no direct step (G::kDirectSteps): an
    // instruction that starts no run is the engine's at once.
    // Three instructions in four start no run on an LC II: this test is all
    // they pay, so the loop stays out of line (inlined here, its frame and
    // constants cost each of them 5 % of the interpreter's time)
    static int runStep(CpuSeam& cpu) {
        auto* self = static_cast<NativeBackend*>(static_cast<Backend*>(cpu.pomDirectBackend));
        // The instruction this loop left to the engine after a run: its next
        // call is for that one, already looked up
        if (self->declined_) { self->declined_ = false; return 0; }
        if (!startable_[cpu.getIRD()]) { if constexpr (kStats) codesLeft_[cpu.getIRD()]++; return 0; }
        return runMore(cpu, self);
    }
    [[gnu::noinline]] static int runMore(CpuSeam& cpu, NativeBackend* self) {
        int done = 0;
        while (startable_[cpu.getIRD()]) {
            const int k = self->tryRun(cpu);
            if (!k) { if constexpr (kStats) codesLeft_[cpu.getIRD()]++; self->declined_ = done != 0; break; }
            done += k;
            if (cpu.getClock() >= cpu.pomDirectTarget || !cpu.pomJitIdle()) break;
        }
        return done;
    }
    bool declined_ = false;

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
            if (!compileAt(cpu, pc0, *rec, s)) {
                if (!s.rec || !s.heat) return 0;   // the buffer was dropped, or not now
                rec->refused = true; if constexpr (kStats) st_.refused++; return 0;
            }
            if constexpr (kStats) st_.compiled++;
        }
        if (rec->skip) [[unlikely]] { rec->skip--; return 0; }
        const Snap& sn = rec->snap;
        const uint8_t* page = nullptr;   // 68030: the host bytes of its page
        if constexpr (G::kHasData) tlbSync(cpu);
        if constexpr (G::kICache) {
            page = enterPage(cpu, pc0, *rec, s);
            if (!page) { if constexpr (kStats) st_.notEnterable++; return 0; }
        } else if (!enterable(cpu, pc0, sn)) {
    // The words changed under the run: compile again once hot
            if (!sameWords(cpu, pc0, sn)) { drop(*rec, s); if constexpr (kStats) st_.invalid++; }
            if constexpr (kStats) st_.notEnterable++;
            return 0;
        }
        Link* const from = want_;
        if constexpr (kChain && G::kICache) { chain_ = Chain{}; chain_.page = page; cur_ = rec; }
        else if constexpr (kChain) { chain_.carry = chain_.cumF = chain_.cumD = 0; want_ = nullptr; }
        inRun_ = true;
        int k;
        if constexpr (G::kICache) k = enterRun030(cpu, *rec, page);
        else k = enterRun(cpu, *rec);   // the emitter's way in (x86-64: its common prologue)
        inRun_ = false;
        if (dropPending_) [[unlikely]] {
            // the flush the deadline handler asked for (flushAll()): rec and
            // s are gone with it, the retired count is the run's own
            dropPending_ = false;
            cc_.flushes++;
            dropAll();
            return k;
        }
        if constexpr (G::kICache)
            if (stale_ || !k) [[unlikely]] {
                // (under kChain the word is the last run's)
                RunRec* at = rec;
                Slot* as = &s;
                if constexpr (kChain) {
                    page = chain_.page;
                    if (stale_ && staleRun_ != pc0) {
                        as = &slots_[(staleRun_ >> 1) & (kSlots - 1)];
                        at = as->pc0 == staleRun_ ? as->rec : nullptr;
                    }
                }
                stale_ = false;
                // (a miss without the page: looked for next time)
                if (page == CpuSeam::pomNative030NoPage()) { if (at) at->wantPage = true; return k; }
                if (at) dropIfStale(*at, *as, page);
            }
        if (k) [[likely]] {
            rec->zeros = 0; rec->level = 0;
            if constexpr (kChain && !G::kICache) {
                // (mode: its words are the memory's at the exit, which the link compares)
                if (Jump& j = jumps_[jumpIndex(pc0)]; (j.pc != pc0 || j.target != rec->entry) && rec->code && rec->entry)
                    j = {pc0, 0, rec->entry, rec, 0};
                if (from && from->pc == pc0 && !from->target && rec->code && rec->entry &&
                    (from->mode || from->queue == (uint32_t(snapWord(rec->snap, pc0)) << 16 | snapWord(rec->snap, pc0 + 2)))) {
                    from->target = rec->entry;
                    from->to = rec;
                    rec->in.push_back(from);
                    if (want_ == from) want_ = nullptr;
                }
            } else if constexpr (kChain)
                if (from && from->pc == pc0 && !from->target && rec->code && rec->pageless && from->queue == rec->queue &&
                    from->latch == rec->latch && from->cost == rec->cost && from->mode == rec->mode) {
                    from->target = rec->entry;
                    from->to = rec;
                    rec->in.push_back(from);
                    if (want_ == from) want_ = nullptr;
                }
        }
        else retiredNothing(*rec);
        if constexpr (kStats) { st_.entered++; st_.instrs += unsigned(k); if (!k) { st_.zero++; opsZero_[size_t(decoded_[cpu.getIRD()].op)]++; zeroPc_[pc0]++; } }
        return k;
    }

    static void retiredNothing(RunRec& rec) {
        if (++rec.zeros < kZeroLimit) return;
        rec.zeros = 0;
        rec.skip = kZeroSkip << rec.level;
        if (rec.level < kZeroLevels) rec.level++;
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
        if (!cpu.pomDirectCoversSpanInline(s.base, s.words)) return false;
        if (cpu.getIRD() != snapWord(s, pc0) || cpu.getIRC() != snapWord(s, pc0 + 2)) return false;
        return std::memcmp(cpu.pomDirectHostAt(s.base), s.bytes, 2u * s.words) == 0;
    }

    // ── The 68030's entry (G::kICache) ──────────────────────────────────
    // Its words are proved one longword at a time where the run fetches them
    // (JitBackendNative030A64.inl): against the instruction cache on a hit,
    // which stores do not update, against host memory on a miss. The entry
    // proves what the first instruction finds: the queue, and the latch, which
    // holds the longword of the queue's second word at every boundary (as it
    // does after a loop's back edge).
    static uint32_t hostLong(const uint8_t* page, uint32_t off) {
        return uint32_t(page[off]) << 24 | uint32_t(page[off + 1]) << 16 | uint32_t(page[off + 2]) << 8 | page[off + 3];
    }
    std::array<CpuSeam::PomPort030, CpuSeam::kPomPorts030> ports_{};
    mutable std::vector<Long> longs_;   // the longwords of the run being assembled
    uint64_t cpuAt_ = 0, icData_ = 0, dcData_ = 0;   // the CPU, its instruction and data caches (prepare())
    uint64_t readPages_ = 0;            // ... and the pages its reads proved
    uint64_t latchAddr_ = 0, latchData_ = 0;   // ... and the instruction cache's latch
    bool stale_ = false;                // the last run left on a word that changed
    // The pages its runs store into, by logical page (CpuSeam::pomNative030Store())
    static constexpr unsigned kStores030 = 32;
    std::array<CpuSeam::PomPage030, kStores030> stores_{};
    CpuSeam::PomKey030 pageKey_{};   // what they, and the pages read, were proved under
    // What a call, a return or a jump found at its target: the exit's state
    using Flow = CpuSeam::PomFlow030;
    Flow flow_;
    uint8_t* span_ = nullptr;           // MOVEM's operand, proved
    static constexpr unsigned kCodes030 = 32;
    std::array<CpuSeam::PomPage030, kCodes030> codes_{};   // the runs' own pages (`inhibited`: a miss's cost)
    static constexpr bool kChain = true;
    // What a chain of runs keeps outside its registers, from tryRun() on.
    // `pend`: the last run's exit, left to be made if the next one retires
    // nothing (null: the CPU's state is up to date, but for its clock).
    struct Chain {
        uint32_t carry = 0;                // retired by the runs before this one
        uint32_t cumF = 0;                 // 68040: ... and the words they fetched (one add with `carry`)
        uint32_t pendPen = 0;              // the penalty of `pend`
        const PostRec* pend = nullptr;
        const uint8_t* page = nullptr;     // the run's page (x27)
        int total = 0;                     // what the chain returns
        uint32_t cumD = 0;                 // 68040: the data cycles of the runs before this one
        Jump* jump = nullptr;              // 68040: where `pend` went, when it had no link
        uint32_t pc = 0;                   // 68030: ... its target and the words there (hop())
        uint16_t words[2] = {};
    } chain_;
    std::deque<Link> mutable links_;       // stable addresses: the code holds them
    Link* want_ = nullptr;                 // the link the last exit left by, empty
    RunRec* cur_ = nullptr;                // the run entered through the CPU's state
    uint32_t staleRun_ = 0;                // where stale_ was found
    static constexpr size_t kNoEntry = ~size_t(0);
    mutable size_t entryAt_ = kNoEntry;    // RunRec::entry in the run being assembled, from its start
    // The run's page in host memory when it can be entered now, else null
    const uint8_t* enterPage(CpuSeam& cpu, uint32_t pc0, RunRec& rec, Slot& s) {
        if (!cpu.pomNative030Ready()) return nullptr;
        if (const auto k = cpu.pomKey030(); !(k == pageKey_)) [[unlikely]] {
            pageKey_ = k;
            stores_ = {};
            codes_ = {};
            for (auto& p : cpu.pomReads030) p = {};
            for (auto& p : cpu.pomBusReads030) p = {};
        }
        const uint8_t mode = cpu.pomNative030Mode();
        if (mode != rec.mode) { drop(rec, s); return nullptr; }
        if (rec.stores && (mode & 4)) return nullptr;   // frozen
        // The page as it was last proved, its ATC entry unchanged; else
        // searched for. Absent, a run the cache may serve goes without it,
        // and does not search again until it meets a miss
        CpuSeam::PomPage030& code = codes_[pc0 >> 12 & (kCodes030 - 1)];
        const uint8_t* page = nullptr;
        uint32_t cost = 0;
        if (code.page == pc0 >> 12 && cpu.pomHolds030(code)) [[likely]] {
            page = reinterpret_cast<const uint8_t*>(code.delta + (pc0 & ~0xFFFu));
            cost = code.inhibited;
        } else if (!rec.pageless || rec.wantPage) {
            const moira::AtcEntry* entry;
            page = cpu.pomNative030Page(pc0, ports_.data(), cost, &entry);
            rec.wantPage = page != nullptr;
            if (page) { cpu.pomKeep030(code, pc0 & ~0xFFFu, page, entry); code.inhibited = cost; }
        }
        if ((uint32_t(cpu.getIRD()) << 16 | cpu.getIRC()) != rec.queue ||
            *cpu.pomICache.latchAddr != ((pc0 + 2) & ~3u) || *cpu.pomICache.latchData != rec.latch) {
            if (page) dropIfStale(rec, s, page);
            return nullptr;
        }
        if (!page) return rec.pageless ? CpuSeam::pomNative030NoPage() : nullptr;
        if (cost != rec.cost) { drop(rec, s); return nullptr; }
        return page;
    }
    POM_DIRECT_INLINE int enterRun030(CpuSeam& cpu, const RunRec& r, const uint8_t* page) const {
#if defined(__aarch64__)
        return reinterpret_cast<int (*)(CpuSeam*, const uint8_t*)>(reinterpret_cast<void*>(r.code))(&cpu, page);
#else
        return enter_(&cpu, reinterpret_cast<void*>(r.code), page);
#endif
    }
    void drop(RunRec& rec, Slot& s) {
        rec.code = nullptr;
        for (Link* l : rec.in) l->target = nullptr;
        rec.in.clear();
        if constexpr (!G::kICache)
            if (Jump& j = jumps_[jumpIndex(s.pc0)]; j.to == &rec) j = Jump{};
        s.heat = 0;
        if constexpr (kStats) st_.invalid++;
    }
    // A run is kept when it met an older word in the cache or the queue, and
    // dropped when memory itself no longer holds its words
    void dropIfStale(RunRec& rec, Slot& s, const uint8_t* page) {
        for (const Long& l : rec.snap.longs)
            if (hostLong(page, l.off) != l.value) { drop(rec, s); return; }
    }

    // ── Compilation ─────────────────────────────────────────────────────
    struct Aux;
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
        // JitBackendNativeAux.inl
        const Aux* aux = nullptr;
        int extra = 0;         // added to its penalty
        uint8_t prog = 0, dcyc = 0;   // its reads in program space, its data cycles (a JSR's push apart)
        bool stores = false, srSet = false;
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
        unsigned cumD = 0;         // data cycles since the iteration began, left to the exit
        bool fclData = false;      // FC pins left at user data, not user program
        bool srSet = false;        // PostRec
        int extra = 0;
        bool pen = false, stale = false;   // 68030 (PostRec)
        bool penConst = false;     // ... its penalty is penK, not in w22 yet (the fast copy)
        int penK = 0;
        bool links = false;        // kChain: an address of the page known here, the run's natural end
        uint32_t latch = 0;
    };
    enum class StubKind : uint8_t { Exit, Refuse0, Limit };

    static bool compilable(Op o) { return G::compilable(o); }
    static bool terminator(Op o) { return G::terminator(o); }
    static bool callOp(Op o) { return G::call(o); }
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
    // It accesses data, or writes some
    static bool stackOp(Op o) { return o == Op::Pea || o == Op::LinkW || o == Op::Unlk; }
    static bool dataOp(Op o) { return memoryOp(o) || stackOp(o) || (callOp(o) && o != Op::Jmp); }
    static bool storesAny(const Item& it) { return storeOp(it.d.op) || it.stores; }
    static bool storeOp(Op o) {
        return o == Op::StMove || o == Op::ClrM || o == Op::Rmw || o == Op::MoveMM || o == Op::MovemStore ||
               o == Op::Pea || o == Op::LinkW || (callOp(o) && o != Op::Jmp && o != Op::Rts && o != Op::Rtd);
    }
    // The frame's scratch slot (sp + kScratch)
    static constexpr uint32_t kScratch = 96;
    static constexpr uint32_t kTarget = 104;   // RTS, JSR (An): the target
    static constexpr uint32_t kDebtIdx = 112;  // a charge in debt: its post's index
    // The modes a run addresses itself; indexed and PC-relative stay with direct040
    static bool nativeMode(uint8_t m) { return m == 2 || m == 3 || m == 4 || m == 5 || m == 6 || m == 7 || m == 8; }

    // The probe of a span (MOVE <mem>,<mem>'s each side, MOVEM's whole
    // list), its data cycles left to the run's exit (the guard noted per
    // word: a note for a store then refused asks the guard about a store
    // direct040 or Moira makes next, and under native040 no block is cached)
    // (The auxiliary instructions ask without the emitted lookup, so it is
    // made here again: the same test on the same entries.)
    static uint8_t* spanProbe(CpuSeam* c, uint32_t ea, uint32_t span, uint32_t write) {
        const Tlb& t = self(c)->tlb_;
        const TlbEntry& e = (write ? t.w : t.r)[ea >> 12 & (kTlb - 1)];
        if (e.page == ea >> 12 && (ea + span - 1) >> 12 == e.page && (span == 1 || !(ea & 1))) [[likely]]
            return reinterpret_cast<uint8_t*>(e.delta + ea);
        return spanProbeAny(c, ea, span, write);
    }
    [[gnu::noinline]] static uint8_t* spanProbeAny(CpuSeam* c, uint32_t ea, uint32_t span, uint32_t write) {
        uint32_t phys;
        uint8_t* p = c->pomDirectProbe(ea, span, write, phys);
        if (p) {
            if (write)
                for (uint32_t o = 0; o < span; o += 2) c->pomDirectNote(phys + o, span == 1 ? 1 : 2);
            self(c)->tlbFill(*c, ea, write, p, phys);
        }
        return p;
    }

    // 68040: the cycles a word fetched costs on the run's port, as it is
    // compiled (the fast copy's; the exact one reads it at entry)
    mutable unsigned narrow_ = 0;
    bool prepare(CpuSeam& cpu) {
        if (!layoutTried_) {
            layoutTried_ = true;
            L_ = cpu.pomNativeLayout();
            // The deadline handler takes the Moira the run was entered with
            layoutOk_ = static_cast<void*>(static_cast<moira::Moira*>(&cpu)) == static_cast<void*>(&cpu) &&
                        L_.r > L_.clock && L_.pc > L_.clock && L_.irc > L_.clock &&
                        L_.flags > L_.clock && L_.penalty > L_.clock;
            if constexpr (G::kICache) {
                layoutOk_ = layoutOk_ && cpu.pomNative030Bind();
                cpuAt_ = reinterpret_cast<uint64_t>(&cpu);
                icData_ = reinterpret_cast<uint64_t>(cpu.pomICache.data);
                dcData_ = reinterpret_cast<uint64_t>(cpu.pomDCache.data);
                readPages_ = reinterpret_cast<uint64_t>(cpu.pomReads030);
                latchAddr_ = reinterpret_cast<uint64_t>(cpu.pomICache.latchAddr);
                latchData_ = reinterpret_cast<uint64_t>(cpu.pomICache.latchData);
            }
            bufReady_ = layoutOk_ && buf_.reserve(codeBytes_);
        }
        return layoutOk_ && bufReady_;
    }

    // What the emitter reads of a run: its address and its words; on a 68030
    // also its page in host memory and what a miss in it costs
    struct Run {
        uint32_t pc0; uint32_t base; uint16_t words; const uint8_t* bytes;
        const uint8_t* page = nullptr; uint32_t cost = 0; uint8_t mode = 0;
        // the data cache off; on, allocating on a write
        bool uncached() const { return !(mode & 1); }
        bool allocate() const { return mode & 2; }
        bool inPage(uint32_t addr) const { return (addr ^ pc0) < 0x1000u; }
    };
    using Words = typename G::Words;

    // An indexed operand in the 68020's full format stays with direct040
    // (and Moira), and so does a MOVE whose destination is indexed by the
    // register its source's (An)+ or -(An) moves (direct040's own refusals)
    static bool extOk(const Words& mem, uint32_t pc, const DirectInstr& d) {
        auto ext = [&](unsigned k) { return mem.peek(pc + 2 + 2 * k); };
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
    // An instruction the emitters write themselves, at `pc`
    bool plainOk(const Words& mem, uint32_t pc, const DirectInstr& d, int i) const {
        if (!compilable(d.op) && !terminator(d.op) && !(callOp(d.op) && (i > 0 || G::kCallStarts))) return false;
        if (!mem.covers(pc, d.words)) return false;
        if (memoryOp(d.op) && !nativeMode(d.mode)) return false;
        if (d.op == Op::MoveMM && !nativeMode(d.dm)) return false;
        if (!extOk(mem, pc, d)) return false;
        // an empty list still reads ahead: Moira's
        if (G::kICache && (d.op == Op::MovemLoad || d.op == Op::MovemStore) && !mem.peek(pc + 2)) return false;
        if ((d.op == Op::BsrB || d.op == Op::BsrW || d.op == Op::BsrL || d.op == Op::Jsr || d.op == Op::Jmp) &&
            (callTarget(mem, pc, d.op, mem.peek(pc)) & 1)) return false;
        return true;
    }
    static uint32_t callTarget(const Words& mem, uint32_t pc, Op o, uint16_t op) {
        auto ext = [&](unsigned k) { return mem.peek(pc + 2 + 2 * k); };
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

    // False with the slot's heat at 0: nothing wrong with the address, ask
    // again once it is hot
    bool compileAt(CpuSeam& cpu, uint32_t pc0, RunRec& rec, Slot& s) {
        if (!prepare(cpu)) return false;
        if constexpr (G::kICache) {
            uint32_t cost = 0;
            const uint8_t* page = cpu.pomNative030Ready() ? cpu.pomNative030Page(pc0, ports_.data(), cost) : nullptr;
            const Words mem{page, pc0 & ~0xFFFu};
            // The queue may hold older words than memory (a stale line)
            if (!page || !mem.covers(pc0, 2) || cpu.getIRD() != mem.peek(pc0) || cpu.getIRC() != mem.peek(pc0 + 2)) {
                s.heat = 0;
                return false;
            }
            rec.cost = cost;
            longs_.clear();
            for (const uint32_t a : {pc0 + 2, pc0}) longs_.push_back({a & 0xFFCu, hostLong(page, a & 0xFFCu)});
            if (!compileRun(cpu, mem, pc0, rec)) return false;
            rec.snap.longs = longs_;
            rec.queue = uint32_t(cpu.getIRD()) << 16 | cpu.getIRC();
            rec.latch = longs_[0].value;   // the longword at pc0 + 2
            rec.wantPage = true;
            rec.pageless = true;
            for (const Long& l : longs_) rec.pageless &= l.value != CpuSeam::kPomNoCode;
            return true;
        } else {
            return compileRun(cpu, Words{cpu}, pc0, rec);
        }
    }

    bool compileRun(CpuSeam& cpu, const Words& mem, uint32_t pc0, RunRec& rec) {
        Snap& sn = rec.snap;
        if constexpr (!G::kICache) narrow_ = reinterpret_cast<const uint8_t*>(&cpu)[L_.fwNarrow] ? 4 : 0;
        fpu_ = cpu.hasInternalFPU() ? 2 : cpu.hasExternalFPU() ? 1 : 0;
        // Decode from the window, as far as the run goes
        std::vector<Item> items;
        uint32_t pc = pc0;
        unsigned cum = 0;
        bool loop = false;
        // The snapshot's span [lo, hi): every item's words and the two after
        uint32_t lo = pc0, hi = pc0;
        for (int i = 0; i < kMaxInstrs; i++) {
            if (!mem.covers(pc, 1)) break;
            const uint16_t op = mem.peek(pc);
            Item it;
            it.op = op; it.pc0 = pc;
            it.d = decode(op);
            const bool plain = plainOk(mem, pc, it.d, i);
            if (!plain && !auxPlan(mem, pc, op, it)) break;
            const DirectInstr& d = it.d;
            if (!mem.covers(pc, d.words + 2u)) break;   // its words and the two after
            // ... which do not end the address space: `next + 4` would be 0,
            // below every other bound of the snapshot
            if (pc + 2u * d.words + 4 < pc) break;
            const uint32_t nlo = pc < lo ? pc : lo;
            const uint32_t nhi = pc + 2u * d.words + 4 > hi ? pc + 2u * d.words + 4 : hi;
            if ((nhi - nlo) / 2 > kMaxWords || !mem.covers(nlo, (nhi - nlo) / 2)) break;
            lo = nlo; hi = nhi;
            it.next = pc + 2u * d.words;
            if (plain) {
                it.fetches = d.words;
                it.fclData = (d.op == Op::StMove && d.mode == 4) || d.op == Op::Rmw || d.op == Op::ClrM ||
                             (d.op == Op::MoveMM && d.dm == 4) || (d.op == Op::Pea && d.mode != 7 && d.mode != 8);
            }
            pc = it.next;
            bool stop = callOp(d.op);
            if (terminator(d.op)) {
                // A branch back to the run's start is its loop; past a Bcc
                // not taken the run goes on; after DBcc it ends; BRA to an
                // even address no item of the run holds yet is followed
                // (its words joining the snapshot), else it ends the run
                const uint32_t t = branchTarget(mem, it);
                if (t == pc0) loop = true;
                else if (d.op != Op::Dbcc && (it.op & 0x0F00) == 0) {
                    bool seen = (t & 1) != 0;
                    for (const Item& o : items) seen |= o.pc0 == t;
                    if (!seen && i + 1 < kMaxInstrs) { it.follow = true; it.fetches = 2; pc = t; }
                }
                stop = loop || d.op == Op::Dbcc || ((it.op & 0x0F00) == 0 && !it.follow);
            }
            cum += it.fetches + it.prog; it.cumF = cum;
            items.push_back(it);
            if (stop) break;
        }
        for (;;) {
            // A BRA whose target the run could not take in ends it instead
            if (!items.empty() && items.back().follow) {
                Item& b = items.back();
                b.follow = false; b.fetches = b.d.words; b.cumF = b.cumF - 2 + b.d.words;
            }
            // 68030: a branch the run could only refuse when taken (a target
            // odd or off its page), BRA or DBcc, is not in it
            if constexpr (G::kICache)
                if (!items.empty() && !loop && terminator(items.back().d.op)) {
                    Item& b = items.back();
                    const uint32_t t = branchTarget(mem, b);
                    if (b.d.op != Op::Dbcc && b.d.imm == 0 && !(t & 1) && !mem.covers(t, 2)) { auxFarBranch(b, t); break; }
                    if ((b.d.op == Op::Dbcc || b.d.imm == 0) && !mem.covers(t, 2)) { items.pop_back(); continue; }
                }
            break;
        }
        if (items.empty()) return false;
        if (items.size() < G::kMinItems && !loop) return false;
        if (items[0].pc0 != pc0) return false;
        rec.loads = rec.stores = false;
        for (const Item& o : items) { rec.loads |= dataOp(o.d.op) || o.dcyc; rec.stores |= storesAny(o); }
        if constexpr (G::kICache) rec.mode = cpu.pomNative030Mode();
        // The snapshot: from the lowest item to the two words after the highest
        lo = pc0; hi = pc0;
        for (const Item& o : items) { lo = o.pc0 < lo ? o.pc0 : lo; hi = o.next + 4 > hi ? o.next + 4 : hi; }
        sn.base = lo;
        sn.words = uint16_t((hi - lo) / 2);
        std::memcpy(sn.bytes, mem.hostAt(lo), 2u * sn.words);
        for (Item& o : items) o.firstExt = (o.pc0 + 2 - lo) / 2;
        if (cpu.getIRD() != items[0].op) return false;
        // 68040: no store of an auxiliary instruction reaches the snapshot
        if constexpr (!G::kICache)
            for (Item& o : items) if (o.aux) const_cast<Aux*>(o.aux)->hi = 2u * sn.words;

        rec.posts.clear();
        if (!commons()) return false;
        std::vector<uint8_t>& code = code_;
        if (!assemble(Run{pc0, lo, sn.words, sn.bytes, runPage(mem), rec.cost, rec.mode}, items, loop, rec.posts, code)) return false;
        if (buf_.used() + code.size() + 64 > codeBytes_) {
            // A run that no drop makes room for is refused; else every run
            // goes, and the next compilation starts an empty buffer
            if (!bufHasRuns_) return false;
            if constexpr (kStats) st_.drops++;
            cc_.drops++;
            afterDrop_ = true;
            dropAll();
            return false;
        }
        if (!buf_.makeWritable()) return false;
        uint8_t* at = buf_.alloc(code.size(), 16);
        if (!at) { buf_.makeExecutable(); return false; }
        std::memcpy(at, code.data(), code.size());
        if constexpr (kStats) st_.bytes += code.size();
        cc_.bytes += code.size();
        if (code.size() > cc_.largest) cc_.largest = code.size();
        bufHasRuns_ = true;
        if (!buf_.makeExecutable()) return false;
        for (PostRec& p : rec.posts) p.rec = &rec;
        rec.code = reinterpret_cast<int (*)(CpuSeam*)>(at);
        if constexpr (kChain) rec.entry = entryAt_ != kNoEntry ? at + entryAt_ : nullptr;
        if constexpr (kStats) dumpRun(pc0, sn, at, code);
        return true;
    }

    // (kStats) Every run compiled, one line each: its address, the host's, the
    // words of its snapshot, its code
    static void dumpRun(uint32_t pc0, const Snap& s, const uint8_t* at, const std::vector<uint8_t>& code) {
        std::FILE* f = std::fopen("native_runs.log", "a");
        if (!f) return;
        std::fprintf(f, "%08x %p %08x ", pc0, static_cast<const void*>(at), s.base);
        for (uint32_t i = 0; i < 2u * s.words; i++) std::fprintf(f, "%02x", s.bytes[i]);
        std::fprintf(f, " ");
        for (const uint8_t b : code) std::fprintf(f, "%02x", b);
        std::fprintf(f, "\n");
        std::fclose(f);
    }
    static const uint8_t* runPage(const Words& mem) {
        if constexpr (G::kICache) return mem.page; else return nullptr;
    }
    static uint16_t word(const Run& s, unsigned i) { return uint16_t(s.bytes[2 * i] << 8 | s.bytes[2 * i + 1]); }
    // The cycles pomDirectEnd() charges (MOVEM: 4 more per register)
    static unsigned cyclesOf(const Run& s, const Item& it) {
        if (it.d.op == Op::MovemLoad || it.d.op == Op::MovemStore)
            return it.d.cycles + 4u * unsigned(std::popcount(word(s, it.firstExt)));
        return it.d.cycles;
    }

    static uint32_t branchTarget(const Words& mem, const Item& it) {
        if (it.d.op == Op::BccB) return it.pc0 + 2 + uint32_t(int32_t(int8_t(it.op & 0xFF)));
        return it.pc0 + 2 + uint32_t(int32_t(int16_t(mem.peek(it.pc0 + 2))));
    }

#include "JitBackendNative030Common.inl"
#include "JitBackendNative040Common.inl"
#include "JitBackendNativeAux.inl"
#include "JitBackendNativeFpu.inl"
#if defined(__aarch64__)
#include "JitBackendNative040A64.inl"
#include "JitBackendNative030RoutinesA64.inl"
#include "JitBackendNative030A64.inl"
#include "JitBackendNativeAuxA64.inl"
#else
#include "JitBackendNative040X64.inl"
#include "JitBackendNative030RoutinesX64.inl"
#include "JitBackendNative030X64.inl"
#include "JitBackendNativeAuxX64.inl"
#endif
};

using Native040Backend = NativeBackend<Guest040>;

#endif  // POM68K_NATIVE040
