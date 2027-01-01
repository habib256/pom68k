// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030's shared routines, AArch64 ──
// Included by JitBackendNative040.inl inside NativeBackend's body, before the
// AArch64 emitters. What a run does out of its straight line (an operand the
// data cache does not hold or that lies over two longwords, a store the same,
// a page not proved yet) and MOVEM's longwords: one copy per code buffer,
// called by address (commons(), dropped with the runs). They keep what a fast
// copy holds (kHostRegs, kFlags, kFlagsX), so that their callers save
// nothing; x1, x3 to x6, x8 to x13, x15 and x17 are theirs. What they do not
// find they ask C++ for, the functions they stand for:
//   read[log2 size]  the operand at w1: 1 << 32 | its value in x17, 0 a
//                    refusal with nothing changed (readHelper())
//   readAny          ... of w9 bytes, always through readHelper()
//   page             the store of w9 bytes at w1: its host byte in x17 or 0,
//                    its address in w8 (storePage())
//   cache[wa][size]  the cache's part of a store of w9 at w8, 2 or 4 bytes
//                    (storeCache()); wa: CACR.WA
//   loadLong         MOVEM: the aligned longword at w1, its host byte at x17,
//                    into w11; both go on to the next; x8 the data cache
//   storeLong[wa]    ... of w11 there
    struct Routines {
        bool ready = false;
        uint64_t read[3] = {}, readAny = 0, page = 0, cache[2][2] = {}, loadLong = 0, storeLong[2] = {};
    } rt_;
    void commonsDropped() { rt_ = {}; }
    bool commons() {
        if constexpr (!G::kICache) return true;
        else {
            if (rt_.ready) return true;
            Asm a;
            std::vector<std::pair<uint64_t*, int>> at;
            auto routine = [&](uint64_t& to) { const int l = a.label(); a.bind(l); at.push_back({&to, l}); };
            for (unsigned k = 0; k < 3; k++) { routine(rt_.read[k]); readRoutine(a, 1u << k); }
            routine(rt_.readAny); askRead(a);
            routine(rt_.page);
            keeping(a, [&] { a.movRegW(2, 9); }, reinterpret_cast<uint64_t>(&storePage));
            for (unsigned wa = 0; wa < 2; wa++) {
                for (unsigned k = 0; k < 2; k++) { routine(rt_.cache[wa][k]); cacheRoutine(a, 2u << k, wa); }
                routine(rt_.storeLong[wa]); storeLongRoutine(a, wa);
            }
            routine(rt_.loadLong); loadLongRoutine(a);
            if (!a.finish()) return false;
            if (buf_.used() + a.byteSize() + 64 > codeBytes_ || !buf_.makeWritable()) return false;
            uint8_t* p = buf_.alloc(a.byteSize(), 64);
            if (!p) { buf_.makeExecutable(); return false; }
            std::memcpy(p, a.bytes(), a.byteSize());
            if (!buf_.makeExecutable()) return false;
            for (const auto& [to, l] : at) *to = reinterpret_cast<uint64_t>(p) + a.offsetOf(l);
            return rt_.ready = true;
        }
    }
    void routineCall(Asm& a, uint64_t fn) const { a.ldrLiteralX(10, fn); a.blr(10); }

    // C++ from a routine, and back to its caller: the answer in x17, w1 in w8
    template <class Args>
    static void keeping(Asm& a, Args args, uint64_t fn) {
        a.subImmX(31, 31, 64);
        a.stpX(0, 2, 31, 0); a.stpX(7, 14, 31, 16); a.stpX(16, 30, 31, 32); a.strX(1, 31, 48);
        args();
        a.movRegX(0, 19);
        a.ldrLiteralX(10, fn);
        a.blr(10);
        a.movRegX(17, 0);
        a.ldpX(0, 2, 31, 0); a.ldpX(7, 14, 31, 16); a.ldpX(16, 30, 31, 32); a.ldrX(8, 31, 48);
        a.addImmX(31, 31, 64);
        a.ret();
    }
    static void askRead(Asm& a) { keeping(a, [&] { a.movRegW(2, 9); }, reinterpret_cast<uint64_t>(&readHelper)); }

    using DC = CpuSeam::PomICache030;
    // The longword at w`at`, its value in w11, into the cache at x8
    // (DCache::read()'s insertion): w4, w5, w6, w12
    static void insertLong(Asm& a, unsigned at) {
        const int same = a.label();
        a.movRegW(12, at); a.bfiW(12, 25, 0, 8);
        a.ubfxW(5, at, 4, 4); a.addXlsl(5, 8, 5, 2);
        a.ldrW(6, 5, DC::kTags); a.cmpW(6, 12); a.bCond(Asm::EQ, same);
        a.strW(31, 5, DC::kValid); a.strW(12, 5, DC::kTags);
        a.bind(same);
        a.ubfxW(4, at, 2, 6);
        a.addXlsl(5, 8, 4, 2); a.strW(11, 5, 0);
        a.addXlsl(5, 8, 4, 0); a.movW(6, 1); a.strB(6, 5, DC::kValid);
    }
    // w`to` nonzero: the cache holds the longword of w`at`, whose slot is left
    // in w4 (w5, w6, w12)
    static void holdsLong(Asm& a, unsigned at, unsigned to) {
        a.movRegW(12, at); a.bfiW(12, 25, 0, 8);
        a.ubfxW(5, at, 4, 4); a.addXlsl(5, 8, 5, 2); a.ldrW(6, 5, DC::kTags);
        a.ubfxW(4, at, 2, 6);
        a.addXlsl(5, 8, 4, 0); a.ldrB(to, 5, DC::kValid);
        a.cmpW(6, 12); a.cselW(to, to, 31, Asm::EQ);
    }
    void readRoutine(Asm& a, unsigned size) const {
        const int ask = a.label(), span = a.label(), held = a.label(), held1 = a.label(), held2 = a.label();
        a.ldrLiteralX(8, dcData_);
        a.ubfxW(9, 1, 0, 2);
        if (size > 1) { a.addImmW(10, 9, size); a.cmpImmW(10, 4); a.bCond(Asm::HI, span); }
        pageLookup(a, size, readPages_, ask);
        a.subX(17, 17, 9); a.ldrW(11, 17, 0); a.rev32W(11, 11);
        insertLong(a, 1);
        if (size == 4) a.movRegW(17, 11);
        else {
            a.movW(10, 4 - size); a.subW(10, 10, 9); a.lslW(10, 10, 3);
            a.lsrVarW(17, 11, 10); a.ubfxW(17, 17, 0, 8 * size);
        }
        a.orrBit32X(17, 17);
        a.ret();
        if (size > 1) {
            // Both longwords proved before the first goes in, which leaves the
            // second where it is (same tag, or another line)
            a.bind(span);
            a.addImmW(13, 1, size - 1);
            holdsLong(a, 1, 10);
            holdsLong(a, 13, 9);
            a.cmpImmW(10, 0); a.cselW(4, 31, 9, Asm::EQ);
            a.cbnzW(4, held);
            pageLookup(a, size, readPages_, ask);
            a.ubfxW(4, 1, 0, 2); a.subX(17, 17, 4);
            a.cbnzW(10, held1);
            a.ldrW(11, 17, 0); a.rev32W(11, 11); insertLong(a, 1);
            a.bind(held1);
            a.cbnzW(9, held2);
            a.ldrW(11, 17, 4); a.rev32W(11, 11); insertLong(a, 13);
            a.bind(held2);
            a.bind(held);
            a.ubfxW(4, 1, 2, 6); a.addXlsl(4, 8, 4, 2); a.ldrW(3, 4, 0);
            a.ubfxW(4, 13, 2, 6); a.addXlsl(4, 8, 4, 2); a.ldrW(11, 4, 0);
            a.lslX(3, 3, 32); a.orrX(3, 3, 11);
            a.ubfxW(4, 1, 0, 2); a.lslW(4, 4, 3); a.movW(5, 64 - 8 * size); a.subW(5, 5, 4);
            a.lsrVarX(17, 3, 5);
            if (size == 4) a.movRegW(17, 17); else a.ubfxW(17, 17, 0, 16);
            a.orrBit32X(17, 17);
            a.ret();
        }
        a.bind(ask);
        a.movW(9, size);
        askRead(a);
    }
    // CpuSeam::pomNative030Cache() over its two longwords (a page not inhibited)
    void cacheRoutine(Asm& a, unsigned size, bool wa) const {
        const int ask = a.label();
        a.ldrLiteralX(3, reinterpret_cast<uint64_t>(stores_.data()) + offsetof(CpuSeam::PomPage030, inhibited));
        a.ubfxW(4, 8, 12, 5); a.addXlsl(3, 3, 4, 6); a.ldrW(3, 3, 0); a.cbnzW(3, ask);
        // The bytes of the two longwords, and where they go: x11, x13
        a.ubfxW(4, 8, 0, 2); a.lslW(4, 4, 3); a.movW(5, 64 - 8 * size); a.subW(5, 5, 4);
        if (size == 2) a.ubfxW(9, 9, 0, 16); else a.movRegW(9, 9);
        a.lslVarX(11, 9, 5);
        a.movX(13, size == 2 ? 0xFFFFull : 0xFFFFFFFFull); a.lslVarX(13, 13, 5);
        a.movRegW(1, 8);
        a.ldrLiteralX(8, dcData_);
        for (int part = 0; part < 2; part++) {
            const int absent = a.label(), next = a.label();
            a.lsrX(3, 13, 32);
            if (part) a.cbzW(3, next);
            holdsLong(a, 1, 10);
            a.cbzW(10, absent);
            a.addXlsl(5, 8, 4, 2); a.ldrW(6, 5, 0);
            a.mvnW(3, 3); a.andW(6, 6, 3); a.lsrX(3, 11, 32); a.orrW(6, 6, 3);
            a.strW(6, 5, 0);
            if (wa) a.b(next);
            a.bind(absent);
            if (wa) a.strB(31, 5, DC::kValid);
            a.bind(next);
            if (!part) { a.lslX(11, 11, 32); a.lslX(13, 13, 32); a.addImmW(1, 1, 4); }
        }
        a.ret();
        a.bind(ask);
        a.movRegW(1, 8);
        keeping(a, [&] { a.movRegW(3, 9); a.movW(2, size); }, reinterpret_cast<uint64_t>(&storeCache));
    }
    void loadLongRoutine(Asm& a) const {
        const int miss = a.label();
        holdsLong(a, 1, 9);
        a.cbzW(9, miss);
        a.addXlsl(5, 8, 4, 2); a.ldrW(11, 5, 0);
        a.addImmW(1, 1, 4); a.addImmX(17, 17, 4);
        a.ret();
        a.bind(miss);
        a.ldrW(11, 17, 0); a.rev32W(11, 11);
        insertLong(a, 1);
        a.addImmW(1, 1, 4); a.addImmX(17, 17, 4);
        a.ret();
    }
    void storeLongRoutine(Asm& a, bool wa) const {
        const int out = a.label();
        a.rev32W(9, 11); a.strW(9, 17, 0);
        if (wa) insertLong(a, 1);      // held or not, it is there after
        else {
            holdsLong(a, 1, 9);
            a.cbzW(9, out);
            a.addXlsl(5, 8, 4, 2); a.strW(11, 5, 0);
        }
        a.bind(out);
        a.addImmW(1, 1, 4); a.addImmX(17, 17, 4);
        a.ret();
    }
