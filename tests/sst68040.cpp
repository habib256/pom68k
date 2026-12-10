// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// SST040 replay harness — the error signal of the Phase-3 improve loop
// (TODO.md § Phase 3, Q2). Replays WinUAE-solo 68040 vectors produced by
// oracle/fuzz/fuzz040.py against Moira (Model::M68LC040 — the LC 475 /
// Quadra 605 CPU: integer + 040 MMU, no FPU) on the same flat 16 MB bus
// as tests/sst68040.cpp. Differences vs the 030 harness:
//
//   * SST040 format (oracle/fuzz/sst040.py) = SST030 + the eight 040 MMU
//     registers (urp040 srp040 tc040 itt0 itt1 dtt0 dtt1 mmusr040); the
//     030-only keys (crp/srp/tc/tt0/tt1/mmusr) stay 0 on an 040 run and
//     are still compared (an 040 must never touch them).
//   * cycles are ADVISORY (functional accuracy is the LC II target):
//     compared only with --cycles.
//   * MMU registers are loaded and compared (O4). Since the bus-translation
//     slice (O4 slice 3) vectors with address translation enabled (initial
//     tc bit 31 = E) replay first-class — TT/ATC/table walks, U/M updates
//     and $A/$B bus-fault frames included. --skip-translation restores the
//     old skip for debugging.
//   * O5: FPU state. Vectors carrying "fp0".."fp7" (each a list of exactly
//     3 u32 words: [0]=(sign|15-bit exp)<<16, [1]=mantissa 63..32,
//     [2]=mantissa 31..0 — CONTRACT with oracle/fuzz, fixed) plus scalars
//     "fpcr"/"fpsr"/"fpiar" replay with a 68882 attached (the LC II PDS
//     FPU); vectors without the keys replay exactly as before, FPU
//     detached => F2xx opcodes take the F-line trap.
//
// Usage: sst68040 <dir> [--max N] [--only NAME,..] [--skip NAME,..]
//                 [--cycles] [--skip-translation] [--fpu] [--verbose] [--dump]
//                 [--examples K]
// Exit 0 = all matched / no data (soft skip); 1 = mismatch; 2 = usage.
// --floors FILE judges a whole-corpus run against per-file agreement floors
// instead (tests/SstFloors.h); --write-floors FILE rewrites them from a run.

#include "MoiraCompat.h"
#include "SstFloors.h"
#include "SstKnown.h"
#if SST_JIT
#include "SstJitLockstep.h"
#endif

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct RamCell { uint32_t addr; uint8_t val; };

bool gDump = false;

struct CpuState {
    uint32_t d[8] = {}, a[8] = {};
    uint32_t usp = 0, isp = 0, msp = 0, pc = 0;
    uint16_t sr = 0;
    uint32_t vbr = 0, sfc = 0, dfc = 0, cacr = 0, caar = 0;
    uint64_t crp = 0, srp = 0;
    uint32_t tc = 0, tt0 = 0, tt1 = 0;
    uint16_t mmusr = 0;
    uint32_t urp040 = 0, srp040 = 0, tc040 = 0;
    uint32_t itt0 = 0, itt1 = 0, dtt0 = 0, dtt1 = 0, mmusr040 = 0;
    uint8_t  stopped = 0;
    // O5: 68882 state; hasFp is set as soon as one FP key appears
    uint32_t fp[8][3] = {};
    uint32_t fpcr = 0, fpsr = 0, fpiar = 0;
    bool hasFp = false;
    std::vector<RamCell> ram;

    // Translation-enabled vectors (040 TC.E = bit 15); the predicate only
    // serves the --skip-translation debugging flag.
    bool needsTranslation() const { return (tc040 >> 15) & 1; }
};

struct Vector {
    std::string name;
    CpuState initial, fin;
    long length = -1;
    long steps = 1;             // instructions to run (fuzz040.py --steps)
};

// ── Flat 16 MB test bus (no Mac hardware, no contention) ─────────────────
class TestCpu : public MoiraCompat {
public:
    TestCpu() : mem(1 << 24, 0) { setModel(moira::CPUModel::M68LC040); }
    std::vector<uint8_t> mem;

    // Every byte a vector set or wrote, so that the next one starts from the
    // zeroed memory the oracle gives each of its own. Until 2026-11-07 the
    // bus was never cleared: a vector reading a byte outside its initial
    // list saw whatever an earlier vector had left there (first seen on an
    // FMOVEM from the stack, which read a previous vector's exception frame).
    std::vector<uint32_t> dirty;
    void clearDirty() {
        for (uint32_t a : dirty) mem[a] = 0;
        dirty.clear();
    }
#if SST_JIT
    // The JIT's write guard: every store the core makes goes through
    // write8, so translated code over a written byte is invalidated.
    jit::CodeGuard* guard = nullptr;
#endif

