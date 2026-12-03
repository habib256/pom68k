# Moira fork — extension surface

This document is the host-side contract of the 68k core in
`extern/moira/Moira/` (POM68K's permanent fork of Dirk W. Hoffmann's Moira).
It says what the core exposes and what a host owes it. It does not describe
Macintosh behaviour except where a seam was tuned on a Macintosh guest; those
cases are listed in § 10. Identifiers are cited as `file` + name. Line numbers
are deliberately absent. "Unverified" marks a statement read from the code
but not proved by execution or by a gate.

Evidence grades apply to the cited rule, not to every choice in its
implementation. `tests/core_manuals.lock` pins five manual editions, their
PDF hashes and reviewed locators; `core_grades_test` holds comment
attribution. `[F]` and `Settled by:` identify a missing witness or a model
approximation. Neither a valid citation nor agreement with another emulator
establishes silicon fidelity (`POM68K_VENDOR.md` § *Manual evidence audit*).

---

## 1. Scope and vocabulary

### 1.1 Models

`MoiraTypes.h` `enum class Model`: `M68000`, `M68010`, `M68EC020`, `M68020`,
`M68EC030`, `M68030`, `M68EC040`, `M68LC040`, `M68040`. The per-enumerator
comments describe the execution paths and their proof in this fork,
including models without a corpus (see `POM68K_VENDOR.md` § *Model support
in this copy*).

`MoiraTypes.h` `enum class FPUModel`: `NONE` (no selected FPU model),
`M68881`, `M68882` (external coprocessor through the 020/030 interface),
`M68040` (integrated 040 FPU). CPU and FPU selection are independent:
`setModel` does not select an FPU model. The qualified full-040 setup calls
`setFPUModel(FPUModel::M68040)` explicitly (`fpu040_test`).

`NONE` retains stock Line-F dispatch on the 020/030 family. The 040
variants always install the cpID-1 handlers: a bare 68LC040/68EC040 takes
the disabled-FPU format-$4 trap, while `hasFPU()` always answers true on
`M68040`, even with `FPUModel::NONE` (`Moira::hasFPU`, `createJumpTable`).
Conversely, attaching a 6888x to a 68000/68010 makes `hasFPU()` answer true
but does not make the handlers reachable (§ 3, `moira_rules_test`). Use
the CPU/FPU pair's documented dispatch contract when integrating a host.

### 1.2 Core template parameter

`MoiraTypes.h` `enum class Core`: `C68000` (used by `M68000`), `C68010`
(`M68010`), `C68020` (every other model). Dispatch helpers (`Moira::reset`,
`Moira::processException`, `Moira::execException`, `Moira::execInterrupt`,
`Moira::addrMask`) switch on `cpuModel` and instantiate the template once per
core. Inside `Core::C68020`, the 030 and 040 are distinguished at run time by
`cpuModel` tests, not by a separate core.

| Model | Core | Bus path for data/prog accesses | Instruction start |
|---|---|---|---|
| 68000, 68010 | C68000 / C68010 | `read<>`/`write<>` (`MoiraDataflow_cpp.h`), 24-bit `addrMask` | prefetch queue (`prefetch`, `fullPrefetch`) |
| 68EC020, 68020 | C68020 | `read<>`/`write<>` plain-020 branch (`kPlain020` stamps) | prefetch queue |
| 68EC030 | C68020 | plain-020 branch (the MMU funnel tests `cpuModel == Model::M68030` exactly) | prefetch queue; no i-cache overlay, no window (`pomJitProbeCode` refuses). Basic MMU-bypass/cache/probe contract held by `moira_rules_test`, no instruction corpus |
| 68030 | C68020 | `mmuRead`/`mmuWrite` (`MoiraExecMMU_cpp.h`), always, even with TC.E clear | "mode 5": `mmuExecuteStart` |
| 68EC040, 68LC040, 68040 | C68020 | `mmu040Read`/`mmu040Write` (`cpuModel >= Model::M68EC040`) | "mode 5": `mmu040InstrStart` |

The 68EC040 takes the same path as an ACU, not an MMU ([B] MC68040UM-1993
App. B): its IACR0/1 and DACR0/1 are the TTR slots `$004`–`$007` with the
TTR format, and it never searches a table, so `setTC040` keeps TC clear on
that model (and `setModel` clears a TC left by another model). An access no
ACR matches passes through untranslated; a write to a W block is an access
error. PTEST and PFLUSH decode and take no exception (App. B.6); what the
manual leaves indeterminate — PTEST's bus cycles, PFLUSH's effect, MOVEC
TC read-back, URP/SRP — is an `[F]` choice of this core: no bus cycle, MMUSR
untouched, TC reads 0. `Moira::hasMMU()` answers false, which is now true.
No board uses it; `moira_rules_test` (68EC040 access control unit) holds it
against a 68LC040 control. Like the 68LC040 it has no FPU; attaching a
6888x model is the host's choice (§ 1.1).

`Moira::reset` is a host cold initialization: it resets registers and
flushes ATCs. It is not a pin-level RESET model. In particular, the 68030
hardware retains ATC contents on RESET (MC68030UM-1989 § 9.2.2); the
fork's stronger reset policy is explicitly F in `Moira.cpp`.

### 1.3 "Mode 5"

The 030 and 040 follow WinUAE's MMU run loop (`m68k_run_mmu030`,
`m68k_run_mmu040`), called "mode 5" in the sources. There is no prefetch queue
carried between instructions: `prefetch<C,F>()` and `fullPrefetch<C,F,delay>()`
return early for these models (`MoiraDataflow_cpp.h`). At every instruction
start the loop head polls the IPL, resets the per-instruction MMU bookkeeping,
and fetches `ird` at `pc` and the one-word lookahead `irc` at `pc+2` through
translation. Extension words are fetched at consumption time (`readExt<C>`).
Both loop heads return false when the fetch faulted, after the bus-error
exception was processed.

### 1.4 "Host"

The host is the class deriving from `moira::Moira` (POM68K: the CPU
wrappers, through `src/MoiraDebugSeam.h` → `src/MoiraSnapshot.h` →
`src/MoiraCpu.h`'s `pom68k::MoiraCpu<Derived, Memory>`, or directly for
`src/Cpu68k.h`). It implements the bus callbacks, owns the clock policy and
device catch-up, and may arm the optional seams of §§ 3, 7, 9.

---

## 2. Host obligations: the virtual interface

All of these are `protected` in `Moira.h` and virtual when
`MOIRA_VIRTUAL_API == true` (POM68K and NeoST both build that way). With
`MOIRA_VIRTUAL_API == false` the same names become non-virtual declarations
the host must define; `pomDidReachWatchpoint` then has an inline body
forwarding to `didReachWatchpoint`. `readModuleCpuSpace8`,
`writeModuleCpuSpace8`, `writeModuleCpuSpace32` are virtual in both
configurations.

### 2.1 Bus callbacks (mandatory)

| Member | Called | Notes |
|---|---|---|
| `u8 read8(u32) const`, `u16 read16(u32) const` (pure) | every physical read the core issues | address already masked with `addrMask<C>()` on the non-MMU path; on 030/040 it is the translated physical address (`mmuTranslateAccess`, `mmu040Translate`). Also used for 030 table walks (`mmuRead32`) and 040 walks, cache line fills and pushes. |
| `void write8(u32,u8) const`, `write16(u32,u16) const` (pure) | every physical write | same masking. Longs are two `write16` (order reversed when `Flags` `REVERSE` is set, `Moira::write`). |
| `u16 read16OnReset(u32) const` | only from `Moira::reset<C>()`: SSP hi/lo at 0/2, PC hi/lo at 4/6, first `irc` | default forwards to `read16`. Any exception escaping it is caught by `reset<C>()` and turns into `halt()` (NeoST patch, kept). |
| `u16 read16Dasm(u32) const` | only by the disassembler (`MoiraDasm_cpp.h`) | default forwards to `read16`, i.e. the LIVE bus. POM68K overrides it with a side-effect-free peek (`src/MoiraCpu.h` `read16Dasm`); a host with read-sensitive I/O must do the same. |
| `u16 readIrqUserVector(u8 level) const` | `Moira::getIrqVector` when `irqMode == IrqMode::USER` | `irqMode` is a protected member with no setter; the host assigns it (NeoST sets `IrqMode::USER` in its `Cpu68k`). Default `IrqMode::AUTO` (vector 24 + level). |

Timing seen by a bus callback:

- `Core::C68000`/`C68010` with `MOIRA_PRECISE_TIMING == true`: `read<>`/`write<>`
  call `SYNC(2)` before the access and `SYNC(2)` after (long: 2 / callback /
  4 / callback / 2). `clock` is therefore mid-cycle when the callback runs and
  every `sync()` has already been delivered.
- `Core::C68020`: `SYNC(x)` expands to nothing (`MoiraMacros.h` `SYNC`); an
  instruction's cycles are charged in one `sync()` at its end through
  `CYCLES_68020` (`(c) + cp`). During a callback `clock` holds the previous
  instruction's end plus whatever was charged mid-instruction: 030 i-cache
  misses (added to `clock` directly by `pomIcacheFetch`, NOT through `sync`),
  6888x busy quanta (`fpuRunBusy`, through `sync`), 040 cache hit/fill/push
  charges (`pomCache040ReadValue`/`WriteValue`/`Writeback`, through `sync`),
  explicit `SYNC_*`-free charges in FPU/MOVE16 paths.

**Position and order of 68000 bus cycles.** On `Core::C68000` every bus cycle
is four clock cycles and the callback fires two cycles into it (`read<>` /
`write<>`: `SYNC(2)`, callback, `SYNC(2)`). The order, addresses, function
codes and start cycles of the bus cycles of every instruction match the
SingleStepTests/680x0 corpus, exception stacking included
(`POM68K_VENDOR.md` rows 40-41); `tests/sst68000.cpp` compares them and is
the reference a port must keep green. A host that arbitrates the bus per
cycle (video contention, a blitter) can rely on that sequence.

### 2.2 Bus errors raised by the host

The core distinguishes three exception types (`MoiraTypes.h`):

