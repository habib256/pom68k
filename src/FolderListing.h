// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// What the GUI's three file browsers (startup guide, Disks, ROM Status) list:
// one folder's entries, and the places a user starts from. No ImGui here.

#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

namespace pom68k {

struct FolderEntry {
    std::filesystem::path path;
    bool folder = false;
};

// The sub-folders of `directory`, then the regular files `keepFile` accepts
// (null: all of them), each sorted by name. `error` is the folder's own: an
// entry that cannot be examined is left out and the listing goes on. macOS
// has such an entry at the root of every system volume, the dangling link
// /.VolumeIcon.icns, and stopping there hid /Volumes (issue #1). Gate:
// folder_listing_test.
std::vector<FolderEntry> listFolder(
    const std::filesystem::path& directory,
    const std::function<bool(const std::filesystem::path&)>& keepFile,
    std::error_code& error);

struct BrowsePlace {
    std::string label;             // UTF-8
    std::filesystem::path path;
};

// The user's home folder, then every mounted volume the host shows: the
// entries of /Volumes on macOS, the drive letters on Windows, the usual
// mount folders of removable media on Linux. Unreadable places are left out.
std::vector<BrowsePlace> browsePlaces();

} // namespace pom68k
