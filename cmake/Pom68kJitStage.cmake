# POM68K — Macintosh 68k emulator
# VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
#
# What the current stage of the JIT rebuild compiles. Included by
# CMakeLists.txt after the backend selection, before the sources are used.
#
# Stage S1 of the rebuild on Dirk Hoffmann's core (TODO.md, Phase 2): the
# engine and `threaded` run on jit::CpuSeam (src/jit/JitCpuSeam.h). The two
# code generators are still written against the fork's core (its register
# layout, its data TLB, its access thunks) and return with stage S4b. Until
# then a POM68K_JIT=ON build has the portable backends only (`threaded`, and
# since stage S4a `direct040`), and `native040` where POM68K_JIT_NATIVE040 is
# set below: `auto` resolves to `native040` on the 68040 (since 2026-12-25),
# to `direct040` where that is not built, and to `threaded` elsewhere, and an
# explicit generator is refused at configure time, not at link time.
if(POM68K_JIT AND POM68K_JIT_NATIVE_BACKEND)
    if(NOT POM68K_JIT_BACKENDS STREQUAL "auto")
        message(FATAL_ERROR
            "POM68K_JIT_BACKENDS=${POM68K_JIT_BACKENDS}: the ${POM68K_JIT_NATIVE_BACKEND} "
            "code generator is not rebuilt on Dirk Hoffmann's core yet "
            "(TODO.md, Phase 2, stage S4); use auto or threaded")
    endif()
    list(REMOVE_ITEM POM68K_JIT_SOURCES
         src/jit/backends/JitBackendX64.cpp src/jit/backends/JitBackendA64.cpp)
    set(POM68K_JIT_DEFS "")
    set(POM68K_JIT_NATIVE_BACKEND "")
    set(POM68K_JIT_HOST "${CMAKE_SYSTEM_PROCESSOR} (portable only until stage S4)")
endif()
# Stage S5: native040, direct040's runs compiled to host code
# (src/jit/backends/JitBackendNative040.inl), on an AArch64 or x86-64
# TARGET (on macOS, CMAKE_OSX_ARCHITECTURES: an x86_64 tree configured on
# an Apple Silicon host is an x86-64 build), outside the portable-only
# configurations, the Universal macOS build included; on Windows for x86-64
# alone (the x86-64 emitter makes both conventions' calls). Its gates follow the same switch
# (Pom68kJitNativeGates.cmake).
set(POM68K_JIT_NATIVE040 OFF)
set(pom68k_target_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(pom68k_target_arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
# (a Universal macOS build has two of them: every one must have its emitter,
# which the sources choose as each is compiled)
set(pom68k_foreign_arch "${pom68k_target_arch}")
list(FILTER pom68k_foreign_arch EXCLUDE REGEX "^(aarch64|arm64|ARM64|x86_64|AMD64|amd64)$")
if(WIN32 AND NOT pom68k_target_arch MATCHES "^(x86_64|AMD64|amd64)$")
    set(pom68k_foreign_arch "${pom68k_target_arch}")
endif()
if(POM68K_JIT AND NOT EMSCRIPTEN AND NOT POM68K_JIT_BACKENDS STREQUAL "threaded" AND
   pom68k_target_arch AND NOT pom68k_foreign_arch)
    set(POM68K_JIT_NATIVE040 ON)
    list(APPEND POM68K_JIT_DEFS POM68K_JIT_NATIVE040)
endif()
# The fork's runtime doors (JitRuntime.cpp) serve the native generators and
# are written against the fork's core: out of every JIT build, native or
# portable-only (Windows, wasm, POM68K_JIT_BACKENDS=threaded), until S5.
list(REMOVE_ITEM POM68K_JIT_SOURCES src/jit/JitRuntime.cpp)
if(NOT POM68K_JIT)
    set(POM68K_JIT_SOURCES src/jit/JitEngineStub.cpp)
    set(POM68K_JIT_DEFS POM68K_NO_JIT)
    set(POM68K_JIT_NATIVE_BACKEND "")
    set(POM68K_JIT_HOST "none (POM68K_JIT=OFF)")
endif()
# direct040's step loop and its Moira entry points are compiled without LTO:
# with LTO the whole program runs the Quadra 605 bench in 4.75 s on the JIT,
# without it on these three units 4.31 s, while the interpreter keeps LTO's
# gain (5.29 s against 5.80 s unoptimized). Measured, not understood
# (CHANGELOG 2026-12-11 (fourth)); a speed setting, not a semantic one.
if(POM68K_JIT AND POM68K_LTO AND NOT MSVC)
    set_source_files_properties(src/jit/backends/JitBackendDirect040.cpp
        src/jit/JitEngineDirect.cpp src/MoiraDirectAccess040.cpp
        PROPERTIES COMPILE_OPTIONS -fno-lto)
endif()