| Thrown | Who may throw | Where it is converted | Frame |
|---|---|---|---|
| `moira::BusError(StackFrame)` via `[[noreturn]] Moira::extBusError000(addr, write)` | the host, from inside `read8/16`/`write8/16`, on `M68000`/`M68010`. The core fills `StackFrame{code, addr, ird, sr, pc, fc, ssw}` with NeoST's `raiseBusError` recipe (status word = IR bits 15-5, R/W, function code). A host may still throw `moira::BusError` with a frame of its own. | `processException<C>` → `execBusError<C>` | 68000: group-0 frame (`writeStackFrameAEBE`); otherwise `writeStackFrame1000` (68010 format $8). Not appropriate for 020+. |
| `MmuBusError` via `[[noreturn]] Moira::extBusError()` | the host, from inside a bus callback, on `M68020`/`M68EC020`/`M68030` | `processException<Core::C68020>` (and the two loop heads' own `catch (MmuBusError&)`) → `execMmuBusError<C>` | format $A/$B with SSW built from the in-flight stamp `mmuAccAddr/mmuAccSsw/mmuAccFc/mmuAccWrite` |
| `MmuBusError` via `[[noreturn]] Moira::extBusError040()` | the host, from inside a bus callback, on `>= M68EC040` | → `execMmu040BusError<C>` | format $7, SSW.ATC clear, from `mmu040AccAddr/AccVal/AccSz/AccWrite/AccData` (+ `mmu040Moves` for FC) |

Rules:

- `extBusError`/`extBusError040` replay the stamp of the access in flight;
  they are meaningful only while the core is inside a callback it issued. The
  stamp is written by `read<>`/`write<>` (plain 020), `mmuTranslateAccess` and
  `mmuFetchWord` (030), `mmu040Read`/`mmu040Write` and `mmu040StampFetch`
  (040, including the separate MOVE16 source/destination descriptors).
  Cacheable read-fill probes use a private abort caught inside the controller:
  only a demanded longword builds an architectural fault; an unused error
  returns requested bytes through a temporary buffer and leaves no cache line.
  Write-allocate probes retain the store descriptor and expose its pending
  data through WB3 on a reported read fault; their unused-beat delivery
  remains conservative and explicitly unverified.
  Raised during a 030 table-search descriptor fetch, `extBusError`
  is not a fault of the access: the search ends with MMUSR B|I, the ATC
  entry carries B, and the retried access faults on its logical address;
  a PTEST reports B|I instead of taking an exception (MC68030UM § 9.5.2,
  Table 9-3; `POM68K_VENDOR.md` row 56; gate `moira_rules_test`).
  During a 040 PTEST descriptor fetch/update, `extBusError040` similarly
  unwinds only the search: MMUSR.B is reported with the other bits clear,
  and an R-clear ATC entry records the failed translation. No access
  exception is taken by PTEST (M68000PRM-1992 PTEST, pp. 6-70/6-71;
  `mmu040_atc_test`). The 040 arms this barrier only for PTEST; ordinary
  accesses keep their existing bus-fault path.
- Called outside `execute()` (e.g. from `read16Dasm` or a host-side peek) the
  C++ exception escapes to the caller.
- On `Core::C68000`/`C68010`, `extBusError` must not be used:
  `processException<C>` handles `MmuBusError` only under
  `if constexpr (C == Core::C68020)`, so that exception would reach the
  trailing `throw exc;` and leave `execute()`. A 68000 board calls
  `extBusError000(addr, write)` (`POM68K_VENDOR.md` row 42; gate
  `moira_rules_test`).
- A fault while stacking a fault is a double fault: `processException` turns
  nested `MmuBusError`/`AddressError`/`BusError`/`DoubleFault` into `halt()`.
- The core requires C++ exceptions (all faults unwind through `throw`).
- On a faulting `MOVES`, `processException` clears `fcSource` before stacking
  (`POM68K_VENDOR.md` row 37); the stacked SSW keeps the alternate FC.

`AddressError` is thrown by the core itself (`misaligned<C,S>`, 68000/68010
only; `MOIRA_EMULATE_ADDRESS_ERROR`). On the 030/040, odd instruction-flow
targets are tested by `oddFlowTarget()` under the same setting, then raise
`execAddressError030` (format $B) or `execAddressError040` (format $2).

### 2.3 Clock

| Member | Contract |
|---|---|
| `virtual void sync(int cycles)` | default `clock += cycles`. The host's override MUST add to `clock` (POM68K: `src/MoiraCpu.h` `MoiraCpu::sync` adds, taps `onSyncCharge`, then `catchUp()` peripherals). It is the only door through which mid-instruction time reaches devices; generated code must also come through it (`pomJitSync`). |
| `getClock`/`setClock` | public; `clock` is `i64` cycles since power-up. |

#### Integrating a machine clock and device deadlines

These are host obligations, not additional CPU timing guarantees. The
030/040 cycle tables and the host's conversion to machine cycles remain
approximations (`TODO.md` § Moteur › Temps). A port must distinguish core
cycles (`clock`) from machine time: a CPU-speed multiplier changes the
conversion, never a device's clock rate. Carry fractional machine cycles
between deliveries. If the multiplier changes, rebase both the machine
clock and the undelivered fraction; POM68K's `Cpu030::pollBoostGate` and
`machineClock()` do this when floppy streaming changes the multiplier.

The rules below were established by POM68K's deadline changes of
2026-11-07 (fourteenth through sixteenth, `CHANGELOG.md`):

- **Stall, then advance devices, then serve the access.** An access aligned
  to a bus edge must observe devices at that edge. A flush before the stall
  leaves them behind if the stall does not cross the next scheduled device
  deadline. The old "next E tick" bound happened to hide that dependency.
  A deadline check alone is not a flush: `catchUp()` may return without
  advancing anything. See `Q605Memory::viaAccess8` and
  `q605_event_scheduler_test`.
- **Re-arm after accesses that change an event.** A timer load, transfer
  command, final DMA byte, interrupt acknowledgement or display-register
  write may change a device's next event without advancing `clock`.
  Recompute the bound after the access, on every exit path. An RAII guard
  is one way to keep early returns covered (`Q605Memory::viaAccess8`,
  `Q630Memory`, `Q700Memory`; `quadra_event_scheduler_test`).
- **Use the countdown's own time base.** A device countdown measured at the
  last delivery is relative to that delivery, not to the current CPU
  clock. Adding it to the current clock postpones already-running events
  by the undelivered span. Conversely, an event armed by the current access
  starts now; measuring it from the last delivery makes it early. POM68K's
  `schedulePeriphDeadline` uses `lastPeriphClock_` and subtracts the carried
  fraction; `tightenPeriphDeadline` uses the access-time `clock` and only
  brings the existing bound forward. Both convert machine cycles back to
  core cycles with the current multiplier (`Cpu030`, `Cpu040`).
- **Prove that device stepping is independent of partitioning.** Advancing
  a device by the same elapsed machine time in different slice sizes must
  produce the same pin/IRQ/data trace, with accesses at the same machine
  times. A changed deadline can expose a device that violates this without
  any CPU-state difference. POM68K's DjMEMC PIC1654S co-step still does:
  additional SCC flushes changed the guest's ADB service result, so the
  deadline port was withdrawn there (`*_prober_oracle_etalon`). A port
  must check its own devices; this is not a property guaranteed by Moira.

**Limit of the current integration:** Q605 SCSI/ASC/DAFB reads and
pseudo-DMA accesses may observe device state from the last delivery, up to
one slice old. The SWIM paths and SCSI command writes flush first. Do not
infer exact device-at-access timing, or global slice independence, from a
green CPU corpus or a stable boot fingerprint. A host requiring that
precision must synchronize the affected device to the access's machine
time, while preserving the ordering above.

### 2.4 Interrupt acknowledge (68000 only)

`virtual int iackSyncBefore(u8 level)` / `iackSyncAfter(u8 level)` (default 4/4)
are called only from `execInterrupt<Core::C68000>`, between the PC-low push
and the SR/PC-high pushes, around `getIrqVector`. They return cycles that
become `SYNC(n)`. NeoST overrides them for E-clock/IACK timing; POM68K does
not. C68010 and C68020 interrupt sequences have no IACK hook and no IACK bus
cycle.

### 2.5 State, instruction and exception delegates

| Member | When | Models |
|---|---|---|
| `cpuDidReset()` | end of `reset<C>()` | all |
| `cpuDidHalt()` | `Moira::halt()` (double fault, nested fault) | all |
| `willExecute(const char*, Instr, Mode, Size, u16)` | handler entry (`AVAILABILITY` macro) for instructions matching `MOIRA_WILL_EXECUTE` (`STOP`, `TAS`, `BKPT` in POM68K's `MoiraConfig.h`) | all |
| `didExecute(const char*, Instr, Mode, Size, u16)` | `FINALIZE` for `MOIRA_DID_EXECUTE` (`RESET`) | all |
| `willExecute(M68kException, u16 vector)` / `didExecute(...)` | before/after `execException<C>`, `execBusError<C>`, `execAddressError<C>`, `execMmuBusError<C>`, `execMmu040BusError<C>`, `execAddressError030/040` | all |
| `willInterrupt(u8 level)` | first thing in `execInterrupt<C>` (before any push) | all |
| `didJumpToVector(int nr, u32 addr)` | end of `jumpToVector<C,F>` (on 030/040 before the loop head refetches) | all |
| `didChangeCACR(u32 raw)` | `Moira::setCACR`, reached by `MOVEC` to CACR; receives the RAW value (write-only strobes such as 030 CI/CEI are visible only here; the stored `reg.cacr` is masked by `cacrMask()`) | 020+ |
| `didChangeCAAR(u32)` | `Moira::setCAAR` (`MOVEC` to CAAR) | 020/030 |
| `illegalOpcodeHook(u16 opcode)` → `bool` | `execIllegal<C>`, before the ILLEGAL exception; returning `true` consumes the opcode like a NOP (`prefetch<C, POLL>`). Default `false` | all |
| `willProcessFault(const StackFrame&)` | `processException<C>` for every `AddressError`/`BusError`, including one raised while stacking another (double fault → `halt()`). MMU faults (`MmuBusError`) are not reported | 68000/68010 faults |
| `setBusLock(bool)` | `execTas`: `true` before the read, `false` after the write, also when either throws | all |

No delegate fires for `CINV`/`CPUSH` (`MoiraExec_cpp.h` `execCinv`,
`execCpush`); with the 040 cache model off they are no-ops apart from timing.
No delegate fires for PMOVE/PFLUSH or 040 MMU MOVECs; those bump
`pomJitMmuGen` (§ 9) instead.

### 2.6 Debugger delegates

Evaluated only while `flags` carries `State::CHECK_BP`, `CHECK_WP` or
`CHECK_CP` (set by `Debugger` in `MoiraDebugger.cpp`):

- `didReachSoftstop(u32)`, `didReachBreakpoint(u32)`: end of `execute()`
  slow path, after the instruction retired.
- `pomDidReachWatchpoint(u32 addr, Size S, bool write, bool program)`: before
  the access, at six sites — `read<>`, `write<>` (masked bus address),
  `mmuRead`, `mmuWrite`, `mmu040Read`, `mmu040Write` (LOGICAL address). The
  default forwards to `didReachWatchpoint(addr)`. A watchpoint disables the
  JIT fetch window and data windows (`pomJitFetch`, `pomJitData` test
  `CHECK_WP`).
- `didReachCatchpoint(u8 vector)`: `jumpToVector`, `execMmu040BusError`,
  `execAddressError030/040`.
- `didReachSoftwareTrap(u32)`: `execLineA` when the opcode is a registered
  `debugger.swTraps` entry.

### 2.7 MC68020 CALLM/RTM access control

`virtual bool readModuleCpuSpace8(u32, u8&) const`,
`writeModuleCpuSpace8(u32, u8) const`, `writeModuleCpuSpace32(u32, u32) const`
— default `false`. Called from `execCallm`/`execRtm` (`MoiraExec_cpp.h`)
for type-$01 module descriptors only, at CPU-space addresses
`$10000`-`$1005F` (CAL/AS/IAL/DAL and descriptor-address registers). `false`
means "no access-control hardware" and the core takes the architected format
error. `CALLM`/`RTM` are available on `AV::M68020` only.

---

## 3. Configuration the host injects

| Setter | Default | Effect |
|---|---|---|
| `setModel(Model)` / `setModel(cpu, dasm)` | `M68000` | rebuilds the 65 536-entry jump tables (`createJumpTable`), masks `reg.cacr`, clears `LOOPING`. Call before `reset()`. |
| `setFPUModel(FPUModel)` | `NONE` | rebuilds jump tables, `fpuResetState()`. FPU handlers are `AVAILABILITY(Core::C68020)`: attached to a 68000/68010 model a 6888x is never reached — every $Fxxx stays the Line 1111 trap, vector 11, with the 68000's 6-byte or the 68010's format $0 frame (`moira_rules_test` § Line-F on a 68000/68010, with a 68020 control row that does execute the FMOVE). |
| `setIplDelay(i64 d4, i64 d2)` | 0, 0 (off) | NeoST deferred IPL recognition (WinUAE `ipl_fetch_next` port, § 4). Never set by POM68K. A JIT backend must refuse when on (`pomJitSimpleIpl`). |
| `irqMode` (protected member, no setter) | `IrqMode::AUTO` | `USER` routes through `readIrqUserVector`; `SPURIOUS` → 24; `UNINITIALIZED` → 15. |
| `setMmu040AtcArmed(bool)` | true | false = walk per access (differential mode); also makes `pomJitProbeCode` refuse. |
| `setPomCache040(bool)` | false | arms the data-bearing 040 I/D caches (§ 7); inert below `M68EC040` (`pomCache040Active`). Flushes JIT data mappings on change. |
| `setPomCmStats040(bool)` | false | diagnostic CM-bit histogram per ATC fill, printed at exit. |
| `setPomCache040Timing(PomCache040Timing)` | `{hit=0, lineFill=8, pushLong=2}` | cycles charged through `sync()`; bumps `pomJitCache040Gen`. |
| `pomIcache` (protected member) | `armed=false`, `missPenalty=0` | 030 i-cache timing overlay, below. |
| `debugger` (public member) | empty | breakpoints/watchpoints/catchpoints/soft traps. |
| `setDasm*`, `setDump*` | — | disassembly style only. |

`irqDelay` is internal state, not configuration: `Moira::setSR` sets it to 2
when `cpuModel >= M68020` and the new mask is lower than the old; the
`execute()` slow path decrements it instead of calling `checkForIrq()`.
`reset<C>()` clears it. The depth is empirical (grade F), originally set
for a SimCity-2000 symptom later attributed to Egret. No manual establishes
it; calibration and a hardware IPL-recognition trace are still owed
(`TODO.md` § Moteur › Temps).

### 3.1 `MoiraConfig.h` macros (POM68K values)

| Macro | POM68K | Meaning |
|---|---|---|
| `MOIRA_ENABLE_JIT` | 1 | optional acceleration API/storage and hot paths; 0 builds the standalone interpreter (§ 9) |
| `MOIRA_PRECISE_TIMING` | true | `sync()` around every bus access; 68000/68010 only (§ 4.4) |
| `MOIRA_VIRTUAL_API` | true | virtual host interface |
| `MOIRA_EMULATE_ADDRESS_ERROR` | true | 68000/68010 odd-address `AddressError` |
| `MOIRA_EMULATE_FC` | true | `fcl` maintained by `setFC` |
| `MOIRA_ENABLE_DASM` | true | disassembler tables |
| `MOIRA_BUILD_INSTR_INFO_TABLE` | true | `getInstrInfo` |
| `MOIRA_MIMIC_MUSASHI` | false | accuracy mode |
| `MOIRA_WILL_EXECUTE` | `STOP \|\| TAS \|\| BKPT` | instruction delegate filter |
| `MOIRA_DID_EXECUTE` | `RESET` | instruction delegate filter |

POM68K edits the file in place; NeoST rewrites it at configure time
(NeoST `CMakeLists.txt` forces `PRECISE_TIMING true`, `MIMIC_MUSASHI false`,
`EMULATE_ADDRESS_ERROR true`).

### 3.2 The 68030 i-cache timing overlay (`PomIcache`)

`Moira.h` `struct PomIcache { armed, missPenalty, tag[16], valid[16],
fetches, hits, misses; reset(); clearEntry(caar); }`. Model: 16 lines × 4
longwords, logical, direct-mapped, tag = A[31:8] | supervisor bit 31,
per-longword valid bits, whole-line eviction on tag change (MC68030UM § 6).

- Charged in `pomIcacheFetch<Words>(pc)`, called from `mmuFetchWord` (one
  word) and from `mmuExecuteStart`'s fused path (two words). Both are 68030
  instruction-fetch paths only: on a 040 the overlay can be `armed` and never
  charges (`PomJitLayout::icLive`).
- `fetches` counts whenever armed; nothing else happens unless `reg.cacr`
  bit 0 (EI) is set. A miss does `clock += missPenalty` directly (not
  `sync()`), before the word is translated and read.
- Fetches served from the post-PMOVE pipe (`mmuPipe*`) return before the
  overlay and count nothing.
- CACR strobes: the host's `didChangeCACR(raw)` should call
  `pomInvalidateIcache030(raw)` — CI (bit 3) → `reset()`, else CEI (bit 2) →
  `clearEntry(reg.caar)`. Hard reset should call `pomIcache.reset()`
  (`reset<C>()` does not).
- Arming: set `armed`, `missPenalty`, call `reset()` (POM68K:
  `src/MoiraCpu.h` `armIcacheOverlay`).

### 3.3 Process environment

The core reads no environment variable except `NEOST_EXC_DIAG`, at three
sites, each a function-local `static const bool` evaluated once: `Moira.cpp`
`Moira::setIPL` (`[PIN]` trace), `MoiraExceptions_cpp.h`
`execInterrupt<Core::C68000>` (`[EXC]` trace), `MoiraDataflow_cpp.h`
`jumpToVector` (`[JTV]` trace; the 030/040 early return skips it). The 040
cache switch and CM histogram were moved to `setPomCache040` /
`setPomCmStats040` (`POM68K_VENDOR.md` row 39).

**Since 2026-11-07 the paragraph above is history**: the three sites test a
member set by `setPomExceptionDiag(bool)` (row 49) and the core reads no
environment variable at all. `docs_test` holds it: no `getenv` under
`extern/moira/Moira/`. A host that wants the trace calls the setter; POM68K
does so from `jit::ResolvedConfig::exceptionDiag`, fed by `NEOST_EXC_DIAG`
through the startup snapshot.

---

## 4. Interrupts and time

### 4.1 Pins and polling

- `setIPL(u8)`: on a change, records history (`iplPrev`, `iplChangeClock`,
  `iplChangeClockPrev`), stores `ipl`, sets `State::CHECK_IRQ`. The host must
  call it on every level change of its interrupt resolver.
- `pollIpl()` (= `POLL_IPL`): copies the pin into the polled `reg.ipl`
  (deferred-recognition rules apply when `iplDelay4 != 0`: settled → new
  value; recent → previous value; very recent → `iplDeferred`, applied at
  the next `execute()` slow path). Also feeds the JIT timing probe.
- `checkForIrq()` takes the interrupt when `irqEligible()`: `reg.ipl`
  above `reg.sr.ipl`, or a sampled level 7 — on the 68000/68010 always, from
  the 68020 up only while `nmiLatch` holds a pin transition to 7 that no
  level-7 acknowledge has consumed yet ([B] MC68030UM-1989 §8.1.9; `setIPL`
  sets the latch). It clears `CHECK_IRQ` once `reg.ipl == ipl` and nothing
  is taken, so a held level 7 under mask 7 no longer keeps the slow path
  armed.

Recognition points (where `reg.ipl` is refreshed):

| Path | Poll site |
|---|---|
| 68000/68010/plain 020 | `read<>`/`write<>` when the access carries `Flags` `POLL` — the instruction's final prefetch (`prefetch<C,POLL>`); long accesses poll between the halves |
| 68030 | top of `mmuExecuteStart` (every instruction), plus `POLL` sites inside `mmuRead`/`mmuWrite` (and the data-window fast path at the same positions) |
| 68040 | top of `mmu040InstrStart`, plus handler-level `POLL_IPL` in selected instructions (`MoiraExec_cpp.h`) |
| STOP | each `execute()` call while `STOPPED` polls, re-arms `CHECK_IRQ` if level > mask (NeoST level-sensitive fix) and `sync(2)` |
| 6888x long ops | `fpuRunBusy`: every 8-cycle quantum `sync`s, polls, and throws `FpuMidInstruction(reg.ipl)` if an interrupt is acceptable and work remains (§ 6) |
| JIT fetch flavours | `pomJitFetch020<P>`, `pomJitFetch000<C,P>` poll exactly where `read<>` would |

The interrupt is then taken in the `execute()` slow path, after `irqDelay`
and before the next instruction; `execInterrupt<C>` clears `STOPPED` and
`LOOPING`, zeroes `reg.ipl`, raises the mask, stacks (020+: format $0, plus
format $1 throwaway when `reg.sr.m`; format $9 after an FPU mid-instruction
checkpoint on 6888x) and vectors.

### 4.2 STOP

`execStop`: `setSR(operand)`, `flags |= STOPPED`. `execute()` then returns
after `sync(2)` per call until an interrupt is taken, a trace fires, or (user
mode) a privilege exception. NeoST's STOP+8 grace (`stopGraceUntil`) is not in
this fork (§ 12). On 020+, a STOP whose operand lowers the mask also arms
`irqDelay = 2`, consumed by the next two `execute()` calls.

### 4.3 Running

`execute()` runs one instruction (fast path when `flags == 0`);
`execute(i64 cycles)` and `executeUntil(i64 cycle)` loop `execute()` while
`clock < target` and may overshoot by one instruction. `execute()` asserts
`reg.pc0 == reg.pc` at entry and exit; a host that sets PC must keep `pc0`
equal and refill the queue (`setIRD`/`setIRC`) on pre-030 models.

### 4.4 `MOIRA_PRECISE_TIMING` per core

- C68000/C68010: true → `SYNC(x)` = `sync(x)` inside handlers and around every
  bus cycle; `CYCLES_68000/68010` are empty. Devices are caught up at bus
  granularity.
- C68020: `SYNC(x)` is always empty (`MoiraMacros.h`); time arrives through
  `CYCLES_68020` = `sync(c + cp)` at instruction end, plus the mid-instruction
  charges listed in § 2.1. The 020 cycle tables are used for the 030 and
  the 040 as well (approximate; § 10).

### 4.5 Time scaling in wrappers

The core has one clock. POM68K's 030/040 wrappers run the core faster than
machine time and scale back down when catching up peripherals: e.g.
`src/Cpu030.h` `cacheBoost_` (core cycles per machine cycle), `boost_`,
`machineClock()`, `flushTicks()`, with `icacheMiss_` passed to the overlay as
`missPenalty`. The contract a host must keep is generic: every cycle the core
reports through `sync()` (and the direct `clock` additions of the i-cache
overlay and `pomJitBiasClock`) is a core cycle; conversion to device time, and
the deadline at which `sync()` calls `catchUp()`, belong to the host.
Device code must never read host wall time (`CLAUDE.md` invariant).

---

## 5. MMU and bus faults

The host provides physical-bus callbacks only. Translation, ATCs, table walks
(including U/M descriptor write-back through `write16`), transparent
translation and fault frames live in the core. No host-side MMU exists or is
expected.

### 5.1 68030 (`M68030` only)

- `MoiraMmu030Walk.h` exposes the table geometry as the header-only
  `moira::mmu030::tableWalk<MaintainHistory>` algorithm. Its inputs are
  TC/CRP/SRP, address, FC, access direction and stopping level, plus physical
  descriptor read/write callbacks. The CPU provides live bus callbacks;
  an inspector can use side-effect-free reads, `MaintainHistory=false`,
  and level zero to resolve the complete mapping without U/M or ATC changes.
  WP/S status is separate from invalid mappings (B/L/I), so inspection may
  ignore protection. TC.E, FC=7 bypass, TT matching and the final page offset
  remain caller decisions. This is not an ATC lookup or an access verdict.
- Funnel: `read<>`/`write<>` → `mmuRead<C,S,F>`/`mmuWrite<C,S,F>` for every
  access (bus splitting, access log `mmuAd`/`mmuIdx`/`mmuIdxDone`);
  `mmuFetchWord` for every instruction word; `mmuTranslateAccess` per
  sub-access (stamps `mmuAcc*`, returns identity when TC.E clear or FC = 7).
- `mmuExecuteStart<C>`: `POLL_IPL`, resets `mmuState`, `mmuIdx/IdxDone`,
  `mmuAd`, `mmuFixupReg`, `mmuCcrSave`, `mmuLogging`, `mmuRmw`, `mmuOpcodeV`;
  fetches `ird`/`irc`.
- ATC: `MmuAtcEntry mmuAtcArr[MMU_ATC_ENTRIES]` (22), fully associative,
  exact FC match, pseudo-LRU (`mmuAtcTouch`, `mmuAtcMruCount`) with a
  last-hit memo `mmuAtcLast[8][2]`. Flushes: `mmuAtcFlushAll/FlushFc/
  FlushPage/FlushPageFc` (PFLUSH family, PMOVE).
- TT registers `reg.tt0`/`reg.tt1`: `mmuMatchTTAccess` (OK-match only;
  locked RMW uses the RWM rule).
- Faults: `mmuPageFault` captures `mmuSsw`, `mmuFaultAddr`, `mmuWb*`,
  `mmuStageB`, applies pending `(An)±` fixups, throws `MmuBusError`;
  `execMmuBusError<C>` stacks format $A (short) or $B (long) via
  `writeStackFrameShortBusFault`/`writeStackFrameLongBusFault`.
- RTE of $B with SSW DF cleared by the handler arms the one-shot latch
  `mmuRteSubstArmed/Write/Addr/Data/Pc`; `mmuRead`/`mmuWrite` complete the
  re-executed access without a bus cycle (read returns the stacked data
  input buffer; write is skipped). Any new fault voids it.
- Pipe carry: PMOVE to TC/CRP/SRP calls `mmuCapturePipe()` with the old
  mapping; `mmuFetchWord` serves up to 4 linear words (`mmuPipeAddr`,
  `mmuPipe[4]`, `mmuPipeCnt`) and drops them on the first non-linear fetch.
  `pomMmuPipeLive()` exposes it.
- External /BERR: § 2.2.

### 5.2 68040 (`>= M68EC040`)

- `mmu040Read<C,S>(addr, data)`/`mmu040Write<C,S>` with page-boundary
  splitting; `mmu040Translate` (TTR `mmu040MatchTTR`, then ATC, then
  `mmu040Walk` with U/M write-back); `mmu040Fault` throws `MmuBusError`;
  `execMmu040BusError<C>` stacks format $7 with the last-write dichotomy
  (fault on the instruction's last write → next PC, no restore; otherwise
  restart: CCR restored, fixups undone, PC = instruction).
  FPU stores and MOVEP stores always take the restart branch in this model.
  For MOVEP every byte, including the final one, keeps PC at the instruction;
  a repaired fault followed by RTE repeats the transfer, preserving earlier
  writes. This is WinUAE evidence @ Hatari e77819f7, held by
  `moira_rules_test`; the manual's generic format-$7 next-PC diagram does
  not specify the partial MOVEP case. A real 040 fault capture is still
  needed before claiming silicon fidelity for this restart policy.
- `mmu040InstrStart<C>`: `POLL_IPL`, resets `mmu040EffAddr`,
  `mmu040AccFirst`, `mmu040AccSplit`, `mmu040LastWrite`, `mmu040Moves`,
  `mmu040Lrmw`, `mmuFixupReg`, `mmu040CcrSave`; fetches `ird`/`irc`.
- ATCs: `Mmu040AtcEntry mmu040AtcI[64]`, `mmu040AtcD[64]`, sixteen
  four-way sets; index LA15:12 for 4 K pages or LA16:13 for 8 K pages.
  Invalid ways have priority; otherwise the low two access-counter bits
  select the victim (MC68040UM-1993 §3.3). Global bit honoured
  by `mmu040AtcFlushNonGlobal`. `setMmu040AtcArmed(false)` forces a walk per
  access.
  Tags distinguish logical page plus access FC2, independently of descriptor
  supervisor protection. MOVES uses SFC/DFC. JIT probes and cache-line
  publications enforce the same domain (`mmu040_atc_test`).
  Hits through instruction/data windows and both native backends debit the
  same phase. Native probes stage semantic operand weights; retirement or
  an exact accessor commits them. Failed speculative accesses restore the
  ATC arrays, phase and last-hit memos before full instruction replay.
  PFLUSH invalidates entries without resetting the phase; reset and snapshot
  restore initialize this derived state. Independent zero-seeded counters,
  lookup/installation debit edges and PTEST phase remain grade-F choices:
  the manual does not pin those details. The directed gates compare victims
  and descriptor U bits, including the code/data windows, threaded replay,
  native DTLBs, cache lines, faults and retained blocks across TC/TTR changes.
- MMU instructions (MC68040UM-1993 §§ 3.7.2/3.7.3;
  M68000PRM-1992 PFLUSH/PTEST): PFLUSH/PFLUSHN select FC2 from DFC and
  invalidate the matching page in both I/D ATCs; PFLUSHA/PFLUSHAN ignore
  DFC and select all pages/domains. The N variants spare global entries.
  PTEST flushes only its DFC-selected I/D entry and privilege, even when
  global, then searches/refills it. Invalid descriptors or descriptor
  /BERR create an R-clear entry; TTR matches allocate none. U/M history
  and MMUSR report the search. The other domain/ATC stays resident.
  Probes refuse negative entries, and later accesses fault without a new
  walk. Undefined DFC values (0/3/4/7) are not qualified. The diagnostic
  `setMmu040AtcArmed(false)` suppresses PTEST fills as well as normal fills.
- Registers: `setURP040`, `setSRP040`, `setTC040` retain the I/D ATCs,
  including across TC.E disable/re-enable (MC68040UM-1993 § 3.7.4,
  `mmu040_atc_test`). Resident translations keep their old mappings;
  misses use the new roots. Guest software must issue PFLUSH when required.
  These setters still bump `pomJitMmuGen` and revoke derived data mappings
  and cache-line publications; retaining the ATC does not retain a fetch
  window through a translation-control change.
  Other accessors:
  `setITT0/ITT1/DTT0/DTT1` (masked `$FFFFE364`, bump `pomJitMmuGen`),
  `setMMUSR040`.
- MOVEM latch: `mmu040MovemArmed`, `mmu040MovemEa` (public) record the
  EA during the transfer; a fault consumes the latch into SSW.CM and the
  format-$7 EA. RTE restores it from CM and the stacked EA. Indexed/PC-relative
  MOVEM uses that EA without repeating memory indirection; other modes use
  current An (MC68040UM-1993 §§8.4.6.2/8.4.6.7, ruling D34). All operands
  repeat, including the completed prefix; source values are current. Success
  clears the latch and a further fault consumes it into another CM frame.
  `moira_rules_test --movem-restart` holds 4 848 sequences. `pomVisitState`
  carries the live continuation without an archive-format change.
- MOVE16: `mmu040Move16[4]` line buffer, `mmu040GetMove16`/`PutMove16`.
  Each direction stamps its aligned logical line, data space, direction and
  line size before translation; the destination also sets the EA used by
  the existing WB2 capture. Neither inherits instruction-fetch attributes.
  `cache040_test` faults every host beat, checks WB2/PD and retries safe RAM
  through RTE, on all five forms and both page sizes. Cache-on cases are
  misses; this does not establish resident-hit coherency or pipeline fidelity.

### 5.3 Function codes

`fcl` holds FC1:FC0, `fcSource` selects the FC source (0 = `sr.s<<2 | fcl`,
1 = `reg.sfc`, 2 = `reg.dfc`; `Moira::readFC`). `setFC<M>()` always drives
`FC::USER_DATA` for operand accesses, including PC-relative reads (SST rule,
§ 12). `MOVES` sets `fcSource` (030) or `mmu040Moves` (040). A host that
decodes FC (e.g. CPU space, FC = 7) reads `readFC()` from inside its
callback. The core never generates FC = 7 cycles for coprocessor
communication (§ 6.4); FC = 7 reaches the host only through `MOVES` with
SFC/DFC = 7 and through CALLM/RTM's own hooks (§ 2.7, which bypass the bus).

### 5.4 Known model limits

- One-word lookahead: `irc` at `pc+2` is fetched (and may fault or touch a
  page) at instruction start on 030/040 even when the instruction is one word
  long; visible only for an instruction on a page's last word.
- Continuation and restart, per model. The 68030 continues a faulted
  instruction from the frame's access log after RTE ([B] MC68030UM-1989
  §8.2.1; since 2026-11-19): completed accesses are not reissued, and a
  DF-cleared frame delivers its data input buffer. The 68040 restarts the
  instruction ([B] MC68040UM-1993 §8.4.6), with its MOVEM latch for the
  indexed modes (ruling D34). The plain 020 is below. `fault_transparency_test`
  holds the property a host relies on — a fault whose handler lets the access
  through and returns leaves the state of a run that never faulted — by
  faulting every recorded cycle of 1 023 instructions on the 68030 and the
  68040; `berr030_test` and `berr020_test` hold the frames. Not covered,
  each named in `TODO.md` § Justesse 68030/68040: a locked read-modify-write
  with DF cleared on the 68030 (excluded from substitution), and the 68040
  bit-field, CAS/CAS2 stores, a MOVEM loading its own base register, and
  packed FPU operands.
- The plain 020/EC020 path seeds its restart context at handler entry,
  before prefetch can advance `pc0`. For a data fault it rolls back the
  interpreter's CCR/EA updates, then uses a format-$B one-shot retry after
  software clears DF. Reads use the right-justified input buffer; writes
  skip the completed transfer. A second longword beat can consume a word
  substitution. Program prefetch never consumes a data result, and reset
  cancels it. Each private 020 frame retains its original PC, so a handler
  redirecting the stacked PC cannot pass an old completion to a new access;
  nested frames retain independent original PCs. `berr020_test` runs 404 sequences with both core builds,
  including user/supervisor, MOVES FC=7 and fresh-instance restoration.
  MC68020UM-1992 §§6.2.1–6.2.3 define the software-completion protocol and
  reserve SSW bit 9; only the 030 still uses that oracle-private marker.
  Internal 020 frame words remain the fork's replay encoding, unverified
  against silicon. Locked RMW with DF cleared and replay of prior successful
  transfers remain outside this proof.
- 030 `MOVEM`/FPU operand fixups follow WinUAE's encoding; see
  `POM68K_VENDOR.md` § *68030 MMU bus layer*.

---

## 6. FPU

### 6.1 Arithmetic backend

`extern/softfloat` (`softfloat.c`, `softfloat_decimal.c`, `softfloat_fpsp.c`,
headers), built as the separate static C library `softfloat68k`
(`extern/softfloat/CMakeLists.txt`); `moira` links it PUBLIC
(root `CMakeLists.txt`). `Moira.cpp` and `MoiraCore_cpp.h` include
`softfloat.h` and `softfloat-specialize.h` inside `extern "C"`; the
library's exports carry the prefix `pom68k_sf_` (`softfloat-prefix.h`). `MoiraTypes.h` `FpuExtended`
mirrors `floatx80` bit for bit so `Moira.h` does not include the C header.

Arithmetic context ownership: each `Moira` owns an opaque `float_status`
through a private `unique_ptr`; the public header forward-declares the C
struct and does not include softfloat. Conversions, rounding/exception flags
and the eight `floatx80_internal_*` capture fields use that instance's context.
The seven result getters take an explicit context. Rearming from FPCR alone
was insufficient even on one host thread: another CPU executing from a memory
callback could change the suspended instruction's rounding or clear its flags.
`fpu_context_test` reproduces both cases on 030+68882 and full 040, checks
interleaved intermediate captures, and runs independent CPUs on two host
threads (2,048 instructions total). The same witness runs on `moira_interp`.
A threadless WebAssembly build executes the deterministic cases.

The context is host scratch, not guest state: instruction-boundary archives
already retain the completed/pending FPU results and FSAVE micro-state. Numeric
instructions rearm and clear the context before using it; restoring a CPU
still uses the existing visitor and payload version (`moira_state_test`).
This adds one pointer and one context allocation per CPU. It removes all eight
writable C-library globals; an `nm` audit and the regression evidence live
under `scratchpad/2026-11-10/fpu-context/`. Sharing one CPU between host threads
still requires host synchronization. The optional `mmu040AtcFill` histogram
remains shared and is touched only with `setPomCmStats040(true)`; no claim is
made that this diagnostic is thread-safe.

### 6.2 6888x vs integrated 040

- `M68881`/`M68882`: full 6888x programmer's model, transcendental set (FPSP
  port), packed decimal, pre-instruction exceptions (format $0) and
  post-instruction exceptions (format $2 with the F-line instruction address
  on the 020/030, MC68030UM-1989 Figure 10-45; D23a, `execFpuException`),
  FSAVE NULL (4 bytes) / IDLE ($1F/$18 on
  68881, $1F/$38 on 68882) / BUSY ($1F/$B4, $1F/$D4); FRESTORE accepts
  these and opaque hardware BUSY frames; invalid frames → format error
  (`execFRestoreFormatError`). On `M68030`, FSAVE skips the eight
  68882-internal longs, as the oracle does.
