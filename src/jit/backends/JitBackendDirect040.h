// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── direct040 — stage S4a (see JitBackendDirect040.cpp) ──

#pragma once
#include "../JitBackend.h"

namespace jit {

Backend* direct040Backend();
// Stage S5: direct040 with its runs compiled to host code (an AArch64 or
// x86-64 target other than Windows, cmake/Pom68kJitStage.cmake;
// JitBackendNative040.inl)
#if defined(POM68K_JIT_NATIVE040) && (defined(__aarch64__) || defined(__x86_64__))
#define POM68K_HAS_NATIVE040 1
Backend* native040Backend();
// Stage S6b: the 68030's (JitBackendNative030.inl), AArch64 only
#if defined(__aarch64__)
#define POM68K_HAS_NATIVE030 1
Backend* native030Backend();
#endif
#endif

}  // namespace jit
