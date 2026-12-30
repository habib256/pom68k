// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3
//
// src/jit/JitFpu.h against Moira's FPU, bit for bit: whatever an arithmetic
// function of the runs answers, Moira's own answers too, with the same INEX2
// and no other exception. No ROM. Operands: random numbers of every size, close
// ones, few-bit ones (ties, exact results), the edges of each format, zeros,
// infinities, NaNs, denormals, unnormals. Each function must also take the
// ordinary operands itself, or it would prove nothing.
#include "jit/backends/JitFpu.h"

#include <cstdio>
#include <cstring>

namespace {
using moira::FloatFlags;
using moira::FpuEnv;
using moira::FpuFormats;
using moira::MFloat80;
using moira::Precision;
using moira::RoundingMode;
namespace f = jit::fpu;

uint64_t s_ = 0x9E3779B97F4A7C15ull;
uint64_t rnd() { s_ ^= s_ << 13; s_ ^= s_ >> 7; s_ ^= s_ << 17; return s_; }

int fails = 0;
void fail(const char* what, const MFloat80& a, const MFloat80& b, const MFloat80& got, const MFloat80& want, unsigned flags) {
    if (fails++ < 20)
        std::printf("FAIL %s: %04X:%016llX, %04X:%016llX -> %04X:%016llX, Moira %04X:%016llX flags %02X\n", what,
                    a.signExp(), (unsigned long long)a.mantissa(), b.signExp(), (unsigned long long)b.mantissa(),
                    got.signExp(), (unsigned long long)got.mantissa(), want.signExp(), (unsigned long long)want.mantissa(), flags);
}

uint64_t mantissa() {
    switch (rnd() % 6) {
        case 0: return rnd() | f::kOne;
        case 1: return f::kOne | (rnd() & 0xFF) << 55;               // few bits
        case 2: return ~0ull << (rnd() % 64) | f::kOne;              // all ones, then zeros
        case 3: return (rnd() | f::kOne) & ~0x7FFull;                // a double's
        case 4: return f::kOne | (1ull << (rnd() % 64));
        default: return (rnd() | f::kOne) & (~0ull << (rnd() % 64)) ; // ends early
    }
}
MFloat80 number() {
    const uint16_t sign = uint16_t(rnd() & 0x8000);
    static const int edges[] = {1, 2, 0x3C00, 0x3C01, 0x3C02, 0x3F80, 0x3F81, 0x3F82, 0x407E, 0x407F, 0x43FE, 0x43FF, 0x7FFD, 0x7FFE, 0};
    switch (rnd() % 24) {
        case 0: return MFloat80::fromBits(sign, 0);
        case 1: return MFloat80::fromBits(sign | 0x7FFF, (rnd() & 1) ? 0 : f::kOne);
        case 2: return MFloat80::fromBits(sign | 0x7FFF, rnd());
        case 3: return MFloat80::fromBits(sign, rnd() >> 1);
        case 4: return MFloat80::fromBits(uint16_t(sign | (rnd() % 0x7FFF)), rnd() >> (rnd() % 64));
        case 5: case 6: case 7: return MFloat80::fromBits(uint16_t(sign | edges[rnd() % 15]), mantissa() | f::kOne);
        case 8: return MFloat80::fromBits(uint16_t(sign | (1 + rnd() % 0x7FFE)), mantissa() | f::kOne);
        default: return MFloat80::fromBits(uint16_t(sign | (0x3FFF - 70 + int(rnd() % 140))), mantissa() | f::kOne);
    }
}

struct Count { const char* name; uint64_t taken = 0, asked = 0; };
}  // namespace