    // Traced vectors (runVector): exceptions taken, and the trace exception
    // execute() has staged for its next call.
    unsigned long exceptions = 0;
    // Dirk's core restarts a faulted instruction rather than resuming it
    // after RTE, so a staged trace is always taken by the next execute().
    bool traceStaged() const { return (flags & moira::State::TRACE_EXC) != 0; }
    void dropStagedTrace() { flags &= ~moira::State::TRACE_EXC; }

private:
    void willExecute(moira::M68kException, moira::u16) override { exceptions++; }
    moira::u8  read8(moira::u32 a) const override { return mem[a & 0xFFFFFF]; }
    moira::u16 read16(moira::u32 a) const override {
        return moira::u16((mem[a & 0xFFFFFF] << 8) | mem[(a + 1) & 0xFFFFFF]);
    }
    void write8(moira::u32 a, moira::u8 v) const override {
        auto& self = *const_cast<TestCpu*>(this);
#if SST_JIT
        if (self.guard) self.guard->note(a & 0xFFFFFF, 1);
#endif
        self.mem[a & 0xFFFFFF] = v;
        self.dirty.push_back(a & 0xFFFFFF);
    }
    void write16(moira::u32 a, moira::u16 v) const override {
        write8(a, moira::u8(v >> 8)); write8(a + 1, moira::u8(v));
    }
#if SST_JIT
    // Queue patch 20's delegate. Only the translated side opens the window
    // (main: setFetchWindow on pair.nat), as the Macintosh wrappers do under
    // both engines; the reference keeps fetching over the bus, so every
    // vector also compares a windowed fetch with a bus fetch. Without it
    // the direct040 backend reads no instruction word and declines every
    // instruction (CHANGELOG 2026-12-10 (fifth)).
    const moira::u8* fetchSpan(moira::u32 phys, moira::u32& len) const override {
        len = 0;
        if (phys >= (1u << 24)) return nullptr;
        len = (1u << 24) - phys;
        return mem.data() + phys;
    }
#endif
};

// ── JSON scanner (same conventions as sst68000.cpp — decimal only) ───────
inline void skipWs(const char*& p) { while (*p==' '||*p=='\t'||*p=='\n'||*p=='\r') ++p; }
inline bool eat(const char*& p, char c) { skipWs(p); if (*p==c) { ++p; return true; } return false; }
// Accepts an optional '-' (the fuzzer emits "length":-1 when the oracle
// could not step); negative values two's-complement into the uint64.
inline uint64_t parseUint(const char*& p) { skipWs(p); bool neg=false; if (*p=='-'){neg=true;++p;} uint64_t v=0; while (*p>='0'&&*p<='9'){v=v*10u+uint64_t(*p-'0');++p;} return neg?~v+1u:v; }
inline void skipString(const char*& p) { skipWs(p); if (*p!='"') return; ++p; while (*p&&*p!='"') ++p; if (*p=='"') ++p; }

void skipValue(const char*& p) {
    skipWs(p);
    if (*p=='"') { skipString(p); return; }
    if (*p=='['||*p=='{') {
        const char open=*p, close=(open=='[')?']':'}'; int depth=0;
        while (*p) { if (*p=='"'){skipString(p);continue;} if (*p==open)++depth; else if (*p==close){if(--depth==0){++p;return;}} ++p; }
        return;
    }
    while (*p&&*p!=','&&*p!='}'&&*p!=']') ++p;
}

void parseRam(const char*& p, std::vector<RamCell>& out) {
    out.clear(); eat(p,'['); skipWs(p);
    if (*p==']'){++p;return;}
    while (true) {
        eat(p,'['); const uint32_t a=uint32_t(parseUint(p)); eat(p,','); const uint32_t v=uint32_t(parseUint(p)); eat(p,']');
        out.push_back({a, uint8_t(v)});
        skipWs(p);
        if (*p==','){++p;continue;} if (*p==']'){++p;break;} break;
    }
}

// O5: "fpN": [w0, w1, w2] — exactly 3 u32 words (see the format contract
// in the header comment)
void parseFpReg(const char*& p, uint32_t w[3]) {
    eat(p,'[');
    for (int i = 0; i < 3; i++) {
        w[i] = uint32_t(parseUint(p));
        skipWs(p);
        if (*p==',') ++p;
    }
    skipWs(p);
    if (*p==']') ++p;
}

