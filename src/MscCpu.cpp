// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)

#include "MscCpu.h"
#include <algorithm>
#include <cstdlib>

MscCpu::MscCpu(MscMemory& mem, const jit::ResolvedConfig& jitConfig,
               const pom68k::CoreCpuConfig& cpuConfig,
               bool withFpu)
    : MoiraCpu(mem, mem.is040() ? jit::kGuest68040 : jit::kGuest68030, jitConfig) {
    setModel(mem.is040() ? moira::CPUModel::M68LC040 : moira::CPUModel::M68030);
    setFPUModel(withFpu && !mem.is040() ? MoiraFpu::M68882 : MoiraFpu::NONE);
    // Queue patch 19 on the Duo 280's 68LC040, as Moira040Cpu arms it on the
    // Quadra boards: instruction words from MscMemory::codeSpan(), under both
    // engines; without it direct040 declines every instruction (it reads only
    // through the window). POM68K_JIT_FETCH=0 turns it off. MoiraCpu
    // arms the 68030 Duos' cache fills (queue patch 25).
    if (mem.is040()) setFetchWindow(jitConfig.fetchWindow);
    // ...and the two engine hooks, on both CPUs: catchUp() below is
    // flushTicks() once the deadline is reached, and no tap listens.
    hookPeriphDeadline(periphDeadline_);
    if (cpuConfig.cacheBoost) cacheBoost_ = *cpuConfig.cacheBoost;
    boost_ = cacheBoost_;
    floppyGate_ = cpuConfig.floppyBoostGate.value_or(true);
    if (cpuConfig.cacr030Flush)
        cacrFlushPolicy_ = *cpuConfig.cacr030Flush ? 1 : 0;
}

void MscCpu::hardReset() {
    mem_.reset();
    pollFloppyGate();
    lastPeriphClock_ = getClock();
    jit_.flushAll();
    reset();                       // SSP/PC from $0 (ROM via overlay)
}

void MscCpu::didChangeCACR(moira::u32 value) {
    if (mem_.is040()) {
        jit_.flushAll();
        return;
    }
    // The CACR SMC hint, retired behind this board's own audited store
    // inventory (MscMemory::kJitStoreInventoryComplete, pinned by
    // store_inventory_test): every RAM store already crosses
    // CodeGuard::note(). POM68K_JIT_030_CACR_FLUSH keeps its three
    // values as on V8/VASP/RBV.
    const bool flush = cacrFlushPolicy_ < 0
        ? !MscMemory::kJitStoreInventoryComplete : cacrFlushPolicy_ != 0;
    if ((value & 0x0C) && flush) jit_.flushAll();
}

void MscCpu::runCycles(moira::i64 n) {
    // PMU wake (port G bit 5 falling) requested a CPU reset — apply it at
    // this safe boundary, never from inside a memory callback.
    if (mem_.consumeWakeReset()) reset();
    mem_.forgetEvents();                     // the host may have moved a device since
    schedulePeriphDeadline();
    if (mem_.isPb150()) {
        // Like Cpu030: deliver machine time across a floppy gate transition,
        // rather than applying one old throughput ratio to the whole frame.
        const moira::i64 end = machineClock() + n;
        while (machineClock() < end && !isHalted()) {
            const moira::i64 chunk = std::min<moira::i64>(end - machineClock(), 4096);
            const moira::i64 target = getClock() + chunk * boost_;
            if (jit_.enabled()) jit_.executeUntil(target); else executeUntil(target);
            flushTicks();
        }
    } else {
        const moira::i64 target = getClock() + n * boost_;
        if (jit_.enabled()) jit_.executeUntil(target); else executeUntil(target);
    }
    flushTicks();
}

void MscCpu::stall(int cycles) {
    if (cycles <= 0) return;
    clock += moira::i64(cycles) * boost_;
    catchUp();
}

void MscCpu::catchUp() {
    if (clock < periphDeadline_) return;
    flushTicks();
}

// At the board's next event, in core cycles from the last flush, where the
// devices stand; what periphAccum_ holds of a machine cycle counts with it.
void MscCpu::schedulePeriphDeadline() {
    const moira::i64 d = moira::i64(mem_.cyclesToNextEvent()) * boost_ - periphAccum_;
    periphDeadline_ = lastPeriphClock_ + std::max<moira::i64>(d, 1);
}

void MscCpu::flushTicks() {
    moira::i64 d = clock - lastPeriphClock_;
    if (d <= 0) return;
    lastPeriphClock_ = clock;
    periphAccum_ += d;
    int m = int(periphAccum_ / boost_);
    periphAccum_ -= moira::i64(m) * boost_;
    if (m) mem_.tick(m);
    pollFloppyGate();
    schedulePeriphDeadline();
}

void MscCpu::pollFloppyGate() {
    if (!mem_.isPb150()) return;
    const int want = floppyGate_ && mem_.internalDrive().motorOn() ? 1 : cacheBoost_;
    if (want == boost_) return;
    machineBase_ += (clock - clockBase_) / boost_;
    clockBase_ = clock;
    periphAccum_ = periphAccum_ * want / boost_;
    boost_ = want;
}