int main() {
    Count n[] = {{"add"}, {"sub"}, {"mul"}, {"div"}, {"sqrt"}, {"round"}, {"fint"}, {"fintrz"}, {"compare"}, {"to integer"},
                 {"to single"}, {"to double"}, {"from single"}, {"from double"}};
    FpuEnv env;
    static constexpr struct { int bits; Precision p; } precs[] = {{64, Precision::EXTENDED}, {53, Precision::DOUBLE}, {24, Precision::SINGLE}};
    static constexpr RoundingMode modes[] = {RoundingMode::NEAREST, RoundingMode::ZERO, RoundingMode::DOWN, RoundingMode::UP};
    moira::FPU chip;
    for (int i = 0; i < 3000000; i++) {
        const MFloat80 a = number();
        MFloat80 b = number();
        if (rnd() % 4 == 0) b = MFloat80::fromBits(uint16_t(a.signExp() ^ (rnd() & 0x8000)), a.mantissa() ^ (rnd() % 3));
        const auto& p = precs[rnd() % 3];
        const RoundingMode mode = modes[rnd() % 4];
        env.setPrecision(p.p);
        auto check = [&](int which, bool took, const MFloat80& r, bool inexact, auto&& moira) {
            n[which].asked++;
            if (!took) return;
            n[which].taken++;
            env.clearFlags();
            const MFloat80 want = moira();
            if (!r.identical(want) || env.flags() != (inexact ? FloatFlags::INEXACT : 0)) fail(n[which].name, a, b, r, want, env.flags());
        };
        env.setRoundingMode(RoundingMode::NEAREST);
        MFloat80 r;
        bool x = false;
        bool t = f::add(p.bits, a, b, false, r, x); check(0, t, r, x, [&] { return env.round(env.add(a, b)); });
        t = f::add(p.bits, a, b, true, r, x);       check(1, t, r, x, [&] { return env.round(env.sub(a, b)); });
        t = f::mul(p.bits, a, b, r, x);             check(2, t, r, x, [&] { return env.round(env.mul(a, b)); });
        t = f::div(p.bits, a, b, r, x);             check(3, t, r, x, [&] { return env.round(env.div(a, b)); });
        t = f::sqrt(p.bits, a, r, x);               check(4, t, r, x, [&] { return env.round(env.sqrt(a)); });
        t = f::round(p.bits, a, r, x);              check(5, t, r, x, [&] { return env.round(a); });
        uint32_t w = 0, cc = 0;
        uint64_t d = 0;
        t = f::toSingle(a, w, x); check(10, t, MFloat80::fromBits(0, w), x, [&] { return MFloat80::fromBits(0, FpuFormats::toSingle(env, a)); });
        t = f::toDouble(a, d, x); check(11, t, MFloat80::fromBits(0, d), x, [&] { return MFloat80::fromBits(0, FpuFormats::toDouble(env, a)); });
        w = uint32_t(rnd()); t = f::fromSingle(w, r); check(12, t, r, false, [&] { return FpuFormats::fromSingle(env, w); });
        d = rnd(); t = f::fromDouble(d, r); check(13, t, r, false, [&] { return FpuFormats::fromDouble(env, d); });
        t = f::compare(a, b, cc);
        check(8, t, MFloat80::fromBits(0, cc), false, [&] {
            chip.fpsr = 0; chip.fcmp(a, b);
            return MFloat80::fromBits(0, chip.fpsr);
        });
        chip.setConditionCodes(a);
        if ((chip.fpsr & moira::FPSR::CC_MASK) != f::codes(a)) fail("codes", a, b, r, r, 0);
        env.setRoundingMode(mode);
        t = f::toIntegral(mode, a, r, x); check(6, t, r, x, [&] { return env.roundToInt(a); });
        env.setRoundingMode(RoundingMode::ZERO);
        t = f::toIntegral(RoundingMode::ZERO, a, r, x); check(7, t, r, x, [&] { return env.roundToInt(a); });
        env.setRoundingMode(mode);
        const int bytes = 1 << rnd() % 3;
        t = f::toInteger(mode, a, bytes, w, x);
        check(9, t, MFloat80::fromBits(0, w), x, [&] { return MFloat80::fromBits(0, uint32_t(FpuFormats::toInteger(env, a, 8 * bytes, rnd() & 1))); });
    }
    for (const Count& c : n) {
        const double share = double(c.taken) / double(c.asked);
        std::printf("%-12s %5.1f %% answered here\n", c.name, 100 * share);
        // (the root needs a 128-bit integer; a third of the numbers are positive and ordinary)
        const bool soft = !std::strcmp(c.name, "sqrt") && !c.taken;
#if defined(__SIZEOF_INT128__) && !defined(MOIRA_SOFT_U128)
        const bool allowed = false;
#else
        const bool allowed = soft;
#endif
        if (share < 0.25 && !allowed) { std::printf("FAIL %s: hardly ever answered\n", c.name); fails++; }
        (void)soft;
    }
    std::printf(fails ? "%d failures\n" : "OK: the runs' FPU arithmetic is Moira's\n", fails);
    return fails != 0;
}