- `M68040`: native subset only; unimplemented opcodes and denormal/packed
  operands trap to FPSP vectors (`execFpuUnimplemented040`,
  `execFpuDatatype040`) with revision-$41 FSAVE frames (NULL/IDLE 4 bytes,
  UNIMP header `$41/$30`, BUSY header `$41/$60`). FPCR keeps all 16 bits (`setFPCR`).
- No FPU on a 040 model (`NONE`): F2xx → vector 11 format $4
  (`execFpuDisabled040`).

### 6.3 Mid-instruction interrupts (6888x only)

`fpuRunBusy<C>` sets `fpu.busy`, `busyOpcode`, `busyExt`, `busyUntil`,
keeps the completed result in `busyFp[8]`/`busyFpsr`, and runs the operation
in 8-cycle quanta. If an acceptable interrupt is pending it throws
`FpuMidInstruction(level)`; `processException<Core::C68020>` sets
`fpuMidInterruptFrame`, calls `execInterrupt<C>`, which stacks format $9
(`writeStackFrame1001` with `fpu.busyIa`) on models below 040. The next FPU
instruction, FSAVE (BUSY frame) or `fpuCompleteBusy(wait)` completes or
serializes the pending command. The integrated 040 never enters this path.

### 6.4 Coprocessor detection

