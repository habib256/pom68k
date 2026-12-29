// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Public startup composition: typed domain decoders feed the immutable model;
// this unit owns only application arguments. Their relaunch serialization —
// the inverse of this parser — is RuntimeConfigRelaunch.cpp.

#include "RuntimeConfig.h"
#include "RuntimeConfigParsers.h"
#include "SessionFile.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace pom68k::app {
RuntimeConfig RuntimeConfig::parse(
    int argc, char* const argv[], const StartupSnapshot& environment,
    const SessionFile* session) {
    RuntimeConfig config;
    // A session's startup values replace the environment's (SessionFile.h).
    const StartupSnapshot startup =
        session ? session->overlay(environment) : environment;
    auto product = detail::parseProductStartup(startup);
    config.cpu_ = std::move(product.cpu);
    config.jit_ = std::move(product.jit);
    config.network_ = std::move(product.network);
    config.devices_ = std::move(product.devices);
    config.diagnostics_ = std::move(product.diagnostics);
    config.core_ = detail::parseCoreStartup(startup);
    config.machineSelection_ =
        detail::parseMachineSelectionStartup(startup);
    config.fullLleAarch64_ = product.fullLleAarch64;
    config.fullLleCheckOnly_ = product.fullLleCheckOnly;
    if (config.fullLleAarch64_) {
        config.jit_.resolved.engineExplicit = true;
        config.jit_.resolved.engine = jit::EngineKind::Jit;
        config.jit_.resolved.backend = "auto";   // the a64 generator it named is in no build
    }

    config.executable_ = argc > 0 && argv[0] ? argv[0] : "POM68K";
    std::optional<SnapMachine> commandLineProfile;
    std::vector<FirmwareOverride> firmwareOverrides;
    // Outer optional: was the option given at all. Inner: the card, or none.
    std::optional<std::optional<int>> commandLineDaynaPort;
    auto consume = [&](std::string_view argument) {
        if (argument == "--version") {
            config.showVersion_ = true;
            return;
        }
        if (argument == "--lle-aarch64" || argument == "--lle-aarch64-check") {
            config.fullLleAarch64_ = true;
            config.fullLleCheckOnly_ =
                config.fullLleCheckOnly_ || argument == "--lle-aarch64-check";
            config.jit_.resolved.engineExplicit = true;
            config.jit_.resolved.engine = jit::EngineKind::Jit;
            config.jit_.resolved.backend = "auto";
            return;
        }

        constexpr std::string_view smokePrefix = "--gui-smoke=";
        constexpr std::string_view smokeRelaunchPrefix = "--gui-smoke-relaunch=";
        constexpr std::string_view smokeSessionPrefix = "--gui-smoke-session=";
        if (isSessionArgument(argument)) return; // loaded at the boundary
        if (argument.starts_with(kMachineProfileOption)) {
            const std::string_view slug =
                argument.substr(kMachineProfileOption.size());
            if (const MachineProfile* profile = machineProfile(slug))
                commandLineProfile = profile->snapshot;
            return;
        }
        if (argument.starts_with(kFirmwareOverrideOption)) {
            if (const auto policy = detail::parseFirmwareOverride(argument))
                firmwareOverrides.push_back(*policy);
            return;
        }
        if (argument.starts_with(kDaynaPortOption)) {
            commandLineDaynaPort = detail::decodeDaynaPortId(
                argument.substr(kDaynaPortOption.size()));
            return;
        }
        if (argument.starts_with(kSeSecondFloppyOption)) {
            config.core_.storage.secondInternalFloppy =
                argument.substr(kSeSecondFloppyOption.size()) == "1";
            return;
        }
        if (argument.starts_with(kGuestAgentOption)) {
            config.core_.storage.agentAutostart =
                argument.substr(kGuestAgentOption.size()) == "1";
            return;
        }
        if (applyAtalkArgument(config.network_, argument)) return;
        if (argument.starts_with(smokePrefix) || argument.starts_with(smokeRelaunchPrefix) ||
            argument.starts_with(smokeSessionPrefix)) {
            const bool relaunch = argument.starts_with(smokeRelaunchPrefix);
            const bool sessions = argument.starts_with(smokeSessionPrefix);
            const std::string_view report = argument.substr(
                relaunch ? smokeRelaunchPrefix.size()
                : sessions ? smokeSessionPrefix.size() : smokePrefix.size());
            if (!report.empty()) {
                config.diagnostics_.smokeRelaunch = relaunch;
                config.diagnostics_.smokeSession = sessions;
                config.diagnostics_.smokeReport = std::string(report);
                // The gate exercises GUI lifecycle, not host devices.
                config.network_.appleTalk = false;
                config.network_.ltoUdp = false;
                config.devices_.audio = config.devices_.driveSounds = false;
                config.devices_.floppyWriteBack = false;
                config.devices_.serialPrinter = config.devices_.serialModem = {};
            }
            return;
        }
        if (!config.romPath_) config.romPath_ = std::string(argument);
        else config.mediaArguments_.emplace_back(argument);
    };
    // Session arguments first, so the command line's later ones win.
    if (session) {
        config.sessionPath_ = session->source;
        for (const std::string& argument : session->arguments())
            consume(argument);
    }
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i] ? argv[i] : "";
        config.launchArguments_.emplace_back(arg);
        consume(arg);
    }
    // Positional ROM/media replace the session's as one set.
    if (session && !config.romPath_ && config.mediaArguments_.empty()) {
        config.romPath_ = session->rom;
        config.mediaArguments_ = session->media;
    }
    if (commandLineProfile) {
        detail::applyMachineProfile(config.machineSelection_, config.cpu_,
                                    config.core_, *commandLineProfile);
        if (session) config.sessionProfile_ = commandLineProfile;
    }
    for (const FirmwareOverride& policy : firmwareOverrides)
        detail::applyFirmwareOverride(config.core_.firmware, policy);
    if (commandLineDaynaPort)
        config.core_.bus.daynaPortId = *commandLineDaynaPort;
    return config;
}

std::optional<std::string_view> RuntimeConfig::romPath() const noexcept {
    if (!romPath_) return std::nullopt;
    return *romPath_;
}

} // namespace pom68k::app