void parseState(const char*& p, CpuState& st) {
    eat(p,'{');
    while (true) {
        skipWs(p);
        if (*p=='}'){++p;break;}
        if (*p=='"') {
            ++p; const char* k=p; while (*p&&*p!='"') ++p; const size_t kl=size_t(p-k);
            if (*p=='"') ++p;
            eat(p,':');
            auto key = [&](const char* s){ return kl==std::strlen(s) && !std::strncmp(k,s,kl); };
            if      (kl==2 && k[0]=='d' && k[1]>='0'&&k[1]<='7') st.d[k[1]-'0'] = uint32_t(parseUint(p));
            else if (kl==2 && k[0]=='a' && k[1]>='0'&&k[1]<='7') st.a[k[1]-'0'] = uint32_t(parseUint(p));
            else if (key("usp"))     st.usp   = uint32_t(parseUint(p));
            else if (key("isp"))     st.isp   = uint32_t(parseUint(p));
            else if (key("msp"))     st.msp   = uint32_t(parseUint(p));
            else if (key("sr"))      st.sr    = uint16_t(parseUint(p));
            else if (key("pc"))      st.pc    = uint32_t(parseUint(p));
            else if (key("vbr"))     st.vbr   = uint32_t(parseUint(p));
            else if (key("sfc"))     st.sfc   = uint32_t(parseUint(p));
            else if (key("dfc"))     st.dfc   = uint32_t(parseUint(p));
            else if (key("cacr"))    st.cacr  = uint32_t(parseUint(p));
            else if (key("caar"))    st.caar  = uint32_t(parseUint(p));
            else if (key("crp"))     st.crp   = parseUint(p);
            else if (key("srp"))     st.srp   = parseUint(p);
            else if (key("tc"))      st.tc    = uint32_t(parseUint(p));
            else if (key("tt0"))     st.tt0   = uint32_t(parseUint(p));
            else if (key("tt1"))     st.tt1   = uint32_t(parseUint(p));
            else if (key("mmusr"))   st.mmusr = uint16_t(parseUint(p));
            else if (key("urp040"))  st.urp040 = uint32_t(parseUint(p));
            else if (key("srp040"))  st.srp040 = uint32_t(parseUint(p));
            else if (key("tc040"))   st.tc040 = uint32_t(parseUint(p));
            else if (key("itt0"))    st.itt0 = uint32_t(parseUint(p));
            else if (key("itt1"))    st.itt1 = uint32_t(parseUint(p));
            else if (key("dtt0"))    st.dtt0 = uint32_t(parseUint(p));
            else if (key("dtt1"))    st.dtt1 = uint32_t(parseUint(p));
            else if (key("mmusr040")) st.mmusr040 = uint32_t(parseUint(p));
            else if (key("stopped")) st.stopped = uint8_t(parseUint(p));
            else if (kl==3 && k[0]=='f' && k[1]=='p' && k[2]>='0'&&k[2]<='7') { parseFpReg(p, st.fp[k[2]-'0']); st.hasFp = true; }
            else if (key("fpcr"))    { st.fpcr  = uint32_t(parseUint(p)); st.hasFp = true; }
            else if (key("fpsr"))    { st.fpsr  = uint32_t(parseUint(p)); st.hasFp = true; }
            else if (key("fpiar"))   { st.fpiar = uint32_t(parseUint(p)); st.hasFp = true; }
            else if (key("ram"))     parseRam(p, st.ram);
            else skipValue(p);
        }
        skipWs(p);
        if (*p==','){++p;continue;} if (*p=='}'){++p;break;}
    }
}

bool parseVector(const char*& p, Vector& v) {
    skipWs(p); if (*p!='{') return false; ++p;
    v.name.clear(); v.length=-1; v.steps=1;
    while (true) {
        skipWs(p);
        if (*p=='}'){++p;break;}
        if (*p=='"') {
            ++p; const char* k=p; while (*p&&*p!='"') ++p; const size_t kl=size_t(p-k); const char* key=k;
            if (*p=='"') ++p;
            eat(p,':');
            if (kl==4 && !std::strncmp(key,"name",4)) { skipWs(p); if (*p=='"'){++p;const char* s=p;while(*p&&*p!='"')++p;v.name.assign(s,size_t(p-s));if(*p=='"')++p;} }
            else if (kl==7 && !std::strncmp(key,"initial",7)) parseState(p, v.initial);
            else if (kl==5 && !std::strncmp(key,"final",5))   parseState(p, v.fin);
            else if (kl==6 && !std::strncmp(key,"length",6))  v.length = long(parseUint(p));
            else if (kl==5 && !std::strncmp(key,"steps",5))   v.steps = long(parseUint(p));
            else skipValue(p);
        }
        skipWs(p);
        if (*p==','){++p;continue;} if (*p=='}'){++p;break;}
    }
    return true;
}

void loadState(TestCpu& cpu, const CpuState& s) {
    cpu.setSR(s.sr);                       // first: selects the active stack
    cpu.setISP(s.isp);
    cpu.setMSP(s.msp);
    cpu.setUSP(s.usp);
    for (int i = 0; i < 8; i++) cpu.setD(i, s.d[i]);
    for (int i = 0; i < 7; i++) cpu.setA(i, s.a[i]);
    cpu.setSP(s.a[7]);                     // a7 is authoritative for the active stack
    cpu.setPC(s.pc);
    cpu.setPC0(s.pc);
    // No prefetch in SST030: refill the pipe from RAM at pc.
    const auto r16 = [&](uint32_t a){ return uint16_t((cpu.mem[a&0xFFFFFF]<<8)|cpu.mem[(a+1)&0xFFFFFF]); };
    cpu.setIRD(r16(s.pc));
    cpu.setIRC(r16(s.pc + 2));
}

