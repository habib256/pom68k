// POM68K — PowerBook 140/170 memory and peripheral graph (GPLv3).
#include "Pb030Memory.h"
#include "ViaEClock.h"
#include "Pb030Cpu.h"
#include <algorithm>

Pb030Memory::Pb030Memory(const pom68k::CoreConfig& config,uint32_t ram,int64_t hz,bool niagra,int colorHeight)
    :ram_(ram,0),rom_(kRomSize,0xff),vram_(niagra?0x20000:kVramSize,0),
     extVram_(niagra?0x80000:0,0),niagra_(niagra),colorHeight_(colorHeight),cpuHz_(hz),pmu_(hz),asc_(hz) {
    via_.configureTrace(config.peripherals.adbLleTrace);
    rtc_.configure(config.peripherals.appleTalkPram,config.peripherals.rtcTrace);
    rtc_.factoryDefaults();
    scc_.configureTrace(config.peripherals.sccTrace);
    drive_.configureFluxJitter(config.storage.fluxJitterPercent);
    lle_=config.firmware.registry;
    pom68k::configureScsiBus(scsi_,disks_,dayna_,config);
    pmu_.onResetRelease=[this](){resetPending_=resetOverlayPending_=true;};
    pmu_.onInterruptPin=[this](bool high){via_.extCb1Int(high);};
    pmu_.adbLine().configure(config.peripherals.adbKeyboardHandlerId,config.peripherals.adbLleTrace);
    pvia_.onPortBRead=[this](){return uint8_t((pmu_.ack()?2:0)|(pmu_.request()?4:0));};
    pvia_.onPortB=[this](uint8_t v){pmu_.setRequest((v&4)!=0);};
    pvia_.onConfigRead=[this](){return pmu_.data();};
    pvia_.onPortA=[this](uint8_t v){pmu_.setData(v);};
    asc_.onIrq=[this](bool high){pvia_.ascIrq(high);updateIrq();};
    if(colorHeight_) color_.configure(colorHeight_);
    reset();
}
bool Pb030Memory::loadRom(const std::vector<uint8_t>& rom) {
    if(rom.size()!=kRomSize) return false;
    rom_=rom;return true;
}
bool Pb030Memory::attachScsi(const std::string& path,bool writeBack,int id) {
    if(id<0 || id>6 || !disks_[id].open(path,writeBack)) return false;
    scsi_.attach(&disks_[id],id);return true;
}
void Pb030Memory::reset() {
    overlay_=true;resetPending_=resetOverlayPending_=false;events_.forgetAll();
    viaAcc_=tickAcc_=c15Acc_=secAcc_=0;niagraVideo_.reset();color_.reset();externalVideo_.reset();
    via_.reset();via_.setInA(0x93);via_.setInB(8|rtc_.dataBit());
    pvia_.reset();rtc_.reset();asc_.reset();scsi_.reset();scc_.reset();
    scc_.setClocks(cpuHz_,7833600);scc_.setAbortIdle(true);
    swim_.reset();swim_.attachDrive(&drive_,nullptr);swim_.configureSuperDrive(true);
    drive_.setSpinClockHz(15667200);
    pmu_.reset();mapChanged();updateIrq();
}
void Pb030Memory::busError() const {
    if(cpu_) cpu_->extBusError();
    throw moira::BusError(0u);
}
int Pb030Memory::iplLevel() const {
    if(scc_.irqAsserted()) return 4;
    if(pvia_.irqAsserted() || externalVideo_.irq()) return 2;
    return via_.irqAsserted()?1:0;
}
void Pb030Memory::updateIrq() { if(cpu_) cpu_->updateIpl(); }
void Pb030Memory::mapChanged() {
    if(guard_) guard_->invalidate();
    if(cpu_) { cpu_->pomJitDtlbFlush();cpu_->closeFetchWindow(); }
}
void Pb030Memory::viaSync() {
    if(!cpu_) return;
    const auto now=cpu_->machineClock();
    const auto end=via_eclock::syncTarget(now, cpuHz_, kViaHz);
    if(end>now) cpu_->stall(int(end-now));
}
Pb030Memory::Rearm::~Rearm() {
    m.events_.forgetAll();
    if(m.cpu_) m.cpu_->schedulePeriphDeadline();
}
uint8_t Pb030Memory::viaAccess(uint32_t a,bool write,uint8_t v) {
    const Rearm rearm{*this};
    viaSync();                               // to the access's own E edge
    if(cpu_) cpu_->flushTicks();
    const int reg=(a>>9)&15;
    if(write) {
        via_.write(reg,v);
        swim_.setSel((via_.portA()&0x20)!=0);
        rtc_.setLines(!(via_.portB()&4),(via_.portB()&2)!=0,(via_.portB()&1)!=0);
    } else via_.setInB(uint8_t(8|rtc_.dataBit()));
    const uint8_t value=write?0:via_.read(reg);
    updateIrq();return value;
}
void Pb030Memory::scsiLines() {
    pvia_.scsiDrq(scsi_.drqActive());pvia_.scsiIrq(scsi_.irqAsserted());updateIrq();
}
uint8_t Pb030Memory::dmaRead() {
    if(!scsi_.drqActive()) busError();
    const auto value=scsi_.dmaRead();scsiLines();return value;
}
void Pb030Memory::dmaWrite(uint8_t v) {
    if(!scsi_.drqActive()) busError();
    scsi_.dmaWrite(v);scsiLines();
}
const uint8_t* Pb030Memory::codeSpan(uint32_t a,uint32_t& len) const {
    len=0;if(overlay_) return nullptr;
    if(a<ram_.size()) {len=uint32_t(ram_.size()-a);return ram_.data()+a;}
    if(a>=0x40000000 && a<0x50000000) {
        const auto offset=a&(kRomSize-1);len=kRomSize-offset;return rom_.data()+offset;
    }
    return nullptr;
}
uint8_t* Pb030Memory::dataSpan(uint32_t a,uint32_t& len,bool write) {
    // The panel's framebuffer: plain bytes (read8, write8). Not the 165c's.
    if(!colorHeight_ && (niagra_ ? a>=0x60000000 && a<0x70000000 : a>=0xfee00000 && a<0xfee10000)) {
        const uint32_t o=a&uint32_t(vram_.size()-1);
        len=uint32_t(vram_.size())-o;return vram_.data()+o;
    }
    if(!write) return const_cast<uint8_t*>(codeSpan(a,len));
    len=0;if(overlay_ || a>=ram_.size()) return nullptr;
    len=uint32_t(ram_.size()-a);return ram_.data()+a;
}
uint8_t Pb030Memory::peek8(uint32_t a) const {
    if(niagra_ && a>=0xfee00000 && a<0xff000000) a-=0xe00000;
    if(a<0x40000000) {
        if(overlay_ && a<kRomSize) return rom_[a];
        return a<ram_.size()?ram_[a]:0xff;
    }
    if(a<0x50000000) return rom_[a&(kRomSize-1)];
    if(colorHeight_) {
        if(a>=0xfc000000 && a<0xfc400000) return color_.memoryRead(a&0x7ffff);
        if(a>=0xfcff8000 && a<0xfd000000) return color_.romRead(a);
    }
    if(niagra_) {
        if(a>=0x60000000 && a<0x70000000) return vram_[a&0x1ffff];
        if(a>=0xfe000000 && a<0xfe000100) return externalVideo_.slotRead(a);
        if(a>=0xfe00e000 && a<0xfe00e004) return 0;
        if(a>=0xfe100000 && a<0xfe180000) return externalVideo_.memoryRead(extVram_,a);
        if(a>=0xfe0fe000 && a<0xfe0fe100) return externalVideo_.peek(a);
    } else if(a>=0xfee00000 && a<0xfee10000) return vram_[a&(kVramSize-1)];
    return 0;
}
uint8_t Pb030Memory::read8(uint32_t a) {
    if(niagra_ && a>=0xfee00000 && a<0xff000000) a-=0xe00000;
    if(a<0x40000000) return peek8(a);
    if(a<0x50000000) {
        if(overlay_) { overlay_=false;mapChanged(); }
        return rom_[a&(kRomSize-1)];
    }
    if(colorHeight_) {
        if(a>=0xfc000000 && a<0xfc400000) return color_.memoryRead(a&0x7ffff);
        if(a>=0xfcff8000 && a<0xfd000000) return color_.romRead(a);
    }
    if(niagra_) {
        if(a>=0x60000000 && a<0x70000000) return vram_[a&0x1ffff];
        if(a>=0xfe000000 && a<0xfe000100) {if(cpu_) cpu_->flushTicks();return externalVideo_.slotRead(a);}
        if(a>=0xfe00e000 && a<0xfe00e004) return externalVideo_.dacRead(a);
        if(a>=0xfe100000 && a<0xfe180000) return externalVideo_.memoryRead(extVram_,a);
        if(a>=0xfe0fe000 && a<0xfe0fe100) {if(cpu_) cpu_->flushTicks();return externalVideo_.read(a);}
    } else if(a>=0xfee00000 && a<0xfee10000) return vram_[a&(kVramSize-1)];
    if(colorHeight_) {
        if(a>=0xfc4003b0 && a<=0xfc4003df) {if(cpu_) cpu_->flushTicks();return color_.ioRead(uint16_t(a));}
        if(a>=0xfc800000 && a<0xfc800004) return color_.controlRead(a);
    }
    if(a<0x52000000 && (!niagra_ || (a&0xfff00000)==0x50f00000)) return ioRead(a&0xfffff);
    return 0;
}
void Pb030Memory::write8(uint32_t a,uint8_t v) {
    if(niagra_ && a>=0xfee00000 && a<0xff000000) a-=0xe00000;
    if(a<0x40000000) {
        if(a<ram_.size() && !(overlay_ && a<kRomSize)) {
            if(guard_) guard_->note(a,1);
            ram_[a]=v;
        }
        return;
    }
    if(a<0x50000000) return;
    if(colorHeight_) {
        if(a>=0xfc000000 && a<0xfc400000) {color_.memoryWrite(a&0x7ffff,v);return;}
        if(a>=0xfc4003b0 && a<=0xfc4003df) {if(cpu_) cpu_->flushTicks();color_.ioWrite(uint16_t(a),v);return;}
        if((a&0xffffcfff)==0xfc4046e8) {color_.modeSetup(v);return;}
        if(a>=0xfc800000 && a<0xfc800004) {color_.controlWrite(a,v);return;}
    }
    if(niagra_) {
        if(a>=0x60000000 && a<0x70000000) {vram_[a&0x1ffff]=v;return;}
        if(a>=0xfe000000 && a<0xfe000100) {externalVideo_.slotWrite(a,v);updateIrq();return;}
        if(a>=0xfe00e000 && a<0xfe00e004) {externalVideo_.dacWrite(a,v);return;}
        if(a>=0xfe100000 && a<0xfe180000) {externalVideo_.memoryWrite(extVram_,a,v);return;}
        if(a>=0xfe0fe000 && a<0xfe0fe100) {externalVideo_.write(a,v);updateIrq();return;}
    } else if(a>=0xfee00000 && a<0xfee10000) {vram_[a&(kVramSize-1)]=v;return;}
    if(a<0x52000000 && (!niagra_ || (a&0xfff00000)==0x50f00000)) ioWrite(a&0xfffff,v);
}
uint16_t Pb030Memory::read16(uint32_t a) {
    if(a>=0x50000000 && a<0x52000000 && (!niagra_ || (a&0xfff00000)==0x50f00000)) {
        const auto low=a&0xfffff;
        if(low<0x2000) {const uint16_t v=viaAccess(low,false);return uint16_t(v*0x101);}
        if(low>=0x4000 && low<0x6000) {const uint16_t v=ioRead(low);return uint16_t(v*0x101);}
        if((low>=0x10000 && low<0x12000) || (low>=0x16000 && low<0x18000))
            return uint16_t(ioRead(low))<<8;
    }
    const uint16_t hi=read8(a);return uint16_t((hi<<8)|read8(a+1));
}
void Pb030Memory::write16(uint32_t a,uint16_t v) {
    if(a>=0x50000000 && a<0x52000000 && (!niagra_ || (a&0xfff00000)==0x50f00000)) {
        const auto low=a&0xfffff;
        if(low<0x2000) {viaAccess(low,true,uint8_t(v));viaAccess(low,true,uint8_t(v>>8));return;}
        if((low>=0x4000 && low<0x6000) || (low>=0x10000 && low<0x12000) ||
           (low>=0x16000 && low<0x18000)) {ioWrite(low,uint8_t(v>>8));return;}
    }
    write8(a,uint8_t(v>>8));write8(a+1,uint8_t(v));
}
uint8_t Pb030Memory::ioRead(uint32_t a) {
    if(a<0x2000) return viaAccess(a,false);
    if(a>=0x10000 && a<0x12000) {            // the 53C80 has no time of its own
        if(a&1) return 0;
        const int reg=(a>>4)&7;
        if(reg==6 && (a&0xfff)>=0x260) return dmaRead();
        const auto v=scsi_.read(reg);scsiLines();return v;
    }
    if(a<0x4000) viaSync();
    if(cpu_) cpu_->flushTicks();
    if(a>=0x14000 && a<0x16000) return asc_.read(a-0x14000);
    const Rearm rearm{*this};
    if(a<0x4000) {auto v=pvia_.read(a-0x2000);
        if(((a>>9)&15)==13 && externalVideo_.irq()) v|=0x82;
        updateIrq();return v;}
    if(a<0x6000) {
        const int ch=(a>>1)&1;
        const auto v=(a&4)?scc_.readData(ch):scc_.readCtl(ch);updateIrq();return v;
    }
    if(a<0x8000 || (a>=0x12060 && a<0x12064)) return dmaRead();
    if(a>=0x16000 && a<0x18000) {
        if(a&1) return 0;
        if(cpu_) cpu_->stall(5);
        return swim_.read((a>>9)&15);
    }
    if(niagra_ && a>=0x20000 && a<0x22000) {if(colorHeight_) busError();return niagraVideo_.gscRead(a-0x20000);}
    if(a>=0x24000 && a<0x28000) busError();
    if(a>=0x80000 && a<0xc0000) {
        if(niagra_) return niagraVideo_.controlRead(a,cpuHz_);
        if(((a-0x80000)>>12)==0x34 && !(a&3)) return cpuHz_==25000000?1:0;
    }
    return 0;
}
void Pb030Memory::ioWrite(uint32_t a,uint8_t v) {
    if(a<0x2000) {viaAccess(a,true,v);return;}
    if(a<0x4000) viaSync();
    if(cpu_) cpu_->flushTicks();
    const Rearm rearm{*this};
    if(a<0x4000) {pvia_.write(a-0x2000,v);updateIrq();return;}
    if(a<0x6000) {
        const int ch=(a>>1)&1;
        if(a&4) scc_.writeData(ch,v);else scc_.writeCtl(ch,v);updateIrq();return;
    }
    if(a<0x8000 || (a>=0x12060 && a<0x12064)) {dmaWrite(v);return;}
    if(a>=0x10000 && a<0x12000) {
        if(a&1) return;
        const int reg=(a>>4)&7;
        if(reg==0 && (a&0xfff)>=0x200) {dmaWrite(v);return;}
        scsi_.write(reg,v);scsiLines();return;
    }
    if(a>=0x14000 && a<0x16000) {asc_.write(a-0x14000,v);if(niagra_) niagraVideo_.soundWritten();return;}
    if(a>=0x16000 && a<0x18000) {
        if(a&1) return;
        if(cpu_) cpu_->stall(5);
        swim_.write((a>>9)&15,v);return;
    }
    if(niagra_ && a>=0x20000 && a<0x22000) {niagraVideo_.gscWrite(a-0x20000,v);return;}
    if(niagra_ && a>=0x80000 && a<0xc0000) niagraVideo_.controlWrite(a,v);
    if(a>=0x80000 && a<0xc0000 && ((a-0x80000)>>12)==0x20) {
        // CPU-only wake reset preserves the RAM reset vectors (MAME jaws_w).
        resetPending_=true;
    }
}
// The nearest of the devices' own events, each in the arithmetic tick()
// advances it with. Not here: the 53C80 and the drives have none but through
// an access, and the color panel's beam raises nothing.
int Pb030Memory::cyclesToNextEvent() const {
    using Events=pom68k::EventBounds;
    int best=pmu_.cyclesToNextEvent();
    events_.take(Events::Via,best,[&]{return Events::cyclesFor(via_.cyclesToNextEvent(),viaAcc_,kViaHz,cpuHz_);});
    events_.take(Events::Ca1,best,[&]{return (cpuHz_*20-tickAcc_+1202)/1203;});
    if(externalVideo_.connected()) events_.take(Events::Vbl,best,[&]{return externalVideo_.cyclesToBlank(cpuHz_);});
    events_.take(Events::Second,best,[&]{return cpuHz_-secAcc_;});
    events_.take(Events::Asc,best,[&]{return int64_t(asc_.cyclesToNextEvent());});
    if(const auto n=Events::cyclesFor(swim_.cyclesToNextEvent(),c15Acc_,15667200,cpuHz_);n<best) best=int(n);
    events_.take(Events::Scc,best,[&]{
        const int n=scc_.cyclesToNextEvent();
        return n==Events::kNone?Events::kNever:int64_t(n);
    });
    return std::max(best,1);
}
void Pb030Memory::tick(int cycles) {
    events_.advance(cycles);
    externalVideo_.tick(cycles,cpuHz_);
    if(colorHeight_) color_.tick(cycles,cpuHz_);
    cdPump_.advance(disks_,cycles,cpuHz_);
    viaAcc_+=int64_t(cycles)*kViaHz;
    const int via=int(viaAcc_/cpuHz_);viaAcc_-=int64_t(via)*cpuHz_;
    if(via) via_.tick(via);
    tickAcc_+=int64_t(cycles)*1203;
    while(tickAcc_>=cpuHz_*20) {tickAcc_-=cpuHz_*20;via_.raiseCa1();pmu_.vblank();}
    secAcc_+=cycles;
    while(secAcc_>=cpuHz_) {secAcc_-=cpuHz_;rtc_.tickSecond();via_.raiseCa2();}
    c15Acc_+=int64_t(cycles)*15667200;
    const int c15=int(c15Acc_/cpuHz_);c15Acc_-=int64_t(c15)*cpuHz_;
    if(c15) {swim_.tick(c15);drive_.tick(c15);}
    asc_.tick(cycles);scc_.tick(cycles);pmu_.tick(cycles);updateIrq();
}
void Pb030Memory::decode(std::vector<uint32_t>& frame) const {
    if(colorHeight_) {color_.decode(pmu_.displayBlank(),frame);return;}
    if(niagra_) {niagraVideo_.decode(vram_,pmu_.displayBlank(),frame);return;}
    frame.resize(640*400);
    if(pmu_.displayBlank()) {std::fill(frame.begin(),frame.end(),0);return;}
    for(unsigned p=0;p<640*400;++p)
        frame[p]=(vram_[p>>3]&(0x80>>(p&7)))?0:0xffffff;
}
