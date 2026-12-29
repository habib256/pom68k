#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// DiskBays -- the one "Disk Library" window, shared by every platform runner.
//
// It replaces ten copy-pasted ImGui menus in main.cpp, and it fixes the two
// things that made the old menu hostile:
//
//   1. **Every click rebooted the machine.** The menu called relaunch()
//      directly from a MenuItem, so a mis-aimed click cold-started the
//      emulator -- and a *series* of mis-aimed clicks walked the user through
//      several boot volumes, leaving each one dirty. Here, changes that need
//      a reboot are STAGED and applied by an explicit button.
//   2. **`.dsk` images were invisible.** listDiskImages() only accepted
//      .vhd/.hda/.img while the command line happily attached .dsk, so
//      `System 7.1 HD.dsk` could boot the machine but never appear in its own
//      disk menu. Discovery here matches what the CLI accepts.
//
// Hot-swap contract -- the part worth understanding before using it:
//
//   Classic Mac OS scans the SCSI bus once, at boot. A *fixed* disk that
//   appears afterwards is never noticed. A *removable* one is: the driver
//   polls TEST UNIT READY, and a medium change answers CHECK CONDITION /
//   UNIT ATTENTION ($28, not-ready-to-ready), which is what makes the Finder
//   mount the volume. So:
//
//     - a bay that is OCCUPIED at boot exists as a removable target from the
//       ROM's probe onward, and its medium can be swapped live, forever;
//     - a FIXED disk can join the bus at any time (`attachBay`, since
//       2026-09-13 — Cmd::AttachDisk on the machine thread), but the
//       System only learns of it at the next power cycle, or through a
//       guest-side mount. The window no longer guesses which: it prints
//       the guest's own drive and VCB queues under each bay
//       (`guestView`, src/GuestScsiView.h, gate scsi_hotplug_etalon);
//     - a FIXED disk leaves the bus live too (`detachBay`, since
//       2026-09-14 — Cmd::DetachDisk), but only once that view shows no
//       volume on the bay: « Retirer » on a mounted volume, or with no
//       view at all, stages a relaunch as before. Unmount first — the
//       Finder's Put Away, or « Démonter » through the guest agent.
//
//   Which is why, since 2026-08-15, every machine that can hold a CD drive
//   BOOTS with one (`ensureCdDrive` below) and the window carries a CD row
//   beside the floppy's. Reserving it used to be an opt-in checkbox at the
//   bottom of the window, off "because the boot-etalon gates are timed
//   against the bus as it stands today" — which was not true of the gates,
//   only of the GUI's usability.
//
//   What the contract still cannot do for you: **the guest needs a driver**.
//   A disc mounts because something on the guest side polls that id, and on
//   a System with no CD stack (no `Foreign File Access`) nothing does — the
//   medium goes in, the window says so, and no icon appears. That is guest
//   software, not the bus (`CHANGELOG.md` 2026-08-15 (fifth)).
// ─────────────────────────────────────────────────────────────────────────────

#include "FixtureStore.h"
#include "GuestScsiView.h"
#include "ScsiAgentMailbox.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace pom68k {

// What one SCSI bay looks like to the window.
struct DiskBay {
    int         id       = 0;       // SCSI target id
    std::string path;               // empty = no medium
    bool        cd       = false;   // CD-ROM target (read-only, 2048-B blocks)
    bool        live     = false;   // medium can be swapped without a reboot
};

// Everything the window needs from a platform runner. Hooks left null mean
// "this machine cannot do that", and the window degrades to staged changes
// rather than hiding the control.
struct DiskBaysHost {
    // --- Current configuration (owned by the runner) ---
    std::string  romName;                       // ROM path for a relaunch
    std::string  bootPath;                      // SCSI 0
    std::vector<std::string>* extras = nullptr; // SCSI 1..N, live view
    std::string  floppyPath;                    // "" when no drive / no disk
    std::string  externalFloppyPath;
    bool         hasFloppyDrive = false;
    bool         hasExternalFloppyDrive = false;
    bool         supportsEmptyCdDrive = true;   // false on the undocked Duo