bool gFpu = false;                     // --fpu: full 68040 with its FPU
bool gStrictRam = false;               // --strict-ram: judge unlisted bytes too
bool gUnlisted = false;                // --unlisted: print every unlisted byte

void setupVector(TestCpu& cpu, const Vector& v) {
    // Q2/Q4: the default target is the 68LC040 — NO FPU. Those corpora
    // still carry the (all-zero) FP keys because the shared SST030
    // serializer emits them; they are ignored: F2xx opcodes must take the
    // format $4 "FP disabled" exception, which an attached 68882 would
    // mask. --fpu (2026-11-06) replays a corpus generated against the full
    // 68040: integrated FPU, FP registers loaded and compared.
    cpu.setFPUModel(gFpu ? MoiraFpu::M68040 : MoiraFpu::NONE);
    cpu.reset();                           // clears STOP/halt state from prior vectors
    cpu.clearDirty();
    for (const RamCell& c : v.initial.ram) {
        cpu.mem[c.addr & 0xFFFFFF] = c.val;
        cpu.dirty.push_back(c.addr & 0xFFFFFF);
    }
    loadState(cpu, v.initial);             // after RAM: prefetch refill reads it
    if (gFpu) {
        for (int i = 0; i < 8; i++) cpu.setFP(i, v.initial.fp[i]);
        cpu.setFPCR(v.initial.fpcr);
        cpu.setFPSR(v.initial.fpsr);
        cpu.setFPIAR(v.initial.fpiar);
    }
    cpu.setVBR(v.initial.vbr);
    cpu.setSFC(v.initial.sfc);
    cpu.setDFC(v.initial.dfc);
    cpu.setCACR(v.initial.cacr);
    cpu.setCAAR(v.initial.caar);
    cpu.setCRP(v.initial.crp);             // O4: MMU registers are live
    cpu.setSRP(v.initial.srp);
    cpu.setTC(v.initial.tc);
    cpu.setTT0(v.initial.tt0);
    cpu.setTT1(v.initial.tt1);
    cpu.setMMUSR(v.initial.mmusr);
    // Q2: the 040 MMU registers load RAW (reg.* direct via the setters is
    // wrong here — the oracle state carries already-masked values, but a
    // fuzzer could seed unmaskable bits; the setters replicate the MOVEC
    // masks, which is exactly what oracle_set_state applies too).
    cpu.setURP040(v.initial.urp040);
    cpu.setSRP040(v.initial.srp040);
    cpu.setTC040(v.initial.tc040);
    cpu.setITT0(v.initial.itt0);
    cpu.setITT1(v.initial.itt1);
    cpu.setDTT0(v.initial.dtt0);
    cpu.setDTT1(v.initial.dtt1);
    cpu.setMMUSR040(v.initial.mmusr040);
}

[[maybe_unused]] void scrubVector(TestCpu& cpu, const Vector& v) {
    cpu.clearDirty();
    for (const RamCell& c : v.initial.ram) cpu.mem[c.addr & 0xFFFFFF] = 0;
    for (const RamCell& c : v.fin.ram)     cpu.mem[c.addr & 0xFFFFFF] = 0;
}

