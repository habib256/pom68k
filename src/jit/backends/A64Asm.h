// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── AArch64 instruction encoder ──
// Knows nothing about the 68k: it turns method calls into 32-bit words,
// with labels, branch fixups and a literal pool. Taken out of the fork's
// generator (JitBackendA64.cpp, out of every build since 2026-11-23) for
// stage S5, whose native runs (JitBackendNative040A64.inl) emit through it.

#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace jit::a64 {

// Minimal fixed-width assembler. Every memory operand is an unsigned scaled
// immediate off x0 (Moira*) or x1 (Frame*); layout() validates the offsets.
// x18 is never an operand; x7 is the scratch that used to be x18.
// [B] Apple, "Writing ARM64 Code for Apple Platforms": x18 is reserved.
// [A] M4, macOS 27.2: x18 reads back 0 after any interrupt (957 of 957);
//     an ADDX lost its X that way. CHANGELOG 2026-11-13 (third); docs_test § 9.
class Asm {
public:
    enum Cond : uint32_t { EQ = 0, NE = 1, CS = 2, CC = 3, MI = 4,
                           VS = 6, HI = 8, LS = 9, GE = 10, LT = 11 };
    struct Fix {
        size_t at;
        int label;
        bool conditional;
        uint32_t cond;
        unsigned rt = 0;
    };
    struct LiteralFix { size_t at; unsigned rt; uint64_t value; };
    struct Mark { size_t code, labels, fixes, literals; };

    Mark mark() const {
        return {code_.size(), labels_.size(), fixes_.size(), literals_.size()};
    }
    void rewind(Mark m) {
        code_.resize(m.code); labels_.resize(m.labels); fixes_.resize(m.fixes);
        literals_.resize(m.literals);
    }

    // Labels are allocated before the instruction body so every emitter can
    // request an exact fallback without having to predict whether it will
    // need one. Most register-only instructions never do. Knowing whether a
    // fixup actually targets a label lets the backend omit their otherwise
    // unreachable cold interpreter stubs instead of spending executable
    // memory and host I-cache on them.
    bool referenced(int l) const {
        return std::any_of(fixes_.begin(), fixes_.end(),
                           [l](const Fix& f) { return f.label == l; });
    }

    int label() { labels_.push_back(size_t(-1)); return int(labels_.size() - 1); }
    void bind(int l) { labels_[size_t(l)] = code_.size(); flagSerial_++; }
    void emit(uint32_t w) {
        // ADDS, SUBS, ANDS (CMP, TST): bit 29 of the add/sub and logical classes
        if (const uint32_t c = w >> 24 & 0x7F; c == 0x2B || c == 0x6B || c == 0x31 || c == 0x71 || c == 0x6A || c == 0x3A || c == 0x7A) flagSerial_++;
        code_.push_back(w);
    }
    // Moves whenever the host's flags may: an instruction that writes them, a
    // label (another way in), a call
    unsigned flagSerial() const { return flagSerial_; }
    size_t here() const { return code_.size(); }
    void makeNop(size_t at) { code_[at] = 0xD503201Fu; }
    void mrsNzcv(unsigned rd) { emit(0xD53B4200u | rd); }
    void msrNzcv(unsigned rn) { emit(0xD51B4200u | rn); flagSerial_++; }
    void movHighW(unsigned rd, uint32_t v) { emit(0x52A00000u | ((v & 0xFFFFu) << 5) | rd); }   // v << 16

    void bCond(Cond c, int l) {
        fixes_.push_back({code_.size(), l, true, uint32_t(c)});
        emit(0x54000000u | uint32_t(c));
    }
    void b(int l) {
        fixes_.push_back({code_.size(), l, false, 0});
        emit(0x14000000u);
    }
    // BL to a label (cond 1 marks the link form)
    // ADR Xd, label
    void adr(unsigned rd, int l) {
        fixes_.push_back({code_.size(), l, true, 19, rd});
        emit(0x10000000u | rd);
    }
    size_t offsetOf(int l) const { return 4 * labels_[size_t(l)]; }
    void bl(int l) {
        fixes_.push_back({code_.size(), l, false, 1});
        emit(0x94000000u);
    }

