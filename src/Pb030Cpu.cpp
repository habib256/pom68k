// POM68K — bounded CPU/PMU co-stepping; machine-time contract (GPLv3).
#include "Pb030Cpu.h"
#include <algorithm>

Pb030Cpu::Pb030Cpu(Pb030Memory& mem,const jit::ResolvedConfig& jit,
                   const pom68k::CoreCpuConfig& config,bool fpu)
    :MoiraCpu(mem,jit::kGuest68030,jit) {
    setModel(moira::CPUModel::M68030);
    setFPUModel(fpu?MoiraFpu::M68882:MoiraFpu::NONE);
    nominalBoost_=config.cacheBoost.value_or(4);boost_=nominalBoost_;
    floppyGate_=config.floppyBoostGate.value_or(true);
    if(config.cacr030Flush) cacrFlushPolicy_=*config.cacr030Flush?1:0;
    schedulePeriphDeadline();hookPeriphDeadline(periphDeadline_);
}

void Pb030Cpu::hardReset() {
    flushTicks();mem_.reset();machineBase_=machineClock();clockBase_=clock;
    boost_=nominalBoost_;lastPeriphClock_=clock;remainder_=0;schedulePeriphDeadline();
    jit_.flushAll();reset();
}
void Pb030Cpu::didChangeCACR(moira::u32 v) {
    // The CACR SMC hint, retired behind this board's own audited store
    // inventory (Pb030Memory::kJitStoreInventoryComplete, pinned by
    // store_inventory_test): every RAM store already crosses
    // CodeGuard::note(). These machines power-cycle the 68030 when idle,
    // and the ROM's wake path clears the instruction cache each time: a
    // PowerBook 180 boot to the Finder writes CACR with CI set 1 337 103
    // times (measured 2026-11-12). POM68K_JIT_030_CACR_FLUSH keeps its
    // three values as on the other boards.
    const bool flush=cacrFlushPolicy_<0
        ? !Pb030Memory::kJitStoreInventoryComplete : cacrFlushPolicy_!=0;
    if((v&12) && flush) jit_.flushAll();
}
void Pb030Cpu::runCycles(moira::i64 cycles) {
    const auto end=machineClock()+cycles;
    mem_.forgetEvents();                     // the host may have moved a device since
    schedulePeriphDeadline();
    while(machineClock()<end && !isHalted()) {
        // Reset is driven by the independently powered PMU. Never reset
        // that MCU or the device graph in response to its host reset pin.
        // The generated code is NOT dropped here. This is the CPU-only
        // wake reset of power cycling — 1 288 797 of them in one PowerBook
        // 180 boot (measured 2026-11-12) — and it changes no byte of RAM.
        // What it does change is the translation (TC cleared, overlay
        // back), and neither moves the map generation (pomJitMmuGen).
        // Moira::reset() runs MMU::reset(), which resets both units, so the
        // 68040 unit's epoch moves on this 68030 too: pomJitCovers() refuses
        // the engine's code window and the next block re-arms it under the
        // new translation. The overlay goes through mapChanged(), the write
        // guard's map flag, so the engine drops every block before the next
        // one runs. After a reset without the overlay a block keeps its
        // generation and is not re-proved against its (logical, physical,
        // length) triple; `threaded` runs each of its instructions through
        // execute() behind the pc and window guards, so that costs nothing
        // but a trace whose shape may be stale. hardReset() still flushes.
        if(mem_.consumeReset()) reset();
        const auto chunk=std::min<moira::i64>(end-machineClock(),256);
        if(mem_.cpuHeld()) stall(int(chunk));
        else {
            const auto target=clock+chunk*boost_;
            if(jit_.enabled()) jit_.executeUntil(target);else executeUntil(target);
        }
        flushTicks();
    }
}
void Pb030Cpu::stall(int cycles) {
    if(cycles>0) { clock+=moira::i64(cycles)*boost_;flushTicks(); }
}
void Pb030Cpu::catchUp() {
    // The devices' next event. An access to one ticks them up to its cycle.
    if(clock>=periphDeadline_) flushTicks();
}
void Pb030Cpu::flushTicks() {
    const auto delta=clock-lastPeriphClock_;
    if(delta<=0) return;
    lastPeriphClock_=clock;remainder_+=delta;
    const int machine=int(remainder_/boost_);remainder_-=moira::i64(machine)*boost_;
    if(machine) mem_.tick(machine);
    const int want=floppyGate_ && mem_.floppyStreaming()?1:nominalBoost_;
    if(want!=boost_) {
        machineBase_+=(clock-clockBase_)/boost_;clockBase_=clock;
        remainder_=remainder_*want/boost_;boost_=want;
    }
    schedulePeriphDeadline();
}

// Like the LC II, this ROM tests the external FPU's response register
// using MOVES/SFC=7. An empty socket must fault in CPU space, not expose RAM.
void Pb030Cpu::checkCoprocessorBus(moira::u32 a) const {
    if((a&0xffffe000u)==0x22000u && getFPUModel()==MoiraFpu::NONE && readFC()==7)
        const_cast<Pb030Cpu*>(this)->extBusError();
}
moira::u8 Pb030Cpu::read8(moira::u32 a) const {pomBusAddr=a;checkCoprocessorBus(a);return mem_.read8(a);}
moira::u16 Pb030Cpu::read16(moira::u32 a) const {pomBusAddr=a;checkCoprocessorBus(a);return mem_.read16(a);}
void Pb030Cpu::write8(moira::u32 a,moira::u8 v) const {pomBusAddr=a;checkCoprocessorBus(a);mem_.write8(a,v);}
void Pb030Cpu::write16(moira::u32 a,moira::u16 v) const {pomBusAddr=a;checkCoprocessorBus(a);mem_.write16(a,v);}