[[maybe_unused]] bool runVector(TestCpu& cpu, const Vector& v, bool checkCycles, std::string& why) {
    setupVector(cpu, v);
    const moira::i64 c0 = cpu.getClock();
    // One instruction (+ its exception, if any) per step: the oracle's unit.
    // Under trace (T1 or T0 in the loaded SR) the oracle's unit differs
    // from execute()'s; see sst68030.cpp runVector for the two rules.
    const bool traced = (v.initial.sr & 0xC000) != 0;
    for (long step = 0; step < (v.steps > 0 ? v.steps : 1); ++step) {
        const unsigned long exc0 = cpu.exceptions;
        cpu.execute();
        if (traced && step == 0 && cpu.exceptions == exc0) cpu.dropStagedTrace();
        else if (cpu.traceStaged()) cpu.execute();
    }
    const long cyc = long(cpu.getClock() - c0);

    bool ok = true; char buf[256];
    auto fail = [&](const char* what, unsigned long got, unsigned long want) {
        if (ok) { std::snprintf(buf,sizeof buf,"%s got $%lX want $%lX",what,got,want); why=buf; } ok=false;
    };
    for (int i = 0; i < 8; i++) if (cpu.getD(i) != v.fin.d[i]) fail("D?", cpu.getD(i), v.fin.d[i]);
    for (int i = 0; i < 7; i++) if (cpu.getA(i) != v.fin.a[i]) fail("A?", cpu.getA(i), v.fin.a[i]);
    if (cpu.getSP()  != v.fin.a[7]) fail("A7",  cpu.getSP(),  v.fin.a[7]);
    if (cpu.getUSP() != v.fin.usp)  fail("USP", cpu.getUSP(), v.fin.usp);
    if (cpu.getISP() != v.fin.isp)  fail("ISP", cpu.getISP(), v.fin.isp);
    if (cpu.getMSP() != v.fin.msp)  fail("MSP", cpu.getMSP(), v.fin.msp);
    if (cpu.getSR()  != v.fin.sr)   fail("SR",  cpu.getSR(),  v.fin.sr);
    if (cpu.getPC0() != v.fin.pc)   fail("PC",  cpu.getPC0(), v.fin.pc);
    if (cpu.getVBR() != v.fin.vbr)  fail("VBR", cpu.getVBR(), v.fin.vbr);
    if (cpu.getSFC() != v.fin.sfc)  fail("SFC", cpu.getSFC(), v.fin.sfc);
    if (cpu.getDFC() != v.fin.dfc)  fail("DFC", cpu.getDFC(), v.fin.dfc);
    if (cpu.getCACR()!= v.fin.cacr) fail("CACR",cpu.getCACR(),v.fin.cacr);
    if (cpu.getCAAR()!= v.fin.caar) fail("CAAR",cpu.getCAAR(),v.fin.caar);
    if (cpu.getCRP() != v.fin.crp)  fail("CRP", (unsigned long)cpu.getCRP(), (unsigned long)v.fin.crp);
    if (cpu.getSRP() != v.fin.srp)  fail("SRP", (unsigned long)cpu.getSRP(), (unsigned long)v.fin.srp);
    if (cpu.getTC()  != v.fin.tc)   fail("TC",  cpu.getTC(),  v.fin.tc);
    if (cpu.getTT0() != v.fin.tt0)  fail("TT0", cpu.getTT0(), v.fin.tt0);
    if (cpu.getTT1() != v.fin.tt1)  fail("TT1", cpu.getTT1(), v.fin.tt1);
    if (cpu.getMMUSR()!=v.fin.mmusr)fail("MMUSR",cpu.getMMUSR(),v.fin.mmusr);
    if (cpu.getURP040()!=v.fin.urp040) fail("URP040",cpu.getURP040(),v.fin.urp040);
    if (cpu.getSRP040()!=v.fin.srp040) fail("SRP040",cpu.getSRP040(),v.fin.srp040);
    if (cpu.getTC040() !=v.fin.tc040)  fail("TC040", cpu.getTC040(), v.fin.tc040);
    if (cpu.getITT0()  !=v.fin.itt0)   fail("ITT0",  cpu.getITT0(),  v.fin.itt0);
    if (cpu.getITT1()  !=v.fin.itt1)   fail("ITT1",  cpu.getITT1(),  v.fin.itt1);
    if (cpu.getDTT0()  !=v.fin.dtt0)   fail("DTT0",  cpu.getDTT0(),  v.fin.dtt0);
    if (cpu.getDTT1()  !=v.fin.dtt1)   fail("DTT1",  cpu.getDTT1(),  v.fin.dtt1);
    if (cpu.getMMUSR040()!=v.fin.mmusr040) fail("MMUSR040",cpu.getMMUSR040(),v.fin.mmusr040);
    if (gFpu) {
        for (int i = 0; i < 8; i++) {
            uint32_t w[3]; cpu.getFP(i, w);
            for (int j = 0; j < 3; j++) if (w[j] != v.fin.fp[i][j]) {
                char what[16]; std::snprintf(what, sizeof what, "FP%d.%d", i, j);
                fail(what, w[j], v.fin.fp[i][j]);
            }
        }
        if (cpu.getFPCR() != v.fin.fpcr)  fail("FPCR",  cpu.getFPCR(),  v.fin.fpcr);
        if (cpu.getFPSR() != v.fin.fpsr)  fail("FPSR",  cpu.getFPSR(),  v.fin.fpsr);
        if (cpu.getFPIAR()!= v.fin.fpiar) fail("FPIAR", cpu.getFPIAR(), v.fin.fpiar);
    }
    if (checkCycles && v.length >= 0 && cyc != v.length) {
        if (ok) { std::snprintf(buf,sizeof buf,"cycles got %ld want %ld",cyc,v.length); why=buf; } ok=false;
    }
    for (const RamCell& c : v.fin.ram) {
        const uint8_t got = cpu.mem[c.addr & 0xFFFFFF];
        if (got != c.val) { if (ok){std::snprintf(buf,sizeof buf,"RAM[$%06X] got $%02X want $%02X",c.addr,got,c.val);why=buf;} ok=false; }
    }
    // The final list holds only the bytes the oracle CHANGED (fuzz
    // oracle_driver.py ram_diff: against the initial cells, zero elsewhere).
    // A byte the core wrote that the list omits must therefore still hold
    // its initial value; until 2026-11-13 such a byte was never looked at,
    // which hid a stale write-back datum in a 68040 locked-read frame.
    if (gStrictRam) {
        std::unordered_map<uint32_t, uint8_t> init;
        for (const RamCell& c : v.initial.ram) init[c.addr & 0xFFFFFF] = c.val;
        std::unordered_set<uint32_t> listed;
        for (const RamCell& c : v.fin.ram) listed.insert(c.addr & 0xFFFFFF);
        // Ruling D37 (oracle/fuzz/disputes/NOTES.md): a MOVE16 fault frame
        // ($7) carries the line address in EA ($08), WB2A ($20) and, for
        // (Ax)+,(Ay)+, the line in WB1D/PD0-PD3 ($2C-$3B); the oracle's
        // glue leaves zeros there. Those fields alone are not judged.
        const auto initByte = [&](uint32_t a) {
            const auto i = init.find(a & 0xFFFFFF); return i == init.end() ? 0 : int(i->second);
        };
        const uint32_t pc0 = v.initial.pc & 0xFFFFFF;
        const bool move16 = ((initByte(pc0) << 8 | initByte(pc0 + 1)) & 0xFFC0) == 0xF600;
        const uint32_t sp = v.fin.a[7] & 0xFFFFFF;
        const bool frame7 = (cpu.mem[(sp + 6) & 0xFFFFFF] >> 4) == 0x7;
        const auto ruledD37 = [&](uint32_t a) {
            if (!move16 || !frame7) return false;
            const uint32_t off = (a - sp) & 0xFFFFFF;
            return (off >= 0x08 && off < 0x0C) || (off >= 0x20 && off < 0x24) ||
                   (off >= 0x2C && off < 0x3C);
        };
        for (uint32_t a : cpu.dirty) {
            if (listed.count(a)) continue;
            if (ruledD37(a)) continue;
            const auto it = init.find(a);
            const uint8_t want = it == init.end() ? 0 : it->second;
            const uint8_t got = cpu.mem[a];
            if (got != want) {
                if (ok){std::snprintf(buf,sizeof buf,"RAM[$%06X] got $%02X want $%02X (unlisted)",a,got,want);why=buf;} ok=false;
                if (gUnlisted)
                    std::printf("UNLISTED %s addr=%06X off=%d got=%02X want=%02X fmt=%04X\n", v.name.c_str(), a,
                                int(a) - int(v.fin.a[7] & 0xFFFFFF), got, want,
                                unsigned(cpu.mem[(v.fin.a[7] + 6) & 0xFFFFFF] << 8 | cpu.mem[(v.fin.a[7] + 7) & 0xFFFFFF]));
            }
        }
    }
    if (!ok && gDump) {
        std::printf("      == %s\n", v.name.c_str());
        std::printf("         PC got %06X want %06X | SR got %04X want %04X | cyc got %ld want %ld\n",
                    cpu.getPC0(), v.fin.pc, cpu.getSR(), v.fin.sr, cyc, v.length);
        for (int i=0;i<8;i++) if (cpu.getD(i)!=v.fin.d[i]) std::printf("         D%d got %08X want %08X\n", i, cpu.getD(i), v.fin.d[i]);
        for (int i=0;i<8;i++) {
            const uint32_t got = (i<7) ? cpu.getA(i) : cpu.getSP();
            if (got!=v.fin.a[i]) std::printf("         A%d got %08X want %08X (init %08X)\n", i, got, v.fin.a[i], v.initial.a[i]);
        }
        // The inactive stack pointers: a faulting user-mode push shows in USP alone.
        if (cpu.getUSP()!=v.fin.usp) std::printf("         USP got %08X want %08X (init %08X)\n", cpu.getUSP(), v.fin.usp, v.initial.usp);
        if (cpu.getISP()!=v.fin.isp) std::printf("         ISP got %08X want %08X\n", cpu.getISP(), v.fin.isp);
        if (cpu.getMSP()!=v.fin.msp) std::printf("         MSP got %08X want %08X\n", cpu.getMSP(), v.fin.msp);
        for (const RamCell& c : v.fin.ram) {
            const uint8_t got = cpu.mem[c.addr & 0xFFFFFF];
            if (got != c.val) std::printf("         RAM[%06X] got %02X want %02X\n", c.addr, got, c.val);
        }
    }
    for (const RamCell& c : v.initial.ram) cpu.mem[c.addr & 0xFFFFFF] = 0;
    for (const RamCell& c : v.fin.ram)     cpu.mem[c.addr & 0xFFFFFF] = 0;
    return ok;
}

