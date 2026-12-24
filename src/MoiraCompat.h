// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── The Macintosh layer on Dirk Hoffmann's Moira (FPU branch) ──
// Since 2026-11-22 the base is Dirk's rewritten Moira (docs/MOIRA_CONVERGENCE.md):
// his core, his MMU030/MMU040, his MFloat80 FPU and his caches, unmodified
// in extern/moira/Moira. POM68K's CPU wrappers were written against the
// fork, whose class carried ~120 `pom*` extensions. This class is the one
// place that maps the names the wrappers still use onto Dirk's API, so the
// wrappers keep their shape while the layer above is ported.
//
// What each group is, and what it costs:
//   - FPU selection: the fork chose the FPU apart from the CPU (MoiraFpu);
//     Dirk selects the 68040's FPU by CPU model and the 6888x by
//     coprocessor model.
//   - read32/write32: required by his interface; a long access is two word
//     cycles, the default DSACK_16 port, as the fork's default was.
//   - Host bus errors: the fork's extBusError*() entry points, all
//     [[noreturn]], throw moira::BusError with the address of the last bus
//     access; his core completes the frame.
//   - The JIT seam (pomJit*): in jit::CpuSeam (src/jit/JitCpuSeam.h), the
//     base of this class, written from his interface alone. His core runs
//     its own 020/030 caches and does not emulate the 68040 caches.
//   - pomVisitState: the save-state payload, his serialize() fed from
//     POM68K's archive, plus the configuration his stream does not see.

#pragma once
#include "Moira.h"
#include "jit/JitCpuSeam.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

// The fork's FPU choice, independent of the CPU model.
enum class MoiraFpu { NONE, M68881, M68882, M68040 };

class MoiraCompat : public jit::CpuSeam {
public:
    // ── Models ──────────────────────────────────────────────────────────
    // The LC040 can use the optional soft 68882 while retaining its CPU
    // identity. Call after setModel().
    //
    // That combination is POM68K configuration, not CPU behaviour (no
    // board has it), so it is built here from Dirk's API alone: the 68882
    // model on his public FPU, and the jump table his protected
    // createJumpTable() registers for the 68040. The two models' tables
    // differ only by the FPU block (MoiraInit_cpp.h: the 68040 MMU and
    // CINV/CPUSH/MOVE16 entries test both models alike), and every handler
    // reads cpuModel at run time, so the CPU keeps the 68LC040's identity,
    // frames and MMU. His setModel() rebuilds the table, hence the two
    // shadows below; nothing in his core calls setModel().
    void setModel(moira::CPUModel cpu, moira::CPUModel dasm) {
        const bool changed = cpu != cpuModel || dasm != dasmModel;
        moira::Moira::setModel(cpu, dasm);
        if (changed && lc040SoftFpu) applyLC040SoftFpu(false);
    }
    void setModel(moira::CPUModel model) { setModel(model, model); }
    // His hasFPU() answers by CPU model and coprocessor only.
    bool hasFPU() const {
        return moira::Moira::hasFPU() ||
               (cpuModel == moira::CPUModel::M68LC040 && lc040SoftFpu);
    }

    void setFPUModel(MoiraFpu f) {
        using moira::CPUModel;
        if (moira::hasCPI(cpuModel)) {
            setCPModel(f == MoiraFpu::M68881 ? moira::CPModel::M68881
                       : f == MoiraFpu::NONE ? moira::CPModel::NONE
                                             : moira::CPModel::M68882);
            return;
        }
        setLC040SoftFpu(cpuModel == CPUModel::M68LC040 && f == MoiraFpu::M68882);
        if (cpuModel == CPUModel::M68040 && f == MoiraFpu::NONE)
            setModel(CPUModel::M68LC040);
        else if (cpuModel == CPUModel::M68LC040 && f == MoiraFpu::M68040)
            setModel(CPUModel::M68040);
    }
    MoiraFpu getFPUModel() const {
        if (cpuModel == moira::CPUModel::M68040) return MoiraFpu::M68040;
        if (cpuModel == moira::CPUModel::M68LC040 && lc040SoftFpu) return MoiraFpu::M68882;
        if (!moira::hasCPI(cpuModel)) return MoiraFpu::NONE;
        switch (cpModel) {
            case moira::CPModel::M68881: return MoiraFpu::M68881;
            case moira::CPModel::M68882: return MoiraFpu::M68882;
            default:                     return MoiraFpu::NONE;
        }
    }
    moira::CPUModel getModel() const { return cpuModel; }

private:
    bool lc040SoftFpu = false;
    void setLC040SoftFpu(bool enabled) {
        if (lc040SoftFpu == enabled) return;
        lc040SoftFpu = enabled;
        applyLC040SoftFpu(true);
    }
    // Selecting the soft FPU resets it; a model change keeps its registers,
    // as his setModel() does for an FPU it keeps.
    void applyLC040SoftFpu(bool resetFpu) {
        using moira::CPUModel;
        if (cpuModel == CPUModel::M68LC040) {
            if (lc040SoftFpu) fpu.setModel(moira::FPUModel::M68882);
            if (resetFpu) fpu.reset();
        }
        if (cpuModel != CPUModel::M68LC040 && dasmModel != CPUModel::M68LC040) return;
        const auto table = [&](CPUModel m) {
            return lc040SoftFpu && m == CPUModel::M68LC040 ? CPUModel::M68040 : m;
        };
        createJumpTable(table(cpuModel), table(dasmModel));
    }

public:

    // ── Registers the fork exposed directly ─────────────────────────────
    moira::u8 readFC() const { return getFC(); }
    // Prefetch queue, for tests that start mid-stream (his core has the
    // getters only).
    void setIRC(moira::u16 v) { queue.irc = v; }
    void setIRD(moira::u16 v) { queue.ird = v; }
    // Whether the core checks catchpoints on every exception (CHECK_CP).
    bool pomCatchpointsChecked() const {
        return (flags & moira::State::CHECK_CP) != 0;
    }

    // 68030 PMMU. Setters go through his MMU030 so the MMU state flag and
    // the enable/disable callbacks follow, as a write to the register would.
    moira::u64 getCRP() const { return mmu.mmu030.crp; }
    void setCRP(moira::u64 v) { mmu.mmu030.crp = v; }
    moira::u64 getSRP() const { return mmu.mmu030.srp; }
    void setSRP(moira::u64 v) { mmu.mmu030.srp = v; }
    moira::u32 getTC() const { return mmu.mmu030.tc; }
    void setTC(moira::u32 v) { mmu.mmu030.setTC(v); }
    moira::u32 getTT0() const { return mmu.mmu030.tt0; }
    void setTT0(moira::u32 v) { mmu.mmu030.setTT0(v); }
    moira::u32 getTT1() const { return mmu.mmu030.tt1; }
    void setTT1(moira::u32 v) { mmu.mmu030.setTT1(v); }
    moira::u16 getMMUSR() const { return moira::u16(mmu.mmu030.mmusr); }
    void setMMUSR(moira::u16 v) { mmu.mmu030.mmusr = v; }

    // 68040 MMU.
    moira::u32 getURP040() const { return mmu.mmu040.urp; }
    void setURP040(moira::u32 v) { mmu.mmu040.urp = v; }
    moira::u32 getSRP040() const { return mmu.mmu040.srp; }
    void setSRP040(moira::u32 v) { mmu.mmu040.srp = v; }
    moira::u32 getTC040() const { return mmu.mmu040.tc; }
    void setTC040(moira::u32 v) { mmu.mmu040.setTC(v); }
    moira::u32 getITT0() const { return mmu.mmu040.itt0; }
    void setITT0(moira::u32 v) { mmu.mmu040.setITT0(v); }
    moira::u32 getITT1() const { return mmu.mmu040.itt1; }
    void setITT1(moira::u32 v) { mmu.mmu040.setITT1(v); }
    moira::u32 getDTT0() const { return mmu.mmu040.dtt0; }
    void setDTT0(moira::u32 v) { mmu.mmu040.setDTT0(v); }
    moira::u32 getDTT1() const { return mmu.mmu040.dtt1; }
    void setDTT1(moira::u32 v) { mmu.mmu040.setDTT1(v); }
    moira::u32 getMMUSR040() const { return mmu.mmu040.mmusr; }
    void setMMUSR040(moira::u32 v) { mmu.mmu040.mmusr = v; }

    // FPU control registers; his FPU applies the architectural masks.
    moira::u32 getFPCR() const { return fpu.getFPCR(); }
    void setFPCR(moira::u32 v) { fpu.setFPCR(v); }
    moira::u32 getFPSR() const { return fpu.getFPSR(); }
    void setFPSR(moira::u32 v) { fpu.setFPSR(v); }
    moira::u32 getFPIAR() const { return fpu.getFPIAR(); }
    void setFPIAR(moira::u32 v) { fpu.setFPIAR(v); }
    // FPn as the three longwords of the extended-precision memory format
    // ([B] MC68881/882UM § 3.1.2): sign and exponent in bits 31-16 of w[0],
    // bits 15-0 zero, then the 64-bit mantissa in w[1]:w[2].
    void getFP(int n, moira::u32 w[3]) const {
        const moira::MFloat80& f = fpu.fpr[n & 7];
        w[0] = moira::u32(f.signExp()) << 16;
        w[1] = moira::u32(f.mantissa() >> 32);
        w[2] = moira::u32(f.mantissa());
    }
    void setFP(int n, const moira::u32 w[3]) {
        fpu.fpr[n & 7] = moira::MFloat80(moira::u16(w[0] >> 16),
                                         moira::u64(w[1]) << 32 | w[2]);
    }

