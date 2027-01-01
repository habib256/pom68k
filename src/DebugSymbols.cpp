// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// DebugSymbols — see DebugSymbols.h for the format.

#include "DebugSymbols.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace pom68k::dbg {

namespace {
bool parseHex(const std::string& s, std::uint32_t& out) {
    if (s.empty() || s.size() > 8) return false;
    std::uint32_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0'
              : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | std::uint32_t(d);
    }
    out = v;
    return true;
}
} // namespace

bool RomSymbols::load(const std::string& path, std::uint32_t romChecksum,
                      std::string& why) {
    why.clear();
    if (path.find('\0') != path.npos) {
        why = "Symbols: invalid path";
        return false;
    }
    std::ifstream in(path);
    if (!in) {
        why = "Symbols: unreadable file " + path;
        return false;
    }
    RomSymbols t;
    bool magic = false, haveSum = false;
    std::string line;
    std::size_t n = 0;
    auto invalid = [&](const char* reason) {
        why = "Symbols: line " + std::to_string(n) + ": " + reason;
        return false;
    };
    while (std::getline(in, line)) {
        ++n;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find_first_of("\r\0", 0, 2) != line.npos)
            return invalid("embedded CR or NUL");
        if (line.empty()) continue;
        std::istringstream ls(line);
        if (line[0] == '#') {
            std::string hash, key, value;
            ls >> hash >> key;
            std::getline(ls >> std::ws, value);
            if (hash != "#") continue;
            if (line == "# POM68K ROM symbols v1") {
                if (magic) return invalid("duplicate header");
                magic = true;
            } else if (key == "rom-checksum") {
                if (haveSum || value.size() != 8 || !parseHex(value, t.checksum_))
                    return invalid("expected one eight-digit ROM checksum");
                haveSum = true;
            } else if (key == "source") {
                if (!t.source_.empty() || value.empty()) return invalid("invalid or duplicate source");
                t.source_ = value;
            } else if (key == "size") {
                if (t.romSize_ || !parseHex(value, t.romSize_) || !t.romSize_)
                    return invalid("invalid or duplicate ROM size");
            } else if (key == "window") {
                std::uint32_t w = 0;
                if (!parseHex(value, w)) return invalid("invalid ROM window");
                t.windows_.push_back(w);
            }
            continue;
        }
        std::string off, name, extra;
        std::uint32_t o = 0;
        if (!(ls >> off >> name) || !parseHex(off, o) || (ls >> extra))
            return invalid("expected a hexadecimal offset and a name");
        t.symbols_.emplace_back(o, name);
    }
    if (in.bad()) return invalid("file read failed");
    char sum[16];
    std::snprintf(sum, sizeof sum, "%08X", romChecksum);
    std::string err;
    if (!magic) err = "Symbols: missing # POM68K ROM symbols v1 header";
    else if (!haveSum) err = "Symbols: missing # rom-checksum";
    else if (t.checksum_ != romChecksum)
        err = std::string("Symbols for another ROM (the current ROM is ") + sum + ")";
    else if (t.source_.empty()) err = "Symbols: missing # source (provenance)";
    else if (!t.romSize_ || t.windows_.empty())
        err = "Symbols: # size and at least one # window required";
    else if (t.symbols_.empty()) err = "Symbols: no symbols";
    if (!err.empty()) {
        why = err;
        return false;
    }
    // Check the whole table before replacing the current one. Use the
    // last included byte so a mirror can end exactly at $FFFFFFFF.
    std::sort(t.windows_.begin(), t.windows_.end());
    for (std::size_t i = 0; i < t.windows_.size(); ++i) {
        const auto w = t.windows_[i];
        if (w > UINT32_MAX - (t.romSize_ - 1) ||
            (i && w - t.windows_[i - 1] < t.romSize_)) {
            why = "Symbols: overlapping ROM windows or window outside address space";
            return false;
        }
    }
    std::sort(t.symbols_.begin(), t.symbols_.end());
    if (t.symbols_.back().first >= t.romSize_) {
        why = "Symbols: offset outside ROM";
        return false;
    }
    *this = std::move(t);
    return true;
}

std::string RomSymbols::label(std::uint32_t addr) const {
    for (std::uint32_t w : windows_) {
        if (addr < w || addr - w >= romSize_) continue;
        const std::uint32_t off = addr - w;
        auto it = std::upper_bound(
            symbols_.begin(), symbols_.end(), off,
            [](std::uint32_t o, const auto& s) { return o < s.first; });
        if (it == symbols_.begin()) return {};
        --it;
        if (it->first == off) return it->second;
        char buf[24];
        std::snprintf(buf, sizeof buf, "+$%X", off - it->first);
        return it->second + buf;
    }
    return {};
}

} // namespace pom68k::dbg
