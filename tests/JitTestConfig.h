// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// Process-environment adapter for standalone test and benchmark executables.
// Production captures the same keys in RuntimeConfig. Keeping this adapter in
// tests makes the core consume only an injected immutable snapshot.

#pragma once

#include "JitStartupConfig.h"

#include <cstdlib>
#include <string_view>
#include <utility>
#include <vector>

namespace testjit {

inline jit::ResolvedConfig resolveFromEnvironment() {
    std::vector<pom68k::StartupSnapshot::Entry> entries;
    for (const pom68k::StartupOptionSpec option :
         pom68k::startup_option::kAll) {
        if (!pom68k::startupDomainIncludes(
                option.domains, pom68k::StartupDomain::Jit))
            continue;
        const char* value = std::getenv(option.name.data());
        if (value && *value) entries.emplace_back(option.name, value);
    }
    return pom68k::resolveJitConfig(
        pom68k::StartupSnapshot(std::move(entries)));
}

// The backends that compile runs to host code (JitBackendNative040.inl). A
// harness asked to judge one of them must have executed some of its
// instructions: every refusal a run's entry makes is exact, so a backend
// that refuses them all still reads "identical".
inline bool compilesRuns(std::string_view backend) {
    return backend == "native040" || backend == "native030";
}

}  // namespace testjit
