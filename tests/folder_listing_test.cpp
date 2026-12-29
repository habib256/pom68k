// POM68K — gate `folder_listing_test`: what the file browsers list
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Issue #1: the browsers stopped at the first entry they could not examine.
// macOS ships one at the root of every system volume, the dangling link
// /.VolumeIcon.icns, so /Volumes never showed. Here a folder holds a
// dangling link among ordinary entries: everything else is listed, folders
// first, and no error is reported; a missing folder does report one. On
// macOS the real root is read too: /Volumes is in it. No ROM, no asset.

#include "FolderListing.h"

#include <chrono>
#include <cstdio>
#include <fstream>

namespace fs = std::filesystem;
using pom68k::FolderEntry;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}
bool lists(const std::vector<FolderEntry>& entries, const char* name) {
    for (const FolderEntry& e : entries)
        if (e.path.filename() == name) return true;
    return false;
}
} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / ("pom68k_listing_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code error;
    for (const char* folder : {"Volumes", "a folder", "zz"}) fs::create_directories(root / folder);
    for (const char* name : {"boot.vhd", "notes.txt"}) std::ofstream(root / name) << "x";
    // Several, so that at least one precedes a real entry in whatever order
    // the file system returns them.
    bool linked = true;
    for (int i = 0; i < 16; ++i) {
        fs::create_symlink("nowhere", root / ("broken" + std::to_string(i)), error);
        linked = linked && !error;
    }
    if (!linked) std::printf("note: this host refuses symbolic links; the dangling case did not run\n");

    auto all = pom68k::listFolder(root, {}, error);
    check(!error, "a dangling link is not the folder's error");
    check(all.size() == 5, "every ordinary entry is listed, no dangling link is");
    check(all.size() == 5 && all[0].folder && all[2].folder && !all[3].folder &&
              all[3].path.filename() == "boot.vhd",
          "folders come first, each group by name");
    auto images = pom68k::listFolder(
        root, [](const fs::path& p) { return p.extension() == ".vhd"; }, error);
    check(images.size() == 4 && lists(images, "boot.vhd") && !lists(images, "notes.txt"),
          "the file filter leaves folders alone");
    check(pom68k::listFolder(root / "absent", {}, error).empty() && error,
          "a folder that cannot be opened reports its error");
    fs::remove_all(root, error);

#if defined(__APPLE__)
    const auto top = pom68k::listFolder("/", {}, error);
    check(!error && lists(top, "Volumes") && lists(top, "Users"),
          "macOS: the root lists /Volumes and /Users");
    bool volume = false;
    for (const auto& place : pom68k::browsePlaces())
        volume = volume || place.path.parent_path() == "/Volumes";
    check(volume, "macOS: the places offer the mounted volumes");
#endif
    for (const auto& place : pom68k::browsePlaces())
        std::printf("place: %s\n", place.path.string().c_str());
    std::printf("%s\n", failures ? "FAILED" : "PASS: file browsers list past a dangling link");
    return failures ? 1 : 0;
}
