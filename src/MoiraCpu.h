// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── Moira wrapper base (CRTP) ──
// Eleven of the twelve CPU wrappers used to carry a private copy of the
// same plumbing: the jit::MemoryHooks factory, the four bus forwarders,
// the side-effect-free disassembly read, sync()/catchUp() dispatch and the
// engine accessors — near-identical text, of which the coverage report
// said the truth: tested in one copy, never in the ten others. This base
// carries that plumbing ONCE, the MachineHost.h precedent applied to the
// CPU side.
//
// What deliberately STAYS in each derived wrapper is everything that makes
// a platform a platform: runCycles pacing, flushTicks scaling, the floppy
// boost gate, the peripheral-deadline policy (capped / uncapped / opt-in),
// CACR semantics, model/FPU selection and the setEngine lock — each with
// the measurement or incident that shaped it. A platform difference must
// be readable in the platform's file, not in a policy flag here.
//
// Cpu68k (the cycle-exact 68000 compacts) stays outside the base: its bus
// forwarders charge the video/RAM contention model on every access and its
// catchUp() has no deadline. It shares only makeJitMemoryHooks().

#pragma once
#include "BusPort.h"
#include "PollHold.h"
#include "MoiraSnapshot.h"
#include "jit/JitEngine.h"
#include <concepts>
#include <cstdint>
#include <limits>

namespace pom68k {

// Bound once, with captureless lambdas: they convert to plain function
// pointers, so the engine reaches the memory map with no virtual dispatch
// and without being templated on the machine type. One copy of what used
// to be pasted into every wrapper's anonymous namespace.
template <class Memory>
jit::MemoryHooks makeJitMemoryHooks(Memory& mem) {
    jit::MemoryHooks h;
    h.self = &mem;
    h.codeSpan = [](void* s, uint32_t phys, uint32_t& len) {
        return static_cast<Memory*>(s)->codeSpan(phys, len);
    };
    h.dataSpan = [](void* s, uint32_t phys, uint32_t& len, int write) {
        return static_cast<Memory*>(s)->dataSpan(phys, len, write != 0);
    };
    h.setGuard = [](void* s, jit::CodeGuard* g) {
        static_cast<Memory*>(s)->setJitGuard(g);
    };
    h.ramBytes = [](void* s) { return static_cast<Memory*>(s)->ramBytes(); };
    // Wired only where the map exposes an alias mask (today: V8Memory,
    // whose A31 decode aliases RAM under $80xxxxxx).
    if constexpr (requires(Memory& m, uint32_t phys, const uint8_t* map,
                           uint32_t pages) {
                      m.jitAliasCodeMask(phys, map, pages);
                  }) {
        h.aliasCodeMask = [](void* s, uint32_t phys, const uint8_t* map,
                             uint32_t pages) {
            return static_cast<Memory*>(s)->jitAliasCodeMask(phys, map,
                                                             pages);
        };
    }
    return h;
}

// The CIIN level a board drives for a physical read cycle (Moira::ciin, which
// a 68030 samples on a cache miss before the fill). The wiring is a fixed
// property of the board, so its memory class owns the answer as a static
// constexpr function of the physical address and states its evidence next
// to it. A class that states none (the 68020 and 68040 boards: Moira
// consults CIIN on the 68030 layout only, Cache::externallyInhibited)
// leaves the pin negated. Gates: ciin_board_test holds every 68030
// profile's answer; icache020_test what the core does with an asserted CIIN.
template <class Memory>
constexpr bool boardCiin(moira::u32 phys) {
    if constexpr (requires { { Memory::ciin(phys) } -> std::same_as<bool>; }) {
        return Memory::ciin(phys);
    } else {
        static_assert(!requires { &Memory::ciin; },
                      "a board's ciin() is a static constexpr function of the address");
        return false;
    }
}

// The port a board presents to a bus cycle at a physical address: its width
// (Moira::dsack, asked on every data cycle, cache fill and code fetch of the
// 020/030 path) and, for a 32-bit port, its termination (Moira::sterm,
// asked by a 68030 on a cache miss only: queue patch 17). Same ownership as
// CIIN: the memory class answers with a static constexpr busPort() and its
// evidence; a class that states nothing gets Moira's own defaults (16 bits;
// STERM | CBACK on a 32-bit port), which is what the 68040 boards and the
// Portable had before the relay. A constant answer folds into the override,
// so the relay costs what the wrappers' fixed dsack() did. Gates:
// bus_port_board_test holds each board's answer per region against
// tests/bus_port_board.tsv; icache020_test what the core does with it.
static_assert(bus::kDsack32 == moira::DSACK_32 && bus::kDsack16 == moira::DSACK_16 &&
              bus::kDsack8 == moira::DSACK_8 && bus::kSterm == moira::STERM &&
              bus::kCback == moira::CBACK, "BusPort.h codes are Moira's");

template <class Memory>
constexpr BusPort boardBusPort(moira::u32 phys) {
    if constexpr (requires { { Memory::busPort(phys) } -> std::same_as<BusPort>; }) {
        return Memory::busPort(phys);
    } else {
        static_assert(!requires { &Memory::busPort; },
                      "a board's busPort() is a static constexpr function of the address");
        return bus::coreDefault(bus::kDsack16);
    }
}

template <class Derived, class Memory>
class MoiraCpu : public MoiraSnapshot {
public:
    jit::Engine& jit() { return jit_; }
    const jit::Engine& jit() const { return jit_; }
    int  engine() const { return jit_.enabled() ? 1 : 0; }

