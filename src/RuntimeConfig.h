// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Typed startup configuration. Product routing and the emulation core consume
// this immutable value; process capture belongs to ProcessEnvironment.

#pragma once

#include "CoreConfig.h"
#include "FirmwareConfig.h"
#include "MachineCatalog.h"
#include "StartupSnapshot.h"
#include "jit/JitConfig.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pom68k::app {

struct SessionFile;

// Startup policy is separated by responsibility. RuntimeConfig parses only
// explicit inputs; consumers receive these immutable value objects by
// reference.
struct CpuConfig {
    bool fpu = true;
    bool q605Fpu = true;
};

struct JitConfig {
    jit::ResolvedConfig resolved;
};

struct NetworkConfig {
    bool appleTalk = true;
    bool appleTalkWasSpecified = false;
    bool ltoUdp = false;
    int appleTalkWireBoost = 8;
    std::string shareDirectory;          // POM68K_SHARE_DIR or --atalk-share=
    // The rest of the in-process services' identity, set only from the
    // relaunch line (`--atalk-<key>=`): what the AppleTalk window edited
    // live comes back after a relaunch. Absent = the hub's own default.
    std::optional<std::string> serverName;    // --atalk-server=
    std::optional<std::string> volumeName;    // --atalk-volume= ('' = folder's name)
    std::optional<std::string> printerName;   // --atalk-printer=
    std::optional<std::string> spoolDirectory;// --atalk-spool=
    std::optional<std::string> printQueue;    // --atalk-queue= ('' CUPS default, #file, queue)
    std::optional<std::string> printOptions;  // --atalk-print-options= (lp -o words)
    std::optional<std::string> gateway;       // --atalk-gateway=a.b.c.d/n
    std::optional<std::string> dns;           // --atalk-dns=a.b.c.d
    std::optional<std::string> etherTalk;     // --atalk-ethertalk=0|1 (the node on the card)
};

enum class SerialTransportKind {
    Disabled,
    Pty,
    Tcp,
    Terminal,   // the « Ports série » window is the endpoint (SerialTerminal.h)
    Invalid,
};

struct SerialPortConfig {
    SerialTransportKind kind = SerialTransportKind::Disabled;
    std::uint16_t tcpPort = 0;
    std::string requested;
};

struct DeviceConfig {
    // Start the machine thread in fast-forward — the GUI's own turbo toggle,
    // set from the command line so a measurement can start every arm the
    // same way (TODO § C.5, 2026-09-07). The menu still toggles it live.
    bool turbo = false;
    bool audio = true;
    bool driveSounds = true;
    bool floppyWriteBack = true;
    std::optional<std::string> startupFloppy;
    std::optional<int> monitorWidth;
    // Cabinet mode and the CRT glass pass (GuiDisplay.h): POM68K_KIOSK=1,
    // POM68K_CRT=off|light|arcade|phosphor. The menu and F8 change both
    // live; these only set the session's start.
    bool kiosk = false;
    std::string crtPreset;
    SerialPortConfig serialPrinter;
    SerialPortConfig serialModem;
};

struct DiagnosticConfig {
    std::optional<std::string> fpuLog;
    // Input-journal recording: a non-empty path arms the session recorder
    // (src/InputJournal.h) — the machine thread snapshots the machine to
    // `<path>.pomss` and stamps every applied input with its machine clock,
    // so the session can be replayed bit-deterministically and timed.
    std::optional<std::string> inputRecord;
    bool keyTrace = false;
    bool freezeProbe = false;
    bool speedLog = false;
    int speedLogSkip = 0;
    int speedLogCount = 0;

    // Internal behavioural GUI gate. A non-empty report path requests a
    // hidden window and a deterministic open/render/engine/save/close/relaunch
    // scenario. It is command-line only so a normal process environment can
    // never enable test behaviour accidentally.
    std::optional<std::string> smokeReport;
    // `--gui-smoke-relaunch=<report>`: the relaunch scenario — the first
    // generation stages the DaynaPort card the AppleTalk window would and
    // really re-executes; the second (told apart by the `--daynaport=` the
    // relaunch line carries) attests the card and closes. gui_relaunch_smoke_test.
    bool smokeRelaunch = false;
    // `--gui-smoke-session=<report>`: generation 1 runs the session the
    // command line opened, then opens the other `.pomsession` beside it
    // through the menu's own path and re-executes; generation 2 attests
    // the session, profile and media it came up with. gui_session_smoke_test.
    bool smokeSession = false;
};

// One normalized selection per ROM-sharing machine family. Raw environment
// spellings cease to exist after RuntimeConfig::parse returns.
struct MachineSelectionConfig {
    SnapMachine plusRom = SnapMachine::Plus;
    SnapMachine macIi = SnapMachine::IIx;
    SnapMachine sonora = SnapMachine::Lc3;
    SnapMachine aio = SnapMachine::Lc520;
    SnapMachine vasp = SnapMachine::IIvx;
    SnapMachine memcJr = SnapMachine::Lc475;
    SnapMachine djMemc = SnapMachine::Centris650;
    SnapMachine spike = SnapMachine::Q700;
    SnapMachine f108 = SnapMachine::Q630;
    SnapMachine msc = SnapMachine::Duo230;
    SnapMachine niagra = SnapMachine::Pb160;
};

inline constexpr std::string_view kMachineProfileOption =
    "--machine-profile=";
std::string machineProfileArgument(SnapMachine profile);
std::vector<std::string> machineProfileArguments(
    std::vector<std::string> arguments,
    std::optional<SnapMachine> profile);

