// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── The engine's side of direct execution (stages S4a/S4b) ──
// A backend that executes instructions itself (Backend::directStep, the
// direct040 backend) is asked at every idle boundary of the window loop;
// the instructions it declines go to Dirk's handler with execute()'s
// idle-boundary contract (CpuSeam::pomDirectExecute). Kept out of
// JitEngine.cpp, whose size is ratcheted (file_size_budget_test).

#include "JitEngine.h"
#include "JitCpuSeam.h"
#include "JitPollSkip.h"

namespace jit {

// The selected backend's own instance (a native backend owns its code
// buffers and cannot be shared by two CPUs), its direct step, and what its
// data accesses need: the board's data spans and the write guard the board
// notes every RAM store to.
void Engine::adoptBackend() {
    if (Backend* instance = backend_->clone()) {
        ownedBackend_.reset(instance);
        backend_ = instance;
    }
    directStep_ = backend_->directStep();
    cpu_.pomDirectBackend = backend_;
    cpu_.pomDirectHot = config_.hotExplicit ? config_.hot : 0;
    cpu_.pomDataSpanFn = mem_.dataSpan;
    cpu_.pomDataSpanSelf = mem_.self;
    cpu_.pomGuard = &guard_;
}

// What a direct backend runs it reads from the core's own fetch window (and
// refuses when the window does not cover it), and everything else is Moira's
// handler, so this loop needs no view of the code: the engine's window only
// bounds recorded blocks.
// Between two device deadlines the wrapper's sync() only advances the clock
// when no tap listens: then a direct instruction (window loop or block)
// charges its cycles itself (CpuSeam::pomDirectCharge). Asked at every
// slice, from executeUntil().
void Engine::refreshDirectCharge() {
    const bool batch = ctx_.periphBatch < 0 && ctx_.periphDue && syncTapsIdle_ &&
                       syncTapsIdle_(syncTapsSelf_);
    cpu_.pomBatchDeadline = batch ? static_cast<const moira::i64*>(ctx_.periphClock) : nullptr;
    cpu_.pomBatchDue = ctx_.periphDue;
}

void Engine::runDirectWindow(int64_t clockTarget) {
    uint32_t n = 0, direct = 0;
    cpu_.pomDirectTarget = clockTarget;
    const bool polls = cpu_.pomBatchDeadline && cpu_.pomPollHold;
    cpu_.pomPoll.head = 1;
    while (cpu_.getClock() < clockTarget) {
        if (!cpu_.pomJitIdle() && !cpu_.pomSettleIrqCheck()) { stats_.bump(Exit::CpuFlags); break; }
        if (!histo_.empty()) [[unlikely]] histo_[cpu_.getIRD()]++;
        if (const int k = directStep_(cpu_)) {
            direct += uint32_t(k);
            if (cpu_.pomDeviceLoad) {
                cpu_.pomDeviceLoad = false;
                if (polls) direct += cpu_.pomPollSkip(n + direct, clockTarget);
            }
            continue;
        }
        cpu_.pomDirectExecute();
        n++;
        if (polls) n += cpu_.pomPollSkip(n + direct, clockTarget);
    }
    if (n) { stats_.add(stats_.instrs, n); stats_.add(stats_.windowInstrs, n); }
    if (direct) stats_.add(stats_.instrs, direct);
}

}  // namespace jit
