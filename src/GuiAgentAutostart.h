// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// « POM68K Disques » without a gesture in the Mac (docs/SCSI_HOTPLUG.md
// § 8): at launch, once the boot disk is attached, the agent's MacBinary
// is put into the blessed System Folder's Startup Items, through ScsiDisk's
// write path so the write log and write-back apply. The Finder then launches
// the agent with the desktop, and the Disks window offers « Mount /
// Unmount » from the first frame.
//
// Only POM68K's own copy of a reference volume gets it unasked. A user's
// image is theirs: until 2026-12-29 it was written too, and the agent
// followed the disk into other emulators (issue #2). There it takes the
// Disks window's button, or `--guest-agent=1`; `--guest-agent=0` and
// `POM68K_NO_AGENT_AUTOSTART=1` leave every disk alone. Idempotent: a copy
// already there is left alone. Every outcome is printed.

#pragma once

#include "FixtureStore.h"
#include "GuiHostServices.h"
#include "HfsInject.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace pom68k::gui {

// Where the agent's MacBinary lives, first hit wins: a fresh Retro68 build
// in dev/scsiagent, then the copy the repository ships (share/README.md),
// where each package puts it relative to the executable — usr/share/ in
// the AppImage and the Pi tarball, Contents/Resources/ in the macOS
// bundle, beside POM68K.exe in the Windows zip.
inline std::string locateAgentBinary(const GuiHostServices& services) {
    for (const char* rel : {"dev/scsiagent/build/POM68KDisques.bin",
                            "share/POM68KDisques.bin",
                            "Resources/POM68KDisques.bin",
                            "POM68KDisques.bin"}) {
        const std::string p = services.locate(rel);
        if (!p.empty()) return p;
    }
    return {};
}

// `disk` is the machine's boot target after attachScsi, `bootPath` the
// image it was asked for. Returns true when the agent is in Startup Items
// at the end (installed now, or already).
inline bool installAgentStartupItem(hfsinject::BlockIo& io, const std::string& bootPath,
                                    const GuiHostServices& services) {
    if (!mayInstallAgent(services.config().core().storage.agentAutostart, bootPath)) return false;
    if (!io.blocks()) return false;
    const std::string bin = locateAgentBinary(services);
    if (bin.empty()) return false;
    std::ifstream in(bin, std::ios::binary);
    const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
    hfsinject::MacBinary app;
    std::string err;
    if (!hfsinject::decodeMacBinary(raw, app, err)) {
        std::fprintf(stderr, "Startup Items: %s: %s\n", bin.c_str(), err.c_str());
        return false;
    }
    const hfsinject::Outcome o =
        hfsinject::installStartupItem(io, app, services.hostMacSeconds());
    std::printf("Startup Items: %s\n", o.message.c_str());
    return o.kind == hfsinject::Outcome::Installed ||
           o.kind == hfsinject::Outcome::AlreadyPresent;
}

inline bool installAgentStartupItem(ScsiDisk& disk, const std::string& bootPath,
                                    const GuiHostServices& services) {
    if (!disk.present() || disk.cdrom()) return false;
    hfsinject::ScsiDiskIo io(disk);
    return installAgentStartupItem(io, bootPath, services);
}

} // namespace pom68k::gui