The core emits no CPU-space (FC = 7) CIR cycles: with an FPU attached, F-line
coprocessor instructions execute internally; with `NONE`, they take Line-F.
A guest that probes the CIR directly (MOVES with SFC = 7 to the coprocessor
CIR window, e.g. `$22000` for coprocessor ID 1) reaches the host's bus
callback with `readFC() == 7`. A host that wants a detectable absent FPU must
raise a bus error there (POM68K: `src/Cpu030.cpp`
`Cpu030::checkCoprocessorBus` calls `extBusError()` when `getFPUModel() ==
FPUModel::NONE`, `readFC() == 7`, `(addr & $FFFFE000) == $22000`;
`src/Pb030Cpu.cpp` does the same). On a present FPU's CIR read the value is
not observed by any Macintosh ROM that probes this way, so the host may
forward the read to its bus as POM68K does:
[C] the nine ROM images carrying the probe (LC `350EACF0`, IIsi `36B7FB6C`,
Classic II `3193670E`, LC II `35C28F5F` at $40A03A8A; IIvx/IIvi `4957EB49`;
Quadra 700/900 and PowerBook 140/170 `420DBFF3`, Quadra 950 `3DC27823`,
Color Classic `ECD99DC0`, Macintosh TV `EAF1678D`) follow `MOVES.W $22000,D1`
with `CMP.B D1,D1` — Z set whatever was read — so only the /BERR path, whose
handler clears the flag, tells the two sockets apart. Gate:
`lcii_boot_etalon` (68882 populated, `HWCfgFlags` $FC00) and its interpreter
twin. [B] MC68881UM-1989 §6.1.12 (p. 246) and Table 7-7 (p. 284): an idle
FPCP answers a null primitive with CA = 0 ($0800-$0802) — the value a
strict host would return; the same section reads the response CIR with
exactly this MOVES/SFC = 7 sequence.
`TODO.md` records that this probe is reimplemented per board for lack of
core-emitted CPU-space cycles.