std::set<std::string> parseNameList(const char* s) {
    std::set<std::string> out;
    while (s && *s) {
        while (*s==','||*s==' ') ++s;
        const char* b=s; while (*s&&*s!=',') ++s;
        if (s>b) out.insert(std::string(b,size_t(s-b)));
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr,"usage: %s <dir> [--max N] [--only NAME,..] [--skip NAME,..] [--cycles] [--skip-translation] [--fpu] [--known FILE] [--floors FILE | --write-floors FILE] [--strict-ram] [--unlisted] [--verbose] [--dump] [--examples K] (sst68040_jit: [--slack N] [--cold] [--ring])\n",argv[0]); return 2; }
    const std::string dir = argv[1];
    long maxPerFile=-1; int examples=3; bool verbose=false, checkCycles=false, skipTranslation=false;
    std::set<std::string> only, skip;
    sstknown::List known;                   // --known FILE (tests/SstKnown.h)
    sstfloors::Floors floors;               // --floors FILE (tests/SstFloors.h)
    std::string writeFloors;                // --write-floors FILE
#if SST_JIT
    sstjit::Options jitOpt;
#endif
    for (int i=2;i<argc;++i){ std::string a=argv[i];
        if      (a=="--max"&&i+1<argc) maxPerFile=std::strtol(argv[++i],nullptr,10);
        else if (a=="--examples"&&i+1<argc) examples=int(std::strtol(argv[++i],nullptr,10));
        else if (a=="--only"&&i+1<argc) only=parseNameList(argv[++i]);
        else if (a=="--skip"&&i+1<argc) skip=parseNameList(argv[++i]);
        else if (a=="--cycles") checkCycles=true;
        else if (a=="--strict-mmu") { /* obsolete: translation is the default now */ }
        else if (a=="--skip-translation") skipTranslation=true;
        else if (a=="--verbose") verbose=true;
        else if (a=="--dump") gDump=true;
        else if (a=="--fpu") gFpu=true;
        else if (a=="--strict-ram") gStrictRam=true;
        else if (a=="--unlisted") gUnlisted=true;
#if SST_JIT
        else if (a=="--slack"&&i+1<argc) jitOpt.slack=std::strtol(argv[++i],nullptr,10);
        else if (a=="--cold") jitOpt.warm=false;
        else if (a=="--ring") jitOpt.ring=true;
#endif
        else if (a=="--known"&&i+1<argc) {
            if (!known.load(argv[++i])) { std::fprintf(stderr,"cannot load --known '%s'\n",argv[i]); return 2; }
        }
        else if (a=="--floors"&&i+1<argc) { if (!floors.load(argv[++i])) return 2; }
        else if (a=="--write-floors"&&i+1<argc) writeFloors=argv[++i];
        else { std::fprintf(stderr,"unknown arg '%s'\n",a.c_str()); return 2; }
    }

