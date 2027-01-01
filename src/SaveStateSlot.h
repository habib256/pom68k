// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// GUI ↔ machine-thread save/restore requests. GuiMachineControls.cpp
// queues them and MachineHost.h applies them between quanta.

#pragma once

#include <cerrno>
#include <cstring>

#include "AtomicReplace.h"
#include "SaveStateMachines.h"

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

// ── Save states (TODO § Preuve) ─────────────────────────────────────────
// Shared plumbing embedded in each machine-thread struct: the GUI queues a
// request; the MACHINE thread performs the save/load between two quanta
// (the Cmd::CpuEngine precedent — a restore replaces the whole tree, so it
// must land between two instructions, never mid-quantum from the GUI
// thread) and posts a one-line outcome the machine window displays. The
// run function fills in the profile tag and the state-file path (tagged
// like the .pram file, so states pair with their boot volume).
struct SaveStateSlot {
    pom68k::SnapMachine kind{};        // 0 = profile not wired

    // The state-file path travels under the slot's own mutex, the
    // `requestInsertFloppy` convention of `MachineHost.h`: the machine thread
    // must never read a std::string the GUI thread may still be assigning.
    // It was a plain public member until TSan caught the GUI frame
    // re-assigning it inside `gui_smoke_test` while the machine thread was in
    // apply() (nightly run 33605191940, 2026-09-02). DEV.md § 6: GUI → machine
    // state crosses the boundary by value with the request, never as a shared
    // mutable member. The lock is taken once per request and once per tick
    // that has one, never inside a quantum.
    void setPath(std::string p) {
        std::lock_guard<std::mutex> l(mu_);
        path_ = std::move(p);
    }
    std::string path() {
        std::lock_guard<std::mutex> l(mu_);
        return path_;
    }

    void request(bool load) {
        std::lock_guard<std::mutex> l(mu_);
        requests_.push_back({load, path_, kind});
    }
    std::string message() {
        std::lock_guard<std::mutex> l(mu_);
        return message_;
    }
    // What the GUI queued and the machine thread has not taken yet
    // (bit 0 = save, bit 1 = load) — gui_machine_window_test reads it.
    int pending() {
        std::lock_guard<std::mutex> l(mu_);
        int mask = 0;
        for (const auto& r : requests_) mask |= r.load ? 2 : 1;
        return mask;
    }

    // Machine-thread side, called from applyCmds() (between quanta).
    // Returns what actually happened (bit 0 = saved, bit 1 = restored) so
    // single-threaded callers (the Plus loop) can resync their frame clock
    // after a restore.
    template <class Mem, class Cpu>
    int apply(Mem& mem, Cpu& cpu) {
        std::vector<Request> batch;
        {
            std::lock_guard<std::mutex> l(mu_);
            batch.swap(requests_);
        }
        if (batch.empty()) return 0;
        int done = 0;
        std::string report;
        for (const auto& r : batch) {
            if (!report.empty()) report += " | ";
            if (r.kind == pom68k::SnapMachine{} || r.path.empty()) {
                report += "Save states: unsupported profile or empty path";
                continue;
            }
            std::vector<uint8_t> blob;
            if (!r.load) {
                pom68k::save(mem, cpu, r.kind, blob);
                if (writeState(r.path, blob, report)) done |= 1;
            } else if (readState(r.path, blob, report)) {
                std::string err;
                if (!pom68k::load(mem, cpu, r.kind, blob.data(), blob.size(), err)) {
                    report += "State NOT restored (" + r.path + "): " + err;
                } else {
                    report += "State restored ← " + r.path;
                    if (!err.empty()) report += " (" + err + ")";
                    done |= 2;
                }
            }
        }
        post(std::move(report));
        return done;
    }

private:
    struct Request {
        bool load;
        std::string path;
        pom68k::SnapMachine kind;
    };

    static bool writeState(const std::string& path, const std::vector<uint8_t>& blob,
                           std::string& report) {
        const std::string tmp = path + ".tmp";
        std::FILE* f = std::fopen(tmp.c_str(), "wb");
        if (!f) {
            const std::string reason = std::strerror(errno);
            report += "State NOT saved: open failed (" + tmp + ") — " + reason;
            return false;
        }
        // A buffered write can fail at close. Only publish a complete file.
        const bool written = std::fwrite(blob.data(), 1, blob.size(), f) == blob.size();
        const int writeError = errno;
        const int closed = std::fclose(f);
        if (!written || closed != 0) {
            const std::string reason = std::strerror(written ? errno : writeError);
            std::remove(tmp.c_str());
            report += "State NOT saved: write failed (" + tmp + ") — " + reason;
            return false;
        }
        if (!atomicReplaceFile(tmp, path)) {
            const std::string reason = std::strerror(errno);
            std::remove(tmp.c_str());
            report += "State NOT saved: rename failed (" + path + ") — " + reason;
            return false;
        }
        report += "State saved → " + path + " (" +
                  std::to_string((blob.size() + 512) / 1024) + " KB)";
        return true;
    }

    static bool readState(const std::string& path, std::vector<uint8_t>& blob,
                          std::string& report) {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            report += "No state to restore (" + path + ")";
            return false;
        }
        const long n = std::fseek(f, 0, SEEK_END) == 0 ? std::ftell(f) : -1;
        if (n < 0 || std::fseek(f, 0, SEEK_SET) != 0) {
            std::fclose(f);
            report += "State NOT restored: seek failed (" + path + ")";
            return false;
        }
        blob.resize(size_t(n));
        const size_t got = blob.empty() ? 0 : std::fread(blob.data(), 1, blob.size(), f);
        std::fclose(f);
        if (got != blob.size()) {
            report += "State NOT restored: truncated read (" + path + ")";
            return false;
        }
        return true;
    }

    void post(std::string m) {
        std::lock_guard<std::mutex> l(mu_);
        message_ = std::move(m);
        std::printf("SaveState: %s\n", message_.c_str());
    }
    std::mutex mu_;
    std::vector<Request> requests_;
    std::string message_;
    std::string path_;
};