---

## 7. 68040 caches

`MoiraCache040.h` `struct Cache040`: 4 KB, 64 sets × 4 ways × 16-byte lines,
physically indexed and tagged (set = PA[9:4], tag = PA[31:10]), per-longword
dirty bits on the data cache, global 2-bit replacement counter, invalid ways
first. CM modes: `CM_WRITETHROUGH`, `CM_COPYBACK`, `CM_SERIAL_NC`, `CM_NC`.
The struct owns no bus and no clock.

In `Moira` (active only when `setPomCache040(true)` and model `>= M68EC040`):
`pomCache040I`, `pomCache040D`, line fills and writebacks through the host's
`read16`/`write16`, charges from `PomCache040Timing` through `sync()`,
`CINV`/`CPUSH` via `pomCacheOp040` (An is physical, without a TTR/ATC/table
lookup; CPUSH invalidates and exports a saved line image to the bus), MOVE16 miss bypass,
locked RMW and MOVES resolving dirty data first. The legacy `PomIcache`
overlay is independent of this model.

`pomCache040Enabled` follows CACR.DE/IE. `pomCache040Cm` separately inhibits
MOVES and locked operand accesses, so the enabled data controller still
pushes a dirty match or invalidates a clean one before using the external
bus. TAS, CAS and CAS2 all arm the locked marker; their operand reads need
write permission. `cache040_test` records actual operand bus transfers on
EC/LC/full 040, including 4K/8K aliases, absent/clean/dirty lines, MOVES
SFC/DFC 1/2/5/6 and successful CAS/CAS2. Separate controls preserve ordinary
CACR-disabled retention and hold protected CAS2 reads in either operand.
Failed comparisons also use the 040 terminal write: CAS writes its read
operand back; CAS2 writes only its second read operand. `cache040_test`
records the transfers and faults each host beat, including WB3 completion
and RTE. 68020/68030 keep their earlier no-write behavior. The 040 write
path preserves the existing final-store/next-PC policy and commits Dc only
after the write. CAS follows the pinned WinUAE ordering; CAS2's extension
of that fault policy remains an explicitly unverified pipeline assumption.
A successful dirty push restores the caller's logical bus stamp before
its following operand access. Seventy MOVES/TAS read-fault cases distinguish
that descriptor from the physical push descriptor. The disabled-cache
locked-hit quirk, simultaneous pending pipeline buffers, write-allocate unused-beat delivery
and MOVE16 resident-hit coherency remain open.

Read fills distinguish the requested byte span from the rest of the wrapped
four-longword read. A demanded abort retains the original logical read
address, size and space. On an unused abort, completed bytes return through
a caller-owned buffer and the new cache line is invalidated. A dirty victim
is restored before returning; successful replacement reads precede its push.
`cache040_test` holds 4 872 data and 224 program-read sequences, including
misalignment, wrap, both host words and dirty-victim preservation. The
write-allocate unused-beat policy, simultaneous pipeline buffers and higher-level deferred
instruction-prefetch exceptions retain their existing limitations.

Write-allocate fills also read before pushing a dirty victim and keep the
original logical store descriptor throughout. A reported fill-read error
builds a read SSW and a register-aligned pending WB3 store, with WB1/WB2
invalid. The existing final-store PC/CCR/EA policy is preserved. The
14 616 MOVE.B/W/L sequences in `cache040_test` exercise every host word,
cross-line stores, both privileges, flat/4K/8K aliases and missing/clean/dirty
victims. Software WB3 completion followed by RTE advances without another
operand access or EA update. WB3 assignment and the conservative reporting
of unused write-fill errors remain model choices awaiting silicon capture.

Push faults now export write/TM=0/TT=0, physical FA=WB1A, an invalid
WB1 status and the complete four-longword PD image. One dirty longword
pushes that longword; multiple dirty longwords push the entire line.
WB3 has an independent logical address for the ordinary pending store.
A successful replacement read remains valid after a push fault; CPUSH
invalidates its selected line even when the push fails. A local line copy
keeps the image alive while the sink is running. A separate private push
probe does not leak a physical beat stamp into pending-store metadata.

The initial 5 733 push sequences expose 15 848 failures. The expanded
12 285 sequences cover B/W/L pending stores, CPUSH line/page/all,
replacement reads/writes, NC reads/writes and locked TAS, every host beat,
all single-dirty positions and several multi-dirty masks, both privileges
and flat/4K/8K aliases. Software completes actual PD first, then WB3 through
architectural memory so a retained new line stays coherent. RTE cannot
repeat a completed push or replacement fill. Ordinary-store WB3 placement
and NC-hit invalidation on push failure remain explicit synchronous-model
choices; asynchronous WB2/WB3 combinations and pending MOVE16 need further
witnesses. The new WB3 address is fault-to-frame scratch, with no state
surviving the instruction boundary and no snapshot payload change.

For split-page ordinary data/fill errors, FA remains the initial logical
address while MA requires an ATC fault on the second page. An external
/BERR clears MA even on a later fragment. `cache040_test` holds 8 592
sequences with 4K/8K aliases, physical/validity/protection faults, read and
pending-store completion, alignment/privilege/cache-mode controls and exact
bus prefixes. This is D32's primary-manual ruling over the pinned oracle's
unconditional MA; it does not change the existing WB3/restart policy or
change the descriptor-error policy described next.