#if SST_JIT
    if (known.hasFrames()) {
        std::fprintf(stderr, "Frame rules judge the oracle, not JIT lockstep: omit --known\n");
        return 2;
    }
#endif
    if (known.hasExternalFrames()) {
        std::fprintf(stderr, "D23a frame rules require the 68030 oracle replay harness\n");
        return 2;
    }
    // A floor judges a whole corpus (tests/SstFloors.h).
    const bool judged = floors.active() || !writeFloors.empty();
    if (judged && (floors.active() == !writeFloors.empty() || !only.empty() || !skip.empty() ||
                   maxPerFile>=0 || skipTranslation)) {
        std::fprintf(stderr,"--floors / --write-floors: one of them, on a whole-corpus run\n"); return 2;
    }
    namespace fs = std::filesystem;
    if (!fs::exists(dir)||!fs::is_directory(dir)) { std::fprintf(stderr,"SKIP: [sst68040] no data at '%s' (run oracle/fuzz/fuzz040.py)\n",dir.c_str()); return 0; }
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dir)) if (e.is_regular_file()&&e.path().extension()==".json") files.push_back(e.path());
    std::sort(files.begin(),files.end());
    if (files.empty()) { std::fprintf(stderr,"SKIP: [sst68040] '%s' holds no .json\n",dir.c_str()); return 0; }

    TestCpu cpu;
    if (gFpu) cpu.setModel(moira::CPUModel::M68040);   // full 68040, integrated FPU
#if SST_JIT
    jitOpt.fpu = gFpu;
    sstjit::Pair<TestCpu> pair;
    sstjit::build(pair, gFpu ? moira::CPUModel::M68040 : moira::CPUModel::M68LC040,
                  jit::kGuest68040);
    pair.nat->setFetchWindow(true);
    std::printf("[sst68040 --jit] backend=%s slack=%ld %s\n", pair.engine->backendName(),
                jitOpt.slack, jitOpt.warm ? "warm" : "cold");
