// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── FPU arithmetic for the runs ──
// The results Moira's FPU (extern/moira/Moira/FPU) gives for the operands
// programs work on: normalized numbers and zeros, rounded to nearest, whose
// result is a normalized number of the precision in effect. Every function
// returns false for anything else (a NaN, an infinity where it matters, a
// denormal, an overflow, a tiny result), nothing written: the caller asks
// Moira's own functions. Gate: jit_fpu_test, bit for bit against them.
#pragma once

#include "Moira.h"
#include "FPU/Wide.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>

namespace jit::fpu {

using moira::MFloat80;
using moira::RoundingMode;
using moira::u128;

// Each is written once into the function of its operation, its result in
// registers: a value written as its two fields and read back whole waits
// for both stores (8 % of a floating point program, CHANGELOG 2027-01-01)
#if defined(__GNUC__)
#define POM_FPU_INLINE inline __attribute__((always_inline))
#else
#define POM_FPU_INLINE __forceinline
#endif
// ... and so a register's value is read field by field
POM_FPU_INLINE MFloat80 fields(const MFloat80& v) {
    const uint16_t se = v.signExp();
    const uint64_t man = v.mantissa();
    return MFloat80::fromBits(se, man);
}

constexpr uint64_t kOne = 1ull << 63;
constexpr int kBias = MFloat80::bias;

inline bool isZero(const MFloat80& v) { return !(v.signExp() & 0x7FFF) && !v.mantissa(); }

// The FPSR's condition codes of a value: FPU::setConditionCodes()
inline uint32_t codes(const MFloat80& v) {
    const uint32_t n = uint32_t(v.signExp() >> 15) << 27;
    if (v.isNormal()) return n;
    return n | (v.isZero() ? moira::FPSR::CC_Z : v.isInfinite() ? moira::FPSR::CC_I : v.isNaN() ? moira::FPSR::CC_NAN : 0u);
}

// FpuEnv::roundPack(), to nearest: sig (bit 63 set) and what lies below it,
// to 'bits' (64, 53, 24) bits of mantissa in that format's exponent range
POM_FPU_INLINE bool pack(int bits, bool sign, int exp, uint64_t sig, uint64_t extra, MFloat80& r, bool& inexact) {
    const int lowest = bits == 64 ? 1 : bits == 53 ? 0x3C01 : 0x3F81;
    const int highest = bits == 64 ? 0x7FFE : bits == 53 ? 0x43FE : 0x407E;
    if (exp < lowest) return false;
    if (bits == 64) {
        inexact = extra != 0;
        if ((extra >> 63) && ((extra << 1) || (sig & 1)) && !++sig) { sig = kOne; exp++; }
    } else {
        const uint64_t unit = 1ull << (64 - bits), frac = sig & (unit - 1), half = unit >> 1;
        inexact = frac || extra;
        sig &= ~(unit - 1);
        if ((frac > half || (frac == half && (extra || (sig & unit)))) && !(sig += unit)) { sig = kOne; exp++; }
    }
    if (exp > highest) return false;
    r = MFloat80::fromBits(uint16_t(exp | (sign ? 0x8000 : 0)), sig);
    return true;
}

// FpuEnv::round(): a register's value to the precision in effect
POM_FPU_INLINE bool round(int bits, const MFloat80& v, MFloat80& r, bool& inexact) {
    if (v.isNormal()) {
        if (bits == 64) { r = v; inexact = false; return true; }
        return pack(bits, v.sign(), v.biasedExponent(), v.mantissa(), 0, r, inexact);
    }
    if (!isZero(v)) return false;
    r = v; inexact = false;
    return true;
}

POM_FPU_INLINE bool add(int bits, const MFloat80& a, MFloat80 b, bool negate, MFloat80& r, bool& inexact) {
    if (negate) b = -b;
    if (!a.isNormal() || !b.isNormal()) {
        const bool az = isZero(a), bz = isZero(b);
        if (az && bz) { r = MFloat80::zero(a.sign() && b.sign()); inexact = false; return true; }
        if (bz && a.isNormal()) return round(bits, a, r, inexact);
        if (az && b.isNormal()) return round(bits, b, r, inexact);
        return false;
    }
    int ea = a.biasedExponent(), eb = b.biasedExponent();
    uint64_t ma = a.mantissa(), mb = b.mantissa();
    bool sa = a.sign(), sb = b.sign();
    if (ea < eb || (ea == eb && ma < mb)) { std::swap(ea, eb); std::swap(ma, mb); std::swap(sa, sb); }
    // One bit of headroom for the carry
    const u128 big = u128(ma) << 63, small = moira::shiftRightJam128(u128(mb) << 63, ea - eb);
    const u128 sum = sa == sb ? big + small : big - small;
    if (sum == u128(0u)) { r = MFloat80::zero(); inexact = false; return true; }
    const int lz = moira::clz128(sum);
    const u128 n = sum << lz;
    return pack(bits, sa, ea - lz + 1, moira::hi64(n), moira::lo64(n), r, inexact);
}

POM_FPU_INLINE bool mul(int bits, const MFloat80& a, const MFloat80& b, MFloat80& r, bool& inexact) {
    const bool sign = a.sign() != b.sign();
    if (!a.isNormal() || !b.isNormal()) {
        if (!(isZero(a) || a.isNormal()) || !(isZero(b) || b.isNormal())) return false;
        r = MFloat80::zero(sign); inexact = false;
        return true;
    }
    const u128 p = u128(a.mantissa()) * u128(b.mantissa());
    uint64_t hi = moira::hi64(p), lo = moira::lo64(p);
    int exp = a.biasedExponent() + b.biasedExponent() - kBias + 1;
    if (!(hi >> 63)) { hi = hi << 1 | lo >> 63; lo <<= 1; exp--; }
    return pack(bits, sign, exp, hi, lo, r, inexact);
}

// (n << 64) / d and its remainder, n < d, bit 63 of d set
inline uint64_t divide(uint64_t n, uint64_t d, uint64_t& rem) {
#if defined(__x86_64__) && defined(__GNUC__)
    uint64_t q;
    __asm__("divq %[d]" : "=a"(q), "=d"(rem) : [d] "r"(d), "a"(uint64_t(0)), "d"(n) : "cc");
    return q;
#else
    // Two digits of 32 bits (Knuth 4.3.1 D), each at most two too large at first
    const uint64_t dh = d >> 32, dl = uint32_t(d);
    auto digit = [&](uint64_t top, uint64_t& left) {
        uint64_t q = top / dh, r = top % dh;
        while (q >> 32 || q * dl > r << 32) {
            q--; r += dh;
            if (r >> 32) break;
        }
        left = (top << 32) - q * d;
        return q;
    };
    uint64_t mid;
    const uint64_t q1 = digit(n, mid);
    const uint64_t q0 = digit(mid, rem);
    return (q1 << 32) + q0;
#endif
}

POM_FPU_INLINE bool div(int bits, const MFloat80& a, const MFloat80& b, MFloat80& r, bool& inexact) {
    if (!b.isNormal()) return false;
    const bool sign = a.sign() != b.sign();
    if (!a.isNormal()) {
        if (!isZero(a)) return false;
        r = MFloat80::zero(sign); inexact = false;
        return true;
    }
    const uint64_t ma = a.mantissa(), mb = b.mantissa();
    int exp = a.biasedExponent() - b.biasedExponent() + kBias;
    uint64_t rem, sig, extra;
    if (ma >= mb) {
        const uint64_t q = divide(ma - mb, mb, rem);
        sig = kOne | q >> 1;
        extra = q << 63 | uint64_t(rem != 0);
    } else {
        exp--;
        sig = divide(ma, mb, rem);
        // the next bit, and whether anything follows it
        const bool bit = rem >= mb - rem;
        extra = uint64_t(bit) << 63 | (bit ? rem != mb - rem : rem != 0);
    }
    return pack(bits, sign, exp, sig, extra, r, inexact);
}

POM_FPU_INLINE bool sqrt(int bits, const MFloat80& a, MFloat80& r, bool& inexact) {
#if defined(__SIZEOF_INT128__) && !defined(MOIRA_SOFT_U128)
    if (!a.isNormal()) {
        if (!isZero(a)) return false;
        r = a; inexact = false;
        return true;
    }
    if (a.sign()) return false;
    const int e = a.biasedExponent() - kBias - 63, shift = (e & 1) ? 63 : 64;
    const u128 n = u128(a.mantissa()) << shift;
    // The host's root of the high half, corrected once by the error's own
    // quotient, then by units: exact whatever the host rounded
    const double top = std::sqrt(double(moira::hi64(n))) * 4294967296.0;
    uint64_t root = top >= 18446744073709551615.0 ? ~0ull : uint64_t(top);
    __int128 left = __int128(n - u128(root) * root);
    const int64_t by = int64_t(double(left) / (2.0 * double(root)));
    if (by > 0 && root > ~0ull - uint64_t(by)) root = ~0ull; else root += uint64_t(by);
    left = __int128(n - u128(root) * root);
    while (left < 0) { root--; left += (__int128(root) << 1) + 1; }
    while (left > __int128(root) << 1) { left -= (__int128(root) << 1) + 1; root++; }
    const uint64_t extra = (left > __int128(root) ? kOne : 0) | uint64_t(left != 0);
    return pack(bits, false, (e - shift) / 2 + kBias + 63, root, extra, r, inexact);
#else
    (void)bits; (void)a; (void)r; (void)inexact;
    return false;
#endif
}

// The magnitude of a value below 2^63 rounded to an integer; false: not one
// of ours, or 2^63 and above
inline bool integral(RoundingMode mode, const MFloat80& v, uint64_t& n, bool& inexact) {
    if (!v.isNormal()) { n = 0; inexact = false; return isZero(v); }
    const int e = v.exponent();
    if (e >= 63) return false;
    const int s = 63 - e;              // the bits below the point
    const uint64_t m = v.mantissa();
    const uint64_t ip = s >= 64 ? 0 : m >> s;
    const uint64_t frac = s > 64 ? 1 : s == 64 ? m : m << (64 - s);   // (bit 63: the half)
    inexact = frac != 0;
    bool up = false;
    switch (mode) {
        case RoundingMode::NEAREST: up = frac > kOne || (frac == kOne && (ip & 1)); break;
        case RoundingMode::ZERO: break;
        case RoundingMode::DOWN: up = v.sign() && frac; break;
        case RoundingMode::UP: up = !v.sign() && frac; break;
    }
    n = ip + up;
    return true;
}
// FINT, FINTRZ: FpuEnv::roundToInt()
inline bool toIntegral(RoundingMode mode, const MFloat80& v, MFloat80& r, bool& inexact) {
    if (v.isNormal() && v.exponent() >= 63) { r = v; inexact = false; return true; }
    uint64_t n;
    if (!integral(mode, v, n, inexact)) return false;
    if (!n) { r = MFloat80::zero(v.sign()); return true; }
    const int lz = std::countl_zero(n);
    r = MFloat80::fromBits(uint16_t((kBias + 63 - lz) | (v.signExp() & 0x8000)), n << lz);
    return true;
}
// FMOVE to an integer of 'bytes': FpuFormats::toInteger(); false when it does not fit
inline bool toInteger(RoundingMode mode, const MFloat80& v, int bytes, uint32_t& out, bool& inexact) {
    uint64_t n;
    if (!integral(mode, v, n, inexact) || n > (1ull << (8 * bytes - 1)) - !v.sign()) return false;
    out = uint32_t(v.sign() ? 0 - n : n);
    return true;
}

// FCMP: FPU::fcmp(), the condition codes of dst - src
inline bool compare(const MFloat80& a, const MFloat80& b, uint32_t& cc) {
    if (!(a.isNormal() || isZero(a)) || !(b.isNormal() || isZero(b))) return false;
    const int ea = a.biasedExponent(), eb = b.biasedExponent();
    const uint64_t ma = a.mantissa(), mb = b.mantissa();
    constexpr uint32_t N = moira::FPSR::CC_N, Z = moira::FPSR::CC_Z;
    if (ea != eb || ma != mb) {
        const bool more = ea != eb ? ea > eb : ma > mb;
        cc = (more ? a.sign() : !b.sign()) ? N : 0;
    } else if (!ma) cc = Z | (a.sign() ? N : 0);
    else cc = a.sign() == b.sign() ? Z : a.sign() ? N : 0;
    return true;
}

// FpuFormats::fromSingle(), fromDouble(): normalized numbers and zeros
inline bool fromSingle(uint32_t raw, MFloat80& r) {
    const uint32_t ex = raw >> 23 & 0xFF, frac = raw & 0x7FFFFF;
    const uint16_t sign = uint16_t(raw >> 16 & 0x8000);
    if (ex - 1 < 0xFE) { r = MFloat80::fromBits(uint16_t(ex + (kBias - 127)) | sign, uint64_t(frac | 0x800000) << 40); return true; }
    if (ex || frac) return false;
    r = MFloat80::fromBits(sign, 0);
    return true;
}
inline bool fromDouble(uint64_t raw, MFloat80& r) {
    const uint32_t ex = uint32_t(raw >> 52) & 0x7FF;
    const uint64_t frac = raw & 0xFFFFFFFFFFFFFull;
    const uint16_t sign = uint16_t(raw >> 48 & 0x8000);
    if (ex - 1 < 0x7FE) { r = MFloat80::fromBits(uint16_t(ex + (kBias - 1023)) | sign, (frac | 1ull << 52) << 11); return true; }
    if (ex || frac) return false;
    r = MFloat80::fromBits(sign, 0);
    return true;
}
// FpuFormats::toSingle(), toDouble(), to nearest
inline bool toSingle(const MFloat80& v, uint32_t& out, bool& inexact) {
    MFloat80 r;
    if (!round(24, v, r, inexact)) return false;
    out = uint32_t(r.sign()) << 31 | (r.mantissa() ? uint32_t(r.biasedExponent() - (kBias - 127)) << 23 : 0) | uint32_t(r.mantissa() << 1 >> 41);
    return true;
}
inline bool toDouble(const MFloat80& v, uint64_t& out, bool& inexact) {
    MFloat80 r;
    if (!round(53, v, r, inexact)) return false;
    out = uint64_t(r.sign()) << 63 | (r.mantissa() ? uint64_t(r.biasedExponent() - (kBias - 1023)) << 52 : 0) | r.mantissa() << 1 >> 12;
    return true;
}

}  // namespace jit::fpu
