// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── Dirk's dataflow for direct040 (stage S4b) ──
// On the Moira layer's side, not in src/jit/: the engine includes only its
// own headers and Moira.h (docs_test), and this unit includes his internals.
// direct040 reads plain memory through its own probe (CpuSeam::
// pomDirectProbe). An access the probe refuses — a device register, a
// transparent translation, an ATC miss — goes through Moira::read() itself,
// so its function code, translation, table search, watchpoint, bus cycle,
// narrow-port split and faults are his. His templates are defined in the
// *_cpp.h files his per-core translation units include (MoiraCore_cpp.h);
// this one includes the dataflow and what it calls, inside his namespace,
// without MOIRA_MAIN_TU, so it defines no non-template function twice.
// Queue patch 22 makes read() reachable from a derived class.

#include "MoiraConfig.h"
#include "Moira.h"
#include "MoiraMacros.h"
#include "jit/JitCpuSeam.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace MOIRA_NAMESPACE {
using namespace Flag;
#include "MoiraALU_cpp.h"
#include "MoiraDataflow_cpp.h"
#include "MoiraExceptions_cpp.h"
#include "MoiraExec_cpp.h"   // with the handler macros, and MoiraExecMMU_cpp.h (translate)
}

namespace jit {

CpuSeam::u32 CpuSeam::pomDirectRead(u32 logical, int size) {
    using moira::Core; using moira::AddrSpace;
    switch (size) {
        case 1: return read<Core::C68020, AddrSpace::DATA, moira::Byte, 0>(logical);
        case 2: return read<Core::C68020, AddrSpace::DATA, moira::Word, 0>(logical);
        default: return read<Core::C68020, AddrSpace::DATA, moira::Long, 0>(logical);
    }
}

// write<C68020, DATA, S>(): a store the probe refused (a device register, a
// first write to a page whose M bit is clear, a TT): his translation (table
// search, M bit), watchpoint, bus cycles, the board's write guard note, and
// on the 68040 a write the MMU rejects held in a write-back buffer
// (holdWriteBack: the instruction completes, the access error is taken at
// the next boundary, where CHECK_IRQ hands the CPU back to execute()).
void CpuSeam::pomDirectWrite(u32 logical, int size, u32 value) {
    using moira::Core; using moira::AddrSpace;
    switch (size) {
        case 1: write<Core::C68020, AddrSpace::DATA, moira::Byte, 0>(logical, value); break;
        case 2: write<Core::C68020, AddrSpace::DATA, moira::Word, 0>(logical, value); break;
        default: write<Core::C68020, AddrSpace::DATA, moira::Long, 0>(logical, value); break;
    }
}

// readBus<C68020, S, 0>() after its translation, for a device page the probe
// has translated (an ATC hit, whose effects pomDirectDataCycle() has
// applied): the board's read8, or read16 (two read8 cycles on an 8-bit
// port), and on a host bus error the frame completed as readBus completes it.
// Byte and word only.
CpuSeam::u32 CpuSeam::pomDirectDeviceRead(u32 logical, u32 phys, int size) {
    try {
        if (size == 1) return read8(phys);
        if (moira::portSize(dsack(phys)) == 1) return read2x8<moira::Core::C68020, 0>(phys);
        return read16(phys);
    } catch (moira::BusError &e) {
        e.stackFrame.write = false;
        if (size == 1) completeBusError<moira::Byte, false>(e, logical);
        else completeBusError<moira::Word, false>(e, logical);
        throw;
    }
}

// read<C68020, PROG, S>(): a PC-relative operand, read in program space
CpuSeam::u32 CpuSeam::pomDirectReadProg(u32 logical, int size) {
    using moira::Core; using moira::AddrSpace;
    switch (size) {
        case 1: return read<Core::C68020, AddrSpace::PROG, moira::Byte, 0>(logical);
        case 2: return read<Core::C68020, AddrSpace::PROG, moira::Word, 0>(logical);
        default: return read<Core::C68020, AddrSpace::PROG, moira::Long, 0>(logical);
    }
}

// fullPrefetchAt<C68020, F>(newpc): fetchFirstAt (the latch flushed, the
// first word read through readInstr, which reopens the fetch window), then
// prefetch. On the 68020 path fullPrefetch<C, F>() after reg.pc = newpc is
// the same sequence (BSR, JSR).
void CpuSeam::pomDirectFullPrefetchAt(u32 newpc, bool poll) {
    if (poll) fullPrefetchAt<moira::Core::C68020, moira::Flag::POLL>(newpc);
    else fullPrefetchAt<moira::Core::C68020, 0>(newpc);
}

// prefetch<C68020, F>() and readExt<C68020>(): readInstr() through the
// window while it holds, else through the MMU and the bus
void CpuSeam::pomDirectBusPrefetch(bool poll) {
    if (poll) prefetch<moira::Core::C68020, moira::Flag::POLL>();
    else prefetch<moira::Core::C68020>();
}
void CpuSeam::pomDirectBusReadExt() { readExt<moira::Core::C68020>(); }

}  // namespace jit