    void runUntil(moira::i64 clockTarget) {
        if (getClock() < clockTarget) executeUntil(clockTarget);
        self().flushTicks();
    }

    // IPL recomputed from the platform's priority resolver. Dirk's core
    // samples the pins into reg.ipl at each instruction's POLL_IPL and
    // checks them at the boundary after it; the fork's forced poll between
    // instructions (pollIpl, for the Mac II POST VBL wait) has no
    // counterpart. Cpu030/Cpu040 shadow this to tap their trace/lockstep
    // hooks.
    void updateIpl() { setIPL(moira::u8(mem_.iplLevel())); }

protected:
    MoiraCpu(Memory& mem, jit::GuestFamily family,
             const jit::ResolvedConfig& jitConfig)
        : mem_(mem), jit_(*this, makeJitMemoryHooks(mem), family, jitConfig) {
        // Queue patch 25: the cache fills of a 68020/68030 read plain memory
        // through fetchSpan() below. The 68040 wrappers arm their own window.
        if (family == jit::kGuest68020 || family == jit::kGuest68030)
            setFetchWindow(jitConfig.fetchWindow);
    }

    // pomBusAddr: the address a host bus error reports (MoiraCompat.h).
    moira::u8  read8(moira::u32 addr)  const override { this->pomBusAddr = addr; return mem_.read8(addr); }
    moira::u16 read16(moira::u32 addr) const override { this->pomBusAddr = addr; return mem_.read16(addr); }
    void write8(moira::u32 addr, moira::u8 v)   const override { this->pomBusAddr = addr; mem_.write8(addr, v); }
    void write16(moira::u32 addr, moira::u16 v) const override { this->pomBusAddr = addr; mem_.write16(addr, v); }
    // Same virtual call per 68030 miss as the delegate's default: the
    // boards' answers are constant expressions and inline away.
    bool ciin(moira::u32 phys) const override { return boardCiin<Memory>(phys); }
    // The board's port (boardBusPort). Moira040Cpu keeps its own dsack().
    moira::u8 dsack(moira::u32 phys) const override { return boardBusPort<Memory>(phys).dsack; }
    moira::u8 sterm(moira::u32 phys) const override { return boardBusPort<Memory>(phys).sterm; }