inline constexpr std::string_view kFirmwareOverrideOption =
    "--firmware-override=";
std::string firmwareOverrideArgument(const FirmwareOverride& override);
std::vector<std::string> firmwareOverrideArguments(
    std::vector<std::string> arguments,
    const std::vector<FirmwareOverride>& overrides);

// The DaynaPort SCSI/Link for the NEXT boot: `--daynaport=<id>` (2-6) puts
// the card at that ID, `--daynaport=0` leaves it off, and either overrides
// POM68K_DAYNAPORT, which execv() carries across a relaunch unchanged. The
// AppleTalk window stages the choice and the relaunch serializes it — a Mac
// probes its bus once, at boot (DiskBays.h), so there is no live control.
inline constexpr std::string_view kDaynaPortOption = "--daynaport=";
std::string daynaPortArgument(std::optional<int> id);
std::vector<std::string> daynaPortArguments(std::vector<std::string> arguments,
                                            std::optional<int> id);

// The SE / SE FDHD's second internal floppy mechanism for the NEXT boot:
// `--se-second-floppy=1` fits it, `=0` leaves the single drive, either
// overriding POM68K_SE_SECOND_FLOPPY. A board option, probed by the ROM at
// boot like the DaynaPort card, so the Disques window stages it and the
// relaunch serializes it. Other boards ignore it.
inline constexpr std::string_view kSeSecondFloppyOption = "--se-second-floppy=";
std::vector<std::string> seSecondFloppyArguments(std::vector<std::string> arguments,
                                                 std::optional<bool> fitted);

// `--guest-agent=1` puts the guest agent into this launch's startup disk,
// `=0` leaves every disk alone; either overrides POM68K_NO_AGENT_AUTOSTART.
// The Disks window's button writes the first. The consent is for one disk,
// once: `withoutGuestAgentRequest` takes it off the line later relaunches
// reuse, so an agent the user threw away does not come back.
inline constexpr std::string_view kGuestAgentOption = "--guest-agent=";
std::vector<std::string> withoutGuestAgentRequest(std::vector<std::string> arguments);
std::vector<std::string> guestAgentRequest(std::vector<std::string> arguments);

// The in-process AppleTalk services' identity for the NEXT boot:
// `--atalk-<key>=<value>` with key ∈ share, server, volume, printer, spool,
// queue, print-options, gateway, dns, ethertalk. The window edits them live (AtalkHub::reconfigure) and the
// relaunch line carries the session's effective values, so a rename made in
// the window survives a disk swap. `applyAtalkArgument` returns false for a
// key it does not know; `atalkArguments` replaces every previous one.
inline constexpr std::string_view kAtalkOptionPrefix = "--atalk-";
bool applyAtalkArgument(NetworkConfig& network, std::string_view argument);
std::vector<std::string> atalkArguments(std::vector<std::string> arguments,
                                        const NetworkConfig& network);

class RuntimeConfig {
public:
    // `session`, when the command line named one, was loaded at the
    // startup boundary (SessionFile.h owns the precedence it gets here).
    static RuntimeConfig parse(int argc, char* const argv[],
                               const StartupSnapshot& startup,
                               const SessionFile* session = nullptr);

    bool showVersion() const noexcept { return showVersion_; }
    bool fullLleAarch64() const noexcept { return fullLleAarch64_; }
    bool fullLleCheckOnly() const noexcept { return fullLleCheckOnly_; }
    const CpuConfig& cpu() const noexcept { return cpu_; }
    const JitConfig& jit() const noexcept { return jit_; }
    const NetworkConfig& network() const noexcept { return network_; }
    const DeviceConfig& devices() const noexcept { return devices_; }
    const DiagnosticConfig& diagnostics() const noexcept {
        return diagnostics_;
    }
    const pom68k::CoreConfig& core() const noexcept { return core_; }
    // Mutable ONLY for the composition root, which binds the session's
    // LLE registry into the policy the devices will receive. Everything
    // downstream takes the const view above.
    pom68k::CoreConfig& mutableCore() noexcept { return core_; }
    const MachineSelectionConfig& machineSelection() const noexcept {
        return machineSelection_;
    }

    const std::string& executable() const noexcept { return executable_; }
    const std::vector<std::string>& launchArguments() const noexcept {
        return launchArguments_;
    }

    // Typed positional startup contract. The first non-application argument
    // is the ROM; remaining values are machine-specific boot/removable media.
    std::optional<std::string_view> romPath() const noexcept;
    const std::vector<std::string>& mediaArguments() const noexcept {
        return mediaArguments_;
    }

    // The session file this process opened (empty: none), and the profile
    // it — or a command-line override — asked for, which MachineFactory
    // holds the ROM to.
    const std::filesystem::path& sessionPath() const noexcept {
        return sessionPath_;
    }
    std::optional<SnapMachine> sessionProfile() const noexcept {
        return sessionProfile_;
    }

private:
    std::string executable_;
    std::optional<std::string> romPath_;
    std::vector<std::string> mediaArguments_;
    std::vector<std::string> launchArguments_;
    std::filesystem::path sessionPath_;
    std::optional<SnapMachine> sessionProfile_;
    CpuConfig cpu_;
    JitConfig jit_;
    NetworkConfig network_;
    DeviceConfig devices_;
    DiagnosticConfig diagnostics_;
    pom68k::CoreConfig core_;
    MachineSelectionConfig machineSelection_;
    bool showVersion_ = false;
    bool fullLleAarch64_ = false;
    bool fullLleCheckOnly_ = false;
};

} // namespace pom68k::app