#endif
    std::printf("[sst68040] dir=%s files=%zu cycles=%s mmu=%s\n", dir.c_str(), files.size(),
                checkCycles?"on":"off(advisory)", skipTranslation?"SKIP-TRANSLATION(debug)":"full");

    long grandTotal=0, grandPass=0, grandMmuSkip=0, grandKnown=0, grandOpen=0, filesRun=0, violations=0; bool anyFail=false;
    std::vector<sstfloors::FileTally> tallies;
    for (const fs::path& f : files) {
        const std::string stem=f.stem().string();
        if (!only.empty()&&!only.count(stem)) continue;
        if (skip.count(stem)) { std::printf("  %-16s : SKIP\n",stem.c_str()); continue; }
        std::ifstream in(f,std::ios::binary);
        if (!in){ std::fprintf(stderr,"  %-16s: cannot open\n",stem.c_str()); anyFail=true; ++violations; continue; }
        std::string buf((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
        const char* p=buf.c_str(); eat(p,'[');
        long total=0,passed=0,mmuSkip=0,knownHere=0,stale=0,broken=0,openHere=0; std::vector<std::pair<std::string,std::string>> firstFew; Vector v;
        while (true) {
            skipWs(p); if (*p==']'||*p=='\0') break;
            if (!parseVector(p,v)) break;
            if (skipTranslation && v.initial.needsTranslation()) {
                ++mmuSkip;
                skipWs(p); if (*p==','){++p;continue;} if (*p==']'){++p;break;}
                continue;
            }
            std::string why; bool ok;
            const auto manualFrame = known.frameRule(v.name);
            const bool validFrame = !manualFrame || sstknown::normalizeFrame(v, *manualFrame, why);
#if SST_JIT
            try { ok = validFrame && sstjit::run(pair, v, jitOpt, setupVector, scrubVector, why); }
#else
            try { ok = validFrame && runVector(cpu,v,checkCycles,why); }
#endif
            catch (const std::exception& e) { ok=false; why=std::string("threw: ")+e.what(); }
            ++total;
            const bool isKnown = known.listed(v.name);
            if (manualFrame && !validFrame) ++broken;   // stale or invalid frame rule
            // Under --floors every ruled-list violation is named: each fails the gate.
            if (manualFrame) {
                if (ok) ++knownHere;
                else if (int(firstFew.size())<examples || (judged && !validFrame)) firstFew.push_back({v.name,why});
            } else if (known.open(v.name)) {         // @OPEN: must keep agreeing
                if (ok) ++openHere;
                else { ++broken; firstFew.push_back({v.name,sstknown::List::kOpenMoved+why}); }
            } else if (ok && isKnown) {
                ++stale;
                if (int(firstFew.size())<examples || judged) firstFew.push_back({v.name,sstknown::List::kStale});
            } else if (ok) ++passed;
            else if (isKnown) ++knownHere;
            else if (int(firstFew.size())<examples) firstFew.push_back({v.name,why});
            if (maxPerFile>0&&total>=maxPerFile) break;
            skipWs(p); if (*p==','){++p;continue;} if (*p==']'){++p;break;}
        }
        ++filesRun; grandTotal+=total; grandPass+=passed; grandMmuSkip+=mmuSkip; grandKnown+=knownHere; grandOpen+=openHere;
        const sstfloors::FileTally tally{stem,total,passed,knownHere,stale+broken,openHere};
        tallies.push_back(tally);
        const bool fileOk = floors.active() ? floors.fileOk(tally)
                          : judged ? stale+broken==0 : (passed+knownHere+openHere==total)&&stale==0;
        if (!fileOk) anyFail=true;
        std::printf("  %-16s : %6ld/%-6ld %s%s%s%s\n",stem.c_str(),passed,total,
                    floors.active()?floors.mark(tally).c_str():fileOk?"OK":"FAIL",
                    knownHere?(" (+"+std::to_string(knownHere)+" known)").c_str():"",
                    openHere?(" (+"+std::to_string(openHere)+" open)").c_str():"",
                    mmuSkip?(" (+"+std::to_string(mmuSkip)+" mmu-skipped)").c_str():"");
        if (!fileOk||verbose) for (auto& mm:firstFew) std::printf("        x \"%s\"  %s\n",mm.first.c_str(),mm.second.c_str());
    }
    // A listed name the corpus does not hold means the list has drifted
    // (only checked on a whole-corpus run).
    if (known.active() && only.empty() && skip.empty() && maxPerFile<0 && filesRun>0) {
        const long missing = known.reportMissing(examples);
        if (missing) { anyFail=true; violations+=missing; }
    }
    const std::string knownNote = !known.active() ? std::string()
        : " " + std::to_string(grandKnown) + " known divergence(s)," +
          (grandOpen ? " " + std::to_string(grandOpen) + " open," : std::string());
    if (!judged)
    std::printf("[sst68040] %s: %ld/%ld across %ld file(s),%s %ld mmu-skipped%s\n",
                anyFail?"FAIL":"OK", grandPass, grandTotal, filesRun, knownNote.c_str(), grandMmuSkip,
                anyFail?"  <<< MISMATCH":"");
#if SST_JIT
    if (!sstjit::report(pair, "sst68040")) return 1;
#endif
    if (filesRun==0) { std::fprintf(stderr,"SKIP: [sst68040] no files matched\n"); return 0; }
    if (!writeFloors.empty()) return sstfloors::Floors::write(writeFloors, tallies, violations) ? 0 : 1;
    if (floors.active()) return floors.judge(tallies, violations) ? 0 : 1;
    return anyFail?1:0;
}