Descriptor-cycle /BERR now unwinds the ordinary 040 walk before building
an original-access ATC fault, with MA on a later page and the original
logical FA/size/direction/FC and pending WB3. An R=0 entry keeps that failure
resident until PFLUSH. PTEST still reports MMUSR.B without a frame. Both
normal and exceptional exits clear the table-search context. Root/pointer
U writes follow the next successful descriptor read (Figure 3-10); the
shared physical longword helper sequences both host words explicitly.

`cache040_test --descriptor-faults` holds an expanded 14 112 cases,
including actual code fetches, PTEST domains, indirect pages, split data,
both halves of descriptor reads/U/M writes and M re-walk hits. A following
TTR physical fault distinguishes cleaned-up search state; software repairs
the original frame and retries or completes WB3 on safe RAM. D33 records
the deferred U order over the pinned oracle. This does not add descriptor
LOCK waveforms, alter the existing pending-store stage policy, or itself establish
ordinary validity/protection failure retention; that is covered next.

Ordinary translation now also publishes validity/protection outcomes before
raising the fault. Cached R=0 and resident W/S-protected entries retain
their attributes and physical mapping after a descriptor repair without a
flush. Permission denial precedes a write's M-bit re-walk: both shortcut
and scanned lookup retain a user S=1/M=0 denial. Permitted M=0 writes still
re-walk; permitted modified writes keep their original mapping.

`mmu040_atc_test --failure-retention` holds 8 192 sequences (33 488 pre-fix
failed checks), including PTEST controls, FC2 isolation, direct/scanned
lookup, cached readable WP mappings and invalid/indirect levels. They
repair to a distinct PA, prove that denied accesses perform no new table
cycles or operand stores, then recover through PFLUSH and the existing
WB3/RTE/restart policy. This adds no CPU/snapshot state or native admission.

Host obligations when the model is armed:

- **Alternate bus masters** (DMA, a second CPU) must snoop:
  `pomSnoop040Read(pa, dst, bytes, invalidate)` supplies dirty D-cache bytes
  into `dst` (returns true if any were supplied) and optionally invalidates
  the touched lines; `pomSnoop040Write(pa, src, bytes, sink)` either
  invalidates the D lines (`sink == false` or a 16-byte line write) or merges
  into resident lines and returns true when a dirty hit means memory must be
  inhibited. Only the data cache is snooped. No POM68K board calls these
  today (only `tests/cache040_test.cpp`).
- **Save states**: `pomVisitState()` preserves both data-bearing caches,
  replacement phase and cache-model mode, even while disabled. Saving does
  not push lines or advance time. Loading flushes old ATC/JIT state and old
  cache lines via `pomFlushAtcs()` before restoring the saved cache payload.
  Dirty copyback and stale instruction bytes need not agree with RAM.
- **Debugger views**: `pomCache040Data()`, `pomCache040Inst()` return the
  live `Cache040&`; `pomCache040Armed()`, `pomCache040Active()`,
  `pomCache040CodeMatches(addr, bytes)`, `getPomCache040Timing()`.

---

## 8. Save-state contract

**On `main` since 2026-12-03 this section is the fork's history** (frozen
on `0139930a`). The CPU payload is Dirk Hoffmann's `Moira::serialize()`
(`MoiraSerialize_cpp.h`): his version, the CPU/disassembler/coprocessor
models, the core's state, both caches, both MMUs with their ATCs (restored,
no longer flushed) and the FPU. `src/MoiraCompat.h` `pomVisitState` feeds
it from POM68K's archive through an `operator<<` adapter, adds the LC040
soft-68882 flag in front, and turns his `SnapshotError` and another CPU
model into a refused load (`Reader::fail(why)`); the session's
configuration is never changed by a load, and a state taken with another
FPU option loads into it (CHANGELOG 2026-12-03 (sixth)). Format v42
(`src/SaveState.h`).

The core owns the state inventory in `MoiraState.h`:
`Moira::pomVisitState(Ar&)`. The host supplies an archive with a variadic
`operator()(fields...)` and `static constexpr bool loading`, handling
integers, enums and fixed arrays (FPU extended values are visited as high/low
halves). It supplies RAM and the file container separately, and must restore
under the same CPU/FPU and timing configuration. Call only between
instructions; a bus callback or a mid-instruction exception notice is not a
snapshot boundary. No Macintosh or JIT engine is needed. POM68K's
`src/MoiraSnapshot.h` adapter delegates `visitCpuCommon` to this method,
using the archive in `src/SaveState.h`. Format **v30** adds the data-bearing
040 caches to v29's continuation inventory; previous formats are refused.

Serialized, in order: `clock`; `reg.pc`, `reg.pc0`, `reg.r[16]`, `usp`,
`isp`, `msp`, `reg.ipl`, `vbr`, `sfc`, `dfc`, `cacr`, `caar`; `reg.sr.t1/t0/
s/m/x/n/z/v/c/ipl`; 030 `crp`, `srp`, `tc`, `tt0`, `tt1`, `mmusr`; 040
`urp040`, `srp040`, `tc040`, `itt0`, `itt1`, `dtt0`, `dtt1`, `mmusr040`;
`queue.irc`, `queue.ird`, `irqMode`, `ipl`, `iplPrev`, `iplChangeClock`,
`iplChangeClockPrev`, `iplDelay4`, `iplDelay2`, `iplDeferred`, `irqDelay`;
`trace040Pending`, `tracePc040`, `fcl`, `fcSource`, `exception`,
`loopModeDelay`, `readBuffer`, `writeBuffer`, `flags` minus debugger bits;
`fpu.fp[8]` (high, low), `fpcr`, `fpsr`, `fpiar`, `state`, `expState`,
`expPend`, `fsaveCcr`, `fsaveEo[3]`, `ea`; `mmuPipeAddr`, `mmuPipe[4]`,
`mmuPipeCnt`; `mmuRteSubstArmed/Write/Addr/Data/Pc`; `fpu.busy`,
`busyUntil`, `busyOpcode`, `busyExt`, `busyIa`, `busyFp[8]` (high, low),
`busyFpsr`; integrated-040 `cmdreg1b`, `cmdreg3b`, `stag`, `dtag`,
`wbtm66`, `grs`, `wbte15`, `e1`, `e3`, `t`, `fpiarCu`, `fpt[3]`, `et[3]`,
`wbt[3]`; `mmu040MovemArmed` and its EA (zero encoded when inactive).
For EC/LC/full 040 only: `pomCache040On`, then `pomCache040I` and
`pomCache040D`, each with `rot`, every line's `valid` bit and, for valid
lines only, `tag`, per-longword `dirty` mask and 16 data bytes. Invalid
slots are cleared on load; their unused bytes and diagnostic counters
are omitted. Retained lines travel even with CACR or the model disabled.

`moira_state_test` saves at executed boundaries, loads a fresh bare CPU,
and compares continuation, clock, serialized state and RAM with an
uninterrupted control: a 68882 SQRT interrupted with format $9 before
FSAVE/FRESTORE/RTE, a 68030 cleared-DF RTE before its retried read,
a PMOVE before old pipe words are consumed (RAM is patched to distinguish
them from a refetch), and 040 UNIMP/BUSY exceptions before FSAVE. These
formerly failed because the visitor omitted the corresponding fields.
`berr020_test` additionally restores a fresh 020/EC020 between the RTE and
its retried read/write, with the same visitor payload; no new fields or
format revision are needed for the 020 latch. Reset explicitly clears it.
The public MOVEM latch also has a host-armed round-trip check. A natural
partial MOVEM, RTE, second fault and second RTE now produce the live latch
before a fresh EC/LC/full-040 CPU restores it and completes the same transfers.
The JIT asset-free gate retains trained MOVEM across interpreter fault/RTE,
then clears RTE’s known-empty IRQ-check request to reach the existing native
CM guard; threaded replay agrees under both CCR layouts. Both AArch64 and x86-64/Rosetta execute the witness; the full asset-free JIT
executable also passes on x86-64/Rosetta. This does not measure x86 hardware
performance.
Six 68LC040/68040 cache
round trips additionally distinguish stale I-cache bytes from newer RAM,
dirty data from older RAM, and future dirty victims from a lost replacement
phase, in active, CACR-disabled and host-disabled modes. The original six
cases failed 24 checks before the cache visitor; invalid-slot/counter
canonicalization has its own check. `savestate_040_test` exercises full
containers on five 040 board rigs in interpreter and JIT modes, including
resumed execution, truncated-CPU rollback and early v29 refusal.

Not serialized:

| Field(s) | Status |
|---|---|
| `cp` | deliberate: zeroed at each `C68020` instruction start (`AVAILABILITY`); set to 0 on load |
| `pomIcache` tags/valid/counters, `mmuAtcArr`, `mmu040AtcI/D` | deliberate: derived caches are flushed on load |
| per-instruction 030/040 MMU bookkeeping (`mmuState`, `mmuAd`, `mmuFixup*`, `mmu040Acc*`, fault capture) | not needed at an instruction boundary (reset by the loop heads) |
| `fpuMidInterruptFrame` | transient inside `processException` |
| models, `mmu040AtcArmed`, `PomCache040Timing`, `pomIcache.armed/missPenalty`, dasm styles | construction/host configuration |
| all `pomJit*` state | derived; rebuilt by the engine |
| `mmu040TtrTab` | derived from ITT0/ITT1 and DTT0/DTT1; self-validating — the first `mmu040MatchTTR` after a load compares the register pair and rebuilds |

The remaining per-instruction bookkeeping is not a continuation inventory:
its omission is justified by the loop heads resetting it. The executed
round trips above establish the reachability of the former omissions.

On load the visitor: restores `flags` as `(guestFlags & ~kDebugFlags) |
liveDebug` (`kDebugFlags` = `CHECK_BP | CHECK_WP | CHECK_CP | LOGGING`, so
debugger requests are host state and are neither saved nor overwritten); sets
`cp = 0`; calls `pomIcache.reset()`, `pomJitDisarm()`, `pomFlushAtcs()`.
`pomFlushAtcs()` (protected, `Moira.h`) runs `mmuAtcFlushAll()` and
`mmu040AtcFlushAll()` — both reach `pomJitMapMoved()`, which also empties the
JIT data TLBs — and invalidates both old 040 caches, before the visitor
restores the saved cache mode and lines. The generation bump makes
the engine re-prove its blocks. RAM, replaced under translated blocks, is
covered on the host side: no POM68K restore calls `jit::Engine::flushAll()`
directly, but every board's `visit()` load branch raises the code guard's
`JitGuard::invalidate()` (all fourteen `*Memory` classes, directly or through
their `mapChanged()`), which the engine treats as `mustFlush` — every block
dropped at its next service — and `pomVisitState()` in `MoiraState.h` disarms
the window and flushes both ATCs. A port with a block cache must do the
equivalent on load.

`readBuffer`/`writeBuffer` are 68010 format-$8 state; every store goes
through `pomSetRB<C>`/`pomSetWB<C>`, which compile to nothing off
`Core::C68010` (argument side effects kept), so snapshots do not depend on
which engine ran (`POM68K_VENDOR.md` row 24).

---

## 9. JIT seam (optional layer)

