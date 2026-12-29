// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── What the 68040's runs call at their exits ──
// Included by JitBackendNative040.inl inside NativeBackend's body, before
// the host's emitter: C++ on both hosts. (native030's exits:
// JitBackendNative030Common.inl.)

    // A run entered in debt, at its first charge (`cycles`
    // since entry): pomDirectCharge() on the CPU's own clock and budget,
    // which the run has not touched, less the handler's call. 2: the deadline.
    static int chargeDebt(CpuSeam* cpu, int cycles) { return cpu->pomNativeChargeDebt(cycles); }
    static int shiftHelper(CpuSeam* cpu, uint32_t op) { return shiftD(cpu->pomReg(), uint16_t(op)); }
    static int bitfieldHelper(CpuSeam* cpu, uint32_t opExt) {
        return bitfieldD(cpu->pomReg(), uint16_t(opExt >> 16), uint16_t(opExt));
    }

    // A run past so many words is not linked to
    static constexpr unsigned kLinkWords = 64;

    // The common exit (`idx` the post's, `iters` the loop's completed
    // iterations, `dyn` the RTS/JSR target kept in the frame): the state
    // after the instruction, then pomDirectEnd()'s program counters or the
    // deadline handler between them. The clock and budget.accumulated are
    // stored. Returns the instructions retired.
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
        if (p.srSet) c->pomArmIrqCheck();
        const Chain& h = self40(c)->chain_;   // (the runs before this one)
        c->pomNativeExit(pc, ird, irc, p.pc0Done, prev, p.f, h.cumF + p.cumF + iters * p.loopF, p.fclData, due,
                         p.iplAfterCharge, h.cumD + p.cumD + iters * p.loopD, p.extra);
        return int(h.carry + p.count + iters * p.loopLen);
    }
    static int exitPlain(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t dyn, const PostRec* posts) {
        self40(c)->want_ = posts[idx].link;
        return exitAt(c, idx, iters, dyn, posts, false);
    }
    // A run of a chain refused at its first instruction: the exit of the one
    // before, whose counts `chain_` already holds
    static int exitNone(CpuSeam* c, uint32_t, uint32_t, uint32_t, const PostRec*) {
        auto* b = self40(c);
        PostRec p = *b->chain_.pend;
        uint32_t dyn = 0;
        if (Link* l = p.link) {
            retiredNothing(*l->to);
            l->target = nullptr;           // (its RunRec::in still names it: harmless)
        } else {
            Jump& j = *b->chain_.jump;
            retiredNothing(*j.to);
            dyn = j.pc;
            j = Jump{};
        }
        p.count = 0; p.cumF = p.cumD = 0;
        return exitAt(c, 0, 0, dyn, &p, false);
    }
    // A target off the fetch window's page (nearTo()): the window goes there
    static uint64_t windowTo(CpuSeam* c, uint32_t target) { return c->pomDirectWindowTo(target); }
    static NativeBackend* self40(CpuSeam* c) {
        return static_cast<NativeBackend*>(static_cast<Backend*>(c->pomDirectBackend));
    }
    // The deadline: after the handler (a device's tick) the run goes on at
    // `resume` when nothing it was entered under has moved: no interrupt or
    // other flag to serve, the slice not over, no flush asked for, the fetch
    // window and the words the same (a device may write memory), and the
    // queue's, when its next instruction is not in the run, those of there.
    // Null: it returns chain_.total. The counters the exit has stepped are
    // taken off what the next exit adds (they count modulo 4).
    static const void* exitDue(CpuSeam* c, uint32_t idx, uint32_t iters, uint32_t dyn, const PostRec* posts,
                               const void* resume) {
        auto* b = self40(c);
        Chain& h = b->chain_;
        const PostRec& p = posts[idx];
        h.total = exitAt(c, idx, iters, dyn, posts, true);
        if (!resume || b->dropPending_ || !c->pomJitIdle() || c->getClock() >= c->pomDirectTarget) return nullptr;
        if (p.words) {   // (an exit's: only its link or its jump follows)
            const uint32_t t = p.words == 2 ? dyn : p.target;
            if (c->pomReg().pc != t + 2 || !c->pomDirectCoversSpan(t, 2) || c->getIRD() != c->pomDirectPeek(t) ||
                c->getIRC() != c->pomDirectPeek(t + 2)) return nullptr;
        } else {
            const Snap& s = p.rec->snap;
            if (c->pomReg().pc != p.pc || !c->pomDirectCoversSpan(s.base, s.words)) return nullptr;
            h.page = c->pomDirectHostAt(s.base);
            if (std::memcmp(h.page, s.bytes, 2u * s.words) != 0) return nullptr;
        }
        b->tlbSync(*c);
        h.cumF = (0u - p.cumF - iters * p.loopF) & 3;
        h.cumD = (0u - p.cumD - iters * p.loopD) & 3;
        return resume;
    }

    static uint64_t exitFn(bool due) {   // (the 68040's exitDue() says where to go on, its exitPlain() what it retired)
        if constexpr (G::kICache) return reinterpret_cast<uint64_t>(due ? &leaveDue : &leave);
        else return due ? reinterpret_cast<uint64_t>(&exitDue) : reinterpret_cast<uint64_t>(&exitPlain);
    }
