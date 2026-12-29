// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// See FolderListing.h.

#include "FolderListing.h"
#include "SessionFile.h"

#include <algorithm>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <pwd.h>
#include <unistd.h>
#endif

namespace pom68k {
namespace fs = std::filesystem;

std::vector<FolderEntry> listFolder(
    const fs::path& directory,
    const std::function<bool(const fs::path&)>& keepFile,
    std::error_code& error) {
    std::vector<FolderEntry> entries;
    error.clear();
    for (fs::directory_iterator it(directory, error), end; !error && it != end;
         it.increment(error)) {
        std::error_code entryError;      // this entry's, never the folder's
        const bool folder = it->is_directory(entryError);
        if (entryError) continue;
        if (!folder) {
            if (!it->is_regular_file(entryError) || entryError) continue;
            if (keepFile && !keepFile(it->path())) continue;
        }
        entries.push_back({it->path(), folder});
    }
    std::sort(entries.begin(), entries.end(),
              [](const FolderEntry& a, const FolderEntry& b) {
        if (a.folder != b.folder) return a.folder;
        return a.path.filename() < b.path.filename();
    });
    return entries;
}

namespace {

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
void addFoldersOf(const fs::path& parent, std::vector<BrowsePlace>& out) {
    std::error_code error;
    for (const FolderEntry& entry : listFolder(parent, {}, error))
        if (entry.folder)
            out.push_back({app::utf8FromPath(entry.path.filename()), entry.path});
}
#endif

} // namespace

std::vector<BrowsePlace> browsePlaces() {
    std::vector<BrowsePlace> places;
#if defined(_WIN32)
    const DWORD drives = ::GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(drives & (DWORD(1) << i))) continue;
        const std::string letter(1, char('A' + i));
        places.push_back({letter + ":", fs::path(letter + ":\\")});
    }
#elif !defined(__EMSCRIPTEN__)
    if (const passwd* user = ::getpwuid(::getuid()); user && user->pw_dir) {
        std::error_code error;
        if (fs::is_directory(user->pw_dir, error))
            places.push_back({"Home", fs::path(user->pw_dir)});
    }
#if defined(__APPLE__)
    addFoldersOf("/Volumes", places);
#else
    // Desktop mounts are one level down, under the user's name.
    for (const char* root : {"/run/media", "/media"}) {
        std::vector<BrowsePlace> users;
        addFoldersOf(root, users);
        for (const BrowsePlace& user : users) addFoldersOf(user.path, places);
    }
    addFoldersOf("/mnt", places);
#endif
#endif
    return places;
}

} // namespace pom68k