The members below are built with `MOIRA_ENABLE_JIT=1` (the compatibility
default in `MoiraConfig.h`). Define `MOIRA_ENABLE_JIT=0` for **every translation
unit** embedding a standalone interpreter: the window/DTLB/native publication
storage, probes, layout and public execution seam are absent, as are their
fetch/data/timing branches on all CPU families. The two builds have different
class layouts and must not be mixed in a process. The `moira_interp` CMake
target propagates the definition to its consumers and links only softfloat.

The switch retains CPU/MMU/FPU execution, fault continuations, the portable
state visitor, architectural 040 caches and their timing, and the independent
030 timing overlay. `execute()` and the enabled build's `pomJitExecOne()` share
one private `executeFastOne()`; fetch fault stamping is MMU bookkeeping
(`mmu040StampFetch`), not a JIT operation. Shared MMU/cache invalidations have
fieldless private no-ops when there are no derived publications.

`moira_interp_test` compares per-instruction state, guest cycles, ordered bus
I/O and final RAM between the two builds, with 030 translation and both 040
page sizes/cache modes. It also checks that acceleration members are absent.
The bare variant reuses `berr020_test`, `berr030_test`, `fpu_sanity`,
`fpu040_test`, `fpu_context_test` and `callm_rtm_test` without linking any JIT or Macintosh object.

### 9.1 Members by purpose

| Group | Members | Caller | Invariant |
|---|---|---|---|
| Fetch window | `PomJitWindow pomJitWindow`, `pomJitArm`, `pomJitDisarm`, `pomJitCovers`, `pomJitPeek`, private `pomJitFetch`, `pomJitFetch020<P>`, `pomJitFetch000<C,P>`, `pomJitCache040Match` | arm/disarm/covers: `jit::Engine`; fetch: interpreter fetch sites (`mmu040InstrStart`, 040 `readExt`, `mmuFetchWord`, fused `mmuExecuteStart`, plain-020 and 68000 `prefetch`/`fullPrefetch`/`readExt`) | window = host pointer into guest RAM/ROM for `[base, base+len)`, `len >= 4`; valid only while `gen == pomJitMmuGen` and `super == sr.s`; refused under `CHECK_WP`; on an active 040 cache every byte must match resident I-cache data. Guest writes are visible through the pointer (no SMC invalidation needed). `pomJitFetch000` replays `read<>`'s SYNC(2)/FC/POLL/bus-stall/SYNC(2) and bails on odd addresses. |
| Translation generation | `pomJitMmuGen`, `pomJitMapMoved()` | interpreter (ATC flushes, PMOVE TC/SRP/CRP, 040 TC/URP/SRP setters, TTR setters, 040 IC CINV/CPUSH) | any logical→physical change bumps the counter and flushes the data TLBs |
| ATC eviction | `pomJitAtcEvict(page, len, code)` | interpreter (`mmuAtcLookup`, `mmuAtcFill`, `mmu040AtcLookup`, `mmu040AtcFill`) | derived state dies with its ATC entry: code eviction disarms an overlapping window; data eviction kills matching DTLB slices and bumps `pomJitCache040Gen` |
| Probes | `pomJitProbeCode`, `pomJitProbeData` (const, no walk, no throw), private `pomIdentityProbeBound` | `jit::Engine` between instructions | read-only ATC scan; identity for TT/TC.E-off/no-MMU (4 KB bound until TC.PS is programmed); 68000/68010 refuse `logical > $FFFFFF`; 68EC030 refuses; data writes require WP clear and M already set |
| Data TLB | `PomJitDtlbEntry {tag, codeMask, atc040, host}`, `PomJitDtlb {kEntries=256, kEmpty, kSliceShift=8}`, `pomJitDtlbR/W`, level-0 `pomJitDataR1/W1`, `pomJitDataTag`, `pomJitDtlbFlush`, `pomJitDtlbFillFn/Ctx`, `pomJitData<N,W>`, `pomJitDataSlow`, `pomJitData030Ok`, `pomJitData030Hits/Refusals` | fill: `jit::Engine::fillDtlbThunk`; lookup: generated code and the interpreter's `mmuRead`/`mmuWrite` (030) and `mmu040Read`/`mmu040Write` (040) | 16-byte entries, 4 KB logical slices, privilege in tag bit 31; refused under watchpoints, MOVES/alternate FC, locked RMW, page straddle, active 040 cache; 16-bit `codeMask` bit = 256-byte code sub-slice; `atc040` records replacement-counter provenance |
| Slow data doors | `pomJitReadData`, `pomJitWriteData`, `pomJitReadProg`, `pomJitJsr040` (all `noexcept`) | generated code | perform the real access; `false` requests full instruction replay, while `pomJitJsr040` processes its post-push exception itself; the native ATC transaction restores speculative private state, not descriptor writes |
| 040 D-cache lines | `PomJitCache040Entry`, `pomJitCache040R/W`, `pomJitCache040Gen`, `pomJitCache040Bump`, `pomJitCache040Tag`, `pomJitCache040Publish`, `pomJitCache040Consumer`, `pomJitCache040NativeReads/Writes` | publish: interpreter (`mmu040Write` when consumer), slow doors; consumer flag: `jit::Engine::setEnabled` | 32-byte entries validated by logical tag, generation, valid bit and physical tag; `atc040` stages the ATC debit, while `atcIndex` remains diagnostic; no MRU/memo guard |
| 040 ATC transactions | `pomJitAtcBacked040`, `pomJitAtcAccesses040`, `PomJitAtcReplay040`, `pomJitAtcReplayBegin040`, `pomJitAtcReplayAbort040` | classification: engine; staged effects and rollback: native backends | four semantic operand slots plus observed instruction fetches; exact accesses debit only preceding operands, retirement commits the remainder; rollback restores private ATC state and revokes derived mappings, without rolling back descriptor U/M writes |
| Execution | `pomJitExecOne()`, `pomJitIdle()`, `pomJitSuper()`, `pomJitIrd()` | `jit::Engine` | caller must have `pomJitIdle()` (`flags == 0`); runs exactly the interpreter's instruction-start contract; false = did not retire normally |
| Timing | `PomJitTiming`, `pomJitBeginTiming`, `pomJitEndTiming`, `pomJitTimingProbe`, `pomJitIcachePeekPenalty`, `pomJitBiasClock` | `jit::Engine` tracer, backends | probe counts IPL positions, 030 fetch words and actual 040 instruction-stream words (`fetchWords040`); native 040 fetch debits use live window provenance, rather than freezing TC/TTR classification in the IR; `pomJitBiasClock` adds to `clock` without `sync()` |
| Clock/IPL helpers | `pomJitSync(int)` (= `sync`), `pomJitSimpleIpl()` | generated code, backends | generated cycles must go through `sync()`; refuse to compile when `iplDelay4 != 0` |
| Bus stall | `pomJitSetBusStall(fn, ctx)`, `pomJitBusStallFn/Ctx` | set by a cycle-exact wrapper (POM68K `src/Cpu68k.cpp`); called by `pomJitFetch000` | reproduces a per-access charge the host applies inside `read16()` |
| Layout | `PomJitLayout pomJitLayout() const` | native backends | byte offsets from the object of registers, flags, queues, DTLBs, 040 cache tables/epoch, I/D ATC counters and window provenance, `mmu040MovemArmed`, `reg.cacr`, `PomIcache` arrays/counters/penalty, plus `cache040Live`, `icLive`, `is030`, `mmuRmw`. Computed from a live object; generated code writes raw offsets, so the layout is per build. |
| Pipe | `pomMmuPipeLive()` | `jit::Engine` | refuse to arm the window while the post-PMOVE pipe is live |
| 030 log counters | `pomMmuBumpIdx`, `pomMmuBumpIdxDone`, `pomMmuIdxCeiling` | interpreter | saturating, because generated 030 code never passes `mmuExecuteStart` |

### 9.2 What an interpreter-only host gets

Since 2026-11-07 (`POM68K_VENDOR.md` row 55) the INTERPRETER arms the fetch
window itself when no engine does: `pomSetInterpWindow(on, codeSpanFn, ctx)`
gives the core a host-pointer provider for physical pages, and the 68030 and
68040 loop heads call `pomInterpArm` on a miss — the decisions of
`Engine::armWindow`, without its block bookkeeping. `jit::Engine` switches
it on while it is disabled and off while it runs; a bare host calls the
setter once with its own span function. The fused 030 `ird`/`irc` fetch
(row 33) is a window hit (`pomJitFetch(reg.pc, 4)`), so it benefits too.
Before that date the window was armed only by `jit::Engine`: The 030
interpreter data window (row 34, `pomJitData030Ok`) needs
`pomJitDtlbFillFn`, which only `jit::Engine`'s constructor binds (when
`config_.dataWindow`; default on for the 68030 family), and unbinds in its
destructor. In POM68K the interpreter arm still benefits from the data window
because an `Engine` object exists even when disabled. **A host that runs bare
`Moira::execute()` without constructing a `jit::Engine` gets the fetch
window and the fused fetch by calling `pomSetInterpWindow`, and still no
data window** (its fill function is the engine's). These window paths require
`MOIRA_ENABLE_JIT=1`; the standalone build deliberately has neither window.

### 9.3 Machine boundary: `jit::MemoryHooks` and `jit::CodeGuard`

`src/jit/JitEngine.h` `struct MemoryHooks` (plain function pointers + `self`):

| Hook | Contract |
|---|---|
| `codeSpan(self, phys, len&)` | host pointer to readable bytes at physical `phys`, `len` = contiguous valid bytes; nullptr for anything that is not plain RAM/ROM (I/O, VRAM, read side effects, a boot overlay still up) |
| `dataSpan(self, phys, len&, write)` | same, for the data TLB; with `write` also refuse ROM, write side effects, debug write-watch |
| `aliasCodeMask(self, physSlice, pageMap, pages)` | optional: extra 256-byte write-mask bits for other bus addresses reaching the same bytes |
| `setGuard(self, CodeGuard*)` | attach/detach the write guard (nullptr while the engine is disabled) |
| `ramBytes(self)` | physical RAM size, for the guard's map |

`src/jit/JitGuard.h` `struct CodeGuard` (dependency-free, the only JIT header
a memory map includes): one byte per 256-byte physical slice (`kShift = 8`),
each byte a mask of 32-byte sub-slices (`kSubShift = 5`). Obligations:

- **Every store into guest RAM that does not come from the CPU must call
  `guard->note(phys, bytes)`** when a guard is attached. CPU stores through
  the host's `write8/16` must call it too (POM68K maps call it in their write
  paths). Otherwise translated blocks keep stale code.
- **Every change of the address map that writes no byte** (overlay flip, ROM
  reload, bank switch) must call `guard->invalidate()` **and** flush the CPU's
  data TLB directly with `pomJitDtlbFlush()` (POM68K `Q605Memory::jitMapChanged`),
  because the interpreter's data window bypasses the guard.

For an Atari ST host this means: blitter writes, DMA sound (if it writes —
unverified), ACSI/floppy DMA into RAM (FDC), any debugger or host poke
(GEMDOS host-disk transfers, snapshot loads, cartridge/TOS reload), and any
second master all call `note()`; MMU/GLUE configuration changes that remap
RAM or ROM call `invalidate()` + `pomJitDtlbFlush()`. With the 040 cache model
armed, alternate masters must also snoop (§ 7). The fetch window itself needs
no notification (it reads the live buffer).

