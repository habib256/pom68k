// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030's members both emitters share ──
// Included by JitBackendNative040.inl inside NativeBackend's body, before
// the host's emitter: what the compilation knows of the caches, and the
// helpers a run calls (C++ on both hosts). What a run may assume of it is
// JitBackendNative030.inl's comment.

    // What the code emitted so far knows of the instruction cache: the
    // longword in the latch, and per line the block its tag names (1: not
    // known) with the longwords valid in it. A longword known valid is the
    // snapshot's: the run proved it there, and a store does not reach the
    // instruction cache.
    struct Fetch {
        uint32_t latch = ~0u;
        struct { uint32_t block = 1; uint8_t valid = 0; } line[16];
    };

    static uint32_t longAt(const Run& s, uint32_t addr) { return hostLong(s.page, addr & 0xFFCu); }
    static uint16_t pageWord(const Run& s, uint32_t addr) {
        return uint16_t(s.page[addr & 0xFFF] << 8 | s.page[(addr & 0xFFF) + 1]);
    }

    // The longwords the `words` fetches from `addr` on look up, after what the
    // latch and the code before serve; `f` as they leave it. `line`: the
    // first of them in its cache line. (Three at most, side by side: an
    // instruction in scope has five words.)
    struct Need { uint32_t at; bool tagKnown; unsigned line; };
    unsigned plan(const Run& s, Fetch& f, uint32_t addr, unsigned words, Need (&need)[3]) const {
        unsigned n = 0;
        for (unsigned i = 0; i < words; i++) {
            const uint32_t at = (addr + 2 * i) & ~3u, block = at & ~0xFFu;
            if (at == f.latch) continue;
            f.latch = at;
            bool known = false;
            for (const Long& l : longs_) known |= l.off == (at & 0xFFC);
            if (!known) longs_.push_back({at & 0xFFC, longAt(s, at)});
            auto& line = f.line[at >> 4 & 15];
            const uint8_t bit = uint8_t(1u << (at >> 2 & 3));
            if (line.block == block && (line.valid & bit)) continue;
            need[n] = {at, line.block == block, n && (need[n - 1].at & ~15u) == (at & ~15u) ? need[n - 1].line : n};
            n++;
            if (line.block != block) line = {block, 0};
            line.valid |= bit;
        }
        return n;
    }

    // BFxxx Dn charges before its last fetch, whose penalty is lost: a run
    // takes it only when no deadline falls there. What its charge may reach
    // (0: both fetches are to be made, which the emitters leave to Moira), and
    // whether the one fetch made is the first, charged. (The 68040's: a narrow
    // port's.)
    unsigned bitfieldReach(const Run& s, const Fetch& f, const Item& it, bool& charged) const {
        static constexpr uint8_t kCycles[8] = {6, 8, 12, 8, 12, 18, 12, 10};
        if constexpr (!G::kICache) return kCycles[it.op >> 8 & 7] + 4u;
        Fetch probe = f;
        Need need[3];
        const unsigned n = plan(s, probe, it.pc0 + 4, 2, need);
        if (n > 1) return 0;
        charged = n && need[0].at < it.pc0 + 6;
        return kCycles[it.op >> 8 & 7] + (charged ? s.cost : 0u);
    }

    static uint32_t readStep(const DirectInstr& d) { return (d.an == 7 && d.size == 1) ? 2u : uint32_t(d.size); }
    // CMP and CMPA of an operand not at an absolute address cost one cycle less
    // than the 68020's table (Moira::cmpEaAdjustment030())
    static bool compareLess(const DirectInstr& d) {
        return (d.op == Op::LdCmp || d.op == Op::CmpaM) && d.mode != 7 && d.mode != 8;
    }

    static uint64_t readHelper(CpuSeam* c, uint32_t ea, uint32_t size) {
        return c->pomNative030Read(ea, size, self(c)->ports_.data());
    }

    // The 68030's own timings where direct040's table is the 68020's column:
    // Moira::execBsr(), execJsr(), execRts()
    static unsigned cycles030(const DirectInstr& d) {
        switch (d.op) {
            case Op::BsrB: case Op::BsrW: case Op::BsrL: return 6;
            case Op::Rts: return 9;
            case Op::Jsr: return (d.mode == 6 || d.mode == 10) ? 10 : (d.mode == 5 || d.mode == 9) ? 8 : 6;
            default: return d.cycles;
        }
    }

    static uint8_t* storePage(CpuSeam* c, uint32_t ea, uint32_t span) {
        if ((ea ^ (ea + span - 1)) >> 12) return nullptr;
        auto& e = self(c)->stores_[ea >> 12 & (kStores030 - 1)];
        if (e.page == ea >> 12 && c->pomHolds030(e)) [[likely]] return reinterpret_cast<uint8_t*>(e.delta + ea);
        CpuSeam::PomPage030 n;
        if (!c->pomNative030Store(ea, n)) return nullptr;
        e = n;
        return reinterpret_cast<uint8_t*>(e.delta + ea);
    }

    // The instruction's own fetches come after its store, and were proved
    // before it: a store into their longwords is Moira's. Later instructions
    // prove theirs after it.
    static void fetchRange(const Item& it, uint32_t& lo, uint32_t& hi) {
        lo = (it.pc0 + 4) & 0xFFCu;
        hi = ((((it.pc0 + 4) & 0xFFFu) + 2 * it.fetches - 1) | 3u) + 1;
    }

    // (storePage() has just answered for its page)
    static void storeCache(CpuSeam* c, uint32_t ea, uint32_t size, uint32_t v) {
        c->pomNative030Cache(ea, size, v, self(c)->stores_[ea >> 12 & (kStores030 - 1)].inhibited);
    }

    // MOVEM, its list in one 4 KB page: pack = list | size << 16 | load << 20
    // | mode << 24 | An << 28; [code, code + bytes) its own fetches
    static uint64_t movemProof(CpuSeam* c, uint32_t ea, uint32_t pack, const uint8_t* code, uint32_t bytes) {
        const uint32_t size = pack >> 16 & 15, n = uint32_t(std::popcount(pack & 0xFFFF));
        const bool load = pack >> 20 & 1;
        const uint32_t span = n * size + (load && size == 2 ? 2 : 0);   // .W reads a word too many
        if (load) {
            if ((ea ^ (ea + span - 1)) >> 12) return 0;
            // (counted: a list may end the address space)
            if (c->pomNative030DataReady() && c->pomNative030ReadsPage(ea)) return 1;
            uint32_t at = ea & ~3u;
            for (uint32_t k = ((ea & 3) + span + 3) >> 2; k; k--, at += 4)
                if (!c->pomNative030Read(at, 4, self(c)->ports_.data(), false)) return 0;
            return 1;
        }
        uint8_t* p = storePage(c, ea, span);
        if (!p || (p < code + bytes && code < p + span)) return 0;
        self(c)->span_ = p;
        return 1;
    }
    static void movemMake(CpuSeam* c, uint32_t ea, uint32_t pack, const uint8_t*, uint32_t) {
        const uint32_t size = pack >> 16 & 15, mode = pack >> 24 & 15, an = pack >> 28;
        auto& r = c->pomReg().r;
        if (pack >> 20 & 1) {
            for (uint32_t i = 0; i < 16; i++) {
                if (!(pack >> i & 1)) continue;
                const uint32_t v = uint32_t(c->pomNative030Read(ea, size, self(c)->ports_.data()));
                r[i] = size == 2 ? uint32_t(int32_t(int16_t(v))) : v;
                ea += size;
            }
            if (mode == 3) r[8 + an] = ea;
            if (size == 2) c->pomNative030Read(ea, 2, self(c)->ports_.data());
            return;
        }
        uint8_t* p = self(c)->span_;
        uint32_t at = ea;
        for (uint32_t i = 0; i < 16; i++) {
            if (!(pack >> (mode == 4 ? 15 - i : i) & 1)) continue;   // -(An)'s list is reversed
            uint32_t v = r[i];
            if (mode == 4 && i == 8 + an) v -= size;
            for (uint32_t k = 0; k < size; k++) p[at - ea + k] = uint8_t(v >> 8 * (size - 1 - k));
            storeCache(c, at, size, v);
            at += size;
        }
        if (mode == 4) r[8 + an] = ea;
    }

    // (`between`: pomNative030Target()'s; odd, there is none)
    static bool target030(CpuSeam* c, uint32_t target, uint32_t between = 1) {
        auto* b = self(c);
        return c->pomNative030Target(target, b->flow_, between,
                                     [=](uint32_t at, uint32_t& cost) { return b->codePage(*c, at, cost); });
    }
    // A code page as it was last proved, its ATC entry unchanged; else asked
    // for (CpuSeam::pomNative030Page())
    const uint8_t* codePage(CpuSeam& cpu, uint32_t at, uint32_t& cost) {
        CpuSeam::PomPage030& code = codes_[at >> 12 & (kCodes030 - 1)];
        if (code.page == at >> 12 && cpu.pomHolds030(code)) [[likely]] {
            cost = code.inhibited;
            return reinterpret_cast<const uint8_t*>(code.delta + (at & ~0xFFFu));
        }
        const moira::AtcEntry* entry;
        const uint8_t* page = cpu.pomNative030Page(at, ports_.data(), cost, &entry);
        if (page) { cpu.pomKeep030(code, at & ~0xFFFu, page, entry); code.inhibited = cost; }
        return page;
    }
    static uint64_t jumpProof(CpuSeam* c, uint32_t target, uint32_t between) { return target030(c, target, between); }
    static int jumpMake(CpuSeam* c, uint32_t) {
        return c->pomNative030Flow(self(c)->flow_);
    }
    static uint64_t callProof(CpuSeam* c, uint32_t target, uint32_t between) {
        if (!target030(c, target, between)) return 0;
        self(c)->span_ = storePage(c, c->pomReg().sp - 4, 4);
        return self(c)->span_ != nullptr;
    }
    static int callMake(CpuSeam* c, uint32_t next) {
        const uint32_t sp = c->pomReg().sp -= 4;
        uint8_t* p = self(c)->span_;
        for (int k = 0; k < 4; k++) p[k] = uint8_t(next >> (24 - 8 * k));
        storeCache(c, sp, 4, next);
        return jumpMake(c, 0);
    }
    // An A-line trap taken in supervisor mode, as execException() takes it
    // [B] MC68030UM 8.1: a four-word frame, the vector, the handler. The
    // vector's longword shares no cache entry with the frame, whose writes
    // could change or drop it.
    static uint64_t trapProof(CpuSeam* c, uint32_t pc0) {
        auto* b = self(c);
        const auto& r = c->pomReg();
        const uint32_t sp = r.sp - 8, vector = (r.vbr & ~1u) + 4 * 10;
        if (!r.sr.s || ((sp | vector) & 1) || (((vector >> 2) - (sp >> 2)) & 63) < 3 || (vector & 3) || !c->pomNoTrapWatch()) return 0;
        const uint64_t v = c->pomNative030Read(vector, 4, b->ports_.data(), false);
        if (!v || !c->pomNative030Handler(uint32_t(v), b->flow_, (pc0 + 2) & ~3u,
                                           [=](uint32_t at, uint32_t& cost) { return b->codePage(*c, at, cost); })) return 0;
        return (b->span_ = storePage(c, sp, 8)) != nullptr;
    }
    static int trapMake(CpuSeam* c, uint32_t pc0) {
        auto* b = self(c);
        auto& r = c->pomReg();
        const uint32_t sr = c->getSR(), sp = r.sp -= 8;
        auto put = [&](uint32_t at, uint32_t v) {
            b->span_[at] = uint8_t(v >> 8); b->span_[at + 1] = uint8_t(v);
            storeCache(c, sp + at, 2, v & 0xFFFF);
        };
        put(6, 4 * 10); put(2, pc0 >> 16); put(4, pc0); put(0, sr);
        c->pomNative030Read((r.vbr & ~1u) + 4 * 10, 4, b->ports_.data());
        return c->pomNative030Flow(b->flow_, true);
    }
    // 1 + the penalty, 0 a refusal
    static uint64_t returnFlow(CpuSeam* c) {
        auto* b = self(c);
        const uint32_t sp = c->pomReg().sp;
        const uint64_t v = c->pomNative030Read(sp, 4, b->ports_.data(), false);
        if (!v || !target030(c, uint32_t(v))) return 0;
        c->pomNative030Read(sp, 4, b->ports_.data());
        c->pomReg().sp = sp + 4;
        return 1 + uint64_t(jumpMake(c, 0));
    }

    // exitAt()'s state for the 68030 (`penalty`: the run's register for it)
    template <bool due>
    static int exit030(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t penalty, const PostRec* posts) {
        const PostRec& p = posts[idx];
        const uint32_t prev = p.prev == 0 ? p.prevPc0
                            : (p.prev == 2 && iters) ? p.lastPc0 : c->pomReg().prev_pc0;
        if (p.stale) self(c)->stale_ = true;
        if (p.srSet) c->pomArmIrqCheck();
        const int k = int(p.count + iters * p.loopLen);
        if (p.words) {               // a target only the run knew (call030())
            const Flow& f = self(c)->flow_;
            const uint32_t latch = *c->pomICache.latchData;
            c->pomNativeExit030(f.pc + 2, f.words[0], f.words[1], latch, p.pc0Done, prev, int(penalty), false, due);
            return k;
        }
        c->pomNativeExit030(p.pc, p.ird, p.irc, p.latch, p.pc0Done, prev, p.pen ? int(penalty) : 0, p.fclData, due);
        return k;
    }

    // ── kChain's exits: exit030(), then where the host code goes on (null:
    // it returns chain_.total) ──
    // After the deadline handler (a device's tick) the run resumes at
    // `resume` when nothing it was entered under has moved: no interrupt or
    // other flag to serve, the slice not over, the caches' enables, the map,
    // no flush asked for. (The CPU's own MMU and caches are no device's.)
    static const void* leaveDue(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t penalty, const PostRec* posts,
                                const void* resume) {
        auto* b = self(c);
        const PostRec& p = posts[idx];
        const uint32_t pc = p.words ? b->flow_.pc + 2 : p.pc;
        const int k = exit030<true>(c, idx, iters, penalty, posts);
        if (resume && !b->dropPending_ && c->pomJitIdle() && c->getClock() < c->pomDirectTarget && c->pomReg().pc == pc &&
            c->pomNative030Ready() && c->pomNative030Mode() == b->cur_->mode && c->pomKey030() == b->pageKey_) return resume;
        b->chain_.total = int(b->chain_.carry) + k;
        return nullptr;
    }
    static const void* leave(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t penalty, const PostRec* posts,
                             const void*) {
        auto* b = self(c);
        Chain& h = b->chain_;
        const PostRec& p = posts[idx];
        h.total = int(h.carry) + exit030<false>(c, idx, iters, penalty, posts);
        h.pend = nullptr;
        if (p.stale) b->staleRun_ = p.run;
        b->want_ = p.link;
        if (!p.words || c->getClock() >= c->pomDirectTarget) return nullptr;
        // A target only the run knew: the run there, if tryRun() would enter it now
        const uint32_t pc0 = c->pomReg().pc - 2;
        Slot& s = b->slots_[(pc0 >> 1) & (kSlots - 1)];
        if (s.pc0 != pc0 || !s.rec || !s.rec->code || s.rec->skip) return nullptr;
        const uint8_t* page = b->enterPage(*c, pc0, *s.rec, s);
        if (!page) return nullptr;
        h.carry = uint32_t(h.total);
        h.page = page;
        b->cur_ = s.rec;
        return s.rec->entry;
    }
    // An exit to a target only the run knew, when a run starts there that
    // enterPage() would enter with the page as it was last proved: gone on to
    // as by a link, the state left in the registers and in `chain_`. Null:
    // leave() is asked.
    static const void* hop(CpuSeam* c, uint32_t iters, uint32_t penalty, const PostRec* p) {
        auto* b = self(c);
        const Flow& f = b->flow_;
        const Slot& s = b->slots_[(f.pc >> 1) & (kSlots - 1)];
        RunRec* const r = s.rec;
        if (s.pc0 != f.pc || !r || !r->code || r->skip || (r->stores && (r->mode & 4))) return nullptr;   // (frozen: enterPage())
        const CpuSeam::PomPage030& code = b->codes_[f.pc >> 12 & (kCodes030 - 1)];
        if (code.page != f.pc >> 12 || !c->pomHolds030(code) || code.inhibited != r->cost || r->mode != b->cur_->mode ||
            (uint32_t(f.words[0]) << 16 | f.words[1]) != r->queue || *c->pomICache.latchData != r->latch) return nullptr;
        Chain& h = b->chain_;
        h.carry += p->count + iters * p->loopLen;
        h.pend = p;
        h.pendPen = penalty;
        h.pc = f.pc; h.words[0] = f.words[0]; h.words[1] = f.words[1];
        h.page = reinterpret_cast<const uint8_t*>(code.delta + (f.pc & ~0xFFFu));
        c->pomReg().prev_pc0 = p->pc0Done;
        b->cur_ = r;
        return r->entry;
    }
    // A run of a chain refused at its first instruction: the exit of the one before
    static const void* leaveNone(CpuSeam* c, uint32_t, uint32_t, uint32_t, const PostRec*, const void*) {
        auto* b = self(c);
        Chain& h = b->chain_;
        RunRec* to = b->cur_;
        if (h.pend) {
            // (the refused instruction may have asked for a target of its own)
            if (h.pend->words) { b->flow_.pc = h.pc; b->flow_.words[0] = h.words[0]; b->flow_.words[1] = h.words[1]; }
            exit030<false>(c, 0, 0, h.pendPen, h.pend);
            if (Link* l = h.pend->link) {
                to = l->to;
                l->target = nullptr;       // (its RunRec::in still names it: harmless)
            }
            h.pend = nullptr;
        }
        h.total = int(h.carry);
        if (h.page == CpuSeam::pomNative030NoPage()) to->wantPage = true;
        else retiredNothing(*to);
        return nullptr;
    }
