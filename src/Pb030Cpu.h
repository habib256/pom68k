// POM68K — 68030 on the Jaws PowerBook board (GPLv3).
#pragma once
#include "MoiraCpu.h"
#include "Pb030Memory.h"
#include <algorithm>

class Pb030Cpu:public pom68k::MoiraCpu<Pb030Cpu,Pb030Memory> {
public:
    Pb030Cpu(Pb030Memory& mem,const jit::ResolvedConfig& jitConfig,
             const pom68k::CoreCpuConfig& cpuConfig,bool fpu=false);
    void hardReset();
    void runCycles(moira::i64 cycles);
    void stall(int cycles);
    void flushTicks();
    // At the board's next event, from the last flush, where the devices stand
    void schedulePeriphDeadline() {
        periphDeadline_=lastPeriphClock_+
            std::max<moira::i64>(1,moira::i64(mem_.cyclesToNextEvent())*boost_-remainder_);
    }
    void setEngine(int e) { jit_.setEnabled(e!=0);pomJitDisarm(); }
    moira::i64 machineClock() const { return machineBase_+(clock-clockBase_)/boost_; }
    template<class Ar> void visit(Ar& ar) {
        visitCpuCommon(ar);ar(lastPeriphClock_,remainder_,machineBase_,clockBase_,boost_);
        if constexpr(Ar::loading) { schedulePeriphDeadline();jit_.flushAll(); }
    }
private:
    friend pom68k::MoiraCpu<Pb030Cpu,Pb030Memory>;
    int nominalBoost_=4,boost_=4;
    // POM68K_JIT_030_CACR_FLUSH: -1 = board default (retired here), 0/1 =
    // forced, as on the other 68030 wrappers.
    int cacrFlushPolicy_=-1;
    bool floppyGate_=true;
    moira::i64 remainder_=0,machineBase_=0,clockBase_=0;
    // Derived from the devices: not saved.
    moira::i64 periphDeadline_=0;
    void catchUp();
    void didChangeCACR(moira::u32 value) override;
    void checkCoprocessorBus(moira::u32 a) const;
    moira::u8 read8(moira::u32 a) const override;
    moira::u16 read16(moira::u32 a) const override;
    void write8(moira::u32 a,moira::u8 v) const override;
    void write16(moira::u32 a,moira::u16 v) const override;
};
