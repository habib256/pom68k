// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── native030 — stage S6b of the JIT rebuild: runs for the 68030 ──
// Included by JitBackendDirect040.cpp after JitBackendNative040.inl, on
// AArch64 hosts: NativeBackend's guest policy for the 68030. There is no
// direct030: an instruction outside the runs is Moira's handler
// (CpuSeam::pomDirectExecute), under the engine's direct window loop.
//
// EMPTY for now: it compiles no instruction, so no run is ever entered and
// every instruction is Moira's. It exists to price that loop against the
// interpreter before an emitter is written, and the entry proof and the
// compilation it inherits are still the 68040's, which refuse every address
// on a 68030 (its fetch window never opens, Moira::openFetchWindow()).
// Never `auto`'s choice (kAutoFamilies): POM68K_JIT_BACKEND=native030 with
// POM68K_CPU_ENGINE=jit asks for it.

#if POM68K_NATIVE030

struct Guest030 {
    static constexpr const char* kName = "native030";
    static constexpr const char* kDescription =
        "AArch64 — 68030, Moira's handlers (its compiled runs are not written yet)";
    static constexpr uint32_t kFamilies = kGuest68030;
    static constexpr uint32_t kAutoFamilies = 0;
    static constexpr bool kDirectSteps = false;
    static constexpr bool kHasData = false;
    static constexpr bool compilable(Op) { return false; }
    static constexpr bool terminator(Op) { return false; }
    static constexpr bool call(Op) { return false; }
};

using Native030Backend = NativeBackend<Guest030>;

#endif  // POM68K_NATIVE030
