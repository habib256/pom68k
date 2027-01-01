// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// DebugHistory — see DebugHistory.h for the format.

#include "DebugHistory.h"
#include "AtomicReplace.h"

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <filesystem>

namespace pom68k::dbg {

bool exportHistory(const std::string& path, const IdentityNotes& identity,
                   const std::string& model, const Target& target,
                   std::string& why) {
    why.clear();
    if (path.empty() || path.find('\0') != path.npos) {
        why = "Export: file path expected";
        return false;
    }
    auto singleLine = [](const std::string& field) {
        return field.find_first_of("\r\n\0", 0, 3) == field.npos;
    };
    if (!singleLine(model)) {
        why = "Export: invalid model";
        return false;
    }
    for (const auto& [key, value] : identity) {
        if (key.empty() || !singleLine(key) || key.find_first_of(" \t\v\f") != key.npos ||
            key == "model" || key == "instructions" || key == "exceptions" ||
            !singleLine(value)) {
            why = "Export: invalid identity field";
            return false;
        }
    }

    std::vector<HistoryEntry> entries;
    std::vector<TrapEntry> traps;
    target.history(entries, 0);
    target.traps(traps, 0);
    const auto recorded = target.historyRecorded();
    const auto trapsRecorded = target.trapsRecorded();
    if (recorded < entries.size() || trapsRecorded < traps.size()) {
        why = "Export: inconsistent history counters";
        return false;
    }

    // Write a sibling exclusively. A failed flush or close must leave
    // the previous export intact, even if a different export is in flight.
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (status.type() != std::filesystem::file_type::not_found &&
        !std::filesystem::is_regular_file(status)) {
        why = "Export: expected a regular file";
        return false;
    }
    std::FILE* out = nullptr;
    std::string temporary;
    for (int attempt = 0; attempt < 32; ++attempt) {
        temporary = path + ".tmp." + std::to_string(attempt);
        out = std::fopen(temporary.c_str(), "wx");
        if (out || errno != EEXIST) break;
    }
    if (!out) {
        why = "Export failed: " + path;
        return false;
    }
    std::fprintf(out, "# POM68K debugger history v1\n");
    for (const auto& [key, value] : identity)
        std::fprintf(out, "# %s %s\n", key.c_str(), value.c_str());
    std::fprintf(out, "# model %s\n", model.c_str());

    std::fprintf(out, "# instructions %" PRIu64 " recorded, %zu kept, %" PRIu64
                      " dropped\n",
                 recorded, entries.size(), recorded - entries.size());
    for (const HistoryEntry& e : entries) {
        std::fprintf(out, "I %" PRId64 " %08X %04X %04X", e.clock, e.pc,
                     e.opcode, e.sr);
        for (std::uint32_t v : e.d) std::fprintf(out, " %08X", v);
        for (std::uint32_t v : e.a) std::fprintf(out, " %08X", v);
        std::fputc('\n', out);
    }

    std::fprintf(out, "# exceptions %" PRIu64 " recorded, %zu kept, %" PRIu64
                      " dropped\n",
                 trapsRecorded, traps.size(), trapsRecorded - traps.size());
    for (const TrapEntry& t : traps)
        std::fprintf(out, "E %" PRId64 " %02X %08X %04X\n", t.clock, t.vector,
                     t.stackedPc, t.trapWord);
    const bool written = !std::ferror(out) && std::fflush(out) == 0;
    if (std::fclose(out) != 0 || !written || !atomicReplaceFile(temporary, path)) {
        std::remove(temporary.c_str());
        why = "Export: incomplete write to " + path;
        return false;
    }
    return true;
}

} // namespace pom68k::dbg