`jit::Engine` also depends on `jit::ResolvedConfig` (`src/jit/JitConfig.h`),
a host-independent policy value. The embedding host constructs and injects
it; no POM68K startup types are required. POM68K's own option decoder lives
outside `src/jit`, in `src/JitStartupConfig.h`. `docs_test` checks that quoted
includes inside `src/jit` resolve within that directory or to `Moira.h`.

---

## 10. Generic vs Macintosh-tuned

| Seam / behaviour | Class | Evidence (`POM68K_VENDOR.md`) |
|---|---|---|
| 030/040 MMU, ATCs, $A/$B/$7 frames, last-write dichotomy | generic (WinUAE-arbitrated) | rows 3-5, 18; `sst68030`, `sst68040` |
| Prefetch-pipe carry (4 words after PMOVE TC/CRP/SRP) | Mac-tuned approximation of the real 030 pipe; motivated by the LC II ROM `pmove tc; nop; bne; jmp (An)` idiom | row 11, § *Prefetch-pipe carry* |
| `POLL_IPL` at mode-5 instruction start | generic necessity of the mode-5 model; found with the LC II ROM TimeDBRA loop | row 11 |
| RTE $B DF-cleared one-shot latch | generic 030 protocol, implemented as restart+substitution; `berr030_test` holds slot-probe recovery, `moira_state_test` its save/load boundary | rows 10, 57 |
| `irqDelay = 2` after a mask-lowering SR write (020+) | Mac-tuned: depth 2 is empirical (SimCity 2000 VBL re-entry); PRM reading is 1 | row 13, § *IRQ-recognition delay* |
| i-cache overlay geometry | generic MC68030UM § 6 | row 14 |
| `missPenalty` value (4) and wrapper `cacheBoost_` (4) | Mac-tuned throughput calibration on the LC II | row 14, `src/Cpu030.h` comment |
| 020 cycle tables reused for 030/040 | approximation, not calibrated per model | `src/Cpu030.h` comment |
| External /BERR on plain 020 with `mmuAcc*` stamping | generic; found with the Mac LC ROM 32-bit probe | row 21 |
| FC = 7 CIR probe | board-side, Mac (V8, PowerBook) | row 37, § *MOVES bus faults* |
| 68000 SST rules (AE idle 0/2, uniform PC−2 frames, early DIVS overflow exit, DIV N/Z preserved, ADDQ/SUBQ.l An 6 cycles, BTST Dn,#imm 10, ASR C/X clear past width; PC-relative reads in program space since ruling D46, against the corpus) | generic 68000 but SingleStepTests-graded (grade D); two contradict higher-grade readings | row 2, § *SingleStepTests convergence* |
| 24-bit pc refusal in `pomJitProbeCode` (68000/68010) | generic (bus width); "Mac code never leaves 24 bits" is only the cost argument | § *JIT seam* point 4 |
| DTLB 4 KB slices (`>> 12`), `kSliceShift = 8`, 4 KB identity bound | generic host choices; 030 pages of 256 B–32 KB are handled by slice loops | rows 22, 31 |
| Data window default on for 030, off for 040 | measured on Mac OS workloads | row 34 |
| `setIplDelay`, `iackSyncBefore/After`, STOP level-sensitive | NeoST/Atari-tuned (Hatari/WinUAE); off/default in POM68K except the STOP fix | NEOST_VENDOR.md |
| Odd-SP interrupt frames (no A0 masking 010/020, single vector scale) | generic; found with Lode Runner | row 15 |
| MOVES releases FC on fault | generic | row 37 |
| FSAVE 030 skipping eight 68882 longs | oracle-specific (WinUAE 68030-MMU build) | § *MC68882 FPU execution* |

---

## 11. What a port must bring along

Minimal file set:

- `extern/moira/Moira/` — all 33 source files (`Moira.cpp`,
  `MoiraCore68000.cpp`, `MoiraCore68010.cpp`, `MoiraCore68020.cpp` and
  `MoiraDebugger.cpp` are the translation units; the rest are headers,
  including the `_cpp.h` inclusions, `MoiraCache040.h`, `MoiraState.h`,
  `MoiraConfig.h`) and
  `extern/moira/Moira/LICENSE`.
- `extern/softfloat/` — `softfloat.c`, `softfloat_decimal.c`,
  `softfloat_fpsp.c`, `softfloat.h`, `softfloat-macros.h`,
  `softfloat-specialize.h`, `softfloat_fpsp_tables.h`, `VENDOR.md`.
- Optional: `src/jit/` (engine + `threaded` backend + native backends), which
  today also needs `jit::ResolvedConfig`'s POM68K startup dependency replaced.
- For save states: a host archive for `Moira::pomVisitState` and a versioned
  container. The visitor already lives in the core (`MoiraState.h`).

Build: C++20 (`CMAKE_CXX_STANDARD 20`, designated initializers in
`Moira.cpp`); C for softfloat; C++ exceptions and RTTI enabled
(`dynamic_cast` in `processException`); `MOIRA_HOT_INLINE` is defined in
`Moira.h` (`always_inline` on GCC/Clang); under Emscripten
`-fwasm-exceptions` for compile and link (root `CMakeLists.txt`); `moira` is
built with `-Wno-unused-parameter -Wno-unused-variable` and included as
`SYSTEM`.

Licences: Moira MIT (`extern/moira/Moira/LICENSE`, Dirk W. Hoffmann; notice
must be kept). softfloat: SoftFloat-2a + BSD (QEMU parts) + GPLv2-or-later
(`extern/softfloat/VENDOR.md`), linked as a separate library. The fork's
own code — its changes inside `extern/moira/Moira/` (the `MoiraState.h`
visitor included), the JIT (`src/jit/`), the host adapters and the
CPU/JIT gates exported by `tools/moira_release.py` — is MIT
(`LICENSE-MIT`, VERHILLE Arnaud). The rest of POM68K's `src/` (machines,
`src/MoiraSnapshot.h`) is GPLv3. A binary linking softfloat is subject to
its GPL obligations.

Mac-free gates (bare `moira` + softfloat, flat RAM, no ROM):

| Gate | Registered in | Proves |
|---|---|---|
| `sst68000` | `cmake/Pom68kComponentGates.cmake` | SingleStepTests 68000 corpus (user-fetched; soft-skips when absent) |
| `sst68030` | same | oracle-generated 030 corpus (local; soft-skips) |
| `sst68040` | same | oracle-generated LC040 corpus (local; soft-skips) |
| `cpu_vectors030_test`, `cpu_vectors040_test` | `cmake/Pom68kCorpusGates.cmake` | 256 public, pinned integer/MMU/fault/FPU vectors; all must execute, including in CI and ASan/UBSan |
| `fpu_sanity` | `cmake/Pom68kCpuGates.cmake` | 6888x smoke, format $9 + BUSY resume, detached F-line |
| `fpu040_test` | same | integrated 040 FPU |
| `fpu_context_test` | same | per-CPU numeric state through nested callbacks, interleaved C contexts and two host threads |
| `cache040_test` | same | 040 cache geometry, policy, copyback, CINV/CPUSH, snooping, timing |
| `callm_rtm_test` | same | CALLM/RTM |
| `moira_rules_test` | same | hand-pinned rules (DIVS of `$80000000` on six models) |
| `moira_state_test` | same | bare-core save/load across pending 68882 work, 030 pipe and DF-cleared retry, 040 UNIMP/BUSY frames; host debugger/model ownership |
| `berr020_test` | same | plain 020/EC020 format-$B software completion, EA/CCR restoration and one-shot replay (404 sequences) |
| `berr030_test` | `cmake/Pom68kMachineGates.cmake` (links `moira` only) | external /BERR, RTE $A/$B, DF-cleared latch |
| `jit_asset_free_lockstep_test` | `cmake/Pom68kJitGates.cmake` (links `pom68k_core` for the engine; flat-RAM 68040 program) | JIT vs interpreter boundaries, restart/last-write frames, guard indexing |

The three SST corpora are not in the repository; a green run proves only
asset detection unless the corpus was present.

---

## 12. Known divergences from NeoST's copy of Moira

POM68K's copy was taken from NeoST at `47d6c39` (lineage `0b96cab` →
`47d6c39`, `POM68K_VENDOR.md` provenance). Both keep NeoST's earlier patches:
`NEOST_IPLFETCH` (`setIplDelay`/`pollIpl`), level-sensitive STOP, guarded
reset, 24-bit-masked watchpoints, `iackSyncBefore/After`, `NEOST_EXC_DIAG`.
The earlier `diff -rq` recorded 13 differing files plus POM68K's
`MoiraCache040.h`; `MoiraState.h` is now another added file.

NeoST's nine post-copy patch groups, and where each stands here:

| NeoST group | Here |
|---|---|
| DIVS unsigned absolute values (`74b2f2d`) | ported, row 38 |
| MOVE to SR `fullPrefetch` (`ce1cc52`); #,SR / #,CCR / MOVE to CCR double reload (`d8d33bb`); DIV internal cycles before the prefetch (`262f63a`) | ported, row 40 |
| `illegalOpcodeHook` (`fdbce2e`), `willProcessFault`, `setBusLock` (`ce1cc52`) | ported, row 42 |
| `willAccessBus(addr, write, size)` / `didAccessBus()` around each bus cycle, with the long access split `SYNC(2)` + hook + `SYNC(2)` (`ce1cc52`) | not ported: two virtual calls per bus cycle. A port needs a compile-time switch and must add the hooks to `pomJitFetch000`, which bypasses `read<>` |
| STOP+8: `stopGraceUntil`, quantised wake-up, STOP with no bus cycle (`993ce5e`, `2fc53a8`) | not ported: no corpus vector covers STOP, the final NeoST code charges the STOP itself 0 cycles, and the wake rounding would reach 020/030/040 STOPs unless guarded |

Added here and absent in NeoST: the 68000 bus-cycle order of row 41 (group-0
frame stacking order and idle placement, RTE/RTR unstack order, JSR fetch
before push, CHK's prefetch, MOVEM.l extra read and predecrement write order,
long ADD/SUB write-back and ADDX/SUBX read order, BTST Dn,#imm idle
placement), and `extBusError000`.

Changed in POM68K, absent in NeoST (68000-visible, `POM68K_VENDOR.md` row 2):
address-error idle cycles (2 for data, 4 for instruction flow, all before
the frame), uniform
`PC − 2` data-fault frames (`makeFrame`, `STD_AE_FRAME = 0`), `(An)+`
post-increment before a faulting read, early DIVS overflow exit with N/Z
preserved, ADDQ/SUBQ `.l` to An = 6 cycles, BTST Dn,#imm = 10 cycles, ASR past
operand width clears C/X (68000/68010 only), LINK A7 pushes the decremented
SP, FC = data for PC-relative operand reads (`readM`, `setFC<M>`),
divide-by-zero stacks the DIV's own address. Plus everything above 68010
(rows 3-39), the odd-SP frame fix (row 15) which also touches 010 frames, and
`MoiraConfig.h` edited in place. The line-level diff (≈1 700 lines in each of
`Moira.h` and `MoiraExec_cpp.h`) was not audited beyond these named patches.
