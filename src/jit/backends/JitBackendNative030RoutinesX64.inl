// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030's shared routines, x86-64 ──
// Included by JitBackendNative040.inl inside NativeBackend's body, between the
// two x86-64 emitters: what JitBackendNative030RoutinesA64.inl's are for, placed
// with the common tails (commons()) and called by address. Unlike them they
// never call C++: eax 0 is a refusal with nothing changed, and the caller
// asks the function the routine stands for. They keep rbx, rbp and r12 to
// r15 (but flow's and back's r13, the penalty) and use the others:
//   read[log2 size]  the operand at kAddr into T12 (readHelper())
//   cache[wa][size]  the cache's part of a store of T9 at kAddr, 2 or 4
//                    bytes (storeCache()); wa: CACR.WA
//   loadLong         MOVEM: the aligned longword at kAddr, its host byte at
//                    T12, into T11; both go on to the next; rdi the data
//                    cache; T9 and T10 kept
//   storeLong[wa]    ... of T11 there
//   flow[push]       a change of flow to kAddr, both its fetches made, r13
//                    the penalty (target030(), jumpMake()); push: a longword
//                    goes to the host byte in kXScratch before the fetches
//   back             RTS, the same (returnFlow())
//   hop              hop(), jumped to: T9 the post, T10 where to go on without
    struct Routines {
        const uint8_t *read[3] = {}, *cache[2][2] = {}, *loadLong = nullptr, *storeLong[2] = {},
                      *flow[2] = {}, *back = nullptr, *hop = nullptr;
    } rt_;
    using DC = CpuSeam::PomICache030;
    static void routineCall(Asm& a, const uint8_t* fn) {
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(fn));
        a.callR(XReg::RAX);
        a.testRR(Sz::L, XReg::RAX, XReg::RAX);
    }
    static void answer(Asm& a, bool yes) { a.movRI(XReg::RAX, yes ? 1u : 0u); a.ret(); }

    // edx the line of `at` in the cache at rdi, eax its tag
    void lineOf(Asm& a, XReg at) const {
        a.movRR(Sz::L, XReg::RDX, at); a.shiftRI(Sz::L, XReg::RDX, 5, 4); a.aluRI(AOp::AND, Sz::L, XReg::RDX, 15);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RDX, 4, 0);
        a.movzx(Sz::B, XReg::RCX, cpuAt(L_.srS));
        a.movRR(Sz::L, XReg::RAX, at); a.aluRI(AOp::AND, Sz::L, XReg::RAX, ~0xFF);
        a.aluRR(AOp::OR, Sz::L, XReg::RAX, XReg::RCX);
    }
    static void slotOf(Asm& a, XReg at) {
        a.movRR(Sz::L, XReg::RCX, at); a.shiftRI(Sz::L, XReg::RCX, 5, 2); a.aluRI(AOp::AND, Sz::L, XReg::RCX, 63);
    }
    // The cache holds the longword of `at`, its slot in ecx; else to `no`,
    // the slot there too (eax, edx)
    void holdsLong(Asm& a, XReg at, Label& no) const {
        lineOf(a, at);
        slotOf(a, at);
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RDX, DC::kTags)); a.jcc(Cc::NE, no);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 1, DC::kValid);
        a.aluMI(AOp::CMP, Sz::B, x64::mem(XReg::RDX, 0), 0); a.jcc(Cc::E, no);
    }
    static void takeLong(Asm& a, XReg to) {
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0); a.movRM(Sz::L, to, x64::mem(XReg::RDX, 0));
    }
    // ... `v` into it (DCache::read()'s insertion): eax, ecx, edx
    void insertLong(Asm& a, XReg at, XReg v) const {
        Label& same = *a.fresh();
        lineOf(a, at);
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, x64::mem(XReg::RDX, DC::kTags)); a.jcc(Cc::E, same);
        a.movMI(Sz::L, x64::mem(XReg::RDX, DC::kValid), 0);
        a.movMR(Sz::L, x64::mem(XReg::RDX, DC::kTags), XReg::RAX);
        a.bind(same);
        slotOf(a, at);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0); a.movMR(Sz::L, x64::mem(XReg::RDX, 0), v);
        a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 1, DC::kValid); a.movMI(Sz::B, x64::mem(XReg::RDX, 0), 1);
    }
    static void hostLong(Asm& a, XReg to, int32_t off) { a.movRM(Sz::L, to, x64::mem(T12, off)); a.bswap(to); }
    // ecx = 8 * (`top` - size - the address's offset in its longword)
    static void bitsOf(Asm& a, unsigned top, unsigned size) {
        a.movRR(Sz::L, XReg::RAX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RAX, 3);
        a.movRI(XReg::RCX, top - size); a.aluRR(AOp::SUB, Sz::L, XReg::RCX, XReg::RAX);
        a.shiftRI(Sz::L, XReg::RCX, 4, 3);
    }
    // T12, the host byte at kAddr, to its longword's first
    static void toLongword(Asm& a) {
        a.movRR(Sz::L, XReg::RAX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RAX, 3);
        a.aluRR(AOp::SUB, Sz::Q, T12, XReg::RAX);
    }

    void readRoutine(Asm& a, unsigned size) const {
        Label &no = *a.fresh(), &span = *a.fresh(), &held = *a.fresh(), &no1 = *a.fresh(), &no2 = *a.fresh(),
              &in1 = *a.fresh(), &in2 = *a.fresh();
        a.leaRM(XReg::RDI, cacheAt(dcData_, 0));
        overLongword(a, size, span);
        pageLookup(a, size, readPages_, no);
        toLongword(a);
        hostLong(a, T12, 0);
        insertLong(a, kAddr, T12);
        if (size < 4) { bitsOf(a, 4, size); a.shiftRCl(Sz::L, T12, 5); }
        answer(a, true);
        if (size > 1) {
            // Both longwords proved before the first goes in, which leaves the
            // second where it is (same tag, or another line)
            a.bind(span);
            a.leaRM(T9, x64::mem(kAddr, int32_t(size - 1))); a.movRR(Sz::L, T9, T9);
            a.movRI(T10, 0);
            holdsLong(a, kAddr, no1); a.movRI(T10, 1);
            a.bind(no1);
            holdsLong(a, T9, no2); a.aluRI(AOp::OR, Sz::L, T10, 2);
            a.bind(no2);
            a.aluRI(AOp::CMP, Sz::L, T10, 3); a.jcc(Cc::E, held);
            pageLookup(a, size, readPages_, no);
            toLongword(a);
            a.testRI(Sz::L, T10, 1); a.jcc(Cc::NE, in1);
            hostLong(a, T11, 0); insertLong(a, kAddr, T11);
            a.bind(in1);
            a.testRI(Sz::L, T10, 2); a.jcc(Cc::NE, in2);
            hostLong(a, T11, 4); insertLong(a, T9, T11);
            a.bind(in2);
            a.bind(held);
            slotOf(a, kAddr); takeLong(a, T12); a.shiftRI(Sz::Q, T12, 4, 32);
            slotOf(a, T9); takeLong(a, T11); a.aluRR(AOp::OR, Sz::Q, T12, T11);
            bitsOf(a, 8, size); a.shiftRCl(Sz::Q, T12, 5);
            if (size == 2) a.movzxRR(Sz::W, T12, T12); else a.movRR(Sz::L, T12, T12);
            answer(a, true);
        } else a.bind(span);
        a.bind(no);
        answer(a, false);
    }
    // CpuSeam::pomNative030Cache() over its two longwords (a page not inhibited)
    void cacheRoutine(Asm& a, unsigned size, bool wa) const {
        Label &no = *a.fresh(), &end = *a.fresh();
        a.movRR(Sz::L, XReg::RDX, kAddr); a.shiftRI(Sz::L, XReg::RDX, 5, 6); a.aluRI(AOp::AND, Sz::L, XReg::RDX, 31 << 6);
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(stores_.data())); a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, XReg::RDX);
        a.aluMI(AOp::CMP, Sz::L, x64::mem(XReg::RAX, offsetof(CpuSeam::PomPage030, inhibited)), 0); a.jcc(Cc::NE, no);
        a.leaRM(XReg::RDI, cacheAt(dcData_, 0));
        // The bytes of the two longwords, and where they go: T11, T12
        bitsOf(a, 8, size);
        if (size == 2) a.movzxRR(Sz::W, T11, T9); else a.movRR(Sz::L, T11, T9);
        a.movRI(T12, size == 2 ? 0xFFFFu : 0xFFFFFFFFu);
        a.shiftRCl(Sz::Q, T11, 4); a.shiftRCl(Sz::Q, T12, 4);
        for (int part = 0; part < 2; part++) {
            Label &absent = *a.fresh(), &next = *a.fresh();
            a.movRR(Sz::Q, T9, T12); a.shiftRI(Sz::Q, T9, 5, 32);
            if (part) { a.testRR(Sz::L, T9, T9); a.jcc(Cc::E, end); }
            holdsLong(a, kAddr, absent);
            a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0);
            a.movRM(Sz::L, XReg::RAX, x64::mem(XReg::RDX, 0));
            a.notR(Sz::L, T9); a.aluRR(AOp::AND, Sz::L, XReg::RAX, T9);
            a.movRR(Sz::Q, T9, T11); a.shiftRI(Sz::Q, T9, 5, 32); a.aluRR(AOp::OR, Sz::L, XReg::RAX, T9);
            a.movMR(Sz::L, x64::mem(XReg::RDX, 0), XReg::RAX);
            if (wa) a.jmp(next);
            a.bind(absent);
            if (wa) { a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 1, DC::kValid); a.movMI(Sz::B, x64::mem(XReg::RDX, 0), 0); }
            a.bind(next);
            if (!part) { a.shiftRI(Sz::Q, T11, 4, 32); a.shiftRI(Sz::Q, T12, 4, 32); a.aluRI(AOp::ADD, Sz::L, kAddr, 4); }
        }
        a.bind(end);
        answer(a, true);
        a.bind(no);
        answer(a, false);
    }
    static void nextLong(Asm& a) { a.aluRI(AOp::ADD, Sz::L, kAddr, 4); a.aluRI(AOp::ADD, Sz::Q, T12, 4); a.ret(); }
    void loadLongRoutine(Asm& a) const {
        Label& miss = *a.fresh();
        holdsLong(a, kAddr, miss);
        takeLong(a, T11);
        nextLong(a);
        a.bind(miss);
        hostLong(a, T11, 0);
        insertLong(a, kAddr, T11);
        nextLong(a);
    }
    void storeLongRoutine(Asm& a, bool wa) const {
        Label& out = *a.fresh();
        a.movRR(Sz::L, XReg::RAX, T11); a.bswap(XReg::RAX); a.movMR(Sz::L, x64::mem(T12, 0), XReg::RAX);
        if (wa) insertLong(a, kAddr, T11);      // held or not, it is there after
        else {
            holdsLong(a, kAddr, out);
            a.leaIdx(XReg::RDX, XReg::RDI, XReg::RCX, 4, 0); a.movMR(Sz::L, x64::mem(XReg::RDX, 0), T11);
        }
        a.bind(out);
        nextLong(a);
    }
    // pomNative030Target() and pomNative030Flow() for kAddr, both words in a
    // page of codes_ as it was last proved; else to `no`, nothing changed.
    // kAddr is kept
    void flowBody(Asm& a, bool push, Label& no) const {
        a.testRI(Sz::L, kAddr, 1); a.jcc(Cc::NE, no);
        a.movRR(Sz::L, XReg::RAX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RAX, 0xFFF);
        a.aluRI(AOp::CMP, Sz::L, XReg::RAX, 0xFFE); a.jcc(Cc::E, no);
        pageLookup(a, 1, reinterpret_cast<uint64_t>(codes_.data()), no);
        a.movRM(Sz::L, T10, x64::mem(XReg::RAX, offsetof(CpuSeam::PomPage030, inhibited)));   // a miss's cost
        if (push) {
            // (the longword pushed is not of the two fetched; the frame is
            // above the return address)
            a.movRM(Sz::Q, XReg::RCX, x64::mem(XReg::RSP, kXScratch + 8)); a.aluRR(AOp::SUB, Sz::Q, XReg::RCX, T12);
            a.aluRI(AOp::ADD, Sz::Q, XReg::RCX, 8); a.aluRI(AOp::CMP, Sz::Q, XReg::RCX, 16); a.jcc(Cc::B, no);
        }
        a.leaRM(XReg::RDI, cacheAt(icData_, 0));
        a.aluRR(AOp::XOR, Sz::L, kPen, kPen);
        // The longword of kAddr, its host byte at T12 + off, into T11
        auto take = [&](int32_t off) {
            Label &miss = *a.fresh(), &have = *a.fresh();
            holdsLong(a, kAddr, miss);
            takeLong(a, T11);
            a.jmp(have);
            a.bind(miss);
            hostLong(a, T11, off);
            insertLong(a, kAddr, T11);
            a.aluRR(AOp::ADD, Sz::L, kPen, T10);
            a.bind(have);
        };
        Label &upper = *a.fresh(), &made = *a.fresh();
        auto latch = [&] {
            a.movRI64(XReg::RAX, latchAddr_); a.movMR(Sz::L, x64::mem(XReg::RAX, 0), kAddr);
            a.movRI64(XReg::RAX, latchData_); a.movMR(Sz::L, x64::mem(XReg::RAX, 0), T11);
        };
        a.testRI(Sz::L, kAddr, 2); a.jcc(Cc::NE, upper);
        take(0);
        latch();
        a.movRR(Sz::L, T9, T11); a.shiftRI(Sz::L, T9, 4, 16);
        a.shiftRI(Sz::L, T11, 5, 16); a.aluRR(AOp::OR, Sz::L, T9, T11);
        a.jmp(made);
        a.bind(upper);
        a.aluRI(AOp::SUB, Sz::Q, T12, 2);
        take(0);
        a.movzxRR(Sz::W, T9, T11);
        a.aluRI(AOp::ADD, Sz::L, kAddr, 2);
        take(4);
        latch();
        a.aluRI(AOp::AND, Sz::L, T11, int32_t(0xFFFF0000u)); a.aluRR(AOp::OR, Sz::L, T9, T11);
        a.aluRI(AOp::SUB, Sz::L, kAddr, 2);
        a.bind(made);
        // what hop() and the exits read: the address, the words
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(&flow_));
        a.movMR(Sz::L, x64::mem(XReg::RAX, offsetof(Flow, pc)), kAddr);
        a.movMR(Sz::L, x64::mem(XReg::RAX, offsetof(Flow, words)), T9);
    }
    void flowRoutine(Asm& a, bool push) const {
        Label& no = *a.fresh();
        flowBody(a, push, no);
        answer(a, true);
        a.bind(no);
        answer(a, false);
    }
    void backRoutine(Asm& a) const {
        Label &no = *a.fresh(), &miss = *a.fresh(), &have = *a.fresh();
        ldA(a, kAddr, 7);
        a.testRI(Sz::L, kAddr, 3); a.jcc(Cc::NE, no);
        a.leaRM(XReg::RDI, cacheAt(dcData_, 0));
        holdsLong(a, kAddr, miss);
        takeLong(a, T11);
        a.jmp(have);
        a.bind(miss);
        pageLookup(a, 4, readPages_, no);
        hostLong(a, T11, 0);
        a.bind(have);
        a.movRR(Sz::L, kAddr, T11);
        flowBody(a, false, no);
        // the read, made (held: as it is)
        a.leaRM(XReg::RDI, cacheAt(dcData_, 0));
        a.movRR(Sz::L, T11, kAddr);
        ldA(a, kAddr, 7);
        insertLong(a, kAddr, T11);
        a.aluMI(AOp::ADD, Sz::L, regAt(15), 4);
        answer(a, true);
        a.bind(no);
        answer(a, false);
    }
    void hopRoutine(Asm& a) const {
        Label& none = *a.fresh();
        static_assert(sizeof(Slot) == 16 && kSlots == 32768, "the emitted hop's layout");
        auto key = [](size_t off) { return x64::mem(XReg::RDI, int32_t(off)); };
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(&flow_));
        a.movRM(Sz::L, kAddr, x64::mem(XReg::RAX, offsetof(Flow, pc))); a.movRM(Sz::L, T11, x64::mem(XReg::RAX, offsetof(Flow, words)));
        a.movRR(Sz::L, XReg::RDX, kAddr); a.shiftRI(Sz::L, XReg::RDX, 4, 3); a.aluRI(AOp::AND, Sz::L, XReg::RDX, 32767 << 4);
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(slots_.data())); a.aluRR(AOp::ADD, Sz::Q, XReg::RAX, XReg::RDX);
        a.aluRM(AOp::CMP, Sz::L, kAddr, x64::mem(XReg::RAX, offsetof(Slot, pc0))); a.jcc(Cc::NE, none);
        a.movRM(Sz::Q, XReg::RDI, x64::mem(XReg::RAX, offsetof(Slot, rec)));
        a.testRR(Sz::Q, XReg::RDI, XReg::RDI); a.jcc(Cc::E, none);
        a.aluMI(AOp::CMP, Sz::Q, key(offsetof(RunKey, code)), 0); a.jcc(Cc::E, none);
        a.aluMI(AOp::CMP, Sz::L, key(offsetof(RunKey, skip)), 0); a.jcc(Cc::NE, none);
        a.movRI64(XReg::RDX, reinterpret_cast<uint64_t>(&cur_)); a.movRM(Sz::Q, XReg::RDX, x64::mem(XReg::RDX, 0));
        a.movzx(Sz::B, XReg::RAX, key(offsetof(RunKey, mode)));
        a.movzx(Sz::B, XReg::RCX, x64::mem(XReg::RDX, offsetof(RunKey, mode)));
        a.aluRR(AOp::CMP, Sz::L, XReg::RAX, XReg::RCX); a.jcc(Cc::NE, none);
        a.movzx(Sz::B, XReg::RCX, key(offsetof(RunKey, stores)));
        a.shiftRI(Sz::L, XReg::RAX, 5, 2); a.testRR(Sz::L, XReg::RAX, XReg::RCX); a.jcc(Cc::NE, none);   // (frozen: enterPage())
        a.movRR(Sz::L, XReg::RAX, T11); a.shiftRI(Sz::L, XReg::RAX, 1, 16);
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, key(offsetof(RunKey, queue))); a.jcc(Cc::NE, none);
        a.movRI64(XReg::RAX, latchData_); a.movRM(Sz::L, XReg::RAX, x64::mem(XReg::RAX, 0));
        a.aluRM(AOp::CMP, Sz::L, XReg::RAX, key(offsetof(RunKey, latch))); a.jcc(Cc::NE, none);
        pageLookup(a, 1, reinterpret_cast<uint64_t>(codes_.data()), none);
        a.movRM(Sz::L, XReg::RCX, x64::mem(XReg::RAX, offsetof(CpuSeam::PomPage030, inhibited)));
        a.aluRM(AOp::CMP, Sz::L, XReg::RCX, key(offsetof(RunKey, cost))); a.jcc(Cc::NE, none);
        a.movRR(Sz::L, XReg::RAX, kAddr); a.aluRI(AOp::AND, Sz::L, XReg::RAX, 0xFFF);
        a.movRR(Sz::Q, kHost, T12); a.aluRR(AOp::SUB, Sz::Q, kHost, XReg::RAX);
        a.movRI64(XReg::RAX, reinterpret_cast<uint64_t>(&cur_)); a.movMR(Sz::Q, x64::mem(XReg::RAX, 0), XReg::RDI);
        a.movRI64(XReg::RCX, reinterpret_cast<uint64_t>(&chain_));
        auto chain = [](size_t off) { return x64::mem(XReg::RCX, int32_t(off)); };
        a.movRM(Sz::L, XReg::RAX, x64::mem(T9, offsetof(PostRec, loopLen))); a.imulRR(XReg::RAX, kIters);
        a.aluRM(AOp::ADD, Sz::L, XReg::RAX, x64::mem(T9, offsetof(PostRec, count)));
        a.aluMR(AOp::ADD, Sz::L, chain(offsetof(Chain, carry)), XReg::RAX);
        a.movMR(Sz::Q, chain(offsetof(Chain, pend)), T9); a.movMR(Sz::L, chain(offsetof(Chain, pendPen)), kPen);
        a.movMR(Sz::L, chain(offsetof(Chain, pc)), kAddr); a.movMR(Sz::L, chain(offsetof(Chain, words)), T11);
        a.movMR(Sz::Q, chain(offsetof(Chain, page)), kHost);
        a.movRM(Sz::L, XReg::RAX, x64::mem(T9, offsetof(PostRec, pc0Done))); stF(a, XReg::RAX, L_.prevPc0, 4);
        a.movRM(Sz::Q, XReg::RAX, key(offsetof(RunKey, entry)));
        a.jmpR(XReg::RAX);
        a.bind(none);
        a.jmpR(T10);
    }

    // All of them after the common tails: each one's place, for where the code goes
    using Placed = std::vector<std::pair<const uint8_t**, Label*>>;
    void routines(Asm& a, Placed& at) {
        auto routine = [&](const uint8_t*& to) { Label& l = *a.fresh(); a.bind(l); at.push_back({&to, &l}); };
        for (unsigned k = 0; k < 3; k++) { routine(rt_.read[k]); readRoutine(a, 1u << k); }
        for (unsigned wa = 0; wa < 2; wa++) {
            for (unsigned k = 0; k < 2; k++) { routine(rt_.cache[wa][k]); cacheRoutine(a, 2u << k, wa); }
            routine(rt_.storeLong[wa]); storeLongRoutine(a, wa);
        }
        routine(rt_.loadLong); loadLongRoutine(a);
        for (unsigned push = 0; push < 2; push++) { routine(rt_.flow[push]); flowRoutine(a, push); }
        routine(rt_.back); backRoutine(a);
        routine(rt_.hop); hopRoutine(a);
    }
