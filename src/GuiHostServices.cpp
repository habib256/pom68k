// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)

#include "GuiHostServices.h"

#include "CrtEffectStack.h"
#include "DiskBays.h"
#include "GuiSessionMenu.h"
#include "GuiShell.h"
#include "MachineHost.h"

#include <GLFW/glfw3.h>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <system_error>

#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#endif
#ifdef _WIN32
#include <process.h>
#endif
namespace pom68k::gui {
namespace {
#ifdef _WIN32
std::time_t utcTime(std::tm* value) { return ::_mkgmtime(value); }
#else
std::time_t utcTime(std::tm* value) { return ::timegm(value); }
#endif
} // namespace
GuiHostServices::GuiHostServices(GuiSessionState& state, GuiSessionObjects& objects, GuiShell& shell, const app::RuntimeConfig& config)
    : state_(state), objects_(objects), shell_(shell), config_(config) {
    const app::NetworkConfig& network = config_.network();
    const app::DiagnosticConfig& diagnostics = config_.diagnostics();
    state_.network.appleTalkEnabled = network.appleTalk;
    state_.network.appleTalkWasSpecified = network.appleTalkWasSpecified;
    state_.network.ltoUdpEnabled = network.ltoUdp;
    state_.network.appleTalkWireBoost = network.appleTalkWireBoost;
    state_.network.shareDirectory = network.shareDirectory;
    // Hub attached or not: processRelaunch serializes the hub's values back.
    applyNetworkConfig(state_.network.atalk, network);
    configureSerial();
    state_.network.atalk.configureDiagnostics(
        config_.core().diagnostics.appleTalkTrace, config_.core().diagnostics.macIpTrace);
    state_.diagnostics.keyTraceEnabled = diagnostics.keyTrace;
    state_.diagnostics.freezeProbeEnabled = diagnostics.freezeProbe;
    state_.cpu.speedGauge = GuiSpeedGauge(diagnostics.speedLog, diagnostics.speedLogSkip, diagnostics.speedLogCount);
    // One binding for the whole UI: the registry the composition root put
    // in the core policy IS the session's, and the window, the menu bar
    // and the qualification verdict all read that one.
    state_.peripherals.registry = config_.core().firmware.registry;
    // The ROM window looks where the devices look, firmware root included.
    state_.roms.search.firmwareRoot = config_.core().firmware.root.value_or(std::string());
    state_.relaunch.launchArguments =
        app::withoutGuestAgentRequest(config_.launchArguments());
    state_.display.kiosk = config_.devices().kiosk;
    // The CRT glass pass: the stack lives in the arena (its GL objects die
    // with the window's context), the display state gets the callbacks.
    gui::bindCrtPass(state_.display, own<gui::CrtEffectStack>());
    if (!config_.devices().crtPreset.empty() &&
        !state_.display.selectPreset(config_.devices().crtPreset))
        std::fprintf(stderr, "POM68K_CRT=%s: unknown preset (off, light, arcade, phosphor)\n",
                     config_.devices().crtPreset.c_str());
    state_.relaunch.daynaPortId = config_.core().bus.daynaPortId;
    if (config_.core().storage.secondInternalFloppy) state_.relaunch.seSecondFloppy = true;
    // « Machine → Session »: beside the AppleShare default when no
    // session is open (configureAppleTalk).
    const std::string executableDir = app::MachineFactory::executableDirectory();
    bindSessionFile(state_, config_, executableDir.empty()
        ? std::filesystem::path("sessions")
        : std::filesystem::path(executableDir) / ".." / "sessions");
    state_.peripherals.relaunch = [this](std::vector<FirmwareOverride> overrides) {
        state_.relaunch.firmwareOverrides = std::move(overrides);
        state_.relaunch.stageOwnCommandLine();
    };
    state_.network.relaunchWithDaynaPort = [this](std::optional<int> id) {
        state_.relaunch.daynaPortId = id;
        state_.relaunch.stageOwnCommandLine();
    };
}
GuiHostServices::~GuiHostServices() {
    state_.sessionFile.capture = {};state_.sessionFile.monitorWidth = {};
    state_.network.atalk.stopEthernetCapture();
    state_.peripherals.relaunch = {};
    state_.network.relaunchWithDaynaPort = {};
    state_.cpu.setCpuEngine = {};
    state_.cpu.getCpuEngine = {};
    state_.cpu.jitStats = {};
    state_.cpu.speedSample = {};
    state_.cpu.jitBackend = nullptr;
}
std::uint32_t GuiHostServices::hostMacSeconds() const {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    ::localtime_s(&local, &now);
#else
    ::localtime_r(&now, &local);
#endif
    return std::uint32_t(std::uint64_t(std::int64_t(utcTime(&local))) +
                         2082844800ULL);
}
void GuiHostServices::configureAppleTalk() {
    if (state_.network.configured) return;
    state_.network.configured = true;
    namespace fs = std::filesystem;
    std::error_code error;
    fs::path directory;
    if (!state_.network.shareDirectory.empty()) {
        directory = state_.network.shareDirectory;
    } else {
        const std::string executableDir =
            app::MachineFactory::executableDirectory();
        directory = executableDir.empty()
            ? fs::path("AppleShare")
            : fs::weakly_canonical(
                  fs::path(executableDir) / ".." / "AppleShare", error);
        if (directory.empty()) directory = "AppleShare";
    }
    fs::create_directories(directory, error);
    state_.network.atalk.setDefaultShareDir(
        fs::absolute(directory, error).string());
    if (!state_.network.appleTalkWasSpecified)
        std::fprintf(stderr,
                     "AppleTalk: in-process stack active (share %s; "
                     "POM68K_APPLETALK=0 disables)\n",
                     directory.string().c_str());
}
void GuiHostServices::initializeDriveSounds(MacAudioHost& audioHost) {
    if (!state_.audio.initialized) {
        state_.audio.initialized = true;
        const std::string probe =
            locate("assets/floppy_samples/35_step_1_1.wav");
        const std::string directory = probe.empty()
            ? std::string("assets/floppy_samples")
            : probe.substr(0, probe.find_last_of('/'));
        const bool floppyLoaded = state_.audio.floppySfx.loadSamples(
            directory, FloppySound::FormFactor::FF35);
        const bool hardDiskLoaded = state_.audio.hddSfx.loadSamples(
            directory, FloppySound::FormFactor::FF525);
        if (!floppyLoaded || !hardDiskLoaded)
            std::fprintf(stderr,
                         "sfx: drive samples not found under %s "
                         "(mechanical sounds off)\n",
                         directory.c_str());
        state_.audio.hddSfx.setVolume(0.25f);
        state_.audio.hddSfx.setAutoMotorOff(1500.0);
        if (!config_.devices().driveSounds) {
            state_.audio.floppySfx.setMuted(true);
            state_.audio.hddSfx.setMuted(true);
        }
    }
    audioHost.attachFx(&state_.audio.floppySfx);
    audioHost.attachFx(&state_.audio.hddSfx);
    audioHost.attachFx(&state_.audio.cdAudio);
}
void GuiHostServices::requestRelaunch(
    GLFWwindow* window, const std::string& romName, const std::string& boot,
    const std::vector<std::string>& extras) {
    state_.relaunch.switchArguments = {romName, boot};
    // A disk swap stays in its session: the positional ROM and media
    // replace the session's set, everything else it says still applies.
    if (!config_.sessionPath().empty())
        state_.relaunch.switchArguments.insert(
            state_.relaunch.switchArguments.begin(),
            std::string(app::kSessionOption) + app::utf8FromPath(config_.sessionPath()));
    for (const std::string& extra : relaunchExtras(extras))
        if (extra != boot) state_.relaunch.switchArguments.push_back(extra);
    glfwSetWindowShouldClose(window, GLFW_TRUE);
}

int GuiHostServices::processRelaunch() const {
#if !defined(__EMSCRIPTEN__)
    if (shell_.smokeEnabled()) {
        // The lifecycle smoke stops at the relaunch boundary; the relaunch
        // smoke's first generation writes its report and goes through it.
        const int verdict = shell_.finishSmoke(!state_.relaunch.switchArguments.empty());
        if (!shell_.smokeExecs() || verdict != 0) return verdict;
    }
    if (state_.relaunch.switchArguments.empty()) return 0;
    auto relaunchArguments = state_.relaunch.verbatim
        ? state_.relaunch.switchArguments : app::seSecondFloppyArguments(app::atalkArguments(
        app::daynaPortArguments(
            app::firmwareOverrideArguments(
                app::machineProfileArguments(state_.relaunch.switchArguments,
                                             state_.relaunch.targetProfile),
                state_.relaunch.firmwareOverrides),
            state_.relaunch.daynaPortId),
        networkConfigOf(state_.network.atalk.config())), state_.relaunch.seSecondFloppy);
    const std::string& executable = config_.executable();
#if defined(_WIN32)
    std::vector<const char*> arguments = {executable.c_str()};
    for (const std::string& argument : relaunchArguments)
        arguments.push_back(argument.c_str());
    arguments.push_back(nullptr);
    ::_execv(executable.c_str(), arguments.data());
#else
    std::vector<char*> arguments = {const_cast<char*>(executable.c_str())};
    for (const std::string& argument : relaunchArguments)
        arguments.push_back(const_cast<char*>(argument.c_str()));
    arguments.push_back(nullptr);
#if defined(__linux__)
    ::execv("/proc/self/exe", arguments.data());
#elif defined(__APPLE__)
    ::execv(executable.c_str(), arguments.data());
#else
    return 0;
#endif
#endif
    std::fprintf(stderr, "relaunch failed — start manually: %s \"%s...\"\n",
                 executable.c_str(),
                 state_.relaunch.switchArguments.front().c_str());
#endif
    return state_.relaunch.switchArguments.empty() ? 0 : 1;
}

void GuiHostServices::traceKey(std::uint8_t adb, bool down) const {
    keyTrace(state_.diagnostics.keyTraceEnabled, "push", adb, down);
}

} // namespace pom68k::gui