    // The fork's disassembly entry: the instruction text only.
    int disassemble(char* out, moira::u32 addr) const {
        int len = 0;
        const std::string s = moira::Moira::disassemble("%i", addr, &len);
        std::snprintf(out, 128, "%s", s.c_str());
        return len;
    }

    // ── Host bus errors ─────────────────────────────────────────────────
    [[noreturn]] void extBusError() { throw moira::BusError(pomBusAddr); }
    [[noreturn]] void extBusError040() { throw moira::BusError(pomBusAddr); }
    [[noreturn]] void extBusError000(moira::u32 addr, bool) {
        throw moira::BusError(addr);
    }
    // Set by the wrappers' bus forwarders before every access. Every
    // override of read8/read16/write8/write16 must store it: a stale value
    // puts a wrong fault address in the frame (the LC II ROM's I/O probe
    // handler at $40A06CCC reads its high byte).
    mutable moira::u32 pomBusAddr = 0;

    // The address map moved under the CPU: empty the ATCs.
    void pomFlushAtcs() {
        mmu.mmu030.atcFlush();
        mmu.mmu040.atcFlush();
    }

    // His checksum(), for a gate that digests the core at every checkpoint.
    // checksum() passes the state through serialize(), which closes the
    // 68040's fetch window (queue patch 19), so a lockstep digesting every
    // instruction would never compare a window that outlived one. The window
    // is a cache of a translation, not state: restored after the digest, it
    // is what the CPU would hold had nobody asked. Gates:
    // fetch_window040_test, jit_lockstep_board_test, jit_lockstep_test.
    moira::u64 pomChecksumKeepingWindow() {
        const moira::FetchWindow window = fetchWindow;
        moira::FillWindow fills[FILL_WINDOWS];
        for (int i = 0; i < FILL_WINDOWS; i++) fills[i] = fillWindows[i];
        const moira::u64 sum = checksum();
        fetchWindow = window;
        for (int i = 0; i < FILL_WINDOWS; i++) fillWindows[i] = fills[i];
        return sum;
    }

    // ── Save states ─────────────────────────────────────────────────────
    // The CPU payload is Dirk's Moira::serialize() (1713d64, 1805397): his
    // version, his configuration (CPU, disassembler and coprocessor models)
    // and every state item of the core and its units — registers, prefetch
    // queue, cycle budget, interrupt state, guest flags, the restart record
    // and the completed data cycle, both caches with the i-cache latch, both
    // MMUs with their ATCs, the FPU with its environment. Debugger flags,
    // delegates, the debugger and the disassembler styles are not in it and
    // keep their live values. The queue patches add no data member (only
    // locals) but patch 16's CDIS pin, which the patch serializes after
    // `ipl` (format v43), so his inventory is the vendored core's (CHANGELOG
    // 2026-12-03).
    //
    // His version check is strict, but his numbers do not see the local
    // patch queue: POM68K's sav::kVersion stays the authority over the
    // layout, and his check is a second refusal behind it.
    //
    // The ATCs travel: a restored machine keeps the table-search timing of
    // one that ran on. They hold page addresses and status bits only, no
    // host pointer and nothing derived from POM68K's map
    // (MOIRA_CONVERGENCE.md row 23).
    //
    // His archive interface is operator<< on bool and integers; this adapter
    // forwards each value to POM68K's archive, so one visitor still drives
    // save, load and the test digests.
    template <class Ar> struct PomMoiraArchive {
        Ar& ar;
        template <class T> PomMoiraArchive& operator<<(T& v) {
            moira::checkArchiveType<T>();
            ar(v);
            return *this;
        }
    };

