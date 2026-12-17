// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── direct040 — stage S4a (see JitBackendDirect040.cpp) ──

#pragma once
#include "../JitBackend.h"

namespace jit {

Backend* direct040Backend();
// Stage S5: direct040 with its runs compiled to AArch64 (an AArch64 target
// other than Windows, cmake/Pom68kJitStage.cmake; JitBackendNative040A64.inl)
#if defined(POM68K_JIT_NATIVE040) && defined(__aarch64__)
#define POM68K_HAS_NATIVE040 1
Backend* native040Backend();
#endif

}  // namespace jit