    // --- Hot-swap hooks (null => staged + reboot) ---
    // insertBay returns false when the bay exists but refused the image.
    std::function<bool(int id, const std::string& path)> insertBay;
    std::function<void(int id)>                          ejectBay;
    // True when SCSI id holds a CD-ROM target (the removable kind — the
    // only kind whose medium can change without a reboot). Null = the
    // runner cannot tell, and no bay swaps live.
    std::function<bool(int id)>                          bayIsCd;

    // --- Floppy hooks (already live on every machine that has a drive) ---
    std::function<void(const std::string&)> insertFloppy;
    std::function<void()>                   ejectFloppy;
    std::function<bool()>                   floppyInserted;
    std::function<void(const std::string&)> insertExternalFloppy;
    std::function<void()>                   ejectExternalFloppy;
    std::function<bool()>                   externalFloppyInserted;
    // The SE / SE FDHD's second internal mechanism (VIA1 PA4 high, drive
    // index 2): live like the others when fitted. Fitting it is a board
    // option the ROM probes at boot, so `stageSecondFloppy` stages the
    // choice and relaunches; `secondFloppyFittable` says the board has the
    // connector at all (never on the Classic or the 128K-Plus family).
    std::string  secondFloppyPath;
    bool         hasSecondFloppyDrive = false;
    bool         secondFloppyFittable = false;
    std::function<void(const std::string&)> insertSecondFloppy;
    std::function<void()>                   ejectSecondFloppy;
    std::function<bool()>                   secondFloppyInserted;
    std::function<void(bool fitted)>        stageSecondFloppy;

    // --- Live attach and the guest's view (docs/SCSI_HOTPLUG.md § 3) ---
    // attachBay puts a fixed disk on the bus NOW (queued to the machine
    // thread; the outcome comes back through bayMessage). Null = staged +
    // reboot, the pre-2026-09-13 behaviour. guestView reads the guest's own
    // drive and VCB queues: what the System knows, not what the host wired.
    std::function<bool(int id, const std::string& path)> attachBay;
    // detachBay takes the fixed disk off the bus NOW (queued; outcome in
    // bayMessage). The window calls it only when guestView shows no
    // volume on that bay — the one condition under which a target may
    // vanish without the System noticing (docs/SCSI_HOTPLUG.md § 7).
    std::function<bool(int id)>                          detachBay;
    std::function<GuestScsiView()>                       guestView;
    std::function<std::string()>                         bayMessage;
    // The guest agent (dev/scsiagent, ScsiAgentMailbox.h): mount/unmount a
    // bay's volume from inside Mac OS. `agentPresent` = it polled within
    // the last ~2 s; `agentReport` = its last answer. Null = no agent path.
    std::function<bool()>                                agentPresent;
    std::function<ScsiAgentSnapshot()>                   agentReport;
    std::function<void(int id)>                          agentMount;
    std::function<void(int id)>                          agentUnmount;
    // Put the agent into the startup disk's Startup Items at the next boot,
    // and relaunch. Null = the runner has no boot disk to write to.
    std::function<void()>                                installAgent;

    // --- Machine control ---
    std::function<void()> hardReset;            // power cycle; ROM re-probes
    std::function<void(const std::string& boot,
                       const std::vector<std::string>& extras)> relaunch;
};

// A checkable entry that toggles the window, inside an already-open menu.
// The label is the caller's: "Disks..." under Peripherals, the window
// title under Windows.
// The window title, shared with the Windows menu and the headless gate.
extern const char* kDiskWindowTitle;

void diskBaysMenuItem(const char* label);

// Draw the window itself (no-op while closed). Call once per frame, after
// the menu bar, from any runner's frame lambda.
void diskBaysWindow(DiskBaysHost& host);

// Install the GLFW drop callback so images can be dragged onto the window.
// Safe to call once per runner at start-up (DiskBaysDrop.cpp).
void diskBaysInstallDrop(GLFWwindow* window);
// What the drop callback does with one path: a disk image joins the
// session's list and the window opens; anything else is ignored (false).
// Public so a headless gate can exercise the window without a drop.
bool diskBaysOfferDroppedImage(const std::string& path);
// The drop callback's router, for every dropped path. The ROM window's test
// runs first (`romDropWanted`: a folder, a zip, or a file exactly the size
// of a catalogued dump — never a floppy or CD size) because firmware dumps
// are often `.bin`, which is a CD image here; then a disk image goes to
// this window; any other small file goes to the ROM importer, which says
// plainly that it is not a dump it knows. Rom inputs are queued for the ROM
// window (`romWindowOfferDrop`).
enum class DropRoute { Rom, Disk, Ignored };
DropRoute diskBaysRouteDrop(const std::string& path);