    // Queue patch 19's delegate: the host bytes behind a physical page, for
    // the 68040's instruction-fetch window (Moira::setFetchWindow, armed by
    // Moira040Cpu) and, since patch 25, behind a 68020/68030 cache fill. codeSpan() is the contract the delegate asks for: plain
    // RAM or ROM only, read exactly as read16() reads it, no side effect,
    // nothing while a ROM overlay is up. The core asks once per page and
    // MMU epoch on a 68LC040/68040, once per 4 KB page on the others; each map's jitMapChanged() closes
    // the window when the bytes behind a physical address change meaning.
    // pomFetchSpans counts the spans served, so a differential gate can tell
    // a window that ran from one that never opened.
    const moira::u8* fetchSpan(moira::u32 phys, moira::u32& len) const override {
        const moira::u8* p = mem_.codeSpan(phys, len);
        if (p) ++pomFetchSpans;
        return p;
    }

public:
    mutable moira::u64 pomFetchSpans = 0;

protected:

    // Moira's disassembler falls back to read16() unless this is overridden,
    // which sent every disassembly read through the LIVE bus: device registers
    // with read side effects (SCC status latches, IWM state lines) and, on
    // unmapped I/O, a busError() that mutates An/MMU fault state and throws.
    // peek8() is the side-effect-free path the tracers already use.
    moira::u16 read16Dasm(moira::u32 addr) const override {
        if (moira::u16 word = 0; dasmOverride(addr, word)) return word;
        return moira::u16(moira::u16(mem_.peek8(addr)) << 8
                          | mem_.peek8(addr + 1));
    }

    // The per-charge path. onSyncCharge() is the trace tap (Cpu030's
    // peripheral trace, Cpu040's lockstep events); the default inlines to
    // nothing. catchUp() is each wrapper's own — deadline-based on the
    // event-paced families, batch-based on the IIfx.
    void sync(int cycles) override {
        clock += cycles;
        self().onSyncCharge(cycles);
        self().catchUp();
    }
    void onSyncCharge(int) {}

    // For a wrapper whose sync() no tap listens to, and whose catchUp() is
    // flushTicks() once the clock reaches `deadline`: generated code tests
    // the deadline itself, and a direct run charges its cycles between two
    // of them (jit::Engine::setPeriphDeadline, setSyncTapsIdle). Called from
    // a constructor: the callback downcasts later, once Derived exists.
    // Gate: jit_lockstep_board_test, each board under native030.
    void hookPeriphDeadline(const moira::i64& deadline) {
        jit_.setPeriphDeadline(&deadline, [](moira::Moira* cpu) {
            static_cast<Derived*>(cpu)->flushTicks();
        });
        jit_.setSyncTapsIdle([](void*) { return true; }, this);
        hookPollLoops();
    }

    // The board's word on the register a wait loop reads (PollHold.h), for
    // jit/JitPollSkip.h. A read that ticked the devices did so at each turn:
    // the last of the turns made in one step ticks them where it would have.
    void hookPollLoops() {
        if constexpr (requires(Memory& m) { m.pollHold(0u); m.pollSkipped(0u, 0u); }) {
            this->pomPeriphClock = &lastPeriphClock_;
            this->pomPollHold = [](moira::Moira* cpu) -> moira::i64 {
                auto& c = *static_cast<Derived*>(cpu);
                const int cycles = c.mem_.pollHold(c.pomBusAddr);
                if (cycles == kPollForever) return std::numeric_limits<moira::i64>::max();
                return c.lastPeriphClock_ + moira::i64(cycles - 1) * coreRatio(c);
            };
            this->pomPollSkipped = [](moira::Moira* cpu, moira::u32 turns, moira::i64 by, bool ticked) {
                auto& c = *static_cast<Derived*>(cpu);
                c.mem_.pollSkipped(c.pomBusAddr, turns);
                const moira::i64 at = c.clock + by;
                if (ticked) { c.clock = c.lastPeriphClock_ + by; c.flushTicks(); }
                c.clock = at;
            };
        }
    }
    // Core clocks in a machine cycle; 1 where a wrapper keeps no ratio
    static moira::i64 coreRatio(const Derived& c) {
        if constexpr (requires { c.boost_; }) return c.boost_;
        else if constexpr (requires { c.cacheBoost_; }) return c.cacheBoost_;
        else return 1;
    }

    Derived&       self()       { return static_cast<Derived&>(*this); }
    const Derived& self() const { return static_cast<const Derived&>(*this); }

    Memory& mem_;
    jit::Engine jit_;
    moira::i64 lastPeriphClock_ = 0;
};

}  // namespace pom68k