    void movW(unsigned rd, uint32_t v) {
        emit(0x52800000u | ((v & 0xFFFFu) << 5) | rd);
        if (v >> 16) emit(0x72A00000u | ((v >> 16) << 5) | rd);
    }
    void movX(unsigned rd, uint64_t v) {
        emit(0xD2800000u | (uint32_t(v & 0xFFFFu) << 5) | rd);
        for (unsigned hw = 1; hw < 4; hw++) {
            const uint32_t part = uint32_t((v >> (16 * hw)) & 0xFFFFu);
            if (part)
                emit(0xF2800000u | (hw << 21) | (part << 5) | rd);
        }
    }
    // Pinned bases. Moira's hot fields sit 47 KB and 72 KB into the object,
    // past the reach of a scaled-immediate load off x0, so every access cost
    // a MOV(+MOVK), an ADD and the load. x28 and x27 hold x0 + base for the
    // whole generated chain (set by the prologue, callee-saved, never
    // written afterwards); an x0-relative operand inside a base's reach is
    // encoded against it instead. Bases of 0 disable the rewrite.
    void pinBases(uint32_t a, uint32_t b) { base_[0] = a; base_[1] = b; }
    bool viaBase(unsigned& rn, uint32_t& off, uint32_t scale) const {
        if (rn != 0) return false;
        for (unsigned i = 0; i < 2; i++) {
            const uint32_t base = base_[i];
            if (base && off >= base && (off - base) % scale == 0 &&
                (off - base) / scale < 4096) {
                rn = 28 - i; off -= base; return true;
            }
        }
        return false;
    }
    void address(unsigned rd, unsigned rn, uint32_t off) {
        if (off >= 4096) viaBase(rn, off, 1);
        if (off < 4096) {
            emit(0x91000000u | (off << 10) | (rn << 5) | rd); // ADD imm
        } else {
            movX(rd, off);
            emit(0x8B000000u | (rd << 16) | (rn << 5) | rd);  // ADD reg
        }
    }
    void ldrX(unsigned rt, unsigned rn, uint32_t off) {
        if (((off & 7) || off / 8 >= 4096) && !viaBase(rn, off, 8)) {
            address(15, rn, off); emit(0xF9400000u | (15 << 5) | rt); return;
        }
        emit(0xF9400000u | ((off / 8) << 10) | (rn << 5) | rt);
    }
    void ldrW(unsigned rt, unsigned rn, uint32_t off) {
        if (((off & 3) || off / 4 >= 4096) && !viaBase(rn, off, 4)) {
            address(15, rn, off); emit(0xB9400000u | (15 << 5) | rt); return;
        }
        emit(0xB9400000u | ((off / 4) << 10) | (rn << 5) | rt);
    }
    void ldrH(unsigned rt, unsigned rn, uint32_t off) {
        if (((off & 1) || off / 2 >= 4096) && !viaBase(rn, off, 2)) {
            address(15, rn, off); emit(0x79400000u | (15 << 5) | rt); return;
        }
        emit(0x79400000u | ((off / 2) << 10) | (rn << 5) | rt);
    }
    void ldrB(unsigned rt, unsigned rn, uint32_t off) {
        if ((off >= 4096) && !viaBase(rn, off, 1)) {
            address(15, rn, off); emit(0x39400000u | (15 << 5) | rt); return;
        }
        emit(0x39400000u | (off << 10) | (rn << 5) | rt);
    }
    void strW(unsigned rt, unsigned rn, uint32_t off) {
        if (((off & 3) || off / 4 >= 4096) && !viaBase(rn, off, 4)) {
            address(15, rn, off); emit(0xB9000000u | (15 << 5) | rt); return;
        }
        emit(0xB9000000u | ((off / 4) << 10) | (rn << 5) | rt);
    }
    void strX(unsigned rt, unsigned rn, uint32_t off) {
        if (((off & 7) || off / 8 >= 4096) && !viaBase(rn, off, 8)) {
            address(15, rn, off); emit(0xF9000000u | (15 << 5) | rt); return;
        }
        emit(0xF9000000u | ((off / 8) << 10) | (rn << 5) | rt);
    }
    void strH(unsigned rt, unsigned rn, uint32_t off) {
        if (((off & 1) || off / 2 >= 4096) && !viaBase(rn, off, 2)) {
            address(15, rn, off); emit(0x79000000u | (15 << 5) | rt); return;
        }
        emit(0x79000000u | ((off / 2) << 10) | (rn << 5) | rt);
    }
    void strB(unsigned rt, unsigned rn, uint32_t off) {
        if ((off >= 4096) && !viaBase(rn, off, 1)) {
            address(15, rn, off); emit(0x39000000u | (15 << 5) | rt); return;
        }
        emit(0x39000000u | (off << 10) | (rn << 5) | rt);
    }
    void cmpX(unsigned rn, unsigned rm) {
        emit(0xEB00001Fu | (rm << 16) | (rn << 5));
    }
    void cmpW(unsigned rn, unsigned rm) {
        emit(0x6B00001Fu | (rm << 16) | (rn << 5));
    }
    void cmpXZero(unsigned rn) { emit(0xF100001Fu | (rn << 5)); }
    void cmpWZero(unsigned rn) { emit(0x7100001Fu | (rn << 5)); }
    void csetW(unsigned rd, Cond c) {
        // CSET Wd,cond == CSINC Wd,WZR,WZR,invert(cond).
        emit(0x1A9F07E0u | (((uint32_t(c) ^ 1u) & 15u) << 12) | rd);
    }
    void addW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x0B000000u | (rm << 16) | (rn << 5) | rd);
    }
    void addsW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x2B000000u | (rm << 16) | (rn << 5) | rd);
    }
    void subW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x4B000000u | (rm << 16) | (rn << 5) | rd);
    }
    void subsW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x6B000000u | (rm << 16) | (rn << 5) | rd);
    }
    void subX(unsigned rd, unsigned rn, unsigned rm) {
        emit(0xCB000000u | (rm << 16) | (rn << 5) | rd);
    }
    void mulW(unsigned rd, unsigned rn, unsigned rm) {
        // MUL Wd,Wn,Wm is MADD Wd,Wn,Wm,WZR.
        emit(0x1B007C00u | (rm << 16) | (rn << 5) | rd);
    }
    void mulX(unsigned rd, unsigned rn, unsigned rm) {
        // MUL Xd,Xn,Xm is MADD Xd,Xn,Xm,XZR.
        emit(0x9B007C00u | (rm << 16) | (rn << 5) | rd);
    }
    void addImmW(unsigned rd, unsigned rn, unsigned imm) {
        emit(0x11000000u | ((imm & 0xFFFu) << 10) | (rn << 5) | rd);
    }
    void addImmX(unsigned rd, unsigned rn, unsigned imm) {
        emit(0x91000000u | ((imm & 0xFFFu) << 10) | (rn << 5) | rd);
    }
    void subImmX(unsigned rd, unsigned rn, unsigned imm) {
        emit(0xD1000000u | ((imm & 0xFFFu) << 10) | (rn << 5) | rd);
    }
    void subImmW(unsigned rd, unsigned rn, unsigned imm) {
        emit(0x51000000u | ((imm & 0xFFFu) << 10) | (rn << 5) | rd);
    }
    void addX(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x8B000000u | (rm << 16) | (rn << 5) | rd);
    }
    void movRegW(unsigned rd, unsigned rn) {
        emit(0x2A0003E0u | (rn << 16) | rd);
    }
    void movRegX(unsigned rd, unsigned rn) {
        emit(0xAA0003E0u | (rn << 16) | rd);
    }
    void andW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x0A000000u | (rm << 16) | (rn << 5) | rd);
    }
    void andX(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x8A000000u | (rm << 16) | (rn << 5) | rd);
    }
    void orrW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x2A000000u | (rm << 16) | (rn << 5) | rd);
    }
    void orrX(unsigned rd, unsigned rn, unsigned rm) {
        emit(0xAA000000u | (rm << 16) | (rn << 5) | rd);
    }
    void eorW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x4A000000u | (rm << 16) | (rn << 5) | rd);
    }
    void mvnW(unsigned rd, unsigned rm) {
        emit(0x2A2003E0u | (rm << 16) | rd);
    }
    void lsrW(unsigned rd, unsigned rn, unsigned shift) {
        emit(0x53000000u | (shift << 16) | (31u << 10) | (rn << 5) | rd);
    }
    void ubfxW(unsigned rd, unsigned rn, unsigned lsb, unsigned width) {
        // UBFX Wd,Wn,#lsb,#width == UBFM Wd,Wn,#lsb,#(lsb+width-1).
        emit(0x53000000u | ((lsb & 31u) << 16) |
             (((lsb + width - 1u) & 31u) << 10) | (rn << 5) | rd);
    }
    void lslW(unsigned rd, unsigned rn, unsigned shift) {
        const unsigned immr = (32 - shift) & 31;
        const unsigned imms = 31 - shift;
        emit(0x53000000u | (immr << 16) | (imms << 10) | (rn << 5) | rd);
    }
    void asrW(unsigned rd, unsigned rn, unsigned shift) {
        emit(0x13000000u | (shift << 16) | (31u << 10) | (rn << 5) | rd);
    }
    void asrVarW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x1AC02800u | (rm << 16) | (rn << 5) | rd);
    }
    void lsrX(unsigned rd, unsigned rn, unsigned shift) {
        emit(0xD3400000u | (shift << 16) | (63u << 10) | (rn << 5) | rd);
    }
    void lslX(unsigned rd, unsigned rn, unsigned shift) {
        const unsigned immr = (64 - shift) & 63;
        const unsigned imms = 63 - shift;
        emit(0xD3400000u | (immr << 16) | (imms << 10) | (rn << 5) | rd);
    }
    void lslVarW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x1AC02000u | (rm << 16) | (rn << 5) | rd);
    }
    void lsrVarW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x1AC02400u | (rm << 16) | (rn << 5) | rd);
    }
    void lslVarX(unsigned rd, unsigned rn, unsigned rm) { emit(0x9AC02000u | (rm << 16) | (rn << 5) | rd); }
    void lsrVarX(unsigned rd, unsigned rn, unsigned rm) { emit(0x9AC02400u | (rm << 16) | (rn << 5) | rd); }
    void asrVarX(unsigned rd, unsigned rn, unsigned rm) { emit(0x9AC02800u | (rm << 16) | (rn << 5) | rd); }
    void sxtB(unsigned rd, unsigned rn) {
        emit(0x13001C00u | (rn << 5) | rd);
    }
    void sxtH(unsigned rd, unsigned rn) {
        emit(0x13003C00u | (rn << 5) | rd);
    }
    void sxtW(unsigned rd, unsigned rn) {
        emit(0x93407C00u | (rn << 5) | rd);
    }
    void udivW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x1AC00800u | (rm << 16) | (rn << 5) | rd);
    }
    void sdivW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x1AC00C00u | (rm << 16) | (rn << 5) | rd);
    }
    void msubW(unsigned rd, unsigned rn, unsigned rm, unsigned ra) {
        emit(0x1B008000u | (rm << 16) | (ra << 10) | (rn << 5) | rd);
    }
    void udivX(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x9AC00800u | (rm << 16) | (rn << 5) | rd);
    }
    void sdivX(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x9AC00C00u | (rm << 16) | (rn << 5) | rd);
    }
    void msubX(unsigned rd, unsigned rn, unsigned rm, unsigned ra) {
        emit(0x9B008000u | (rm << 16) | (ra << 10) | (rn << 5) | rd);
    }
    void rorW(unsigned rd, unsigned rn, unsigned shift) {
        emit(0x13800000u | (rn << 16) | (shift << 10) | (rn << 5) | rd);
    }
    void rorVarW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x1AC02C00u | (rm << 16) | (rn << 5) | rd);
    }
    void rev16W(unsigned rd, unsigned rn) {
        emit(0x5AC00400u | (rn << 5) | rd);
    }
    void rev32W(unsigned rd, unsigned rn) {
        emit(0x5AC00800u | (rn << 5) | rd);
    }
    void clzW(unsigned rd, unsigned rn) {
        emit(0x5AC01000u | (rn << 5) | rd);
    }
    void cbnzW(unsigned rt, int l) {
        fixes_.push_back({code_.size(), l, true, 16, rt});
        emit(0x35000000u | rt);
    }
    void cbzW(unsigned rt, int l) {
        fixes_.push_back({code_.size(), l, true, 17, rt});
        emit(0x34000000u | rt);
    }
    void cbzX(unsigned rt, int l) {
        fixes_.push_back({code_.size(), l, true, 18, rt});
        emit(0xB4000000u | rt);
    }
    void ldrLiteralX(unsigned rt, uint64_t value) {
        literals_.push_back({code_.size(), rt, value});
        emit(0x58000000u | rt);          // imm19 patched by finish()
    }
    // Stage S5 (JitBackendNative040A64.inl)
    // ADD Xd,Xn,Xm,LSL #shift
    void addXlsl(unsigned rd, unsigned rn, unsigned rm, unsigned shift) {
        emit(0x8B000000u | (rm << 16) | ((shift & 63u) << 10) | (rn << 5) | rd);
    }
    void cmpImmX(unsigned rn, unsigned imm) {
        emit(0xF100001Fu | ((imm & 0xFFFu) << 10) | (rn << 5));
    }
    void cselX(unsigned rd, unsigned rn, unsigned rm, Cond c) {
        emit(0x9A800000u | (rm << 16) | (uint32_t(c) << 12) | (rn << 5) | rd);
    }
    void ret() { emit(0xD65F03C0u); }
    // STP Xt1,Xt2,[Xn,#off]! and LDP Xt1,Xt2,[Xn],#off (off a multiple of 8)
    void stpPreX(unsigned t1, unsigned t2, unsigned rn, int off) {
        emit(0xA9800000u | ((uint32_t(off / 8) & 0x7Fu) << 15) | (t2 << 10) | (rn << 5) | t1);
    }
    void ldpPostX(unsigned t1, unsigned t2, unsigned rn, int off) {
        emit(0xA8C00000u | ((uint32_t(off / 8) & 0x7Fu) << 15) | (t2 << 10) | (rn << 5) | t1);
    }
    void stpX(unsigned t1, unsigned t2, unsigned rn, int off) {
        emit(0xA9000000u | ((uint32_t(off / 8) & 0x7Fu) << 15) | (t2 << 10) | (rn << 5) | t1);
    }
    void ldpX(unsigned t1, unsigned t2, unsigned rn, int off) {
        emit(0xA9400000u | ((uint32_t(off / 8) & 0x7Fu) << 15) | (t2 << 10) | (rn << 5) | t1);
    }
    // BFI Wd,Wn,#lsb,#width == BFM Wd,Wn,#(-lsb mod 32),#(width-1)
    void bfiW(unsigned rd, unsigned rn, unsigned lsb, unsigned width) {
        emit(0x33000000u | (((32 - lsb) & 31u) << 16) | ((width - 1) << 10) | (rn << 5) | rd);
    }
    void andsW(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x6A000000u | (rm << 16) | (rn << 5) | rd);
    }
    void cmpImmW(unsigned rn, unsigned imm) {
        emit(0x7100001Fu | ((imm & 0xFFFu) << 10) | (rn << 5));
    }
    void cselW(unsigned rd, unsigned rn, unsigned rm, Cond c) {
        emit(0x1A800000u | (rm << 16) | (uint32_t(c) << 12) | (rn << 5) | rd);
    }
    // ADD Xd,Xn,Wm,UXTW
    void addXuxtw(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x8B204000u | (rm << 16) | (rn << 5) | rd);
    }
    // ADD Xd,Xn,Wm,SXTW
    void addXsxtw(unsigned rd, unsigned rn, unsigned rm) {
        emit(0x8B20C000u | (rm << 16) | (rn << 5) | rd);
    }
    void blr(unsigned rn) { emit(0xD63F0000u | (rn << 5)); flagSerial_++; }
    void adcsW(unsigned rd, unsigned rn, unsigned rm) { emit(0x3A000000u | (rm << 16) | (rn << 5) | rd); }
    void sbcsW(unsigned rd, unsigned rn, unsigned rm) { emit(0x7A000000u | (rm << 16) | (rn << 5) | rd); }
    void smullX(unsigned rd, unsigned wn, unsigned wm) { emit(0x9B207C00u | (wm << 16) | (wn << 5) | rd); }
    void umullX(unsigned rd, unsigned wn, unsigned wm) { emit(0x9BA07C00u | (wm << 16) | (wn << 5) | rd); }
    void andsX(unsigned rd, unsigned rn, unsigned rm) { emit(0xEA000000u | (rm << 16) | (rn << 5) | rd); }
    void orrBit32X(unsigned rd, unsigned rn) { emit(0xB2600000u | (rn << 5) | rd); }   // rn | 1 << 32
    void eorX(unsigned rd, unsigned rn, unsigned rm) { emit(0xCA000000u | (rm << 16) | (rn << 5) | rd); }
    void cbnzX(unsigned rt, int l) {
        fixes_.push_back({code_.size(), l, true, 20, rt});
        emit(0xB5000000u | rt);
    }
    void br(unsigned rn) { emit(0xD61F0000u | (rn << 5)); }

    bool finish() {
        for (const Fix& f : fixes_) {
            if (f.label < 0 || size_t(f.label) >= labels_.size() ||
                labels_[size_t(f.label)] == size_t(-1)) return false;
            const int64_t d = int64_t(labels_[size_t(f.label)]) - int64_t(f.at);
            if (f.conditional) {
                if (d < -(1 << 18) || d >= (1 << 18)) return false;
                const uint32_t imm = uint32_t(d) & 0x7FFFFu;
                if (f.cond == 16) code_[f.at] = 0x35000000u | (imm << 5) | f.rt;
                else if (f.cond == 17) code_[f.at] = 0x34000000u | (imm << 5) | f.rt;
                else if (f.cond == 18) code_[f.at] = 0xB4000000u | (imm << 5) | f.rt;
                else if (f.cond == 19) code_[f.at] = 0x10000000u | (imm << 5) | f.rt;
                else if (f.cond == 20) code_[f.at] = 0xB5000000u | (imm << 5) | f.rt;
                else code_[f.at] = 0x54000000u | (imm << 5) | f.cond;
            } else {
                if (d < -(1 << 25) || d >= (1 << 25)) return false;
                code_[f.at] = (f.cond == 1 ? 0x94000000u : 0x14000000u) | (uint32_t(d) & 0x03FFFFFFu);
            }
        }
        // Literal pool is unreachable after the generated RET. Loading a
        // stable edge-cell address this way is one instruction instead of
        // a 3-4 instruction MOVZ/MOVK sequence at every constant transfer.
        // One pool slot per distinct value
        std::vector<std::pair<uint64_t, size_t>> pool;
        for (const LiteralFix& l : literals_) {
            size_t literalAt = size_t(-1);
            for (const auto& [v, at] : pool) if (v == l.value) { literalAt = at; break; }
            if (literalAt == size_t(-1)) {
                if (code_.size() & 1u) emit(0xD503201Fu); // 8-byte alignment
                literalAt = code_.size();
                code_.push_back(uint32_t(l.value));
                code_.push_back(uint32_t(l.value >> 32));
                pool.push_back({l.value, literalAt});
            }
            const int64_t d = int64_t(literalAt) - int64_t(l.at);
            if (d < -(1 << 18) || d >= (1 << 18)) return false;
            code_[l.at] = 0x58000000u |
                ((uint32_t(d) & 0x7FFFFu) << 5) | l.rt;
        }
        return true;
    }

    const uint8_t* bytes() const {
        return reinterpret_cast<const uint8_t*>(code_.data());
    }
    size_t byteSize() const { return code_.size() * sizeof(uint32_t); }

private:
    uint32_t base_[2] = {0, 0};
    unsigned flagSerial_ = 0;
    std::vector<uint32_t> code_;
    std::vector<size_t> labels_;
    std::vector<Fix> fixes_;
    std::vector<LiteralFix> literals_;
};

}  // namespace jit::a64