// Images discoverable from the usual places (hdv/ref/, hdv/work/, hdv/,
// disks35/, cd/, the boot image's own directory) plus anything the user
// has dropped, typed or created this session.
std::vector<std::string> diskBaysKnownImages(const std::string& nearPath);

// CD image for the window and every runner's typed-media loop. Extension
// first (.iso/.cdr/.toast/.cue/.bin) so a 2048-aligned `.dsk` stays a hard
// disk; then the Apple prefix so a 512-byte Toast/DDM dump is not sent to
// the CD bay, where the guest never mounts it.
bool diskBaysPathIsCd(const std::string& path);
bool diskBaysPathIsImage(const std::string& path);
bool diskBaysPathIsFloppy(const std::string& path);

// The reserved-bay placeholder: an extras entry equal to this names an empty
// CD drive that must exist on the bus at boot (runners attachCdromEmpty it).
inline const char* kCdBayToken = "cdbay";
// An empty bay that must keep its position: the extras list is positional
// (entry i = SCSI id i+1) and the relaunch line is built from it, so a
// disk detached live under an occupied higher id, or one attached live
// into a gap, used to shift every id above it on relaunch (latent since
// the live attach of 2026-09-13, closed 2026-09-14). Runners consume the
// token as « nothing here, next id ».
inline const char* kEmptyBayToken = "emptybay";

// The extras list as the relaunch line carries it: interior gaps become
// kEmptyBayToken so ids survive, trailing gaps are dropped. Pure; the
// window's live and staged lists both go through it (GuiHostServices).
inline std::vector<std::string> relaunchExtras(std::vector<std::string> extras) {
    while (!extras.empty() && (extras.back().empty() || extras.back() == kEmptyBayToken))
        extras.pop_back();
    for (std::string& e : extras)
        if (e.empty()) e = kEmptyBayToken;
    return extras;
}

// ── Every machine that can have a CD drive boots with one ──────────────────
// Call once per runner, straight after the additional-media loop.
//
// This is the whole reason the window's CD row can behave like its floppy
// row. The hot-swap contract above is not negotiable — Classic Mac OS probes
// the bus once — so a disc can only be inserted live into a drive that was
// already there at boot. Leaving that to the user meant: find the checkbox at
// the bottom of the window, apply, restart, *then* pick the .iso. An empty
// drive costs one SCSI id and nothing else: the ROM enumerates the same seven
// targets either way, and a System with no CD driver simply never talks to it.
//
// It was OFF by default until 2026-08-15, on the argument that "it adds SCSI
// targets to every machine's bus, and the boot-etalon gates are timed against
// the bus as it stands today". The second half of that does not hold: the
// gates build their machines directly in `tests/`, and never run a line of
// this file. What it really cost was the GUI's usability.
//
// A machine whose memory has no `attachCdromEmpty` (currently only the
// undocked Duo) compiles this out and keeps `supportsEmptyCdDrive = false`.
// `POM68K_NO_CDBAY=1` opts out for a session — for anyone comparing a bus
// against a pre-2026-08-15 capture.
template <class Mem>
inline void ensureCdDrive(Mem& mem, std::vector<std::string>& extras,
                          bool enabled = true) {
    if (!enabled) return;
    if (extras.size() >= 6) return;
    for (const std::string& e : extras)
        if (e == kCdBayToken || diskBaysPathIsCd(e)) return;   // already one
    const int id = int(extras.size()) + 1;
    if constexpr (requires { mem.attachCdromEmpty(id); }) {
        if (mem.attachCdromEmpty(id)) {
            extras.push_back(kCdBayToken);
            std::printf("SCSI CD %d: <empty> (default drive)\n", id);
        }
    }
}

} // namespace pom68k