    // The session's configuration is the authority over a load. A state
    // taken with another FPU option loads into the session's FPU option: the
    // LC040's soft 68882 on or off, another coprocessor model (none, 68881,
    // 68882) and, on the profiles whose FPU option selects the CPU itself
    // (Moira040Cpu::selectIdentity: POM68K_CENTRIS_FPU, POM68K_Q630_LC040,
    // POM68K_Q700_LC040), the 68040 against the 68LC040. That was the rule
    // before v42, whose stream carried no model at all. Another CPU model
    // is refused.
    template <class Ar> void pomVisitState(Ar& ar) {
        // The LC040's soft 68882 is POM68K configuration his stream does not
        // see: written in front of it, read back and not applied.
        bool softFpu = lc040SoftFpu;
        ar(softFpu);
        const auto cpu0 = cpuModel, dasm0 = dasmModel;
        const auto cp0 = cpModel;
        const auto fpu0 = fpu.getModel();
        PomMoiraArchive<Ar> moiraAr{ar};
        try {
            serialize(moiraAr);
        } catch (const moira::SnapshotError& e) {
            // Thrown before his stream mutates the CPU (version, then an
            // out-of-range model): a refused load, never an exception across
            // the session boundary.
            if constexpr (Ar::loading) { pomRefuseState(ar, e.what()); return; }
            else throw;
        }
        if constexpr (Ar::loading) {
            // His load applies the stream's models with the base setModel(),
            // which knows nothing of the soft 68882. The session's models are
            // put back in every case, so the transactional rollback of a
            // refused load reloads into the configuration it saved.
            if (!pomSameCpu(cpuModel, cpu0) || !pomSameCpu(dasmModel, dasm0)) {
                // Another CPU model, or a truncated stream read as zeros.
                const std::string why = "the state's CPU is " +
                    pomConfigName(cpuModel, cpModel, softFpu) + ", this session's is " +
                    pomConfigName(cpu0, cp0, lc040SoftFpu);
                pomKeepSessionModels(cpu0, dasm0, cp0, fpu0);
                pomRefuseState(ar, why);
                return;
            }
            pomKeepSessionModels(cpu0, dasm0, cp0, fpu0);
            // Neither his setModel() nor his setCPModel() touches the FPU
            // registers or the pending state, so a session with an FPU keeps
            // what the stream loaded. A session without one can never take a
            // pending arithmetic trap or deliver an unimplemented-instruction
            // frame: its FPU goes to the state reset() leaves (NaNs, zero
            // control registers, NULL frame), the state of a session that
            // never had one.
            if (!hasFPU()) fpu.reset();
        }
    }

private:
    // Two models are the same CPU to a load if they differ by the FPU
    // option alone: the 68040 and the 68LC040.
    static bool pomSameCpu(moira::CPUModel a, moira::CPUModel b) {
        const auto family = [](moira::CPUModel m) {
            return m == moira::CPUModel::M68LC040 ? moira::CPUModel::M68040 : m;
        };
        return family(a) == family(b);
    }
    // Puts the session's models back over the stream's. The only CPU model
    // change a load accepts (a refused one is rolled back) is 68040 against 68LC040, where what his
    // setModel() resets is not state: it empties caches his core does not
    // emulate on a 68040 (nor latch: Moira::readInstr tracks the fetch
    // latch below the 68EC040 only), masks the CACR with the same mask
    // (MoiraInfo_cpp.h getCacrMask) and leaves loop mode, a 68010 state.
    // moira_state_test compares the whole stream after such a load.
    void pomKeepSessionModels(moira::CPUModel cpu, moira::CPUModel dasm,
                              moira::CPModel cp, moira::FPUModel fpuModel) {
        setModel(cpu, dasm);
        setCPModel(cp);
        // configureUnits() leaves the FPU model alone on a 68LC040 and on a
        // coprocessor set to none: put back the session's.
        fpu.setModel(fpuModel);
    }
    // A reader that can name its refusal gets the reason (sav::Reader); one
    // that cannot report a failure gets the exception.
    template <class Ar> static void pomRefuseState(Ar& ar, const std::string& why) {
        if constexpr (requires { ar.fail(why); }) ar.fail("CPU state: " + why);
        else if constexpr (requires { ar.fail(); }) ar.fail();
        else throw moira::SnapshotError(why);
    }
    static std::string pomConfigName(moira::CPUModel cpu, moira::CPModel cp, bool softFpu) {
        static constexpr const char* kCpu[] = {"68000", "68010", "68EC020", "68020",
            "68EC030", "68030", "68EC040", "68LC040", "68040"};
        const auto i = std::size_t(cpu);
        std::string s = i < std::size(kCpu) ? kCpu[i] : "an unknown model";
        if (moira::hasCPI(cpu) && cp != moira::CPModel::NONE)
            s += cp == moira::CPModel::M68881 ? " with a 68881" : " with a 68882";
        if (cpu == moira::CPUModel::M68LC040 && softFpu) s += " with the soft 68882";
        return s;
    }

public:

protected:
    // CIIN (Moira::ciin) is answered by each board, not here: MoiraCpu
    // relays its memory class's wiring (docs/CACHE_BUS_030.md § 2).

    moira::u32 read32(moira::u32 addr) const override {
        return moira::u32(read16(addr)) << 16 | read16(addr + 2);
    }
    void write32(moira::u32 addr, moira::u32 val) const override {
        write16(addr, moira::u16(val >> 16));
        write16(addr + 2, moira::u16(val));
    }
};
