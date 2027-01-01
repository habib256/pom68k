# DEV.md — developer guide and implementation deep-dives

**What this file is.** The index to the non-obvious internals: the facts a
port depends on, and the *reason* each one is the way it is. The code is
the documentation — every entry here points at a class, a file or a MAME
line and stops. When a section and the code disagree, **the code wins**;
fix the section.

**What lives elsewhere.** Per-machine bring-up narratives (what broke, in
what order) → `CHANGELOG.md`. The compiled machine roster →
`src/MachineCatalog.h`; the generated gate state → `STATUS.md`; the
high-level repository map → `CLAUDE.md`. Open work only → `TODO.md`.
User-facing setup and operation → `README.md`. JIT design →
`src/jit/POM68K_JIT.md`. Moira's local changes →
`extern/moira/POM68K_VENDOR.md`. LC II research, AppleTalk, HLE inventory
and the LC 520 bring-up → `docs/`.

## Developer quick start

The normal local loop builds the GUI and the asset-free verification tier:

```bash
./setup_imgui.sh
git config core.hooksPath tools/githooks   # once per clone: the pre-push CI gate
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel 4   # bounded: a bare --parallel exhausts memory
ctest --test-dir build -L asset-none --output-on-failure
git diff --check
```

**Green CI is a push condition.** `tools/githooks/pre-push` asks `gh` for
the last completed run of the CI, macOS and Nightly workflows on `main` and
refuses the push while any of them concluded red — ten days of unread red
buried two real regressions once (CHANGELOG 2026-09-02 (tenth)). Unknown is
not red: without `gh` or offline the push proceeds with a warning. The push
that repairs red passes when a pushed commit carries one
`CI-Fix: <run-id>` trailer per red workflow, naming that workflow's last
completed run on `main`; the hook checks the id against the live run. The
conscious bypass is `git push --no-verify`, and the red becomes the day's
first task, not a queue entry.

`setup_imgui.sh` fetches the pinned Dear ImGui docking release. A headless
configuration may omit `imgui/`: `pom68k_core` and the test targets still
build, while the `POM68K` GUI target is not declared. Tests are enabled by
default; use `-DPOM68K_TESTS=OFF` only for a deliberate package-only build.

For a standalone interpreter, `moira_interp` builds the same CPU sources with
`MOIRA_ENABLE_JIT=0` and propagates that definition to its clients. It removes
the acceleration storage/API and hot-path probes while retaining CPU/MMU/FPU,
architectural caches, timing and snapshots. Run `ctest --test-dir build -L
interp-only --output-on-failure` for the comparison and reused bare CPU gates.
The normal `moira` target keeps the enabled compatibility default; the two
class layouts must not be mixed. See `extern/moira/POM68K_SURFACE.md` § 9.

Private ROMs, firmware and disk images are not needed for `asset-none`.
Machine and full-system gates soft-skip when their declared assets are absent;
never report a green soft-skip as executed coverage. `STATUS.md`, generated
from the configured manifests, owns the current totals and recorded execution
census. Section 6 below explains the labels and asset contracts.
To populate a private tree, the ROM downloader (`src/RomFetch.h`) fills
`roms/` and `python3 tools/fetch_test_media.py` installs the reference media
listed in `tools/test_media.sha256` — see
[the ROM catalogue](#the-rom-catalogue-status-download-and-import).

### Sources of truth before editing

| Question | Authoritative source |
|---|---|
| Which machine profiles exist? | `src/MachineCatalog.h` (`kMachineProfiles`) |
| How are startup options parsed? | `src/StartupOptions.h`, then the `RuntimeConfig*` decoders |
| Which CPU/JIT backend is selected? | `src/jit/JitEngine.cpp` and each backend's `caps()` declaration |
| Which gates exist on this host? | CMake's generated `pom68k_gates*.tsv` and `pom68k_gate_manifest.tsv` |
| What is the published gate state? | generated `STATUS.md` |
| What work remains? | `TODO.md`, which contains unchecked open work only |
| Why was a decision made? | newest applicable entry in `CHANGELOG.md` |
| Which environment options exist? | `src/StartupOptions.h` and the `config_knobs.tsv` registry, held exact by `config_test`; §5 explains them |

When prose and code differ, correct the prose and add or strengthen the gate
that would have caught the drift. Do not copy generated gate counts into a
hand-maintained backlog or overview.

---

## Index

| Looking for | Go to |
|---|---|
| First build and verification loop | [Developer quick start](#developer-quick-start) |
| Which file owns a fact | [Sources of truth](#sources-of-truth-before-editing) |
| Why a change to the CPU clock broke a *device* | [§1.2 Bus time is machine cycles](#12-family-wide-invariants) |
| Why unmapped I/O must read 0, not `$FF` | [§1.2](#12-family-wide-invariants) |
| Which pseudo-VIA flavour a machine gets | [§1.2](#12-family-wide-invariants) |
| How the boot overlay clears (it differs per family) | [§1.2](#12-family-wide-invariants) |
| Where POM68K hooks into Moira | [§1.3 CPU integration seam](#13-cpu-integration-seam) |
| How save/load cannot drift apart | [§1.4 Save states](#14-save-states-the-visit-contract) |
| A machine's address map, ID longword, straps, gates | [§2 Platforms](#2-platforms) |
| Floppy, SCSI, ADB, MCU, SCC, DAFB internals | [§3 Shared devices](#3-devices-shared-across-platforms) |
| The JIT | [§4](#4-jit--the-second-execution-engine) → `src/jit/POM68K_JIT.md` |
| Every environment variable the code reads | [§5 Environment knobs](#5-environment-knobs--the-complete-list) |
| Which `ctest` tier to run | [§6 Test tiers](#6-test-tiers-and-gates) |
| Where a ROM dump is looked for, downloaded or imported | [§6 ROM catalogue](#the-rom-catalogue-status-download-and-import) |

Platform sections are **one per board generation**, each with a reference
machine; the other members of a family are identity/clock variants listed
inside that section. Sixteen platforms in twelve sections and the Jaws/Niagra/Pangola and Portable board notes (VASP shares
Sonora's), 58 profiles
(`kMachineProfiles` in `src/MachineCatalog.h` is the one place the roster,
ROM identity and stable save-state id live).

| Platform | Reference machine | Variants in the same section | § |
|---|---|---|---|
| 68000 + PAL glue | **Mac Plus** | 128K, 512K, 512Ke, SE, SE FDHD, Classic (`MacMemory::Model`) | [2.1](#21-68000--pal-glue--mac-plus-se-se-fdhd-classic) |
| GLUE + NuBus | **Mac II** | II FDHD (68020 + SWIM), IIx, IIcx, SE/30 (68030 on the same board; the SE/30 is the compact IIx) | [2.2](#22-glue--nubus--mac-ii-iix-iicx-se30) |
| V8 gate array | **Mac LC II** | LC, Classic II (Eagle), Color Classic (Spice), Mac TV (Tinker Bell) | [2.3](#23-v8-gate-array--mac-lc-ii-lc-classic-ii-color-classic-mac-tv) |
| RBV (RAM-based video) | **Mac IIsi** | IIci (PIC ADB modem + discrete RTC) | [2.4](#24-rbv-ram-based-video--mac-iisi-iici) |
| Sonora gate array | **Mac LC III** | LC III+, LC 520/550, Color Classic II; **VASP** = IIvx / IIvi | [2.5](#25-sonora-gate-array--lc-iii-lc-iii-aio-family--the-vasp-recombination) |
| MEMCjr + PrimeTime | **Quadra 605** | LC 475, LC 575 | [2.6](#26-memcjr--primetime--quadra-605-lc-475-lc-575) |
| djMEMC + IOSB | **Centris 650** | Centris 610, Quadra 610/650/800 | [2.7](#27-djmemc--iosb--centris-650-centris-610-quadra-610650800) |
| Discrete 040 + DAFB | **Quadra 700** | Quadra 900 / 950 (the same board + the IIfx's IOP front end) | [2.8](#28-discrete-040--dafb--quadra-700--900--950) |
| F108 + PrimeTime II + Valkyrie | **Quadra 630** | LC 580 | [2.9](#29-f108--primetime-ii--valkyrie--quadra-630-lc-580) |
| OSS + 2 Apple PIC IOPs | **Mac IIfx** | (Quadra 900/950 reuse the IOPs on the Q700 board) | [2.10](#210-oss--two-apple-pic-iops--mac-iifx) |
| Niagra / Pangola + Misc GLU | **PowerBook 160** / **180c** | PowerBook 165/165c/180 (33 MHz; 68882 on 165c/180/180c, WD90C26 color on 165c/180c) | [board note](docs/PB030_BRINGUP.md) |
| Jaws + Misc GLU | **PowerBook 140** | PowerBook 145/145B, 170 | [board note](docs/PB030_BRINGUP.md) |
| 68000 + M50753 + LCD VRAM | **Macintosh Portable** | PowerBook 100 | [board note](docs/PORTABLE_BRINGUP.md) |
| MSC + PG&E Power Manager | **PowerBook Duo 230** | Duo 210 (25 MHz), 250; 270c (68882/CSC), 280/280c (68LC040/CSC); PB150 (GSC/IDE/SWIM) | [2.11](#211-msc--pge-power-manager--powerbook-duo-230-210-250) |

---

## 1. Ground rules

### 1.1 Sources, ranked

Every subsystem port must cite its source **plus a gate test**. The ranking
is the evidence grades of `CLAUDE.md` § *Evidence grades* — one hierarchy for
the whole emulator family, written into the code as a bracket at the head of
the comment:

- **A — measured on real hardware.** Outranks everything.
- **B — primary documents.** *Guide to the Macintosh Family Hardware* 2e
  (GttMFH), *Inside Macintosh*, the Motorola 68000/68030/68040 and
  6888x manuals, chip datasheets, Apple technical notes.
- **C — ROM disassembly.** Apple's own ROM source (`elliotnunn/mac-rom`,
  `docs/BASILISK_ROM_NOTES.md` § 8.9) and the ROM images themselves.
- **D — another emulator, all equal.** MAME `src/mame/apple/*` and its
  `m68000` family, the Hatari/WinUAE 68k cores that serve as the
  differential oracle under `oracle/`, pce-macplus, Mini vMac, Basilisk II.
  A grade-D citation names its revision.

**A lower grade never overrules a higher one.** The CPU oracle keeps two
standing roles that this does not touch: where the manual is silent
(undefined flags, internal frame words) it is the best reading available,
and its pinned corpora are gates. What changed on 2026-11-06 is the rule for
a true conflict: until then "the oracle wins" (rulings D12 and D23, and the
68000 rules flagged in `extern/moira/POM68K_VENDOR.md` § *SingleStepTests*);
from now on the manual does. The rulings already taken that way are kept as
**known exceptions**, because reverting any of them turns pinned vectors red
— `oracle/README.md` § *Rulings taken against a manual* lists each with what
would settle it.

For CPU manual citations, `tests/core_manuals.lock` identifies the reviewed
edition, source PDF hash and one-based PDF page for each locator. Run
`python3 tools/core_grades.py --check` to hold the comments to it; reviewers
with those PDFs can additionally run `--verify-manual-files DIRECTORY`.
The normal gate needs no PDF download. A B citation identifies primary
evidence; approximations remain F with a `Settled by:` witness. The checker
holds attribution, not semantic correctness or uncited hardware claims.

The Plus material is cross-checked across MAME `mac128.cpp`, pce-macplus,
Mini vMac, GttMFH and *Inside Macintosh* III (web research, 2026-07-14).
LC II and Quadra details use MAME's Apple machine/device models plus the
real ROM and System drivers as protocol oracles. Full citation list: [§7](#7-sources).

### 1.2 Family-wide invariants

The four rules below were each learned by breaking one machine and then
finding they applied to five. They are here, not in a platform section,
because that is the mistake they encode.

**Bus time is charged in machine cycles, never in boosted core cycles.**
The 030/040 CPUs carry a throughput scaler (`POM68K_*_CACHE_BOOST`; the 030s
add an i-cache timing overlay on top of it),
so the *core* clock is a multiple of the real one. Anything a device can
observe — VIA E-clock alignment (`viaSync`), `stall()`, SWIM C15M sync —
must run off `machineClock()` and be scaled by the boost. The **Mac IIsi**
is the machine that exposed this: its ROM's Egret transport is a *host-paced*
bit-bang (`bclr`/`bset` of VIA1 PB4 / `via_full` back to back), and until
2026-07-25 `viaSync` aligned in the boosted domain, so every pulse came out
`cacheBoost_`× too short and the firmware missed it. Same root cause as the
LC III / IIvx black screens. Fixed on every 030 wrapper (five today —
`MscCpu` was built boost-invariant from the start, `MscCpu.h:58`); the whole
040 family is likewise boost-invariant, which is what let the default rise
from 1 to 4 (CHANGELOG 2026-07-25).

`via_eclock::syncTarget` computes the phase within a single second, then
adds back the whole seconds in machine cycles. Both frequencies are
integral in Hz, so this preserves the exact grid even across a second
boundary. Multiplying the absolute half-cycle count by 40 MHz overflowed
after about 41 hours of emulated time. The default grid is 783,360 Hz.
PowerBook 030 boards pass their own 1,566,720 Hz. A deadline beyond the
scheduler's signed 32-bit range saturates at its existing `INT_MAX`
sentinel. See `via6522_parity_test`.

**Unmapped I/O reads back 0, not open-bus `$FF`.** MAME parity
(`iosb.cpp:54-65`) for the whole V8 / VASP / Sonora / RBV / IOSB line. An
open-bus `$FF` hard-wedges the LC III+ ProductInfo RAM-device poll at
`$50F0A000`, and misleads every ROM device probe that tests for
"nothing there". *Exception*: the Plus deliberately returns
address-dependent open bus above the real ROM window — see the SCSI-probe
story in [§3.3](#33-scsi-ncr-5380).

**The pseudo-VIA flavours are not interchangeable.** `PseudoVia::Flavour`
= `{Level, Base, Msc, Sonora}`, one per MAME device (`pseudovia.cpp`), and
the axis that matters is IFR bit 4 (ASC). MAME's `rbv.cpp:66` and
`vasp.cpp:90` instantiate the **Base** `pseudovia_device`, where bit 4
latches only the 0→1 *edge* and the guest's write-1-to-ack sticks; **Level**
(`v8_pseudovia_device`, with its `~$10` ack mask) follows the line, so the
ack is a NOP. Getting it backwards is not cosmetic in either direction:
those Base boards pair the cell with a V8-flavour ASC whose IRQ line is
itself level-sticky, so Level on top makes an enabled ASC interrupt
unacknowledgeable — and Level boards hang System 7 sound if the ack
sticks. `Sonora` and `Msc` are Level's ASC semantics with a wider decode
(`PseudoVia.h:34-44`): Sonora answers the full `$00-$1F` on *reads* too
(regs 4/5 are real backing store, not port-B mirrors), and the Duo's decodes
all 256 bytes with no port-A window, adds a port-B *input* carrying the PMU
`/PMU_ACK` (PB1) / `/PMU_REQ` (PB2) lines, and the MSC block at `$20-$2F`.

**The boot overlay clears three different ways.** Plus: only when the ROM
explicitly clears VIA PA4 ([§2.1](#21-68000--pal-glue--mac-plus-se-se-fdhd-classic)).
SE and later 68000/68020 compacts, and every `$40000000`-ROM machine: the
**first read anywhere in the ROM window** clears it (`rom_switch_r`).
Mac II: a **one-way latch** — the System rewrites VIA1 PA with bit 4 set
after Welcome, and re-arming the overlay there opens the bus (CHANGELOG
2026-07-20). Because clearing is a *read* side effect it also invalidates
JIT translations directly, via `jitMapChanged()` ([§4](#4-jit--the-second-execution-engine)).

### 1.3 CPU integration seam

- **Moira precise timing**: `sync()` runs before every bus access —
  RAM contention and VIA E-clock alignment hook there (NeoST pattern:
  `iackSyncBefore/After` for IACK E-clock waits).
- `MOIRA_EMULATE_ADDRESS_ERROR=true`: Mac software (and the oracle phase)
  needs address-error frames.
- **030 PMMU vs 020 HMMU**: once the 030's own PMMU is on (TC bit 31),
  Moira hands the bus a *physical* address, so a machine's own 24-bit
  remap must be **skipped**. `V8Memory` had this first; `MacIIMemory::physAddr`
  needed it for the IIx/IIcx ([§2.2](#22-glue--nubus--mac-ii-iix-iicx-se30)).
- `DemoRom.h` mimics the real boot for gate purposes: DDRA=`$7F`, then
  ORA=`$40` (overlay off + main screen buffer).
- JIT seam inside the vendored core: `extern/moira/POM68K_VENDOR.md`
  § *The JIT seam on Dirk's core*.
- **68040 fetch window** (queue patch 19, `MOIRA_FETCH_WINDOW=true` in
  `POM68K_MOIRA_DEFS`): `Moira040Cpu` arms it for both engines
  (`POM68K_JIT_FETCH=0` leaves it off); `MoiraCpu::fetchSpan` hands the
  core the board's `codeSpan()`, and each 68040 map's `jitMapChanged()`
  closes it when the bytes behind a physical page change (boot overlay
  flip, ROM reload, RAM resize). A windowed fetch is the bus fetch minus
  the MMU lookup and `read16()`: same clock, same ATC replacement counter.
  Gates: `fetch_window040_test`, and the locksteps whose reference runs
  without it (`jit_lockstep_test`, `jit_lockstep_board_test`).
- **68020/68030 cache fills** (queue patch 25): `MoiraCpu` arms the same
  switch on those boards. A miss passes the MMU, then reads its longword
  from the board's `codeSpan()`, asked once per physical 4 KB page. The
  board must announce every move of its map with `jitMapChanged()`, its own
  `reset()` and a state load included. Gates: `fill_window030_test`, and the
  68030 fuzz sets and board locksteps, whose reference runs without it.
- Debugger seam: `MoiraDebugSeam.h`, the common base under `MoiraSnapshot`,
  turns Moira's breakpoint/soft-stop delegates into a host hook and lets a
  disassembly read through a caller's fetch. No vendored change; the
  service built on it is [§6 The debugger](#the-debugger-srcdebugsession-srcdebugcputargeth-srcguidebuggerwindow).

### 1.4 Save states: the `visit()` contract

`SaveState.h` / `SaveState.cpp` / `SaveStateMachines.h/.cpp`, plus one
`template <class Ar> void visit(Ar& ar)` per serializable class.

- **One method drives both directions.** `Writer` and `Reader` instantiate
  the *same* body, so a field added to `visit()` is immediately live on
  save and load. Hand-written `save()`/`load()` pairs are the classic
  emulator save-state corruption source — a field added to one and
  forgotten in the other restores as garbage months later. The visitor
  removes the failure mode by construction rather than by review.
- **What must NOT go through `visit()`** (`SaveState.h:20-26`):
  `std::function` callbacks and inter-device pointers (**re-bound** by the
  machine after restore, never serialized); pure caches (JIT blocks —
  **flushed**, re-derivable; Moira's ATCs are not among them since v42);
  host-backed bulk data (ROM, disk
  images — the snapshot carries an identity checksum plus whatever the
  guest has modified since, `DiskTimeline`'s copy-on-first-write log).
- **A state is (RAM, disk content).** `DiskTimeline.h` owns the history of
  every writable `ScsiDisk`/`AtaDisk`: a content digest (XOR of keyed
  per-block hashes, updated per write) that the state records and a restore
  must reproduce exactly; the since-open write log; and, with write-back, a
  reverse journal `<image>.pomundo` beside the backing file. Each save marks
  an epoch; each later first write per block per epoch appends the old
  bytes, flushed before the image changes. A restore is planned before it
  mutates: log replay first, then the journal from the latest epoch with
  the state's digest; the plan is applied through the disk's normal write
  path, so the backing file is rewound too, in this process or a later one.
  No candidate reaches the digest → the load is refused with a named
  reason (`Reader::fail(why)`) and the transactional loader rolls back. The
  journal trims a torn tail at attach and is cut at an epoch past 256 MB;
  the oldest states then become refusable, never silently wrong. A state
  saved without a disk loads over one; the reverse is refused. Gate:
  `media_timeline_test`.
- **Refusal is early and total.** The loader validates magic, format
  version, machine profile, ROM checksum and RAM size *before* touching a
  byte of state: a half-applied snapshot is worse than none. Unknown
  chunks are skipped and counted as a warning, not a failure.
- **CPU state** is Dirk's `Moira::serialize()` (`MoiraSerialize_cpp.h`),
  fed from POM68K's archive by `MoiraCompat::pomVisitState`
  (`src/MoiraCompat.h`); `MoiraSnapshot` delegates to it, so one visitor
  still drives save and load. His stream carries his version, the CPU,
  disassembler and coprocessor models, and every state item of the core,
  the caches, both MMUs with their ATCs and the FPU; POM68K adds the
  LC040 soft-68882 flag in front. The host owns the configuration: a load
  never changes it, and the session's models are put back over the
  stream's on every load. A state taken with another FPU option loads
  into the session's: the soft 68882 on or off, another coprocessor
  (none, 68881, 68882), and the 68040 against the 68LC040 where the FPU
  option selects the CPU (`POM68K_CENTRIS_FPU`, `POM68K_Q630_LC040`,
  `POM68K_Q700_LC040`). Where the session has an FPU it keeps the
  stream's FPU registers and state; where it has none its FPU is reset,
  so no pending trap or unimplemented-instruction frame survives, and the
  next FPU instruction takes the F-line exception. His version check and his model check throw
  `SnapshotError`; the adapter turns it, another CPU model and a
  truncated stream into `Reader::fail(why)`, and the transactional loader
  rolls back. `sav::kVersion` stays the authority (his version does not
  see the local patch queue). `moira_state_test` loads fresh bare CPUs at
  executed PMMU/FPU continuation boundaries and checks resumed execution,
  and loads each FPU option into the others.
- **Format v45** follows Dirk's PR #61 (`773ca42`): a 68040 write the MMU
  rejects waits in a write-back buffer until the instruction ends, and the
  access error is taken at the boundary. `Moira::serialize()` writes the
  pending writes (a count, then two address/SSW/data triples) after the
  completed data cycle. Versions through v44 are refused.
- **Format v44** follows Dirk's 68040 ATC rework (`6fe8598`): each ATC
  is four-way set-associative with 16 sets and one 2-bit replacement
  counter (MC68040UM 3.3). `MMU040::serialize()` writes the two counters
  after MMUSR and no longer writes a history bit per entry. Versions
  through v43 are refused.
- **Format v43** adds the CPU's /CDIS pin to Dirk's stream (queue patch
  16 since 2026-12-09), one byte after `ipl`. On the GLUE boards it is a copy of VIA2 PB0:
  `MacIIMemory::updateCdis` re-drives it after either chunk is restored
  (`glue_cdis_test`). Versions through v42 are refused.
- **Format v42** replaces the CPU payload with Dirk's `serialize()`: his
  order and field set, and the ATCs of both MMUs, which were flushed on
  load before. A restored machine keeps the table-search timing of one
  that ran on (`moira_state_test`, 68030 and 68040 mapped loops, cycle for
  cycle). Versions through v41 are refused.
- **Format v32** adds softfloat's intermediate-result precision and
  rounding mode: a trapped single-precision FMOVE out rounds the
  exceptional operand of its 6888x frame with the previous operation's
  values. Versions through v31 are refused.
- **Format v31** adds Moira's 68000 STOP iteration phase
  (`stopGraceUntil`): a machine saved while stopped wakes on the same
  4-cycle boundary. Versions through v30 are refused.
- **Format v30** preserves the 040 data-bearing I/D caches, including dirty
  copyback bytes, stale instruction bytes, replacement phase and cache-model
  mode. Saving does not push lines or advance guest time; loading drops old
  ATC/JIT state before restoring the cache payload. Disabled retained lines
  travel too. `moira_state_test` covers bare CPU continuation;
  `savestate_040_test` covers full containers, rollback and both engines on
  Q605, Centris, Q700, Q900 and Q630. Versions through v29 are refused.
- **Format v29** adds the 030 pre-switch pipe and DF-cleared retry, the
  suspended 6888x result, 040 UNIMP/BUSY micro-state and an armed MOVEM
  latch. Loading preserves the live debugger requests and CPU/FPU model;
  the host must construct the matching configuration. Older versions are refused.
- **Format v28** replaces the SCSI and ATA modified-block payloads with
  `DiskTimeline`'s: block size and count, the blocks written since open,
  and the content digest (above). Older versions are refused.
- **Format v27** adds the PA4 internal-connector line level and the second
  internal Sony mechanism to every compact chunk (§ 3.1).
- **Format v26** carries the `FloppyTrackMedium` owner: all native tracks,
  modified sector-backed tracks, the original MOOF container and the IWM write
  origin, plus the live IWM bit shifter, deadlines and pending magnetic arc. Native import accepts Macintosh 400K/800K/1.44 MB MOOF bitstreams
  and flux maps, validates nonzero CRC32 and absolute track extents, and uses
  rational conversion from 125 ns to C15M/1024 ticks. CRC zero is valid.
  A generous one-second turn limit bounds spindle products for malformed
  inputs; supported Sony mechanisms rotate much faster.
  Native writes retain physical transitions even when no sector verifies.
  Export uses MOOF's 125 ns bit grid, preserves phase and opaque chunks,
  and rounds guest-written positions by at most 62.5 ns; source MOOF timings
  are exact at that resolution. Full-media snapshots can be tens of MB.
  Older versions are refused. Gates: `moof_image_test`, the two Plus MOOF
  boot gates and `maciifdhd_moof_boot_etalon`.
- **Format v24** retains the floppy container format (raw, DC42 or DART)
  together with its write-back metadata. `dart_image_test` verifies fresh
  snapshot restoration followed by DART persistence. DART import decodes
  stored/RLE/LZH data forks for Mac 400K, 800K and 1.44 MB geometries; GCR
  tags remain physical sector metadata. MFM tag padding must be zero, and
  Lisa/Apple II/DOS types are refused. Resource-fork metadata/checksums are
  outside this data-fork import/export contract. Earlier states are rejected.
- **Format v23** stores CD-DA's fractional sector phase in millionths of a
  sector, replacing rounded microsecond periods. Exactly 75 sectors consume
  one second of guest time; pause and restore retain the pending deadline.
  Earlier format versions are rejected. `cd_audio_test` checks both timing
  boundaries, fresh-device restoration and irregular tick delivery.
- **Format v22** retains every GCR sector's twelve physical tag bytes in
  `SonyDrive`, including raw media in memory. DC42 import/export preserves
  them; raw-file write-back persists data only (tags stay in memory/states).
  `gcr_test` and `floppy_persist_test` check the physical fields and persistence.
  For sector images, explicit `.dart` selects DART. Otherwise exact 400,
  800 and 1440 KiB sizes select raw media even if boot bytes 82–83 look
  like a DC42 signature. A failed speculative DART decode can fall back
  to DC42. Its 84-byte header, data and optional tags must fill the file
  exactly so write-back cannot silently drop a trailer.
  With write-back enabled, a failed save blocks eject and replacement of
  file-backed media. The drive retains the dirty image for a retry.
  Run `ctest --test-dir build -V -R '^(floppy_persist|moof_image)_test$'`
  for the numbered cases. Cases 001–072 repeat sector, DC42 and DART
  checks across the three geometries, 073–082 exercise drive changes
  and persistence, and 083–100 cover MOOF import and export.
- **Format v21** restores ATA's PIO buffer, selected geometry and modified
  sectors together. `ata_disk_test` checks continuation into a fresh drive
  and repeated rewind. (Since v28 a restore also rewinds the write-back file,
  above.)
- **Format v16** adds the 400K spindle PWM servo to every `SonyDrive`: six
  integers after the GCR write buffer — whether a duty was ever commanded,
  the running window's counts, the two speeds being debounced and the
  adopted one. It had been left out as a reading that re-derives from the
  guest's sound buffer within 100 scan lines, but the adopted speed is what
  `rpmNow()` answers the 64 K ROM's tachometer calibration with, and a
  restored 128K ran at 300 rpm for a quarter of a frame meanwhile. Gate:
  `iwm_write_test` (a half window cut by the snapshot completes identically
  on both sides).
- **Format v15** adds the DaynaPort SCSI/Link chunk to all twelve machine
  families: the card can sit on any SCSI bus since 2026-09-12, and its enable
  bit, guest-set MAC, RX ring and sense are guest state. `attached_` and
  `sendFrame` stay out — the machine's configuration re-attaches the card and
  re-binds the callback. The chunk is written whether or not a card is
  configured, so the layout never depends on configuration.
- **Format v14** adds the original DFAC's serial lines, shift byte and live
  settings to the V8-family chunk. Version 13 added both Sony mechanisms on
  every floppy-equipped desktop; either longer layout would shift following
  device fields in an older reader, so both changes require hard bumps.
- **`SnapMachine`** is one tag per **profile**, not per class — identity
  twins share a ROM (LC III / LC III+, Q605 / LC 475) so the header
  checksum cannot tell them apart. Values are part of the file format:
  append, never renumber. All **58** profiles are enumerated
  (`MachineCatalog.h`, tags 1-58 contiguous) and each of the **14**
  machine families has a `save`/`load` overload pair
  (`SaveStateMachines.h`).
- Gates: `savestate_test`, `savestate_v8_test`, `savestate_030_test`,
  `savestate_040_test`, `savestate_68k_test` (all `unit`), plus the
  whole-machine `lcii_savestate_etalon` and `q605_savestate_etalon`, and
  the `*_savestate_relaunch_etalon` trio (LC II, Quadra 605, compact),
  which load the saved file into a freshly built machine.
  The GUI hook shipped 2026-07-30; the remaining item (a hands-on GUI
  pass) is in `TODO.md` § Preuve, outillage et dettes de mesure.

---

## 2. Platforms

### 2.1 68000 + PAL glue — Mac Plus (SE, SE FDHD, Classic)

`MacMemory` (`Model {Plus, SE, SEFDHD, Classic, Mac128, Mac512, Mac512e}`) + `Cpu68k`.
**Cycle-exact** (M0-M7). The SE family is the same map with a bigger ROM, the
SE-style overlay clear ([§1.2](#12-family-wide-invariants)) and **ADB on the
PIC1654S firmware LLE** (PB4/PB5 = ST) in place of the M0110 — see
[§3.6](#36-input-adb--pic1654s-transceiver-lle). `setModel()` exists because
`main()` builds the machine before it has read the ROM, and the compacts are
told apart by its checksum.

The **128K and 512K** go the other way: the same map with LESS of it — a
64 KB ROM, 128 KB / 512 KB of soldered RAM, the Plus's M0110 and quadrature
mouse, the single-sided 400K mechanism, and **no SCSI bus** (`hasScsi()`;
they are the tree's only `scsi = false` profiles). RAM size is therefore a
profile fact rather than a constant: `ramSize()` drives the RAM mirror mask
and the top-of-RAM screen and sound buffers alike.

Gates: `rom_boot_etalon`, `disk_boot_etalon`, `system_boot_etalon`,
`scsi_boot_etalon`, `se_boot_etalon`, `sefdhd_boot_etalon`,
`classic_boot_etalon`, and the three explicit
`{se,sefdhd,classic}_scsi_boot_etalon` cells.

The 128K and 512K have registered boot gates, `mac128k_boot_etalon` and
`mac512k_boot_etalon`, plus `mac128k_mfs_etalon` and `mac512k_mfs_etalon`
for Finder file duplication on their 400K MFS floppy. Their asset-free
storage facts are held by `storage_profile_test`. The earlier Sad Mac
`$0F0004` was traced to vector 5, a zero divide during spindle calibration,
not a failed RAM sub-test (CHANGELOG 2026-09-13 (later)); the diagnostic
probes remain in `tests/mac128k_boot_etalon.cpp`.

#### Address map (24-bit)

| Range | Device | Notes |
|---|---|---|
| `$000000-$3FFFFF` | RAM | mirrors modulo RAM size (MAME `offset & ram_mask`) |
| `$400000-$4FFFFF` | ROM 128 KB (64 KB on the 128K/512K, 256/512 KB above) | mirrored only within `$400000+romSize` (A0 undecoded); above that = address-dependent open bus (`MacMemory.cpp`, § 3.3bis — the SCSI probe depends on it). pce mirrors to `$57FFFF`; this map deliberately does not |
| `$580000-$5FFFFF` | SCSI NCR 5380 | reg = A4-A6 (×16); A0: 0=read 1=write; A9=DACK (pseudo-DMA `$580201`/`$580260`). **Absent on the 128K/512K/512Ke** — `hasScsi()` leaves the quarter as open bus |
| `$600000-$7FFFFF` | RAM overlay window | RAM lives here while overlay on |
| `$800000-$9FFFFF` | SCC **read** (even, D8-D15) | `sccRBase=$9FFFF8`; A1=channel (0=B), A2=ctl/data; **odd read resets the SCC** (Mini vMac) |
| `$A00000-$BFFFFF` | SCC **write** (odd, D0-D7) | `sccWBase=$BFFFF9` |
| `$C00000-$DFFFFF` | IWM / SWIM1 (odd, D0-D7) | reg = A9-A12 (`$200` spacing), `dBase=$DFE1FF`; Plus/SE stay IWM+800K, SE FDHD/Classic expose SWIM ISM+SuperDrive |
| `$E80000-$EFFFFF` | VIA (even, D8-D15) | reg = A9-A12, `vBase=$EFE1FE`=ORB; `$EFFFFE`=ORA_NH (reg 1 never used); E-clock sync via /VPA |
| `$FFFFF0-$FFFFFF` | autovector space | glue asserts /VPA on IACK |

#### Boot overlay

Reset ⇒ OVERLAY=1 (VIA PA4): ROM mirrored over `$000000-$5FFFFF`, RAM at
`$600000-$7FFFFF`. ROM tests RAM at `$600000`, then clears PA4 → normal map.
Writes to the RAM window are discarded while overlay is on (MAME). **SE and
later auto-clear on first `$400000` access — the Plus does not.**

#### Video

- Main buffer **ramTop−$5900**, alt **ramTop−$D900** (main−$8000). 4 MB:
  `$3FA700`/`$3F2700`; 128 KB: `$1A700`; 512 KB: `$7A700`. `ScrnBase`
  global = `$0824`.
- 512×342×1 bpp = 21 888 bytes, 64 bytes/row contiguous; **MSB = leftmost,
  1 = black**. VIA **PA6: 1 = main, 0 = alternate**.

#### Sound (M6)

- Main **ramTop−$300**, alt **ramTop−$5F00**; 370 words/frame: even byte =
  8-bit sample, odd byte = disk-PWM (ignored by the Plus's 800K drives).
  One word fetched per scan line ⇒ **22 254.55 Hz** (15.6672 MHz / 704).
  Output is 1-bit PWM into an integrator; we take the byte as unsigned
  linear PCM `(byte-128)/128` (the standard approximation). VIA PA3 selects
  the buffer (1=main); PB7 enable (0=enabled); PA2-0 volume (0-7).
- `MacAudio` extracts the 370 samples/frame; `MacAudioHost` (miniaudio,
  GUI-only) converts the guest stream onto the output device's **native
  callback clock** and queues those host-rate stereo frames in a lock-free
  SPSC ring. Only **non-silent frames** are pushed, so the ring stays drained
  while the machine turbos through the silent RAM test — the startup chime
  and system beeps still play at the right pitch, just slightly delayed.
- The **startup chime** is a clean ~601 Hz (≈D5) tone for ~0.7 s at power-on
  (before the RAM test), then PB7 mutes it. `sound_test` captures it to
  `chime.wav` and checks it is an audible decaying tone in the beep band.

#### VIA 6522 wiring

- **Port A** (`$EFFFFE`, DDRA=`$7F`): 7 in vSCCWrReq · 6 out vPage2 (screen)
  · 5 out vHeadSel (floppy) · 4 out vOverlay · 3 out vSndPg2 · 2-0 out volume.
- **Port B** (`$EFE1FE`, DDRB=`$87`): 7 out vSndEnb (0=on) · 6 in **H4 =
  horizontal blanking** (1 = in hblank; MAME returns a constant `$40` — we
  derive it from the beam counters) · 5/4 in mouse Y2/X2 · 3 in button
  (0=pressed) · 2 out rTCEnb (0=on) · 1 out rTCClk · 0 i/o rTCData.
  Mouse X1/Y1 quadrature → SCC DCD (level-2 IRQs).
- **Clock: φ2 = E = 7.8336/10 = 783.36 kHz** (T1/T2 tick 1.2766 µs).
- IFR bits: 7 IRQ · 6 **T1=Sound Driver** · 5 **T2=Disk Driver** · 4 CB1 kbd
  clk · 3 CB2 kbd data · 2 SR · 1 **CA1=VBL 60.1475 Hz** · 0 CA2=one-second.
- **IPL: 1=VIA, 2=SCC, 4=programmer's switch**, and they are *not* simply
  ORed — see the glue-disconnect trap in [§3.5](#35-input-m0110-keyboard--quadrature-mouse).
  All autovectored. No SCSI IRQ on the Plus (polled).

#### Timing (M4 cycle accuracy)

- Dot clock 15.6672 MHz; CPU C7M = 7.8336 MHz; SCC PCLK = 3.9168 MHz (MAME).
- Line: 704 dots = 512 visible + 192 hblank = **352 CPU cycles**,
  22 254.5 Hz. Frame: **370 lines** (342 visible + 28 vblank), **60.1474 Hz**
  = **130 240 CPU cycles** (hard-coded in Mini vMac and pce; ours matches).
- **RAM contention**: CPU and video alternate 4-cycle slots during the 512
  visible dots — the CPU loses **128 of the first 256 cycles of each visible
  line**, plus **4 cycles per line (all 370)** for the sound-word fetch. ROM
  and I/O are never contended. Validation target: average CPU RAM bandwidth
  **2.56 MB/s** (GttMFH Table 5-3). MAME lump-sums per line; we model it in
  `Cpu68k::contentionDelay`.

#### ROM and RAM sizing

128 KB (two 64 KB byte-lane ROMs, A0 undecoded). Versions by 4-byte Apple
checksum: v1 `$4D1EEEE1` "Lonely Hearts" (SCSI boot bug), v2 `$4D1EEAE1`
"Lonely Heifers" (most common), v3 `$4D1F8172` "Loud Harmonicas". Early
boot: ROM checksum (Sad Mac 01) → RAM tests at `$600000` (Sad Mac 02-05) →
overlay clear → VIA/IWM/SCC init → SCSI probe → beep → blinking-?.
**Minimum to reach the blinking-?** (BMOW Plus Too): CPU + ROM + RAM +
framebuffer + partial VIA (overlay, IER/IFR, CA1 VBL, CA2 one-sec) + an IWM
stub reading `$1F`; SCC/SCSI/RTC reads must merely terminate.

RAM configs: 1/2/2.5/4 MB (two SIMM rows). The ROM sizes RAM itself via
mirror/address-uniqueness tests and stores top+1 in `MemTop` (`$0108`) —
emulators just mirror via a mask and let the ROM discover it.

#### What is and is not modelled (M4)

- Contention: implemented exactly as above (slot-accurate, iterative across
  busy slots); `contention_test` reproduces the 2.56 MB/s figure. RAM only,
  before each bus access (Moira precise-timing `sync` has already run).
- VIA timers: φ2 ticks batched through `MacMemory::tick` from the CPU's
  peripheral catch-up. A VIA access is a /VPA cycle landed on the E clock
  (`Cpu68k::vpaTarget`, MAME `vpa_sync`/`vpa_after`), and T2 interrupts N+3
  ticks after its T2CH write (Apple's SetUpTimeK budget). Together they give
  the ROM's own TimeDBRA/TimeSCCDB ($0312/$0165) exactly as MAME does on the
  SE, SE FDHD and Classic (`compact_timing_etalon`). Not modelled: T1's
  write → IRQ latency (N+1) and the E-synced autovector IACK.
- RTC: full command/read/write serial protocol; seconds start at 0
  (deterministic tests). The silicon part here is the 343-0040 with 20
  bytes of NVRAM, but `Rtc` runs the -0042 superset — one flat 256-byte
  XPRAM on boards with this discrete RTC; PMU boards persist their own RAM.
  **PRAM persists on all sixteen platforms**, `loadPram`/`savePram` on the
  `*Memory` class, file `<boot image>.<profile>.pram`, wired by each
  family's GUI runner (`GuiRunner*.h`, plus `PlatformCompact.cpp:143` for
  the compacts) (`MacMemory.h:243-244`).
- PB6 H4 is derived from the true beam position (`clock % 352 < 256`),
  unlike MAME's constant.

The `Mac512e` profile has 512 KB RAM and the Plus's 128 KB ROM, with
M0110/quadrature input, no SCSI and a self-regulating double-sided 800K
mechanism. Unlike the Plus, its ROM repeats through `$4FFFFF`, and its
`$600000-$6FFFFF` RAM alias remains decoded with the overlay down. The ROM
uses repeated ROM contents to detect absent SCSI. `early_profile_test`
checks the interpreter, inspection and JIT memory windows for these facts;
`mac512ke_boot_etalon` and `mac512ke_external_boot_etalon` boot System 3.3.

### 2.2 GLUE + NuBus — Mac II (IIx, IIcx, SE/30)

`MacIIMemory` (`Model {MacII, IIx, IIcx, SE30}`) + `Cpu020` (`is030` flag).
Functional accuracy.

- **CPU:** Moira's 68020 at 15.6672 MHz; no PMMU (HMMU translation only
  where the ROM needs it), no FPU requirement for Sys 6/7 boot
  (`POM68K_NOFPU`).
- **Memory/GLUE:** the 32-bit GLUE map, ROM overlay (**one-way latch**,
  [§1.2](#12-family-wide-invariants)), VIA1 + VIA2, classic ASC
  (`AscV8` version `$00`, MODE bits 0-1 only, edge half-empty + empty-cycle
  re-IRQ), SCC, IWM, `Rtc` (with `factoryDefaults` SPConfig `$22` seeding)
  and NCR 5380 pseudo-DMA at `$50F060xx` (A0..A1 decoded across the
  `$6000-$7FFF` window).
- **NuBus:** `NuBus` + `DeclRom` model the 32-bit slot windows and
  declaration ROMs; `TobyVideo` is the slot-9 640×480 card with a Bt453
  CLUT (whole-frame decode). `DisplayCard824` (`POM68K_VIDEO_CARD=8-24`)
  replaces it with Apple's Display Card 8•24 — MAME's JMFB: CRTC, clock
  synthesizer and RAMDAC programmed by the card's own 341-0868 driver,
  1/2/4/8 bpp indexed and 24-bit packed direct colour, its declaration ROM
  answering only at the top of the slot (`NuBus::DeclWindow::TopOfSlot`).
  VIA2 CA1 slot IRQ fires **only** when the interrupting slot has a
  handler — an empty-queue CA1 gives SysError 51. The ROM's tables sit at
  `($D08)` (PA bit numbers) and `($D04)` (headers by bit); System 7 swaps
  in the rewritten manager, whose `SlotQDT` record at `($D04)` holds
  `slotIntQHeads` by slot number at `+$40` (mac-rom `SlotMgrEqu.a`) —
  read wrongly, the Mac II cursor never moved under System 7. The 8•24
  holds its line until acknowledged, so an edge withheld before its
  handler existed is delivered once it does (`MacIIMemory::tick`).
- **ADB:** LLE `Pic1654s` by default when `roms/adbmodem/342s0440-b.bin`
  is present; the mouse only moves on that path
  ([§3.6](#36-input-adb--pic1654s-transceiver-lle)).
- **RTC / XPRAM:** the ROM runs **unmodified** since 2026-07-21 — `Rtc`
  speaks the full 343-0042 protocol (falling-edge shift, 256-byte extended
  XPRAM, MAME `macrtc` mapping: classic regs 8-11/16-31 = XPRAM
  `$08-$0B`/`$10-$1F`), so the ROM cold-inits its own PRAM and boots SCSI
  from its own `$78-$7B` defaults (driver refNum −33 = SCSI ID 0).
- **Boot HLE: none left** (LLE steps 1-4, 2026-07-21). Sys 7 EtherTalk
  CautionAlerts are dismissed by the *tests* pressing Return over real ADB
  (`keyEvent $24`); SPConfig `$22` (AppleTalk inactive) is only a
  reset-time factory seed.
- **II FDHD** (`MacIIFDHD`): the II's 68020 and VIA ID pins, the shared
  `97221136` ROM and SWIM/SuperDrive on both drive outputs, independently of
  the 68030 selection. `--machine-profile=maciifdhd` selects it; the legacy
  `POM68K_MACII_MODEL=fdhd` now selects the same identity. The default for
  this shared ROM remains IIx. `maciifdhd_boot_etalon` boots a SCSI system
  volume; `maciifdhd_floppy_boot_etalon` boots the 1.44 MB System 6.0.8
  Startup image and checks ADB keyboard/mouse. `early_profile_test` verifies
  single word accesses through the SWIM aperture, MFM writes and a full
  clocked revolution, including gap4/index wrap. The physical track length
  and guest-cycle spindle clock are unchanged.
- **Variants IIx / IIcx**: 68030 + 68882 on the shared `mac2fdhd` ROM
  `$97221136`, same GLUE, same Toby NuBus. Identity is VIA machine-ID pins
  only (IIx VIA2 PB `$87`, IIcx VIA1 PA `$C1`). **The wall** was the PMMU
  double-translation described in [§1.3](#13-cpu-integration-seam) — the
  boot wedged mid-System, SCSI freezing ~351 commands in.
- **Variant SE/30** (2026-07-31): the compact IIx — MAME `macse30` is
  "IIx with no slots and built-in video". Identity is the *combination*
  of both siblings' pins (VIA1 PA `$C1` + VIA2 PB `$87`). The internal
  512×342×1 video is `Se30Video.h`, an ordinary `NuBusDevice` on
  pseudo-slot $E: 64 KB VRAM served across the slot (MAME `$FE000000` +
  the `$FEE00000` 24-bit mirror), the linear 8 KB `se30vrom.uk6` dump as
  its declaration ROM at the top of the $FE window, page select on VIA1
  PA6 (from the written byte — PA6-as-input is the machine-ID pull-up).
  VBL is a slot-$E interrupt gated by VIA1 PB6=0 (`se30_via_out_b`),
  kept at MAME's every-other-frame phase toggle; flipping PB6 is the
  driver's ISR ack. No new brick — Finder on the gate's first run.
- **Gates:** `macii_post_etalon`, `macii_boot_etalon` (Sys 6),
  `macii_sys7_boot_etalon`, `macii_mouse_etalon`, `iix_boot_etalon`,
  `iicx_boot_etalon`, `se30_boot_etalon`, `declrom_test`, `nubus_test`,
  `toby_test`.

### 2.3 V8 gate array — Mac LC II (LC, Classic II, Color Classic, Mac TV)

`V8Memory` (`Model {LcII, Lc, ClassicII, ColorClassic, MacTv}`) + `Cpu030`.
Functional accuracy (O6).

- **CPU:** Moira's 68030 + PMMU + 68882 at 15.6672 MHz. `sst68030` pins
  **3 082** integer/MMU/bus-fault/FPU vectors generated by the WinUAE/Hatari
  oracle. The machine adds a functional instruction-cache *throughput*
  overlay — it is not a cycle-exact 68030 bus/cache model.
- **Map:** RAM/ROM overlay, V8/pseudo-VIA registers, VIA1, SCC, SWIM1,
  ASC-V8 and NCR 5380 pseudo-DMA. `Egret` + `AdbBus` implement the 68HC05
  transport, ADB keyboard/mouse, RTC and XPRAM stream commands
  ([§3.7](#37-mcus-egret--cuda-68hc05-firmware-lle)). `V8Video` decodes the
  built-in framebuffer through the Ariel CLUT.
- **Sound:** the 22 257 Hz ASC stream crosses the original DFAC on LC/LC II/
  Classic II (Egret PA4/PB6/PB7 latch/data/clock; HLE pseudo command `$0E`),
  then `MacAudioHost` resamples it onto the native host callback clock. The
  Color Classic keeps its upstream-faithful DFAC2 ACK/pass-through and the
  Mac TV has no DFAC.
- **RAM:** 4/6/8/10 MB (motherboard + SIMM pair); 10 MB is the V8 hard
  limit (12 MB installed, 2 MB wasted).
- **Boot contract:** the real 512 KB LC II ROM boots System 7.x from SCSI
  to the Finder. AppleTalk defaults inactive via SPConfig XPRAM
  ([§3.8](#38-scc-8530--appletalk)).
- **Variants** — one enum covers the whole V8 / Eagle / Spice / Tinker Bell
  spread, with a `spiceClass()` predicate (Color Classic ∪ Mac TV: SWIM2 +
  Sonora EASC `$BC` + Cuda) and a `cpuHz` ctor param: the gate array stays
  in the C15M domain while the CPU ticks rescale (the VASP pattern).
  - **LC** — 68020 + HMMU, 2 MB soldered, HMMU mask on pseudo-VIA PB3.
  - **Classic II** — Eagle, VIA1 PA reads `$93` (`$92` Eagle ID | the
    diagnostic-disabled PA0 — the IIci lesson), mono 512×342 out of RAM at
    `$1F9A80`, forgiving bus.
  - **Color Classic** — Spice, PA `$82`, fixed sense 2, SWIM2 in the gate
    array, **factory Cuda 341S0417 (2.35) firmware LLE, default since
    2026-07-29**; the long-standing "0417 wedge" was the missing DFAC2 I2C
    ACK, not an M68hc05 bug (`CudaLle::setI2cDfac`, `V8Memory.cpp:158-162`).
    341S0788 (2.37) stays as the no-0417 fallback.
  - **Mac TV** — its own `$EAF1678D` Tinker Bell ROM (PA id `$84`, fixed
    640×480 sense 6, 8 MB cap, 68030 @ 31.3344 MHz), *not* the EDE66CBD
    Sonora AIO ROM despite the archive filename.
- **Gates:** `lcii_boot_etalon`, `lcii_sys7_boot_etalon`,
  `lcii_soak/persist/launch/floppy_etalon`, `lc_`, `classic2_`,
  `cclassic_`, `mactv_boot_etalon`; devices via `egret_test`,
  `pseudovia_test`, `v8_ramsize`, `v8_video_test`, `asc_test`,
  `scsi_pdma_test`.

### 2.4 RBV (RAM-based video) — Mac IIsi (IIci)

`RbvMemory` (`iici` flag) / `RbvCpu` / `RbvVideo`. The **ancestor** of the
whole V8/VASP/Sonora line (MAME `rbv.cpp:6-9`): RBV originated the
pseudo-VIA and the video-out-of-system-RAM those gate arrays inherited.

68030 @ 20 MHz (IIsi) / 25 MHz (IIci), 512 KB ROM at `$40000000` (any read
clears the overlay), all windows mirroring `$00F00000`:

| Offset | Device |
|---|---|
| `+$00000` **and** `+$40000` | VIA1 |
| `+$04000` | SCC |
| `+$10000` | SCSI 5380 (pseudo-DMA `+$06000` / `+$12000`) |
| `+$14000` | discrete ASC (version `$00`, the Mac II cell) |
| `+$16000` | SWIM1 |
| `+$24000` | RBV = Bt478 DAC, MSB lane (the `Ariel` register model) |
| `+$26000` | pseudo-VIA (**base** flavour, [§1.2](#12-family-wide-invariants)) |

**There is no machine-ID longword.** The ROM identifies the box from VIA1
PA and the monitor sense (`montype << 3`) through the pseudo-VIA
video-config hook. The framebuffer is the **start of system RAM**
(`rbv.cpp set_ram_info`) — which is why guest-global asserts in tests read
desktop pixels unless they account for the PMMU.

- **IIsi**: Egret **344S0100** firmware LLE; VIA1 PA reads `$97`
  (`via_in_a_iisi` `$96` | diag-disabled PA0).
- **IIci**: same map, different front end — PIC1654S **ADB modem**
  (`AdbVia` + `342s0440-b.bin`) on VIA1 CB1/CB2 + PB4/PB5, and a discrete
  **343-0042 RTC** on PB0-2/CA2 (the Mac II / Centris wiring). No MCU
  reset-hold, so the 68030 runs from power-on. Three empty NuBus slots
  read 0. ROM `$368CADFE`, 25 MHz. **VIA1 PA must read `$C7`, not `$C6`**:
  MAME's `via_in_a` is `0xC6 | BIT(config,1)` and diagnostic mode is
  disabled by default, so PA0 = 1 (`RbvMemory.cpp:185-190`). With PA0 = 0
  the ROM takes the diagnostic path and spins forever in its VIA-T2
  calibration loop.
- **The IIsi is the machine that exposed the bus-time bug** —
  [§1.2](#12-family-wide-invariants).
- Gates: `iisi_boot_etalon`, `iici_boot_etalon`, `iisi_input_etalon`.

### 2.5 Sonora gate array — LC III, LC III+, AIO family + the VASP recombination

`SonoraMemory` / `SonoraCpu` / `SonoraVideo`: machine-ID longword at
`$5FFFFFFC`, 1 MB VRAM at `$60000000`, video = the `mv_sonora` cell
(5 modelines, CLUT, monitor sense in `vctrl`). Parameterised by ctor —
`cpuHz` × `machineId` × `cudaAdb`:

| Machine | ID | Clock | MCU |
|---|---|---|---|
| LC III | `$A55A0001` | 25 MHz | Egret 341S0851 |
| LC III+ | `$A55A0003` | 33.33 MHz | Egret 341S0851 |
| LC 520 | `$A55A0100` | 25 MHz | **Cuda 341S0060** |
| LC 550 / Color Classic II | `$A55A0101` | 33 MHz | **Cuda 341S0060** |

The all-in-ones carry a Cuda 341S0060 (2.40) instead of the Egret — 2.37
livelocks on pseudo-cmd `$0E`. Color Classic II is the LC 550 board with
sense 2 (512×384) instead of sense 6 (640×480×8). MAME's stubs for this
family do not boot, so the ROM itself was the oracle: the from-scratch
bring-up is written up in **`docs/LC520_BRINGUP.md`**.

**VASP** (`VaspMemory` / `VaspCpu` / `VaspVideo`) is the same Sonora shell
with **V8 peripherals** hung off it — `AscV8`, SWIM1, `Ariel`, pseudo-VIA
video hooks — and a **fixed 2048-byte row pitch**. `$A55A2015` @
31.3344 MHz = **IIvx**, `$A55A2016` @ 15.6672 MHz = **IIvi**; shared
`4957EB49` ROM, Egret 341S0851, empty NuBus. It booted first try: recombine
proven pieces per the MAME map before reverse-engineering.

Unmapped I/O on both maps reads back 0 — the LC III+ lesson,
[§1.2](#12-family-wide-invariants).

Gates: `lc3_`, `lc3plus_`, `lc520_`, `lc550_`, `cclassic2_`, `iivx_`,
`iivi_boot_etalon`, plus `lc3_input_etalon`, `lc520_input_etalon`,
`iivx_input_etalon`.

### 2.6 MEMCjr + PrimeTime — Quadra 605 (LC 475, LC 575)

`Q605Memory` + `Cpu040`. Functional accuracy (Q1-Q8). Machine ID at
`$5FFFFFFC`: LC 475 `$A55A2221`, Quadra 605 `$A55A2225`, LC 575
`$A55A222E` (`POM68K_Q605_ID` overrides). The profile → board ID/FPU
mapping lives once in `BoardIdentity.h`: the product's profile application
and the `q605_*` rigs (`tests/Q605Profile.h`, the Quadra 605) both read it.

- **Core:** the Q1-Q4 Moira 040 at 25 MHz — MOVE16, 040 control registers,
  040 exception frames, TTRs, three-level URP/SRP translation, MMUSR/PTEST
  and restartable MMU faults. `sst68040` pins **7 200/7 200** vectors
  across integer, random and MMU families. Q8 adds separate I/D ATCs (64
  entries each in sixteen four-way sets since vendor row 75), the
  `cacheBoost_` throughput scaler,
  and data-bearing 4 KB I/D caches with WT/CB/NC modes, dirty writeback,
  CPUSH/CINV, snooping and bus-transaction timing. Pin-level BCLK/TA
  waveforms are not modelled.
- **`POM68K_Q605_CACHE_BOOST` default is 4** (since 2026-07-25). The old
  default of 1 carried the note "boost 2+ fails SCSI bring-up" — re-measured,
  that was a stale symptom of the machine-cycle bug in
  [§1.2](#12-family-wide-invariants); the whole 040 family is green at 4.
- **FPU compatibility:** a real Quadra 605 has a full 68040+FPU, an LC 475
  a 68LC040. The MAME `macqd605` oracle is a full 68040 and POM68K defaults
  to M68040 + Moira's integrated-040 FPU model. `POM68K_Q605_NOFPU=1` selects
  **M68LC040 + soft 68882** (SoftwareFPU-equivalent); `=2` selects a TRUE
  bare `FPUModel::NONE`, and Mac OS 8.1 then installs the ROM's **integer
  PACK 4** — the selector is the ROM-resource combo in XPRAM `$AE`,
  validated against UniversalInfo `defaultRSRCs` and HWCfgFlags bit 12
  (CHANGELOG 2026-07-21). Gates `q605_nofpu_boot_etalon` /
  `q605_barefpu_boot_etalon`.
- **Memory/I/O:** MEMCjr ROM overlay and RAM sizing, plus the PrimeTime
  window: VIA1, Quadra pseudo-VIA2 (`PseudoVia`), SCC, IOSB/MEMCjr
  registers, Cuda-flavoured `Egret` (+ `CudaLle` firmware LLE), IOSB ASC
  `$BB` stereo (`AscIosb`), SWIM2 and `Ncr53c96`. VRAM 1 MB at `$F9000000`;
  DAFB registers at `$F9800000`, with MEMCjr transferring DAFB values
  through the real 6+6-bit holding protocol (the split stays with the bus
  decoder in `Q605Memory`; the cell itself is
  [§3.9](#39-dafb--antelope)).
- **Boot/UI:** the FF7439EE 1 MB ROM boots Mac OS 8.1 at 640×480×8 and
  System 7.5 / 7.5.5 / 7.6 (often 1 bpp until Monitors) to the Finder.
  `q605_trace` is the diagnostic whole-machine runner (`EXCLUDE_FROM_ALL`,
  not a gate); `q605_boot_etalon` is the whole-machine gate (soft-skips
  when the user-provided assets are absent).
- Gates also: `q605_dafb_test`, `q605_asc_test`, `q605_turboscsi_test`,
  `q605_floppy_boot_etalon`, `q605_cudalle_*`, `q605_cdrom/cdboot_etalon`,
  `q605_ot_bind_etalon`, `lc475_boot_etalon`, `lc575_boot_etalon`.

### 2.7 djMEMC + IOSB — Centris 650 (Centris 610, Quadra 610/650/800)

`CentrisMemory` / `CentrisCpu`. The two-ASIC I/O generation (MAME
`macquadra800.cpp` + `djmemc.cpp` + `iosb.cpp`), recombining Q605 parts:
DAFB video, 53C96 TurboSCSI, SWIM2, IOSB ASC, Quadra pseudo-VIA2 — **plus**
a discrete 343-0042 `Rtc` and the PIC1654S ADB transceiver (`AdbVia`). No
reset-holding MCU, so the CPU runs from power-on.

The model is strapped in **VIA1 port A**, and the `$5FFFxxxx` longword is
the fixed IOSB `$A55A2BAD` for all of them:

| Machine | PA | CPU |
|---|---|---|
| Centris 610 | `$40` | 68LC040 @ 20 MHz |
| Centris 650 | `$46` | 68LC040 @ 25 MHz |
| Quadra 610 | `$44` | 68040 @ 25 MHz |
| Quadra 650 | `$52` | 68040 @ 33.33 MHz |
| Quadra 800 | `$12` | 68040 @ 33.33 MHz (SONIC + NuBus on the real board — see below) |

(Clocks are `CentrisMemory.h:64-67`, straps `:69-75`, the runner table
`PlatformDafb.cpp:409-460`. The Q650 and Q800 share one constant — the "33 MHz"
on the Q800's GUI label is a rounding, not a second rate.)

`POM68K_CENTRIS_FPU` / `_BAREFPU` pick the FPU; `POM68K_CENTRIS_MODEL`
(or the legacy `POM68K_CENTRIS610`) picks the strap. SONIC and NuBus stay
unmapped, but the Ethernet address ROM at `$50008000` is modelled on
**every** model of the board (six MAC bytes at +0..5, the inverted XOR at
+7 — the ROM's SONIC presence probe), not only the Quadra 800.

**The one map delta that matters:** djMEMC maps a **2 MB** VRAM window
(`$F9000000-$F91FFFFF`) where MEMCjr mapped 1 MB — the 1 MB of VRAM must be
*mirrored* across it, or the ROM's VRAM sizer bus-errors at `$F91FFFFC` and
drops into the ROM serial monitor. (Related decode trap: decode the
framebuffer at the PixMap `rowBytes`, not the DAFB stride.)

Gates: `centris610/650_boot_etalon`, `quadra610/650_boot_etalon`,
`quadra800_boot_etalon`, `lc575_boot_etalon` (the `$A55A222E` identity on
the Q605 board).

### 2.8 Discrete 040 + DAFB — Quadra 700 / 900 / 950

`Q700Memory` / `Q700Cpu`. The **first** Quadra, and the machine that shows
the family seam: a full 68040 @ 25 MHz (50 MHz XTAL / 2) whose front end is
the **Mac II's** (VIA1 + a *real* VIA2 6522, discrete 343-0042 RTC,
PIC1654S ADB transceiver on firmware LLE) and whose back end is the
**Quadra's** (DAFB, 53C96, SWIM1, EASC, SCC, SONIC), at the `$5000xxxx`
layout the Centris/Q800 share. ROM `$420DBFF3`; VIA1 PA reads `$C1`
(diagnostic disabled — the IIci lesson); 2 MB VRAM; no machine-ID longword.

- **SCSI hangs off DAFB, not IOSB.** DAFB register `$24` latches four
  wait-state selections (`src/mame/apple/dafb.cpp:480-530`) and reads back the **live DRQ
  in bit 9**; registers at `+$0F000`, pseudo-DMA at `+$0F100` with the
  bit-18 waitstated alias. This is the cell `docs/LLE_VS_HLE.md` §3 had
  parked as "only matters for a future Q700/Q950-class profile".
- **VIA2 is a real 6522** with the Mac II interrupt fan-in: slot/DAFB IRQs
  on CA1 + port A (active low, DAFB = slot `$F` → bit 6), ASC on CB1, SCSI
  on CB2, SONIC on PA0.
- *Simplification*: the 60.15 Hz tick is generated directly into VIA1 CA1;
  real hardware routes VIA2's T1 out of PB7 into VIA1 CA1
  (`via2_out_b`, "chain 60.15 Hz to VIA1").
- Gate: `q700_boot_etalon` (Mac OS 8.1, 640×480 DAFB); the same binary takes
  `<q700|q900|q950>` and backs the two tower gates below.

**The "Eclipse" towers — Quadra 900 and 950** (`Model {Spike, Q900, Q950}`,
`eclipse()` is the one predicate the code branches on; full blueprint and
bring-up history in `docs/IOP_BRINGUP.md` § M7). Same board, with the **Mac
IIfx's front end** grafted on:

- The SCC and SWIM decodes are replaced by two **Apple PIC IOP** host
  windows — the SCC's over `+$0C000-$0DFFF`, the SWIM's over the whole
  `+$1E000-$1FFFF` decode (each takes the entire span the device it replaces
  had), register offset `(addr >> 1) & $1F` on **both** byte lanes. Each IOP runs a 65C02 on firmware the host ROM uploads at
  boot — there is no dump.
- **ADB is bit-banged by the SWIM IOP's firmware** through its GPIO onto
  `AdbLine`, exactly as on the IIfx — measured, not assumed: through the
  Egret nothing arrives, through the IOP the cursor moves, the click lands
  and the KeyMap bit sets (`q900_input_etalon`, 2026-08-14). MAME wires the device
  line to both, and `gpout0` — the driving end — belongs to the IOP.
- The **Egret** on VIA1 CB1/CB2 replaces the discrete RTC and owns clock,
  PRAM, power and the reset line: it holds the 68040 until its own PC3 edge
  releases it, and a firmware `RESET_SYSTEM` re-arms the overlay through
  `Q700Cpu::runCycles`. Its `341S0851` firmware has run on POM68K's own
  68HC05 since 2026-08-14 (`CudaLle`, `Flavor::Egret`);
  `POM68K_EGRET_LLE=0` falls back to the command-level model, loudly.
  A **second 53C96** bus sits at `+$0F400` (registers) / `+$0F500`
  (pseudo-DMA), its wait states latched by DAFB register `$28`.
- VIA1 PA reads `$D1` (Q900) / `$91` (Q950) — the identity nibble `$D0`/`$90`
  OR the diagnostic-disabled PA0, exactly as the Spike's `$C1`; the Q950 runs at
  **33.333 MHz** on its own `$3DC27823` ROM, the Q900 shares the Quadra
  700's `$420DBFF3` (so `POM68K_Q700_MODEL` is the only thing that tells
  those two apart).
- **The rule that cost a day**: a Quadra 700 quirk is not automatically an
  Eclipse quirk. The Spike's SWIM1 hangs off the odd byte lane, so `read16`
  and `write16` truncate a word there — on the towers that same window is an
  IOP host window answering on both lanes, and applying the Spike rule made
  the ROM write over the IOP's stack. Both directions now carry
  `!eclipse()`. Four M7 bugs were this same shape; `docs/IOP_BRINGUP.md`
  § 5b lists them.
- Gates: `q900_boot_etalon` (640×480×1), `q950_boot_etalon` (640×480×8),
  Eclipse save states in `savestate_040_test` (`Q900Rig` — the only rig that
  reaches the `eclipse()` tail of `Q700Memory::visit`).

### 2.9 F108 + PrimeTime II + Valkyrie — Quadra 630 (LC 580)

`Q630Memory` / `Q630Cpu` / `Valkyrie`. "Show and Tell": the **last 68k
desktop board**, the Quadra 605 cost-reduced twice over — DAFB replaced by
the fixed-mode **Valkyrie** framebuffer, the SCSI hard disk by an **ATA/IDE**
port wedged into the chipset, MEMCjr by the **F108** memory controller
(ROM/RAM switch + ATA + SCC + a "just like a 53C96" SCSI cell). The I/O
block is otherwise the Q605's PrimeTime, so the machine is `Q605Memory`
with the video cell swapped — the VASP recombination pattern again.
68040 @ 33 MHz, Cuda 341S0060 replacing Egret+RTC (VIA1 PB3=TREQ,
PB4=BYTEACK, PB5=TIP, CB1/CB2 = clock/data). Machine ID at `$5FFFFFFC`:
Quadra 630 `$A55A2252`, LC/Performa 580 `$A55A225A` (`POM68K_Q630_ID`).

**The ATA port serves `AtaDisk`** (`+$1A000` cs0/cs1); without an attached
image it reports an empty bus. `+$1A100` is the PrimeTime II special
interrupt status (VBL/ATA). Anything else in I/O space bus-errors — the
ROM's address-map probe relies on it, the same discipline as the LC II V8.

**Valkyrie** (`Valkyrie.h`, MAME `valkyrie.cpp`) has **no CRTC to program**:
just a *video timing number* selecting one of a handful of hardwired modes
(`$00`, bit 7 = blank), a depth register (`$04`: 0=1, 1=2, 2=4, 3=8,
4=16 bpp), a 3-byte RAMDAC at `$50F24000` (payload in the **top** byte of
each longword) and 1 MB of VRAM whose frame buffer starts at **+$1000**.
Row stride is `strideForMode << depthIndex` (`valkyrie.cpp:154`). The pixel
clock is programmed over I2C by the Cuda (Valkyrie is slave `$28`), and
**that bus is modelled since 2026-08-02**: `CudaLle` decodes the i2c_hle
framing and hands `Valkyrie::i2cWrite(reg, value)` the M/N/P divisors of a
3.9864 MHz reference — `pixelClock = 3986400 × 2^P × N / M`. Register 0 is
written and ignored, as in MAME. A traced Q630 boot programs N=27, M=14,
P=2 → **30.752 MHz**, not the 31.3344 MHz reset value; the clock is what
paces `Valkyrie::tick`, so it sets the VBL cadence the guest sees. The
header states it plainly now (`Valkyrie.h:20-24`, `i2cWrite` at `:67-72`).

Gates: `q630_boot_etalon`, `lc580_boot_etalon` (640×480×8 Finder),
`valkyrie_i2c_test` (the clock-generator arithmetic and its cadence effect).

### 2.10 OSS + two Apple PIC IOPs — Mac IIfx

`IIfxMemory` + `IIfxCpu` (Moira 68030 @ **40 MHz**, functional). Blueprint
and milestone history: `docs/IOP_BRINGUP.md`. What makes this board unlike
every other one in the tree: **three processors**, and the other two run
firmware the host uploads at boot.

- **No VIA2.** The **OSS** (`$5001A000`) replaces it: a flat `$400`-byte
  register file where `regs[0..15]` hold each input's requested IPL and
  `regs[$202]/[$203]` are the pending flags; the highest pending priority
  is driven into the CPU. Inputs: 0-5 = NuBus slots 9-E, 6 = SWIM IOP,
  7 = SCC IOP, 8 = ASC, 9 = SCSIDMA, 10 = the 60.15 Hz tick (also pulses
  VIA1 CA1; acked by writing OSS `$207`), 11 = VIA1.
- **No built-in video.** The IIfx boots on a NuBus card — `TobyVideo` on
  slot 9, the same port the Mac II uses ([§2.2](#22-glue--nubus--mac-ii-iix-iicx-se30)).
- **Two Apple PIC IOPs** (`ApplePic`, one per SCC and SWIM), each an
  `R65c02` at C15M/8 with 32 KB of RAM, a timer, two DMA channels and a
  host mailbox window. **There is no IOP ROM**: the internal map is all
  RAM + registers, so the system ROM downloads the firmware through the
  shared-RAM window and then releases `/RSTPIC` — the Duo BORG pattern.
  `iifx_post_etalon` proves the upload is the real firmware: the 64 bytes
  at each PIC's reset-vector target must appear verbatim somewhere in the
  system ROM (observed SCC vector `$040E` at ROM+`$5F471`, SWIM vector
  `$5000` at ROM+`$5A7EE`).
- **ADB is bit-banged by the SWIM IOP.** Its GPIO pair drives the wire
  (gpout0 **inverted** on the board) and `AdbLine`'s LLE keyboard+mouse
  answer — no HLE anywhere on that path, unlike every MCU-based family.
- **SCSIDMA** (`$50008000`): an NCR 53C80 cell plus Apple handshake logic
  over `Ncr5380`. **`$00-$03` is both the handshake data port and 5380
  reg 0** — with no DRQ active it must fall through to the register
  (`scsidma.cpp:262-310`); swallowing it means selection never puts the
  target ID on the bus. True DMA + the restartable handshake stall are
  A/UX-only and deliberately absent.
- **The FMC probe**: `$50024000-$50027FFF` must **bus error** — that is
  how the ROM recognises the board (`maciifx.cpp:204`).
- **Clocks**: the CPU is 40 MHz, every peripheral is on C15M (15.6672 MHz)
  or C15M/20 for the VIA; `tick()` converts with integer accumulators and
  carries the remainder ([§1.2](#12-family-wide-invariants)).
- **System ceiling**: the ROM is 32-bit dirty, so 7.6 is the practical
  top (8.x needs a 32-bit-clean ROM).

Gates: `r65c02_test`, `applepic_test`, `iifx_post_etalon`,
`iifx_boot_etalon` (Finder on 7.6), `iifx_input_etalon` (mouse repaint +
KeyMap through the IOP firmware), save states in `savestate_030_test`.

### 2.11 MSC + PG&E Power Manager — PowerBook Duo 230, 210, 250

`MscMemory` / `MscCpu` / `PgePmu` / `M68hc05Pge`. The only laptops: the Duo
230 (the 37th profile, `SnapMachine::Duo230`), a 68030 @ **33 MHz**
(`kCpuHz230`), and since 2026-10-14 the Duo 210 (25 MHz, `kCpuHz210`,
`SnapMachine::Duo210`) and Duo 250 (33 MHz, `SnapMachine::Duo250`). The three
share the board and the `ECFA989B` ROM; `mscBoardIdentity()` in
`BoardIdentity.h` maps the catalogue profile to the clock and CPU ID that
`runDuo` (`PlatformDuo.cpp`) and the gates construct `MscMemory` with, and
the typed `--machine-profile=duo210|duo250` is the selector (no environment
spelling). The 250's active-matrix panel is invisible to the ROM (MAME gives
every GSC Duo panel id 6). MAME enables an FPU on its 250; POM68K does not —
Apple's ROM lists all three among the optional-FPU machines (the FPU lives
in the Duo Dock, `USTNonCritTsts.a:3681-3683`), and those three profiles keep none.
Blueprint
and the remaining milestones: `docs/DUO_BRINGUP.md`. The map is
`MscMemory.h:180-210` — the LC-family `$50Fxxxxx` shape with three deltas: a
**GSC** LCD controller (regs `$50F20000`, 128 KB VRAM at `$60000000`),
`$50FA0000` power_cycle_w, and no floppy at all (the Duo Dock carries it).
Box IDs at `$5FFFFFFC`: Duo 210 `$A55A1004`, **230 `$A55A1005`**, 250
`$A55A1006` — decoded by the ROM into BoxFlag 23 / 26 / 32
(`boxPowerBookDuo210/230/250`, mac-rom `InternalOnlyEqu.a:1043-1052`).

The Duo 270c (`Duo270c`, id 44) uses its own `0024D346` ROM, a
68882 and CPU ID `$A55A1002` (BoxFlag 71, Gestalt 77). `CscVideo.h`
implements its CSC registers at `$50F20000-$50F2007F`, palette RGB
ports, 1/2/4/8bpp and RGB555, a 640×480 panel (400-line modes centered),
and 2 MB mirrored VRAM within `$60000000-$60FFFFFF`, following MAME's
`csc.cpp`. VBL is latched/acknowledged through CSC status `$14` before
reaching the MSC pseudo-VIA. The GUI publishes the panel's actual height.
The 270c and 280/280c append CSC to their save-state payload; the GSC
profiles retain their byte layout. `msc_parity_test` covers the bus,
pixels, VBL and machine-state round trip; `duo270c_boot_etalon` and its
agent variant exercise the real ROM and System 7.5.5.

The Duo 280/280c (`Duo280` / `Duo280c`, ids 45/46) share ROM
`015621D7` and board ID `$A55A1000`, with a 33 MHz **68LC040 and no FPU**.
CSC panel ID 4 selects 640×400 grayscale (280); ID 0 selects 640×480
color (280c). Their BoxFlags are 96/97 (Gestalt 102/103). MSC routes
SCSI /BERR into the 040 format-7 frame and the wrapper selects the 040
MMU/JIT family. The ROM writes the power-cycle command `$5A` as a BYTE
at `$50FA0000`; it must immediately request a wake reset, otherwise the
Finder remains drawn while guest time and input stop. The boot gates also
check guest KeyMap/Mouse, clock progress and an exact save-state restore;
agent gates exercise Disques and hot-attached storage on both panels.

The PowerBook 150 (`Pb150`, id 47) reuses MSC/PG&E with a bare 33 MHz
68030, ROM `FDA22562`, board ID `$A55A1001` (ROM ProductInfo +$44),
BoxFlag 109 / Gestalt 115. GSC panel 4 selects 640×480 at 1/2 bpp.
`MscPb150Devices.h` wires ATA at `$50F1A000` (four-byte task-file stride,
16-bit data in natural sector-byte order), and SWIM/SuperDrive at
`$50F16000`; the devices and pending PIO latch are serialized only for
this profile. Existing Duo payloads retain their layout. The GUI attaches its startup image to IDE, adds the floppy row and accepts
`POM68K_FLOPPY` / `POM68K_IDE`. `AtaDiskIo` installs Disques onto ATA;
an IDE-only session has a non-storage POM68K processor endpoint at SCSI
ID 0 for the existing agent mailbox, displaced by any real SCSI target 0.
The IDE boot gate has no SCSI boot disk: the ROM's `.ATDrvr` reads the
reference HFS volume directly. Source: Apple's
[PowerBook 150 Developer Note](https://www.macdat.net/files/pdf/apple/developer_notes/powerbook_150.pdf),
pp. 1-2, 1-4 and 3-3; the machine is not executable in MAME.

What makes it a platform rather than a variant: **there is no Egret or
Cuda**. Power, clock, PRAM, the matrix keyboard, the trackball and the
1-Wire battery ID all live behind the **PG&E**, an Apple semi-custom 68HC05
with 512 B of boot mask ROM, 960 B of internal RAM and **32 KB of SRAM that
receives the main firmware, uploaded by the system ROM over SPI at every
boot** (the IIfx IOP pattern, one processor further down). The PMU boots
first and **holds the 68030 in reset** while its port E bit 2 is LOW; the
**rising** edge is the release, and it also re-arms the ROM overlay and
restarts the CPU from the reset vector (`PgePmu.h:66`, `:77-81`, MAME `msc.cpp:151`
for the hold). So without `roms/pge/pge_boot.bin` there is no release and
the ROM stalls loudly at its first PMU exchange. The wire is VIA1's shifter
(SCK→CB1, MOSI→CB2, MISO→SR bit 7) with `/PMU_ACK` on pseudo-VIA2 port B
bit 1 and `/PMU_REQ` — the host's half — on bit 2 (`MscMemory.cpp:50-54`).

- **PRAM is the PMU's own RAM + SRAM**, not an RTC and not an XPRAM —
  persisted byte for byte in MAME's layout, including the `$91` power-flag
  scrub on load (`MscMemory.cpp`). It is the one platform where the battery
  file is not a `Rtc`/MCU XPRAM dump.
- **Screen is fixed 640×400 grayscale** (`MscMemory::decodeScreen`) on the GSC models, depth
  from GSC register 4 bits 0-1: 0 → 1 bpp, 1 → 2 bpp, 2 → 4 bpp; pen *p* of
  16 renders as the P2/P5 gray `((15-p)<<4) | $F`.
- **Input is the PMU's own hardware**, not its ADB modem cell: the matrix
  scanner since 2026-08-13 (rows on port C, columns on port A + port B bits
  0-2, modifiers on port B bits 3-7, all active low) and the **trackball
  quadrature counters** since 2026-08-14 (`$14` TBCS / `$15` X / `$16` Y).
  The ADB cell is what an *external* Duo keyboard/mouse would use, and
  nothing arrives there today — the guest's own Mouse global never moved on
  that route, so the A/B lever was retired. **The counters are
  latched, not drained on read**: one frame's motion moves into the registers
  at 60 Hz (`PgePmu::tbLatch`, MAME's `vbl_w` cadence) and holds there for
  the whole frame, because the firmware reads a register more than once per
  sample and a live drain turns that into a race — measured, two directions
  out of four silently stopped working. Sleep/wake — the path no other
  machine can test — is gated by `duo230_sleep_etalon`: the lid (port F
  bit 3) runs the System's own sleep, a key wakes it through the ROM's
  `WakeVector` (`docs/DUO_BRINGUP.md` milestone 6).
- **A machine reset must scrub the PG&E's `$91` power flag** (`PgePmu::reset`).
  The MCU restarts from its mask ROM with its RAM intact, and `$91` is what
  the ROM branches on at `$FE28`: left at the last session's `$62` it takes
  the RESUME path, STOPs at `$FE0D` waiting for a wake event, and never
  releases the 68030 — which is why the persist leg's reboot used to fail
  with zero SCSI commands behind it. Same rule `loadPram` already followed,
  same reason (`src/devices/cpu/m6805/m68hc05pge.cpp:959`).
- The PG&E core is a **separate interpreter clone** of `M68hc05`, not a
  subclass: same M6805 opcodes, but different address width (16 vs 13 bits),
  stack window, vector table, memory map and every peripheral — and the E1's
  Cuda/Egret transport is phase-fragile enough that unifying them needs both
  sides green first (`M68hc05Pge.h:18-24`).
- Gates: `duo230_boot_etalon` (Finder on System 7.5.5, and the
  `etalon-core` representative for this platform), `duo210_boot_etalon` and
  `duo250_boot_etalon` (the same binary under `POM68K_DUO_MODEL`: Finder plus
  the model's own BoxFlag), `msc_parity_test`
  (MAME-parity unit gate, asset-free — SOUND_BUSY bit, the port E reset
  edge, port H's `$00` latch, the RTC seed, PRAM round trip, and two
  deliberate parity deltas pinned so a diff cannot flip them), save states
  in `savestate_030_test` (with the three profile ids kept apart). `duo_trace` is the diagnostic runner
  (`EXCLUDE_FROM_ALL`, its own `DUO_*` knobs — [§5](#5-environment-knobs--the-complete-list)).

---

`Pb030Memory`/`Pb030Cpu` compose the Jaws, Niagra and Pangola PowerBooks
with `Pb030Pmu` (`M740` + `M50753`), GUI and public session identities.
Map, provenance, tests and remaining limits:
[PB030_BRINGUP.md](docs/PB030_BRINGUP.md).

`PortableMemory`/`PortableCpu` compose the Macintosh Portable/PB100 68000
board with `PortablePmu`: real-ROM System 7.1 Finder, PMU input, dedicated
LCD VRAM, GUI, battery files and public sessions (ids 57/58):
[PORTABLE_BRINGUP.md](docs/PORTABLE_BRINGUP.md).

### 2.12 Adding a platform — the check-list, derived rather than remembered

Written 2026-08-27 for the sixth item of the 2026-08-26 review, which measured
the cost of a new family as "considerable cross-cutting knowledge". The cost is
real; what was missing is that it was never *enumerated*. This list is derived
from what the last platform actually touched — the PowerBook Duo, `5c6e3f6`
(the board) then `b407929` (the profile) — re-expressed in today's structure,
and every line was checked against the tree by grepping for `Duo230`.

**The board** — new code, one concern per file:

1. `src/<Family>Memory.{h,cpp}`: the address map, the I/O decode, `cpuHz`, the
   PRAM store (`loadPram`/`savePram` — all thirteen have one, but the *store*
   differs: discrete RTC, Egret/Cuda XPRAM, or the PMU's own RAM).
2. `src/<Family>Cpu.{h,cpp}`: the CPU wrapper — bus seam, interrupts, the JIT
   engine, `sync()`/`catchUp()` discipline.
3. Any genuinely new part (`M68hc05Pge.*` + `PgePmu.*` were the Duo's).

**The profile** — one row and one tag each, and `docs_test` compares several of
them with the code:

4. `src/MachineCatalog.h`: one `kMachineProfiles` row (label, slug, runner kind,
   platform/CPU family, `SnapMachine` id, ROM path and checksum) **and** the
   `SnapMachine` enumerator itself.
5. `src/MachineFactory.cpp`: the ROM-checksum branch that selects it.
6. `src/SaveStateMachines.{h,cpp}`: a `save`/`load` pair for the new memory+CPU.
7. `src/Platform<Family>.cpp` and `src/GuiRunner<Family>.h`: typed construction
   and the render loop — or, if it is a sibling of an existing board, one more
   descriptor row in the family's existing runner spec.

**The proof** — a platform without gates is a claim, not coverage:

8. `tests/<slug>_boot_etalon.cpp` + its registration in
   `cmake/Pom68kMachineGates.cmake`.
9. `cmake/Pom68kGatePolicy.cmake`: add the slug to `POM68K_ETALON_CORE` if it is
   a new *platform* (one profile per platform, enforced at configure time), and
   **check the `m030`/`m040` label regexes** — they match name fragments, and a
   name they do not match drops the gate out of its family tier silently
   (that is the 2026-08-12 `quadra_event_scheduler` bug).
10. A beyond-boot pair (`*_soak_etalon` / `*_persist_etalon`) through
    `tests/BeyondBoot.h`. Boot proves the machine starts; the pair proves it
    keeps running and writes.
11. `assets.lock` and `src/RomCatalog.h`: the ROM identity with this
    profile's slug, in both — `tools/verify_assets.py` requires every
    catalogue profile among the `machine-rom` rows, the catalogue's
    `static_assert` requires one default machine ROM per profile (the
    required row under the identity `kMachineProfiles` names), and `rom_catalog_test` requires the two files to agree row for
    row. Any new firmware or declaration ROM the board opens gets a row in
    both too.

**The record**: `CLAUDE.md`'s machine table and profile count (compiled and
compared by `docs_test`), `DEV.md` § 2.x, a `docs/*_BRINGUP.md` if the board
needed research, and a dated `CHANGELOG.md` entry.

**Three traps this list exists to stop repeating**, each paid for once:

- **the ROM filename**: a gate that names a ROM under a spelling no archive uses
  SKIPs, exits 0 and counts green — the Quadra 630 (2026-08-06) and the Mac II
  beyond pair (2026-08-27). Use the same lookup its sibling gates use, and check
  with `tools/gate_execution_census.py` that the gate actually RAN.
- **the declaration ROM**: a NuBus board on the synthetic decl ROM boots System
  6 and, since 2026-09-15, System 7.0 too — the synthetic sResource declared a
  frame buffer at offset 0 with 80 bytes per row where the card serves `$20`
  and 128, which System 6 never asked and System 7 did. System 7.5.5 needs
  the real 342-0008-a: it parks a slot VBL task the fallback never releases,
  and the fallback is not firmware to invent (TODO § Fidélité). `declrom_dump`
  (dev tool) lists any declaration ROM's sResources beside the synthetic one.
- **the volume**: read `drVolAtrb` bit 8 on the image before theorising about
  the code. Every gate prints it.

---

## 3. Devices shared across platforms

### 3.1 Storage: IWM-compatible mode + Sony 400/800K GCR

`Iwm.h/.cpp` + `SonyDrive.h/.cpp` (M5, research-pinned + trace-verified).
The Plus, original SE and original Mac II are the three shipped 800K-only
profiles. All other floppy-equipped profiles retain this personality for
400/800K GCR media inside a SWIM; the Duo 230 has no floppy mechanism.
Drive B (external) is wired where MAME connects a second mechanism by
default — the seven compacts and the II FDHD, IIx, IIcx and SE/30 — and left
unwired
(`nullptr` at the controller, `externalFloppyPort()` false, no GUI row)
everywhere else, MAME's `add_35_nc`: the LC family has no external floppy
port at all (CHANGELOG 2026-10-02 (late night)). IWM line SELECT and SWIM
soft-select choose between the two mechanisms where both exist;
`storage_profile_test` strobes STEP through every board implementation —
drive B reached on those eleven profiles, reaching nothing on the rest — and holds each
board to the catalogue's `externalFloppy`. `external_floppy_boot_etalon`
boots the Plus ROM with drive A empty and the synthetic 800K boot disk
present only in drive B.
The SE, SE FDHD and Classic boards also wire VIA1 PA4 as an
internal-connector select behind ENABLE1 (and the ISM drive-1 enable): their
ROMs' DiskSelect set PA4 for physical slot 1 and clear it for slot 2, slot 3
being ENABLE2. `drive_` answers PA4 low. A mechanism on PA4 high exists only
when `CoreStorageConfig::secondInternalFloppy` fits it (the dual-floppy SE /
SE FDHD); otherwise, as on the single-floppy SE and the Classic, PA4 high
selects nothing. The ROM numbers a fitted PA4-high mechanism drive 1 and
tries it first at boot; alone, the PA4-low mechanism becomes drive 1.
Before PA4 was wired both slots reached `drive_`, and the Finder mounted the
boot floppy twice. `se_drive_select_test` covers the line, empty connector,
unwired boards and snapshots (format v27); `se_three_drive_etalon`,
`sefdhd_three_drive_etalon`, `se_single_floppy_pa4_etalon` and
`classic_pa4_drive_etalon` check the guest's drive and volume queues.
Full spec tables in the M5 research report (MAME `iwm.cpp` / `floppy.cpp` /
`flopimg.cpp` / `ap_dsk35.cpp`, pce, Snow — cross-verified). What the
implementation actually depends on, several found the hard way with
`sony_trace`:

- **8 state lines** at `$DFE1FF + reg*$200`, reg = A9-A12: CA0-CA2/LSTRB,
  ENABLE, SELECT, Q6, Q7. **Any** access — read *or* write — toggles the
  line: the ROM strobes EJECT with a `tst.b $DFEFFF` READ.
- **(Q7,Q6) select** data/status/handshake/mode; the ROM reads data through
  the q6L/q7L addresses (each read also clears that line). Mode = `$1F`.
- **Data register**: nibble MSB-set when ready; it clears **~14 IWM clocks
  AFTER a read**, not immediately — the ROM does `tst.b` (poll) then
  `move.b` (capture) and both must see the same nibble. Modelled with a
  14-cycle countdown re-armed only on the first read. The flip side: a
  poll landing back inside the hold after a CONSUME re-reads the SAME
  nibble (silicon does too — MAME `iwm.cpp:284`), and Apple's denibble
  inner path is hand-timed to JUST clear the window at real speed — which
  is why the 030 i-cache boost must freeze to 1 while the motor runs (the
  floppy boost gate, `Cpu030::pollBoostGate`; CHANGELOG 2026-08-05
  (eighth)/(ninth)).
- **TACH (sense 7) must be time-based** (spin counter × zone RPM
  394/429/472/525/590, 120 edges/rev): the ROM measures spindle speed by
  timing tach edges against VIA T2 *before* reading data. A
  position-derived tach freezes when the IWM is not streaming, and the ROM
  ejects the disk.
- **Sense/command tables** per the MFD-51W (sense F "new interface" = 1,
  SIDES = 1, STEP completes instantly — matches MAME). Commands: CA2 =
  value, (CA1,CA0,SEL) = address, LSTRB rising edge. **READY is not
  `!motorOn`** since 2026-08-14: `SonyDrive::driveReady()` spends a
  two-index spin-up counter (MAME `floppy.cpp:825`, `:888-891`), so it
  arrives up to two revolutions after the motor command — and less than two
  when the spindle restarts mid-revolution, because the counter follows
  pulses, not elapsed time.
- **GCR read is a CELL engine** since 2026-08-14 (flux plan step 6): MAME's
  `src/devices/machine/iwm.cpp:398-455` window state machine over `SonyDrive`'s flux store,
  re-centring on every transition, framing a byte on the shifter's MSB.
  It replaced a fixed one-nibble-per-128-CPU-cycles cadence, and the
  cadence is no longer uniform — a data nibble costs eight cell times, a
  10-cell self-sync group ten, which is how the format keeps a real IWM in
  step. Reads now also start at the head's true rotational position, and
  the track's gap4 is written self-sync rather than dead cells (a cell
  engine has nothing to re-centre on across a transition-free arc).
  Interleave is 2:1; MAME's `build_mac_track_gcr` rolling checksum is
  ported verbatim and cross-validated against pce's independent
  formulation (200 random sectors, identical output). Gate
  `iwm_read_test`. The read frame runs in time from the angle it was
  parked at, so it re-parks whenever either revolution length changes
  under it (a zone seek, a PWM speed adoption on the 400K spindle): writes
  start at `fluxAngleTicks()`, and a reader left on the old frame finds a
  header where the write does not land (`mac128k_mfs_etalon`, 2026-10-09).
- **Boot blocks**: the ROM validates bbID 'LK' AND the bbVersion word at
  +6 (`$4418`), then jumps to bbEntry at +2 (a `BRA.W` in real blocks).
  Code placed directly at +2 is rejected by the version check → eject.
- Debug tooling: `sony_trace` (instruction-level driver trace with
  idle-loop filtering), `lcii_sony_trace` (the V8/030 sibling: Prime/
  Control journal off the unit table, `_MountVol` at trap level, per-PC
  loss/duplicate attribution — the tool that located the boost-vs-hold
  mechanism, CHANGELOG 2026-08-05 (eighth)), IWM per-reg/sense counters,
  consumed-nibble ring.
- Gates: `gcr_test`, `iwm_read_test`, `iwm_write_test`,
  `floppy_persist_test`, `floppy_sound_test`, `storage_profile_test`.

### 3.2 Storage: SWIM1 and the SWIM2 cell engine

- **`Swim1`** — IWM + ISM modes, 1.44 MB MFM. Used by the SE FDHD, Classic,
  II FDHD, IIx, IIcx and SE/30, by V8, RBV, VASP, the IIfx (behind its SWIM IOP) and
  the discrete-040 board (direct on the Quadra 700, behind the SWIM IOP on
  the Eclipse towers). The same wrapper is configured IWM-only on Plus, SE
  and Mac II so the 1-0-1-1 ISM switch and HD mechanism remain absent. Gates
  `swim1_test`, `storage_profile_test`. `Swim2` covers Sonora, Q605, Centris and Q630, plus the V8's
  `spiceClass()` boards; the Duo has no internal drive at all.
- **`Swim2`** (2026-07-23, `docs/LLE_VS_HLE.md` step 13) runs MAME
  `swim2.cpp`'s **bit engines**: the MFM sync-hunting shifter with serial
  CRC-CCITT (`$CDB4` seed, `M_CRC0` on handshake bit 1), the GCR high-bit
  framer, and the TSS write serializer in half-cycles. `SonyDrive` stores
  each track as **flux** — transition times, one revolution (§ 1.3 flux
  plan step 5, 2026-08-14) — with the discrete cell ring derived from it
  through a `FluxPll`; ACTION start lands the head at the spin-counter
  angle, i.e. **real rotational latency** (`setSpinClockHz` declares the
  spin tick unit — Q605 25 MHz). Writes hand `commitFlux()` their TSS
  half-cycle times directly, so a controller writing at its own rate — the
  SWIM2 `setup` bit 3 doubling, the SWIM1 ISM's P_TIME0/1 — writes that
  rate onto the disk; the write-back decode is clocked by that same
  controller, and **only CRC-valid sectors commit**. A commit no longer
  re-lays the track canonically, and a failed one no longer heals itself.
  `SonyDriveMedia.cpp` owns insertion/atomic persistence; untouched sector
  tracks are synthesized lazily, while modified and native tracks survive
  seeks, side/mode changes and reset. Native MOOF tracks have no sector shadow.
  `IwmWrite.cpp` serializes individual cells on both sector and native media,
  following MAME 0.285's LOAD/MIDDLE/END states: seven chip clocks to load,
  a transition at each cell midpoint, and two half-windows per written bit.
  Write exit retains partial bytes; async starvation stops at its load deadline.
  Synchronous data writes replace the live shifter. Motor-off transfers do not
  alter the medium. Chip and tick clocks remain separate for the Mac SE.
  `iwm_write_test` and `moof_image_test` cover exact edges and mid-byte restore. `FloppyReadNoise.h` models
  read-amplifier noise after 16 us without a physical transition, at the shared
  SonyDrive read-channel boundary (IWM/SWIM1/SWIM2). A deterministic hash of
  track, face, gap start and time slot supplies an approximate 50%/4 us pulse
  distribution, following MAME 0.285 rather than a measured Sony response.
  Noise never enters the medium, sector decoder or export. No mutable random
  generator is introduced; the v26 drive/controller clocks resume
  the same stream. `moof_image_test` checks real IWM framing and fresh restore.
  `interp_plus_oids_moof_etalon` runs the original
  mixed bit/flux Oids v1.4 capture on a Plus booted from `Disk605.moof`.
  They require the user-provided `disks35/ref/Oids v1.4.moof` (or its legacy
  root twin), pin its SHA-256, launch through Finder input, load a galaxy and
  compare thrust against an equal-time neutral branch. A fresh machine must
  reproduce the controlled branch's displayed pixels and complete v26 state.
  `POM68K_OIDS_DUMP=<prefix>` emits per-phase PGM screenshots; the frame clock
  and raster decoder are the production ones. This is a capture-specific
  application gate, not an independent proof of a particular protection check.
  Gates: `swim2_test`, `swim2_media_test`, `q605_floppy_boot_etalon`.

### 3.3 SCSI: NCR 5380

`Ncr5380.h/.cpp` + `ScsiDisk.h/.cpp` (M7, research-pinned + ROM-verified).
Boots System 6 from a raw Apple SCSI image (`hdv/*.vhd`, 512-byte blocks,
'ER' DDM at block 0, 'PM' partition map, Apple_Driver43 + Apple_HFS).

- **Controller**: register-write-driven phase engine at `$580000`,
  reg = A4-A6, A0 = byte lane, A9 = pseudo-DMA/DACK. Polled — no CPU
  interrupt on the Plus. Selection **without arbitration** (the Plus way):
  it triggers on ICR SEL asserted + BSY released with the target-ID bit on
  ODR, independent of the Mode ARBITRATE bit. Phases
  COMMAND→DATA(IN/OUT)→STATUS→MSG IN with REQ/ACK per byte; pseudo-DMA
  auto-handshakes one byte per A9 access. Seven target slots by ID
  (`targets_[7]`, ID 7 = the initiator, never used): the boot volume at 0,
  additional typed media at 1-6, a CD bay wherever the machine puts it. The
  compact runner exposes the same seven-target topology and live CD bay as
  the later desktop families. Bit
  layouts from MAME `ncr5380.cpp`; sequence from pce `macplus/scsi.c` and a
  bit-exact ROM disassembly (`SCSI_DO_SELECT`).
- **Target** (`ScsiDisk`, one implementation of `ScsiTarget` —
  [§3.3bis](#33bis-what-else-can-live-on-the-bus-scsitarget--daynaport)):
  SCSI-1 direct-access — TEST UNIT READY, REQUEST SENSE, INQUIRY (byte 0 =
  `$00`, direct-access, is all the ROM keys on), READ CAPACITY, READ(6/10),
  **WRITE(6/10)**, MODE SENSE. Also CD-ROM (`Kind::Cdrom`,
  `POM68K_CD_TRACE`).
- **The guest-side half of the target, added 2026-08-07.** Everything above
  is what the *ROM* needs to read a volume, and it is all the boot etalons
  can prove. Nothing running INSIDE the guest could work on a disk: MODE
  SENSE answered a bare header with no pages at all, so HD SC Setup, Drive
  Setup, Silverlining and FWB each refused the drive — which is why the tree
  grew a host-side `tools/wrap_hfs.py` + DDM-template façade instead. Now:
  - **mode pages** 1 (error recovery), 2 (disconnect/reconnect), 3 (format
    device), 4 (rigid geometry — 8 heads × 25 sectors, cylinders derived),
    8 (caching) and **`$30`, the Apple signature** (`"APPLE COMPUTER,
    INC."` at page offset `$0A`) — the hard-disk twin of the page `$30` the
    CD-ROM personality already carried. `$3F` returns the set; an
    unsupported page is CHECK CONDITION / `$24`, not an empty reply. PC=1
    (changeable) reports only what MODE SELECT could actually alter.
  - **INQUIRY** answers as the Apple-branded Seagate an internal Mac drive
    reports (`" SEAGATE"` / `"          ST225N"`); `POM68K_SCSI_INQUIRY=pom68k`
    restores the emulator's own identity.
  - **commands** REZERO, REASSIGN BLOCKS, SEEK(6/10), SEND DIAGNOSTIC,
    START/STOP, PREVENT/ALLOW, WRITE AND VERIFY(10), VERIFY(10) (BytChk
    compares for real and answers MISCOMPARE / `$1D`), SYNCHRONIZE CACHE,
    READ DEFECT DATA(10), MODE SELECT(10), MODE SENSE(10).
  - Oracle: **RaSCSI** (`RASCSI-X68k src/raspberrypi/disk.cpp:1473-1616` +
    `:2857-2918`, BSD-3-Clause). MAME's `nscsi_hd` models none of it, so
    for this one area RaSCSI outranks the usual source order.
  - Gate: `scsi_target_test` (builds its own image — no asset, never skips).
- **SCSI media checks** (`scsi_cdrom_test`, `cd_audio_test`). WRITE(6),
  WRITE(10) and WRITE AND VERIFY(10) reject incomplete DATA OUT on a fixed
  disk with ILLEGAL REQUEST / `$1A` before updating the image, counters or
  timeline. Both 512-byte removable dumps and 2048-byte CDs report write
  protection in MODE SENSE and refuse all three writes with DATA PROTECT /
  `$27`. VERIFY with BytChk compares whole logical blocks. On mixed discs
  READ and VERIFY use absolute disc addresses and subtract the data track's
  start when indexing the image. An audio-only disc counts as present even
  with zero data blocks. Removing the disc stops playback and clears its TOC.
- **DATA OUT sizing belongs to the target**, not the controller
  (`ScsiTarget::writeByteCount` / `::extendDataOut`). Both engines used to
  carry their own partial copy of that table and they disagreed: the 5380
  knew MODE SELECT(6) and the FORMAT UNIT defect-list header, the 53C96
  knew only WRITE(6)/(10). A parameter-list command on any 53C96 machine
  therefore reached STATUS while the driver still had its list to send.

**CD audio (`CdAudioSink.h`, `CdAudioSource.h`, `CdAudioPump.h`).** A CD
does not play through the sound chip. The AppleCD drive decodes CD-DA
itself and puts it out as analog on a cable of its own, beside the SCSI
cable (*Macintosh Quadra 900 Developer Note*); the guest starts the play
with a SCSI command and then hears music the CPU never reads. POM68K
models the wiring:

- `CdImage` (`src/CdImage.h`) owns the disc: it parses the sheet and lays
  tracks at absolute disc LBAs over spans, each either a source region or
  synthesized silence. Sources are BINARY, MOTOROLA (CD-DA big-endian,
  swapped on read) and WAVE (RIFF PCM, 16-bit stereo 44.1 kHz only; a
  partial last sector is padded). INDEX 00 is a stored pregap, as are the
  leading sectors of a file whose first INDEX 01 is past 0; PREGAP and
  POSTGAP add silence that is in no file. INDEX 02+ must stay within the
  track's stored sectors and precede POSTGAP. CUE numbers use unsigned
  decimal fields. The reader checks chunk boundaries against the declared
  RIFF size, verifies four bytes per frame and 176400 bytes per second,
  and checks the full PCM GUID and 16 valid bits for extensible WAVE. FLAGS
  DCP/PRE/4CH become the track's Q control bits, which READ TOC and READ
  SUB-CHANNEL report, and a PRE track is de-emphasized on its way to the
  sink (`CdDeemphasis.h`, 50/15 µs). Refused, each with a reason: other WAVE
  encodings and FILE types, MODE2, a stored track-1 pregap, a second data
  track, later sessions, malformed timing, short or missing sources.
  `ScsiDisk` keeps the commands and asks `CdImage` for the TOC, the data
  extent and raw sectors. Gates: `cd_image_test`, `cd_audio_test`,
  `scsi_cdrom_test`; `q605_cdaudio_etalon` presents a two-file disc to
  Mac OS itself.
- `PLAY AUDIO (10)` `$45`, `PLAY AUDIO MSF` `$47`, `PAUSE/RESUME` `$4B`
  and `READ SUB-CHANNEL` `$42`. PLAY validates the whole interval before
  moving the head. It may cross audio tracks and end exactly at the start
  of a data track or at lead-out. Including a data sector returns ILLEGAL
  REQUEST / `$64`. Reversed ranges, positions past the disc and invalid
  MSF seconds or frames return `$24`. A refusal preserves the previous
  play. A new play resets both fractional clocks. Pause preserves them.
  The current-position reply is 16 bytes, including its four-byte header.
  A short allocation returns the requested prefix with the original length
  field. A status-only reply ends at four bytes. `CdTransportCases.h`
  exercises these boundaries in `cd_audio_test`.
- The head advances on **machine time**, 75 sectors a second. Every board
  pumps its transports from its own `tick()` in 1 ms grains
  (`CdAudioPump` — a board's tick is the bus-access path on the 68000
  boards, and CD-DA needs no finer resolution). The transport is snapshot
  state; the track table is not, being an attachment property.
- The samples are not in `image_`: `open()` cuts a mixed disc down to the
  data track, since de-framing audio would turn music into user data, so a
  play reads them back through `CdImage` from the sources the `.cue` named. The data track is
  found, not assumed to be track 1 — CD Extra puts it in a second session —
  and `dataStartLba_` holds where it begins, because READ(10) carries
  absolute disc addresses while the image starts at the track.
- `MODE SELECT` page `$0E` (CD Audio Control) is honoured per output port
  and channel mask — the Sound control panel's CD slider — and multiplies
  with the host user's own volume.
- The host end (`CdAudioSource`) is an `AudioFxSource`, mixed beside the
  mechanical sounds rather than through the ASC: lock-free SPSC ring,
  44.1 kHz → host DAC through `HostAudioResampler`, stereo.
  A full ring counts every discarded output frame, including several
  generated by one input interval. STOP advances the read cursor to the
  current write position. The callback validates its cursor before mixing
  a frame so an overlapping STOP cannot restore the old read position.
  A change in DAC rate discards queued samples at the previous rate.
- `READ TOC` answers formats 0 (track list), 1 (session) and **2 (full
  TOC)**. Format 2 used to be refused, copying MAME — until Mac OS 8.1's
  own CD-ROM driver was observed asking for it on every disc, and taking
  the refusal as "not an audio disc" (CHANGELOG 2026-09-17). PMA and ATIP
  stay refused. The lead-out's control follows the last track, so an
  all-audio disc has no data entry anywhere in its TOC.
- Gates: `cd_audio_test` (asset-free, synthesizes its own mixed disc),
  `scsi_cdrom_test`, and `q605_cdaudio_etalon` — a consumer gate: Mac OS
  mounts a synthesized audio CD and plays it with no command from POM68K,
  against a control arm with an empty tray. `docs_test` holds every board
  with SCSI disks to advancing and cabling its transport.

**ATA/IDE (`AtaDisk.h`, `Q630Memory`, `MscMemory`).** The F108 machines
(Quadra 630, LC/Performa 580) and the PowerBook 150 share the ATA target.
On F108 the ROM carries the driver and the port is at `+$1A000` with a four-byte
stride — `+$00` Data … `+$1C` Status, and the control block's Device Control
/ Alternate Status at `+$38`. `AtaDisk` is a PIO task-file target: SRST and
the post-reset signature, IDENTIFY DEVICE, READ/WRITE SECTORS (LBA or CHS),
READ/WRITE BUFFER, EXECUTE DEVICE DIAGNOSTIC and INITIALIZE DEVICE
PARAMETERS. READ, WRITE and READ VERIFY check the whole range before any
transfer. A count of zero requests 256 sectors. CHS sectors start at one
and heads at zero. An invalid head, sector or range reports ID NOT FOUND.
The count tracks remaining sectors and the address ends on the last sector
transferred. Only accesses in the requested direction while DRQ is set
advance the data port. A replacement command discards any unfinished
transfer. The 100 cases in `ata_disk_test` exercise these boundaries.

The F108 board puts a sector's FIRST byte on D15-D8 — measured, and since
confirmed by MAME's `cs0_swap`/`cs1_swap` accessors (`f108.cpp:39-41`).
The ATA interrupt takes `via2_irq_w<0x10>` into the active-low NuBus set
and the slot IRQ (`iosb.cpp:712-716`, `:354-373`), and it must be forwarded
after DATA-register accesses too: the last word of a transfer is what
raises INTRQ, and a guest waiting on it otherwise waits out its timeout
(CHANGELOG 2026-09-18). Gate: `ata_disk_test`, asset-free. Mac OS formats and mounts an IDE disk on its own
(`q630_ide_etalon`, with a no-click control arm), and a Quadra 630 **boots**
from one (`q630_ide_boot_etalon`): the guest's own Drive Setup writes the
partition map, the `$0701` driver descriptor and Apple's `Apple_Driver_ATA`,
the reference volume is cloned into the HFS partition, and the machine
reaches the Finder with zero SCSI commands. Nothing about the driver is
synthesized here — Drive Setup ships on the reference volume. `tools/inspect_apm.py <image>` answers the
question for any candidate image: it prints the driver descriptor record's
entries and the partition map, and says whether an `Apple_Driver_ATA`
partition is there.

### 3.3bis What else can live on the bus: `ScsiTarget` + `DaynaPort`

`ScsiTarget.h` is the four-method interface both controllers hold
(`present`, `command`, `writeByteCount`, `extendDataOut`) — deliberately
without block size, media or geometry, because a controller that knows
those has grown a device model. `ScsiDisk` is one implementation;
`DaynaPort` is the other.

**`DaynaPort`** (`DaynaPort.h/.cpp`) is the DaynaPort SCSI/Link: an
Ethernet card that answers SCSI commands. READ(6) with control byte
`$C0`/`$80` pulls one received frame behind a 6-byte header (2-byte length
including the FCS, 4-byte flags — `$10` = more queued); WRITE(6) pushes one
out in either the raw or the `$80` header format; `$09` retrieve stats,
`$0C` set mode / set MAC, `$0D` set multicast (accepted, discarded), `$0E`
enable/disable. INQUIRY is a processor device (`$03`) in **37 bytes** — the
Mac driver rejects the usual 36. Received frames are padded to the 60-byte
Ethernet minimum and given a real CRC-32 FCS; the 6 KB Rx ring drops the
arriving frame when full and counts it.

**`EtherLink`** (`EtherLink.h/.cpp`) is the wire between that card and the
NAT already inside `MacIpGateway`: Ethernet framing plus an ARP responder
that **proxies for the whole subnet** (the gateway is the only thing on the
segment) while never answering for the guest's own address — a reply there
reads as a duplicate address and MacTCP refuses to initialise.
The link also answers RFC 950 ICMP address-mask requests for the card's own
MAC: unicast to an addressed client, IPv4/Ethernet broadcast for source zero.
It uses the configured gateway mask, preserves identifier/sequence and checks
IPv4/ICMP lengths, checksums and fragmentation before replying. Replies use the
same machine-time wire queue as ordinary traffic. This discovers a mask, not
an address. RFC 903 RARP separately reserves an address for the attached card
in the shared MacIP/Ethernet pool, excluding gateway, DNS and occupied leases.
MAC bindings survive IP refresh, and link detach/reconfiguration releases them.
`daynaport_test` covers the SCSI WRITE/READ round trip, malformed requests,
collisions, exhausted pools, wire latency/unplug and a subsequent echo. BOOTP
is not implemented; router and DNS configuration remain separate.
`q605_dayna_rarp_etalon` qualifies the real Dayna driver with MacTCP Server
address acquisition and subsequent local ICMP, incoming echo and cable recovery.
`q605_dayna_rarp_network_etalon` extends that proof with NetProbe's own bounded
UDP A-record DNS client and a TCP exchange against controlled host sockets.
It configures the router separately before selecting Server; RARP still
supplies the guest address. Build `dev/netprobe` with Retro68 first. Apple DNR,
control-panel DNS settings and automatic router discovery are separate work.
`MacIpGateway` leases now record which link they were learned on, and
`sendIpToGuest` routes DDP or Ethernet accordingly.

The network window also controls `EthernetCapture`, a passive observer at
the Dayna card boundary before IP/EtherTalk demultiplexing. Frames are raw
Ethernet without FCS, including incoming frames later dropped by the Rx ring.
The producer has a fixed 256-frame queue and never allocates, waits for its
mutex or performs file I/O. Full/contended queues count lost observations;
the guest transport and its counters remain independent. A worker writes
PCAP 2.4 plus `<path>.tsv` with actual board clock Hz, per-record machine
cycles/direction and final write/loss counts. Timestamps are cycles divided
by the board clock, anchored at Unix epoch zero, not host wall time.
Existing output files are refused. Stop drains asynchronously; I/O errors
and a backwards machine clock (reset/restore) terminate capture visibly.
Capture callbacks, files and queues remain outside guest save states.

Wiring: `POM68K_DAYNAPORT=<id>` puts a card on **every** machine's SCSI bus
(`=1` → the default ID 3, where MAME parks the CD-ROM), and so does the
AppleTalk / Ethernet window (`src/NetworkWindow.cpp`): presence and ID are
staged there and applied by a relaunch carrying `--daynaport=<id>`, which
overrides the variable — the Mac probes its bus once, at boot. The window
greys out the IDs a disk holds; a command-line choice that lands on one is
not refused, but `attachDaynaPort` says aloud that the card displaced the
disk (`src/DaynaPortBus.h`). Each memory map's
constructor populates its bus with one call, `pom68k::configureScsiBus`
(`src/DaynaPortBus.h`) — its disk slots configured, the card attached when
asked — and carries a `DaynaPort` member plus a `daynaPort()` accessor, which
`AtalkHub::attach` and `GuiHostServices` detect with a `requires` clause. No
registry: the NCR 5380 and the 53C96 both take any `ScsiTarget`. Both the card and its NAT uplink work with
`POM68K_APPLETALK=0`: the GUI attaches and schedules the Ethernet path
independently. Disabling MacIP retires its DDP leases and sockets, not
Ethernet flows. NAT timers still advance while LocalTalk protocols remain
silent. `daynaport_test` pins the hub path and `macip_gw_test` exercises
UDP/TCP on both links with real loopback sockets.

Measured: `q605_boot_etalon` reaches the same Mac OS 8.1 desktop with the
card at ID 4 — identical screen signature, 4558 SCSI commands against 4551
without it, which is one bus probe of one extra target.

**The driver's own opinion** (2026-09-10): Dayna's shipped software has
now been run against the card. `q605_dayna_driver_etalon` boots System
7.5.5 on the Quadra 605, mounts the ORIGINAL DaynaPORT installer floppy
image, and drives Dayna's installer from the Finder: it probes the bus,
recognises the card and offers "DaynaPORT SCSI/Link version 1.2.5", which
it merges into the System file. The installed ADEV then appears in the
Network control panel as "EtherTalk Alternative", and selecting it makes
the real driver open the card and put AARP probes and DDP on the wire
(EtherTalk 2.5.7 by the panel's own reading). MacTCP 2.0.6 on the same
card, addressed by hand at 192.168.151.2 with the gateway at .1, ARPs for
the gateway, gets EtherLink's proxy answer and sends ICMP echo requests;
an echo request injected the other way is answered by the guest's own
stack. INQUIRY, ENABLE, WRITE(6) format `$80` and READ(6) with control
`$C0` are therefore all confirmed against a driver, not just a document.

Two findings from that run. MacTCP's AppleTalk link ("EtherTalk (A)")
carries IP inside DDP — MacIP, which this card does not bridge — so the
Ethernet link is the one to choose. And a real defect: MacTCP Ping
reported "timeout" for replies whose checksums verify, because
`MacIpGateway` answers synchronously and the frame reached the Rx ring
INSIDE the guest's own WRITE(6) — the driver READ it back in the same SCSI
transaction, before the send had returned. No wire can do that.
`EtherLink` now holds frames bound for the guest for the segment's own
latency, in machine cycles, released from `AtalkHub::tick`; the hub sets
1 ms of the machine's clock at attach. With it the application reports
five successes out of five, 0% loss, round trip 0/6/13 ticks. A latency of
zero keeps the immediate path for a unit test that owns no clock.

**`EtherTalkLink`** (`EtherTalkLink.h/.cpp`, 2026-09-10) is AppleTalk on
the same card: 802.3 + LLC/SNAP framing (`AA AA 03`, OUI `08 00 07` for
DDP `$809B`, OUI `00 00 00` for AARP `$80F3`), an AARP responder that
defends this node's address and no other, and the EXTENDED RTMP Data a
node on an extended network needs — `AtalkStack`'s own RTMP is the
non-extended LocalTalk form and is dropped on this segment. Everything
above DDP is the existing stack: NBP, ATP, ASP, AFP and ZIP need nothing
of their own. The hub demuxes the card by frame shape (802.3 with an
AppleTalk SNAP header here, DIX IPv4/ARP to `EtherLink`) and the
`ethertalk` service switches it; it is ON by default since 2026-09-14 — a
machine without a card builds no link, and every LocalTalk gate runs on a
card-less machine — and off with AppleTalk itself (`POM68K_APPLETALK=0`),
through the window's « AppleTalk on card (EtherTalk) » box, or through the
relaunch key `--atalk-ethertalk=0`.

Measured against Dayna's own driver (`q605_dayna_driver_etalon`): a
Macintosh with no router probes `$FFF9.1` ten times and stays in the
startup range. When the bridge starts beaconing, the guest says so
itself — "Access to your AppleTalk internet has now become available" —
re-probes (AARP 10 → 30), moves onto net 2, reads back "Current Zone:
POM68K" in the Network control panel, and its Chooser lists this node's
AppleShare server. With the bridge beaconing from power-on
(`q605_dayna_hubfirst_etalon`, the product default) the same guest joins
at the moment it selects EtherTalk — the panel reads the zone at once and
no dialog is raised; the 2026-09-10 note that the Finder « stopped opening
control panels » in that case was the gate's own alert-dismissing
keystroke landing on a Finder with no alert. From there the gate runs the same chain
`q605_afp_live_etalon` drives over LocalTalk: Guest login, the volume
mounted, and a folder the guest creates in it appearing on the HOST
filesystem — NBP, ATP, ASP and AFP over 802.3/SNAP, with the SCC idle
throughout. And the point of the exercise, measured on the same two-fork
fixture, the same Cmd-D gesture and the same Quadra 605, in MACHINE cycles
so the number repeats run to run:

| link | bytes | guest time | rate |
|---|---|---|---|
| LocalTalk, SCC (`q605_afp_live_etalon`, Mac OS 8.1) | 41108 | 4.65 s | 8.6 KiB/s |
| EtherTalk, DaynaPort (`q605_dayna_driver_etalon`, 7.5.5) | 41984 | 2.20 s | 18.6 KiB/s |

About twice as fast on the card. The LocalTalk row read 165-241 s
(0.2 KiB/s) when first measured, and the reason given then — a handshake
per frame — was wrong: the lossless wire held each multi-packet reply
behind the previous frame's unread FCS until the guest's ATP timer fired,
~80 retransmissions per copy (`docs/APPLETALK.md` § 0.4, CHANGELOG
2026-09-11 (fourth)).

Still not done: no GUI menu entry; zone multicast addresses are not joined
(the ZIP reply says UseBroadcast, which is what makes that legal). The card
itself travels in save states since format v15 (§ 1.4). Gates:
`daynaport_test` and `ethertalk_test` (asset-free) and
`q605_dayna_driver_etalon` (the real driver, asset-gated).
- **THE GATE (why it took a day): the ROM's SCSI-presence probe.**
  `E_SoftReset` does `MOVE.L ($420000),D0; CMP.L ($440000),D0; BEQ no-scsi`.
  On real hardware the 128 KB ROM does **not** mirror across the whole
  `$400000-$4FFFFF` window, so those two longwords differ → SCSI present →
  `HWCfgFlags` (`$0B22`) bit 7 set → `CheckSCSI` (`$407D40`) runs the 6→0
  scan, reads block 0, loads Apple_Driver43, JSRs its init (which registers
  the drive in `DrvQHdr` `$0308`), and the boot dispatcher boots it. Our
  `MacMemory` originally mirrored the ROM everywhere → the probe saw
  equality → "no SCSI", no scan. Fix: the ROM answers only at
  `$400000-$41FFFF`; above that it returns address-dependent open bus
  (`addr >> 16`). **The Plus does not consult PRAM for the boot device**
  (that is a 256K-ROM/SE+ feature) — the scan is automatic and
  unconditional once HWCfgFlags is set.
- **WRITE support is mandatory**: the disk driver writes to the volume
  during mount, and a read-only target hangs the boot in a VIA interrupt
  storm right after the driver loads. Writes land in the in-memory image;
  persistence is `ScsiDisk`'s copy-on-first-write log
  ([§1.4](#14-save-states-the-visit-contract)).
- Gates: `ncr5380_test`, `scsi_disk_test`, `scsi_boot_etalon`,
  `scsi_pdma_test`, `scsi_cdrom_test`, `scsi_hfs_facade_test`.

### 3.4 SCSI: NCR 53C96 TurboSCSI

`Ncr53c96.h/.cpp` (Q6). Streamed CDBs, PIO Transfer Info, DRQ-gated
pseudo-DMA, STATUS/MSG completion, and the OS 8.1 SCSI Manager's mixed
PIO/DMA chunking. On the Quadra 700 the surrounding cell is DAFB's, not
IOSB's ([§2.8](#28-discrete-040--dafb--quadra-700--900--950)). Gates:
`ncr53c96_test`, `q605_turboscsi_test`.

### 3.4bis The bus as the guest sees it, and a disk that joins it live

Classic Mac OS enumerates the SCSI bus once, at boot. Two mechanisms
since 2026-09-13 let the Disks window state what the System actually
knows instead of guessing (`docs/SCSI_HOTPLUG.md`):

- **`src/GuestScsiView.h`** walks the guest's own drive queue (`DrvQHdr`
  `$308`) and VCB queue (`VCBQHdr` `$356`) through a side-effect-free
  `peek8`. A drive-queue element whose driver reference number is
  `−(33 + ID)` belongs to SCSI bay ID (Inside Macintosh: Devices); a VCB
  on that drive number names the mounted volume (Inside Macintosh: Files,
  offsets in the header). Both walks are bounded (64 elements, aligned
  non-null links, HFS/MFS signature) and a queue that fails them yields
  `valid = false` — shown as « guest: unknown », never as « no drive ».
  `MachineHost::sampleGuestScsiView` runs it on the machine thread every
  15th publish; addresses are logical, translated by Dirk's
  `MMU030::peek()` (`MoiraDebugSeam::debugTranslate`) when a 68030's TC.E
  is set, physical otherwise —
  the 68040 boards identity-map their low memory and heap, as the etalons
  already relied on. Gate: `guest_scsi_view_test` (synthetic image).
- **`Cmd::AttachDisk`** (`MachineHost::requestAttachDisk`) opens the image
  and calls the memory map's `attachScsi` between two quanta, so a fixed
  disk joins the bus with the machine running. The outcome crosses back as
  text (`bayMessage`). Nothing mounts until the System looks again: a
  power cycle (the ROM re-probes) or a guest-side mount. Gate:
  `scsi_hotplug_etalon` — boot volume named from the queues, a live attach
  invisible for 15 s of guest time, mounted by name after the reset.

The window binds both through `bindScsiBays` (`GuiFloppyBays.h`) and
prints a « guest: … » line under SCSI 0 and every fixed bay; an empty
bay's pick and « Create » attach live rather than staging. The relaunch
line still carries the extras list, so a live attach survives a machine
switch.

- **The guest agent** (`dev/scsiagent`, « POM68K Disques », Retro68) is
  step 3: it polls the emulator through two vendor SCSI commands the
  controllers answer for any selected POM68K target (`ScsiAgentMailbox.h`,
  `$C0` POLL / `$C1` REPORT) and mounts or unmounts on request with its own
  block driver, installed at the target's SCSI unit. `Cmd::AgentMount` /
  `AgentUnmount` post the request; a poll within ~2 s shows « Guest agent: present »;
  the window offers « Mount / Unmount » on fixed bays while it is. Gates:
  `scsi_agent_mailbox_test` (protocol) and `scsi_agent_etalon` (the 8.1
  Finder launching the agent from its floppy, a live-attached blank disk
  mounted, unmounted and remounted by name, the boot volume refused).
  The lessons — the DRQ interrupt the old SCSI Manager API needs, the
  driver's unit number the Finder classes by, `PBDTCloseDown` before
  `UnmountVol` — are in `docs/SCSI_HOTPLUG.md` § 6.
- **`Cmd::DetachDisk`** (`MachineHost::requestDetachDisk`) is the reverse:
  the memory map's `detachScsi` empties the controller's slot and
  `ScsiDisk::close()` drops the image, between two quanta. Both
  controllers refuse a detach inside a session on that target
  (`sessionOn`), and the host re-queues it for the next quantum rather
  than report a failure. The window offers it as « Remove » only while
  the guest's VCB queue shows no volume on the bay; otherwise « Remove »
  stages a relaunch as before. Gates: `scsi_detach_test` (both
  controllers, the target, a 5380 and a 53C96 board; synthetic image),
  `machinehost_test` (the re-queue) and `scsi_agent_etalon` step 2b (the
  cycle unmount → detach → re-attach → mount on the Quadra 605).
  `docs/SCSI_HOTPLUG.md` § 7.
- **The agent launches itself** (`GuiAgentAutostart.h`): after the boot
  attach the runner puts the agent's MacBinary into the blessed System
  Folder's Startup Items through
  `src/HfsInject.h` — host-side catalog B*-tree insertion (leaf, index
  and root splits, allocation bitmap, MDB and folder bookkeeping) over
  `ScsiDisk::hostWrite`, so the write log and write-back apply. Idempotent,
  printed. Unasked, only the work clone of a reference volume gets it
  (`mayInstallAgent`, `FixtureStore.h`); a user's image takes the Disks
  window's button, which relaunches with `--guest-agent=1` once (issue #2).
  `POM68K_NO_AGENT_AUTOSTART=1` or `--guest-agent=0` refuses both. Where
  nothing answers its polls the agent shows no window and quits
  (`scsi_agent_foreign_etalon`). Gates:
  `hfs_inject_test` (asset-none), `scsi_agent_autostart_etalon` (the 8.1
  Finder on the Quadra 605 launches the installed agent; it polls with no
  input and mounts on request) and `lc520_agent_autostart_etalon` (the
  same on a French System 7.5.5 — GISTPERSO's « Ouverture au démarrage »
  — over the NCR 5380 and the Cuda). `docs/SCSI_HOTPLUG.md` § 8.
- **The agent on the whole roster** (`tests/AgentBootProbe.h`,
  `cmake/Pom68kAgentGates.cmake`): `POM68K_TEST_AGENT=1` makes any boot
  etalon install the agent into its boot volume in memory and, on top of
  its Finder verdict, require the first poll and a live-attached blank
  disk mounted by name. 38 `<profile>_agent_boot_etalon` variants, the
  DaynaBootProbe.h pattern; a boot-time alert is dismissed with Return
  after ten idle seconds; a verdict that names the front application
  accepts the agent there (`finderOrAgent`); the compacts and the Glue
  boards boot the System 7.0 volume (`POM68K_BEYOND_IMG`) and chase its
  AppleTalk CautionAlerts the way `macii_sys7_boot_etalon` does. `docs/68K_FAMILY_SCOPE.md`
  § 5 has the roster and what is still boot-only.

### 3.5 Input: M0110 keyboard + quadrature mouse

`MacInput.h/.cpp` + `Scc8530` + VIA (M5.5, research-pinned and
System-verified). Plus-family only; everything later is ADB.

- **IPL wiring — the bug that cost a session.** The glue **disconnects**
  the VIA's /IPL0 while the SCC interrupts, so level 3 never occurs on a
  Plus. Its ROM vector is a bare RTE, so a naive `via | scc<<1` OR
  livelocks the machine the moment both are pending (keyboard SR + mouse
  DCD). The formula is `IPL = (VIA & ~SCC) | (SCC << 1)` (Mini vMac /
  GttMFH Table 3-1).
- **Mouse**: X1 → SCC DCD-A, Y1 → DCD-B; X2/Y2 → VIA PB4/PB5; button → PB3
  (0 = down). Per step: set the phase bit **first**, then toggle DCD.
  Direction: PB4 ≠ DCD-A → right; PB5 = DCD-B → down (X and Y senses are
  opposite). Max ~1 step/axis per 350-450 µs — faster starves Y, because
  B-ext has lower priority than A-ext. Quadrature loses ±1 count at
  direction changes; so does real hardware.
- **Keyboard (M0110A)**: commands Inquiry `$10` / Instant `$14` / Model
  `$16` (→ `$0B`) / Test `$36` (→ `$7D`); Null = `$7B`; transition =
  keycode*2+1, bit 7 = release. A transaction is **two** VIA SR interrupts:
  one when the command finishes shifting out (ACR mode 111), one ~3 ms
  later when the response lands after the driver flips ACR to shift-in
  (mode 011). Verified against System 6's own state: RawMouse (`$82C`),
  MBState (`$172`), KeyMap (`$174`, **8 bytes** — asserting over 16 made a
  dead ADB stack look half-alive once). Gate `input_etalon`.
- **The `$79` keypad prefix.** The M0110A is an M0110 plugged into an
  M0120 keypad, so the keypad *and the arrow keys* are reported as a
  multi-byte sequence: `$79` then the transition byte (MAME
  `src/devices/bus/mackbd/pluskbd.cpp` header; raw-code chart in tmk
  `tmk_core/protocol/m0110.h`). The four calc keys (`= / * +`) share their
  raw code with an arrow key and are told apart only by a **synthetic
  Shift** the keyboard sends around them — `$71` before the sequence on
  press, `$F1` on release. One wire byte still leaves per Inquiry/Instant
  transaction, so `MacKeyboard` queues the whole sequence and the pacing is
  unchanged. The ROM resolves a prefixed code to `$40 + (raw >> 1)` and
  posts it to **KeypadMap (`$17C`)**, not KeyMap — so the arrows are keypad
  codes here (`$46` left, `$42` right, `$48` down, `$4D` up), not the ADB
  `$3B`–`$3E` the host surface uses. Main-block keys are untouched: one
  byte, `(code << 1) | 1`. Gates `m0110_keypad_test` (bytes) and
  `input_etalon` (the bit System 6 lights).

**Typing host text and reading the guest's scrap** (`src/TextTyping.h`,
`src/GuestScrap.h`, « Machine → Type text... », 2026-10-10). Text
typed into the guest goes through the keyboard like a user's keys. It never
writes into the guest's memory. `planTyping` turns UTF-8 into physical key
transitions for a layout the user chooses explicitly, US or Apple French
AZERTY (`src/GuestKeyboard.h`; the guest's KCHR cannot be located from low
memory). The planner counts each unsupported character and lists distinct
ones in first-seen order. Each malformed UTF-8 byte counts as one skipped
U+FFFD. Overlong encodings cannot produce keystrokes.
`MachineHost` polls a `TextTyper` before every quantum. It emits at most one
transition per quantum, each a fixed machine-time delay after the previous
(about 9 characters a second), so typing does not depend on the GPU frame
rate. Delays round up to whole cycles. A paste queued behind another
keeps its own inter-character gap. Even cancellation releases wait for
the clock to advance. Each emitted key is journaled as an ordinary `key` event; the
`TypeText` request itself is not, so a recorded paste replays as typing.
The way back: `readGuestScrapText` reads ScrapSize/ScrapHandle/ScrapCount/
ScrapState (`$0960`-`$096A`) and the TEXT entry through the debugger's
side-effect-free logical read, on the machine thread between quanta. It
follows the master pointer as it is now and masks 24-bit flags, and it
refuses by name a scrap on disk, uninitialized, purged, unreadable or
malformed. Both the four-byte handle read and the declared block must fit
the active 24- or 32-bit address space. A partial entry header encountered
while looking for TEXT is malformed. The final odd-length payload can end
without padding. The TEXT is bounded and converted from MacRoman to UTF-8.

The Type text window samples the host clipboard once per paste. Its
65,536-byte editor and 4,096-byte guest preview both stop at UTF-8
character boundaries. The typing plan still has its own 16,384-character
limit. Copy to host uses the full converted result. While a guest read
is pending, the window disables the read button and hides the previous
result. A change from the sequence number recorded at request time
signals completion, including a wrap to zero. `TypingWindowCases.h`
exercises these paths in 100 headless UI cases.

Gates: `clipboard_typing_test`, `guest_scrap_test`,
`gui_machine_window_test`, and `q605_clipboard_etalon` (the round trip on
Mac OS 8.1: typed into SimpleText, Cmd-A Cmd-C, read back identical).

### 3.6 Input: ADB — PIC1654S transceiver LLE

Default on Mac II / IIx / IIcx, IIci, Centris/Quadra, Quadra 700 and the
SE/Classic compacts; `POM68K_ADB_LLE=0` or a missing dump falls back to
HLE.

**Why LLE.** The HLE `AdbVia` byte-model (NEW/EVEN/ODD/IDLE over the VIA SR
feeding `AdbBus`) drops ~99.99 % of the ROM's fast `ADBReInit` traffic — its
fixed timer misses the rapid ST transitions — so the ROM's device map
diverges from `AdbBus` and the mouse ends up polled at a phantom address,
frozen. The LLE path runs the *real* transceiver, the way MAME does: the
whole NEW/EVEN/ODD/IDLE handshake and the ADB timeouts live in the
firmware, so they are exact by construction.

- **`Pic1654s`** — PIC16C5x-family 12-bit core, the GI/NMOS PIC1654S
  variant Apple used as the ADB Modem **342S0440-B**. Ported from MAME
  `pic16c5x.cpp` with the `0x1654` quirks: OPTION/SLEEP/CLRWDT/TRIS decode
  as NOP, port read = external pins AND the output latch, STATUS NMOS
  masking, `/8` clock (3.6864 MHz → 460.8 kHz), TMR0/RTCC counts external
  edges. Runs `roms/adbmodem/342s0440-b.bin` (1024 B, CRC `cffb33eb`,
  user-provided — never committed). Gate: `pic1654s_test`.
- **`AdbLine`** — bit-serial ADB keyboard+mouse device model (wired-AND
  open-collector line, attention/sync/8-bit/stop framing, SRQ, Listen-R3
  reassignment, change-detected Talk R0), ported from MAME `macadb.cpp`.
  Timing is calibrated to the PIC's *own* wire rate under cycle-exact
  co-stepping — bit cell 1564 cyc ≈ 99.8 µs, attention 12410 ≈ 792 µs, i.e.
  the ADB spec values, because the firmware's delay loops **are** the
  reference. Gate: `adbline_test`.

  A stationary secondary press or release produces a Talk R0 reply under
  handler 4. A one-button poll leaves a held secondary button available
  for a later switch to handler 4. The serial ADB, command-level ADB and
  quadrature mice add host deltas in 64 bits before limiting each queue
  to ±256 steps. The Duo trackball retains its wider signed 32-bit queue
  and latches up to 127 steps in either direction per frame.

  The **device registers** are completed against DingusPPC's
  `adbkeyboard.cpp`/`adbmouse.cpp` (2026-08-02), MAME modelling none of
  them: the handler ID is a real register selected by a Listen R3 activator
  (keyboard 1/2/3 — and a standard keyboard **refuses** 3, which is the
  probe that identifies an Extended Keyboard II; mouse 1/2/4, where 4 is the
  Extended Mouse Protocol that puts the **second button** in bit 7 of the
  second report byte and answers R1 with the 8-byte identifier block),
  Listen R2 latches the keyboard LEDs (active low, read back via
  `keyboardLeds()`), and SendReset restores the default handler as well as
  the default address. Reset ID stays 1; `POM68K_ADB_KBD_ID` moves it.
- **`Via6522::extShiftCB1`** — external-clock (CB1) shift-register support
  for the ADB modes (011 shift-in, 111 shift-out), rising-edge clocked to
  match the firmware's shift routines (`0x065` send, `0x077` receive).
- **`AdbVia`** wires the PIC ports to the VIA (RA0/RA1←PB4/PB5 ST,
  RB2/RB3→CB1/CB2 shifter, RB4→PB3 IRQ, RA2/RA3→ADB line) and steps the PIC
  at every VIA1 access (`MacIIMemory::viaAccess` → `AdbVia::syncTo`).

**Four things this path will not survive without** (each cost a session;
the narrative is CHANGELOG "Mac II LLE ADB default", 2026-07-22, the date
LLE became the default):

1. **ST-idle pull-up** — PB4/PB5 read high when the 68k leaves them as
   inputs, so idle = ST=IDLE(3) and not a spurious NEW that RESET-loops the
   PIC (`readA` does `portB | ~ddrb`).
2. **Real PIC instruction cost** — `tickLle` charges `run(1)`'s actual
   1-3 cycles; only then does the firmware's own delay-loop wire timing land
   on the ADB spec values.
3. **No phantom IFR.SHIFT** from the Slot-Manager ORB `armShiftComplete()`
   hack (gated off in LLE — the firmware's idle-timeout byte serves the
   `$7100` POST wait for real; its `$15D(A3)` guard is ADBBase→flags).
4. **VIA mode-111 ext shift-out must not advance the SR on the *first* CB1
   falling edge** — that delivers every ROM byte `<<1` to the PIC.

**Note for future co-stepping work:** `syncTo`'s burst-at-VIA-access
interleaving is temporally *exact* — VIA state only changes at VIA accesses
and the CPU only sees PIC effects through VIA reads, both of which sync
first; only the cost accounting (2) was ever wrong.

Firmware map (from disassembly): ST-change dispatch @`0x022` with index =
(last-cmd-op<<2)|newST; `0x065` = shift byte PIC→VIA; `0x077` = VIA→PIC
(8 CB1 cells); `0x0C5` ladder = wire bit-width measurement; `0x1A0` =
execute command on the wire; `0x1F3` = IRQ (RB4/PB3) decision.
Diagnostics: `POM68K_ADB_LLE_TRACE=1` (wire edges + `adbtalk` decode),
`POM68K_ADB_PIC_TRACE=1` (ST samples, PIC port-B writes, VIA1 traffic).
Gate: **`macii_mouse_etalon`** (binary `tests/macii_mouse_trace.cpp`) — the
mouse must move; it also exercises the `via2Ca1SlotTaskArmed` slot-VBL →
jCrsrTask fix (same CHANGELOG entry).

### 3.7 MCUs: Egret / Cuda (68HC05 firmware LLE)

`M68hc05` + `CudaLle` + `Egret` (transport) + `AdbBus`. Real firmware dumps
under `roms/cuda/`, `0x1100` bytes each mapped at `$0F00`: **341S0417** =
Cuda 2.35, **341S0788** = 2.37, **341S0060** = 2.40; Egret flavours
341S0851 (LC III / VASP / **Eclipse Q900-Q950**), 344S0100 (IIsi).
`POM68K_EGRET_LLE=0` /
`POM68K_CUDA_LLE=0` fall back to the HLE byte model;
`POM68K_CUDA_FW=<path>` forces a specific dump.

- **Firmware LLE is the default** — Cuda since 2026-07-23, the LC II Egret
  flavour since 2026-07-24 (instruction-slaved ADB wire,
  `M68hc05::onCycles`), and the Eclipse towers since 2026-08-14, which put
  every Egret/Cuda board in the tree on real firmware.
- **The transport is phase-fragile.** A 2 % shift in the MCU instruction
  rate (the 6805's 11-cycle interrupt charge) deadlocks the Mac TV. Keep
  `serviceInterrupts` at 0, and always run `mactv_boot_etalon` after any
  MCU timing change.
- **Clock drift**: `CudaLle::tick` must carry `M68hc05::run` overshoot as
  `mcuDebt_`, or the MCU overclocks ~37 % and the guest's RTC drifts. Boot
  gates do not see this; `lcii_soak_etalon` does.
- **Run-ahead**: past its slice the MCU keeps executing the instructions
  that touch neither a port, a DDR nor /IRQ (`M68hc05::nextIsInternal`),
  up to `CudaLle::kRunAhead` cycles, and carries them as debt. The board
  is then woken at the next *port* instruction instead of at every
  instruction; port accesses stay on their exact MCU cycle and the
  instruction rate is unchanged. `CudaLle::tick` enters `run()` even when
  the debt covers the slice — that is what makes the state independent of
  the slicing. Gate: `m68hc05_runahead_test`.
- **The DFAC2 I2C slave** (`CudaLle::setI2cDfac`) is not optional on the
  boards that have it: without the ACK, Cuda 2.35 takes its DFAC-error path
  after one aborted probe and never completes the next host VIA session —
  that was the whole "0417 wedge". Enabled for the Color Classic, the
  Sonora AIOs and the Quadra 630.
- **The original DFAC** on LC/LC II/Classic II is a different three-wire
  device: Egret PA4 latches, PB6 carries data and PB7 clocks it. `Dfac`
  implements the input gate and the seven hardware attenuation steps; the
  LLE drives those pins directly, while Egret HLE forwards pseudo command
  `$0E`. `lcii_asc_chime_etalon` proves the real 341S0850 programs `$EA` and
  that the boot chime remains audible through the stage.
- **Egret XPRAM wire protocol** (O6.11, pinned from the ROM's own drivers):
  ReadXPram `[1,2,1,addr]` and GetPram `[1,7,hi,lo]` are **byte streams
  with no length on the wire** — Egret keeps supplying successive bytes;
  the HOST takes its count, drops SYS_SESSION and waits for the
  XCVR_SESSION release (32-bit engine `$40A149C4`, 24-bit reader
  `$A4A3B4-BC`). WriteXPram is `[1,8,1,addr,data…]` (length = data). The
  ROM's SysParam restore is **two** GetPram streams: 16 bytes at XPRAM
  `$10` → `$1F8-$207`, then 4 at `$08` → `$208-$20B` — that is where
  low-mem SPConfig (`$1FB`) comes from. Getting this wrong fails the 'NuMc'
  validity read at `$0C` and re-runs the cold-PRAM XPRAM re-init on every
  boot.
- Gates: `m68hc05_test`, `cuda_lle_test`, `egret_test`, `egret_lle_test`,
  `q605_cudalle_boot_etalon`, `q605_cudalle_mouse_etalon`,
  `q605_cudalle_key_etalon`.

### 3.8 SCC 8530 + AppleTalk

`Scc8530.h/.cpp`; the network stack is `AtalkStack` / `AfpServer` /
`PapServer` / `MacIpGateway` / `AtalkHub`, and **its reference is
`docs/APPLETALK.md`** — read that before touching LocalTalk/AppleShare.
Only the SCC-side facts live here.

- **Minimal model** (what the Plus ROM actually uses): pointer reg
  (auto-reset), WR1.0 / WR9.3 / WR15.3 enables, WR0 cmd `$10` (reset ext
  status), and crucially **RR2 on channel B = the WR2 vector with bits 3:1
  replaced by the highest pending source** (A-ext = 101, B-ext = 001,
  idle = 011) — the ROM's level-2 handler dispatches Lvl2DT on those bits
  and never reads RR3.
- **LC II AppleTalk path** (O6.10; the `Scc8530` at V8 `$50F04000`, IPL 4).
  The LC II has no LocalTalk peer, so the System's `.MPP`/LAP layer must
  hit its own "no network" timeout rather than hang. Two additions, both
  standard 8530 behaviour, both gated by `scc_ext_test` and invisible to
  the Plus mouse path:
  1. **Break/Abort on the open line** — `setAbortIdle(true)` (set by
     `V8Memory`) makes RR0 bit 7 stand, and arming WR15 bit 7 latches the
     external/status interrupt: AppleTalk's carrier-sense wait (`$A5B28`
     spin on the driver mutex `$63E`) unblocks.
  2. **Tx Buffer Empty interrupt** — the transmit buffer accepts a byte
     instantly (no shift register), so enabling Tx ints (WR1 bit 1) or
     writing data latches Tx-empty (RR3 D4/D1, RR2 status codes 100/000,
     cleared by WR0 Reset Tx Int Pending `$28`). The LAP driver arms a
     serial transaction and sleeps on this completion interrupt (`$A6540`
     mutex spin); without it the ISR never runs and boot hangs at the
     « Bienvenue » bar. WR2/WR9 are mirrored to both channels (chip-global
     on a real 8530); RR0 bit 2 (Tx empty) stays asserted.
- **O6.13**: V8 *word* accesses on `$F04000` take one ctl/data side effect
  (mirrored lanes) so they cannot double-advance `ptr_`.
- **The `/RTS` and `/DTR` pins** (2026-08-02, `updateRts`). `/RTS` is *not*
  a view of WR5 bit 1: with Auto Enables (WR3 bit 5) the chip holds it
  asserted after the bit is cleared until the transmitter is completely
  empty, so its release lives in `tick()` as the shifter drains, not at the
  register write (MAME `tra_complete:1090`). `/DTR` follows WR5 bit 7 unless
  WR14 bit 2 repurposes the pin for DMA request. Read them as *asserted*
  (`rtsAsserted`/`dtrAsserted`) — the package pins are active low, and no
  caller should have to remember that. **No consumer yet.**
- **SDLC residue codes** (RR1 bits 3-1): a byte-granular wire only produces
  the byte-aligned code **011**, which is also the chip's reset value — hence
  `rr1Rd = $07`. Frame bytes used to report `000` (a *partial* character),
  so the idle register and a live frame byte disagreed. Both read 011 now.
- **AppleTalk is off in the factory PRAM.** Since O6.11 the path above only
  runs when the user turns AppleTalk on in the Chooser: the default is
  **inactive** via classic-PRAM SPConfig (XPRAM `$13` = `$22`, port B
  nibble 2 = useAsync; 1 = useATalk — Apple supermario `BeforePatches.a` /
  Patches note #1032330). `.MPP` then never opens LocalTalk. XPRAM
  `$E0-$E3` is only the LAP connection selector ('atlk' id, 0 = built-in)
  and **cannot** disable AppleTalk (a bad id falls back to built-in).
- **An 040 board's SCC access waits for the VIA clock** on the Quadra 605
  and 630 (`viaSync()` before the access, MAME's `via_sync` in
  `f108.cpp`/PrimeTime): without it an SCC read cost nothing and the ROM's
  TimeSCCDB calibration came out nine times MAME's. It is withheld on the
  djMEMC and Quadra 700 boards, where the same sync loses the ADB mouse
  (`TODO.md`). Gate: `calibration_040_etalon`.
- Gates: `scc_ext_test`, `scc_baud_test`, `scc_engine_test`,
  `llap_loop_test`, `llap_address_defense_test`, `ltoudp_test`,
  `llap_two_system_etalon`, `atalk_stack_test`, `afp_server_test`,
  `pap_server_test`, `print_queues_test`, `macip_gw_test`.

### 3.8bis The raster beam (`VideoBeam.h`)

The scan position and the row schedule every converted decoder renders
against (`docs/LLE_VS_HLE.md` § 1.1, landed 2026-08-02).

**It owns no clock.** Each platform already accumulates CPU cycles into the
current frame to generate its VBL — `framePos_` in `V8Memory`,
`SonoraMemory`, `VaspMemory`, `RbvMemory`, `MacIIMemory`, `TobyVideo`,
`Dafb`, `Valkyrie`. `VideoBeam::setPos()` adopts that accumulator, so there
is exactly one source of frame time and the VBL edges stay untouched. Adding
a second clock here would be the easy version and the wrong one.

Geometry is `(frameCycles, activeCycles, totalLines, visibleLines)`.
`line()` is derived from `totalLines` (blanking included, for registers that
expose a position); the **row schedule** is derived from `activeCycles`
instead — deliberately independent, so a decode height that does not match
the modeline's line count (a 640×480 surface on the V8's 407-line modeline)
still emits every row exactly once per frame.

Decoder contract: `decodeRows(out, y0, y1)` renders half-open row runs into
a persistent surface; `raster(out)` sets the geometry, calls `setPos()`, and
pumps. `decode()` (whole frame, state as of now) stays for stills and tests.

**`frameCount_` is required, not decorative.** A caller that samples once per
frame at a fixed phase — which the machine loops are — cannot be served by
the position alone: it is modulo, so a whole elapsed frame reads identically
to no time at all and the row cursor never advances. Every memory class that
owns a frame accumulator therefore carries a completed-frame counter, and it
is real machine state (serialized). The beam treats a position decrease *or*
a sequence change as a wrap. A wrap stays pending through later position
samples until `pumpRows()` emits the old tail and the new head. Repeating
the same geometry after clamping the active span preserves the cursor.
A mode change or loss of valid geometry discards the old cursor and any
pending tail.

The row cursor inside `VideoBeam` is **not** serialized — a pure cache,
re-derivable from the accumulator and the surface (`SaveState.h`'s rule); a
restore self-heals on the first sequence mismatch.

Gates: `video_beam_test` (schedule), `v8_raster_test` (behaviour).

### 3.9 DAFB / Antelope

`Dafb.h/.cpp` (split out 2026-07-21 — one concern per file; each machine's
VRAM window and holding-port protocol stay with its bus decoder). Used by
Q605/MEMCjr, Centris/djMEMC and the Quadra 700's discrete cell.

MAME-parity pass (2026-07-21): the Swatch CRTC timing registers drive
`recalc_mode()`-derived geometry (`dafbHres/Vres`), the clock generator's
bit-banged word sets the pixel clock, and frame/VBL timing follows the
guest's programmed `htotal×vtotal/pclk` (OS 8.1 programs 896×525 at
30.25 MHz). Extended monitor sense (drive pins + ext-code readback), the
Swatch display-disable bit, VBL/cursor interrupts, CLUT and RAMDAC-selected
1/2/4/8/16/24-bit modes are all `dafb.cpp` semantics.

**The clock generator is per flavour** (`Dafb::Clockgen` ctor variant,
2026-07-27) — and one decoder for all three was not merely incomplete:

| Flavour | Machine | `dafb.cpp` | Wire |
|---|---|---|---|
| **Gazelle** | MEMCjr (Q605) | `:1322` | serial word at `$3C3` |
| **DP8534** | djMEMC (Centris/Quadra) | `:1197` | MSB-first bitstream into `$303`, committed by any write to `$313`, decoded as five bit-reversed bytes → P/RCNT/NCNT |
| **DP8531** | discrete DAFB (Q700) | `:884` | nibble registers at `$3n3`, latched by register 15 → R/P and the A/B swallow-counter split of the N modulus |

The DP8531's register-12 nibbles land on `$3C3`, which **is** the Gazelle's
own serial port — so the shared decoder used to latch a Quadra 700 pixel
clock out of unrelated data, and silently froze the Centris/Quadra pclk.
Real ROM values, visible with `POM68K_DAFB_CLOCK_TRACE=1`: Centris 650 →
30.26 MHz, Quadra 700 → 25.175 then 30.24 MHz.

`q605_dafb_test` pins register/depth/reset/CRTC/sense **and all three clock
generators**; the 256-colour Finder is proven live by `q605_boot_etalon`
(mode 3, base `$1000`, stride 1024). `q605_trace --dafb-io N` gives DAFB and
MEMCjr holding-port traffic its own trace budget. Remaining gaps: no VRAM
arbitration (audited 2026-08-03: no oracle — MAME's four video devices
model none either; `docs/LLE_VS_HLE.md` § 1.1), VBL line hard-coded at 480
(as in MAME).

---

## 4. JIT — the second execution engine

`src/jit/` (`JitEngine`, `JitBackend`, `JitIr`, `JitCodeBuffer`, `JitGuard`,
`JitCpuSeam.h`, `backends/` = `threaded`, `direct040`
(`JitBackendDirect040.cpp`) and `native040` (`JitBackendNative040*.inl`)).
The fork's code generators `JitBackendX64`/`JitBackendA64` stay in the tree
for reference but are removed from every build
(`cmake/Pom68kJitStage.cmake`).

**Design, invariants, measurements, the block-cache attribution, the
native backends, the inline data TLB, block linking and the full environment
table are in `src/jit/POM68K_JIT.md`** — that file is authoritative and this
section deliberately does not restate it. Its opening box gives the state on
`main`, rebuilt on Dirk Hoffmann's core by stages (S1 to S5); the body
below the box describes the engine as it ran on the fork (`0139930a`). The four-point extension the
engine needs inside the vendored core is in `extern/moira/POM68K_VENDOR.md`
§ *JIT seam*. What belongs *here*, because it is about the rest of the tree:

- **It is a second engine, not a replacement.** It runs a family by default
  only where a backend measured faster than the interpreter and the
  family's tier is green under it (owner's ruling 2026-12-10,
  `jit::Engine`'s constructor): today the 68040, on `native040` (stage S5,
  since 2026-12-25) or `direct040` where it is not built, and the 68030 on
  `native030` (stage S6b, AArch64 since 2026-12-28, x86-64 since 2026-12-30).
  Both native backends are compiled for AArch64 and x86-64 targets, each slice
  of a Universal macOS build and Windows x86-64 included. Where `native030`
  is not built, the 68030 starts on the interpreter (`threaded` measured 6.0 % slower,
  `CHANGELOG.md` 2026-12-11). The engine does not execute the 68000 or the
  68020 at all. An explicit `x64` or `a64`, the fork's generators, is an
  unknown backend and falls back to `auto`. On the fork (0.3.5's engine)
  both generators were `auto`'s choice for the 68030 and the 68040
  (`CHANGELOG.md` 2026-08-18 to 2026-09-06).
  The GUI **CPU** menu switches it live (through the machine thread's command
  queue, so the swap lands between two instructions), and
  `POM68K_CPU_ENGINE=interp|jit` overrides the family default. The
  interpreter remains an explicit etalon tier and the accuracy oracle.
- **Configuration is per engine, not live process state.**
  `ProcessEnvironment` captures one startup map and the product decoder behind
  `RuntimeConfig` resolves
  every JIT knob from it; after backend selection the engine resolves
  the native defaults for blocks/hot and publishes a const `ResolvedConfig`
  through `Context`. Every CPU wrapper and `Engine` require that
  snapshot by const reference: omission is a compile error, and unit fixtures
  which want deterministic policy must name `defaultResolvedConfig()`.
  Product code contains a single process read site, in
  `ProcessEnvironment.cpp`;
  autonomous gates capture their environment in `tests/JitTestConfig.h` and
  inject the resulting snapshot. Changing an experiment variable cannot
  mutate an already-running machine.
- **The IR owns meaning, memory, extensions and control.** `Instr::semantics`,
  `Instr::memory`, its copied extension words and its
  `DecodedEffectiveAddress` plans are filled together by `JitEngine::record`.
  Full 68020 index plans retain base/index suppression, distinct base/outer
  displacements and pre/post-indexed indirection; `ControlFlowPlan` carries
  target, fallthrough and return address. Backends lower those facts; they do
  not keep an ISA/EA/control decoder. On the fork both generators lowered
  the proved direct full-index subset for `LEA`, and A64 additionally
  lowered proved memory-indirect `LEA`/`JMP`/`JSR`, register-destination
  `MOVE` and read-only ALU sources. Their pointer access is explicit in the memory
  contract and precedes the resolved operand/stack access. `docs_test` enforces the
  boundary and `jit_backend_test` covers the reserved and variable-length
  forms.
- **Where it is wired.** The CPU wrappers carry a `jit::Engine`: the
  030s `Cpu030`, `SonoraCpu`, `VaspCpu`, `RbvCpu`, `MscCpu`, the 040s
  `Cpu040`, `CentrisCpu`, `Q700Cpu`, `Q630Cpu`, and — since 2026-08-06 —
  `Cpu020` (Mac II / IIx / IIcx / SE-30) and `Cpu68k` (Plus / SE / SE FDHD
  / Classic) and `IIfxCpu` (the IIfx). **Every CPU wrapper in the tree now
  carries one** — but since 2026-11-21 the engine executes the 68030 and
  68040 only (`jit::Engine::executionAvailable`, `POM68K_JIT.md` § 2.2): on
  a 68000 it was 6.8 % slower than the interpreter, on a 68020 the
  instruction cache handed it every fetch back. On those machines the GUI
  menu offers the interpreter alone, and the 68000's engine object only
  arms the interpreter's fetch window. The backends' masks today
  (each `caps()` is the source): `threaded` declares every family and is
  `auto`'s choice wherever no other backend is; `direct040` declares the
  68040 and is `auto`'s choice there where `native040` is not built or the
  host grants no executable memory; `native040` declares the 68040 and is
  `auto`'s choice there since 2026-12-25; `native030` declares the 68030 and
  is `auto`'s choice there.
- **…and what it is worth there**, because "wired" and "worth switching on"
  are not the same claim. On the current core, on the Quadra 605 bench in
  the release configuration, `direct040` took 18 to 22 % less time than the
  interpreter on the x86-64 host (2026-12-22, two runs a cell, host not
  quiet) and 24 to 34 % on the M4 (2026-12-16 to 2026-12-18), depending on
  run length; `native040` 68 % less than `direct040` over 3 000 frames,
  40 % over 8 000 on the x86-64 host (2026-12-22), 62 % and 36 % on the M4
  (2026-12-18 (third), its emitter unchanged since)
  (`CHANGELOG.md` 2026-12-16 to 2026-12-22). On the 68030
  `native030` took 15 to 47 % less time than the interpreter on the M4, by
  board and run length (`CHANGELOG.md` 2026-12-28), and 60 to 67 % less on
  the LC II bench since 2026-12-29. On the 68020 and the 68000 the engine lost or
  did nothing on a fixed budget (2026-11-21) and no longer runs there. The
  fork's figures (68040 ×5.0, 68030 ×1.21 under the native generators) and
  their method are in `POM68K_JIT.md` § 2.2 and § 3.
- **The compacts are the one family where the window is not free** — and
  the window, armed by the interpreter, is all that is left of the engine
  there. Moira's
  `SYNC(x)` macro is a no-op on `Core::C68020` only — which covers the
  68020, 030 and 040. On `Core::C68000` it is real, `MOIRA_PRECISE_TIMING`
  is on, and the Mac Plus carries the tree's only cycle-exact timing claim
  (`sst68000`, 1 000 058 vectors *with cycles*). On the fork,
  `pomJitFetch000` replaced the bus read and nothing else, and the contention
  `Cpu68k::applyContention` charges from inside `read16()` was handed back
  through `Moira::pomJitSetBusStall`. Neither exists on Dirk's core: an
  instruction word is a bus cycle of his core charged by `Cpu68k::read16`,
  and what remains of the window is `MacMemory::read16` serving a word
  wholly inside the ROM window from the ROM image (`POM68K_JIT.md`, stage
  S2a). Gates: every
  compact boot etalon (the interpreter arms the window by default), and the
  decisive `jit_lockstep_68000_test` — a Mac Plus on the bare bus and one
  with the window, stepped together with **`clock`** compared at every
  checkpoint (2.5 M of them over ~646 M guest cycles, one per instruction
  for the last 100 000) — with `jit_program_fuzz_000_test` /
  `_000_trace_test` on random programs. Deleting the contention charge made
  the lockstep red at step 982 402; deleting a `SYNC(2)` at step 0.
- **A harness on this family must raise the VBL itself.** `MacMemory::tick()`
  does not generate it — `MacFrameClock::runFrame()` raises VIA CA1 between
  two `runUntil()` calls (`MacFrame.h`). A stepping loop built on
  `runCycles()` alone delivers no vertical blank, and the machine spins in
  early boot with the overlay still up: hundreds of millions of cycles that
  look like a boot and execute nothing but ROM. `jit_lockstep_68000_test`
  shipped that way for one round and passed its own negative controls; it
  now reproduces `runFrame()`'s shape and asserts its reach (overlay down,
  IWM polled) before reporting success.
- **Check that it is doing something, not just switched on.**
  `POM68K_JIT_VERBOSE=1` prints a retired / window-covered / arms / failed
  line at teardown. It exists because the compacts' first wiring reported
  itself ON while retiring **zero** instructions: their main loop is
  `runUntil()` (`MacFrameClock` subdivides a frame into 16 absolute
  targets), not the `runCycles()` every other family uses.
- **The `threaded` backend generates no code and is always compiled and
  always usable**, so `POM68K_JIT_BACKEND=auto` never fails to produce a
  working engine — Emscripten and hardened kernels included.
- **What the rest of the tree owes the JIT.** Three things invalidate a
  cached window or block, and all three are hooks *outside* `src/jit/`:
  a write into a physical page holding translated code (`jit::CodeGuard`'s
  page map, hooked into the memory maps' `write8`/`write16` — hence the
  `#include "jit/JitGuard.h"` at the top of every `*Memory.h`); a change of
  the address map itself (boot-overlay flip, a *read* side effect, so it
  calls `jitMapChanged()` directly, [§1.2](#12-family-wide-invariants));
  and a change of translation (`Moira::pomJitMmuGen`, bumped by every ATC
  flush and TTR write).
- **Gates.** `ctest -L jit` combines asset-free protocol/lockstep coverage
  with machine boot twins running under the accelerated engine. Native-only
  locksteps register only on the host that can execute their backend. The
  exact roster and current host split are generated in `STATUS.md`;
  `src/jit/POM68K_JIT.md` §5 explains what each gate proves.

---

## 5. Environment knobs — the complete list

Derived from the code — the same harvest `config_test` performs, every
`POM68K_…` **string literal** in the three directories it scans:

```bash
grep -rhoP '"\KPOM68K_[A-Z0-9_]+(?=")' \
     src/ tests/ extern/moira/Moira --include=*.h --include=*.cpp | sort -u
```

`config_test` prints the current count. Match on the literal, not on `getenv`:
the complete startup surface is declared by `StartupOptions.h` and resolved
into typed immutable snapshots, including `JitConfig`; a `getenv`-anchored
pattern misses most of it. **Re-derive rather
than extend by hand** — the two cross-checks that built this list found 22
and then 12 knobs the code read that no document mentioned.

The prose below explains behaviour; [`config_knobs.tsv`](config_knobs.tsv) is
the exact lifecycle registry. Its rows contain no wildcard and classify each
literal as `product`, `diagnostic`, `test` or `chantier` (`config_test`
prints the split). A product row cites at least one configured regression gate; a permanent
diagnostic or test row names the source file that owns it; a chantier row names
the document and closeout topic that decides its removal or graduation.

Knobs that test only for *presence* — `POM68K_NOFPU`, `POM68K_FLOPPY_RO`,
`POM68K_Q605_NOFPU`, `POM68K_CENTRIS_FPU` /
`_BAREFPU`, `POM68K_Q630_LC040` / `_BAREFPU`, `POM68K_Q700_LC040` /
`_BAREFPU`, `POM68K_LTOUDP`, `POM68K_CENTRIS610`, `POM68K_PERIPH_STATS`,
`POM68K_NO_CDBAY`, `POM68K_NO_AGENT_AUTOSTART`, `POM68K_JIT_REQUIRE_NATIVE`,
every `*_TRACE` — **activate on `=0` too**. Setting one to zero to turn it
off is the trap; unset it instead. The knobs that do honour `=0` say so
below.

**Session files** (`--session=<file>` or a positional `<file>.pomsession`,
[`SessionFile.h`](src/SessionFile.h), 2026-10-10). A session file holds one
configured machine: profile, ROM and boot media, engine and backend, FPU,
firmware provenance, the DaynaPort card, AppleTalk/LocalTalk and the hub's
service names, serial endpoints, startup floppy, IDE disk, monitor, kiosk,
CRT preset, turbo, audio and drive sounds. Guest execution state stays in
`.pomss`. It is not a second configuration path: every key maps onto an input
`RuntimeConfig::parse` already reads — a relaunch argument
(`--machine-profile=`, `--daynaport=`, `--firmware-override=`, `--atalk-*=`),
a `StartupOptions.h` value, or the positional ROM/media — through one table
in `SessionFile.cpp`. `main` reads the file once, before any machine exists,
and refuses it whole with every error listed by line (unknown or duplicate
key, invalid value, missing or unsupported `pom68k-session <n>` line, missing
input file). Precedence is **command line > session > environment >
default**: session arguments are consumed before the command line's, session
startup values replace the environment's (`0` *removes* a presence knob, the
trap above), and positional ROM/media on the command line replace the
session's whole set. Relative paths resolve against the file; the writer
keeps paths below the file's directory relative, so a directory moved whole
reopens. The writer validates the temporary file in that same directory
before replacing an existing session. A missing medium or invalid setting
leaves the previous session intact. Keys and values occupy one line and
cannot contain NUL. The session parser converts decimal DaynaPort IDs to
canonical text so that `02` selects ID 2 even though a leading zero disables
the card on the command line. `MachineFactory` refuses a session whose ROM starts another profile
than the one it names. The relaunch line carries `--session=<file>`, not its
expansion, and a disk-swap relaunch keeps it. « Machine → Session » saves
the running machine (`SessionCapture`: the startup configuration with the
GUI's live engine, card, hub names, display and drive-sound choices written
over it; media are those the machine booted with) and lists the directory's
sessions; opening one is a *verbatim* `--session=` relaunch, so this
machine's card and hub names are not appended to it. Gates:
`session_config_test`, `gui_machine_window_test`, `gui_session_smoke_test`.

**Machine selection** (README documents these in prose):
`POM68K_MACII_MODEL`, `POM68K_LC3_PLUS`, `POM68K_AIO_ID`, `POM68K_IIVI`,
`POM68K_Q605_ID`, `POM68K_CENTRIS_MODEL`, `POM68K_CENTRIS610` (legacy
alias), `POM68K_Q700_MODEL` (`q700` / `q900` / `q950` on the discrete-040
board — the GUI menu sets it before relaunching, and a `$3DC27823` ROM
overrides it: that dump IS a Quadra 950 whatever the environment
inherited), `POM68K_Q630_ID`, `POM68K_MONITOR` (on Niagra/Pangola,
`640` attaches the external 13-inch RGB display; `0` disconnects it).
At startup these spellings are normalized into the eight `SnapMachine` fields
of `MachineSelectionConfig`; neither `MachineFactory` nor `GuiShell` receives
the raw map. The menu's current marker uses the session snapshot itself and a
selection is relaunched as `--machine-profile=<slug>`, which overrides the
legacy environment spelling without modifying the current process.

**CPU configuration** — one family per line. `ProcessEnvironment` captures
these values once; `RuntimeConfigCore` parses them into `CoreConfig`, then the
result passes through the `RuntimeConfig` composition root and the platform
composer to the CPU and memory objects; the components do not read the process
environment. Board-memory constructors are the local fan-out roots for the
complete aggregate. Leaf contracts stay narrower: CPU wrappers consume
`CoreCpuConfig` (`Cpu040` also receives `CoreDiagnosticConfig`), ADB/Cuda
consume firmware/peripheral views, and PG&E consumes `CorePeripheralConfig`.
Every one of those constructor contracts is mandatory: board roots accept
`CoreConfig` first, configured CPU leaves require their view, and PG&E requires
its peripheral view. Unit fixtures which want deterministic empty policy name
the sole `defaultCoreConfig()` explicitly; there are no section fallbacks.
`docs_test` rejects both a whole-`CoreConfig` reference in leaves and any
defaulted policy parameter. Only the Q605 pair was documented before 2026-07-31:

| knob | effect |
|---|---|
| `POM68K_Q605_NOFPU` | 1 = 68LC040 + soft 68882, 2 = bare `FPUModel::NONE` |
| `POM68K_Q605_CACHE_BOOST` | throughput scaler (guest cycles per machine cycle), default **4** |
| `POM68K_CENTRIS_FPU` / `_BAREFPU` / `_CACHE_BOOST` | the same three for `CentrisCpu` |
| `POM68K_Q700_LC040` / `_BAREFPU` / `_CACHE_BOOST` | …and for `Q700Cpu` |
| `POM68K_Q630_LC040` / `_BAREFPU` / `_CACHE_BOOST` | …and for `Q630Cpu` |
| `POM68K_CACHE_BOOST` | the **five** 030 CPUs — `Cpu030`, `SonoraCpu`, `VaspCpu`, `RbvCpu`, `MscCpu`. Boost 1-64 default 4; the per-class defaults live in the headers (`Cpu030.h` `cacheBoost_` and siblings) |
| `POM68K_FLOPPY_BOOST_GATE` | `=0` disables the floppy boost gate on the `Swim1` 030s (`Cpu030`, `RbvCpu`, `VaspCpu` — **not** `SonoraCpu` or `MscCpu`, which never read it) — the boost then compresses the Sony denibble path below the IWM's 14-tick hold and GCR mounts fail with badDCksum (the pre-2026-08-05 defect, kept reproducible for `lcii_sony_trace`) |
| `POM68K_JIT_040_LINE_READ` | `=0` disables only native reads from published physical 040 D-cache lines; attribution control, default on when the architectural cache is active |
| `POM68K_JIT_040_LINE_WRITE` | `=0` disables native sole-access copyback write hits (including BSR return-address pushes) while retaining native line reads; exact-path attribution control, default on when the architectural cache is active |
| `POM68K_JIT_040_LINE_PAIR` | `=0` disables the atomic two-proof native path for hot longword MOVE pairs (`$2F38`/`$21DF`) while leaving independent line reads/writes enabled; attribution control, default on |
| `POM68K_JIT_040_LINE_STATS` | `=1` emits separate diagnostic native read/write hit counters; the cache-on native locksteps require both enabled paths to be exercised |
| `POM68K_PERIPH_STATS` | count the peripheral catch-up path (Cpu040; Cpu030 keeps the same counters behind `setPeriphStats`, split by the door each flush came through — sync, stall, chunk, board — and the two fixed-cycle rigs print them under `POM68K_BENCH_PERIPH_STATS=1`): catchUp/flushTicks/mem.tick calls + cycles per call, printed at exit. The old `POM68K_PERIPH_BATCH` knob is GONE — fixed batching was replaced by event deadlines, on every board but the IIfx (`docs/LLE_VS_HLE.md` § 1.2) |
| `POM68K_NOFPU` | no 68881/68882. Captured by `ProcessEnvironment`, parsed by `RuntimeConfig` and injected into the V8, Toby and Sonora-family composition units (`PlatformV8.cpp`, `PlatformToby.cpp`, `PlatformSonora.cpp`). The 68040 families have their own `*_LC040`/`*_NOFPU` knobs above |
| `POM68K_Q605_EVENT_SCC` / `_SCSI` | per-device event-deadline splits on the MEMCjr board (`RuntimeConfig`, parsed `!= '0'`, then injected into `Q605Memory`) — same family as the `*_EVENT` pair above |

**Devices and subsystems**: `POM68K_EGRET_LLE`, `POM68K_CUDA_LLE`,
`POM68K_CUDA_FW` (`<path>` = load THIS dump for the Egret/Cuda MCU, ahead of
the board's own candidate list — since 2026-08-14 honoured on **all seven**
Egret/Cuda platforms rather than only the V8, and surfaced as the
Peripherals window's per-device picker. The name covers both MCU flavours;
it predates the generalisation and is kept rather than renamed under a
documented script. An unusable path warns and falls through to the factory
list — a diagnostic left in the environment must not stop a machine
booting), `POM68K_ADB_FW` (the same for the PIC1654S ADB transceiver),
`POM68K_ADB_LLE`, `POM68K_TOBY_DECL` / `POM68K_TOBY_DECL_LLE` (the Toby
video card's declaration ROM on the Mac II, IIx, IIcx and IIfx: `<path>` =
load THIS 342-0008-a dump ahead of `roms/342-0008-a.bin` and the archive
layout; `0` = run the synthetic fallback even when a dump is present. Chosen
and reported through `fw::select` like the MCU dumps — `TobyDeclChoice.h` —
so the Peripherals window shows which one the card carries, states what
the substitute cannot do (System 7.5.5 never leaves « Welcome to
Macintosh »), and applies a change by relaunch as `--firmware-override=toby:`),
`POM68K_ADB_KBD_ID` (`AdbLine`'s
power-on keyboard handler ID: 1 = Apple Standard, the default, 2 = Extended
Keyboard II, 3 = the extended protocol with distinct right-hand modifier
codes — a guest can select any of them itself with a Listen R3, this only
moves the reset value), `POM68K_APPLETALK`,
`POM68K_SHARE_DIR` (the AFP folder; the rest of the services' identity has
no knob — it is edited live in the AppleTalk window and travels on the
relaunch line as `--atalk-<key>=`, `RuntimeConfigNetwork.cpp`, which also
overrides this variable through `--atalk-share=`), `POM68K_ATALK_WIRE_BOOST`,
`POM68K_LTOUDP`,
`POM68K_SERIAL_MODEM` / `POM68K_SERIAL_PRINTER` (`pty`, `tcp:<port>` or
`terminal` = connect the SCC A modem port / SCC B printer port to a
non-blocking host endpoint — PTY on macOS and Linux, loopback TCP on every
desktop host, BSD sockets or Winsock 2 behind one socket layer in
`SerialHostTransport.cpp` — or to the « Serial ports » window's own terminal
(`SerialTerminal.h`); `tcp:0` selects a free loopback port and the actual
endpoint is printed. Printer serial is refused while AppleTalk or LToUDP owns
channel B, and the window says so, as it does for a port already in use. The
window's terminal OBSERVES a pty/tcp port, mirroring only the bytes the SCC
actually took, so it never draws from what the bridge is owed. It is the
ENDPOINT of a `terminal` port. Its 4096-byte queue drains only into free
slots of the SCC's three-byte FIFO (`pumpSerialChannel`). The byte-stream
API `send` returns the number of bytes accepted. The window uses `sendLine`
to reserve space for the whole line and optional CR under the queue lock.
Only adjacent CR and LF from the same direction share a line ending.
Clearing the 16 KiB history resets its eviction count and preserves the
port's lifetime traffic and transport loss counts. The 100 scenarios in
`tests/SerialTerminalCases.h` run under `gui_windows_test`. `scc_serial_host_test` gates PTY and TCP
round trips, disconnect/reconnect, partial writes, saturation and both
terminal roles; it also passes as a Windows build, under wine and on a
Windows host under MSVC. `q605_serial_etalon` has a real Serial Driver client
(`dev/serprobe`) exchange a hello, a 6000-byte burst and an order-sensitive
receipt with the terminal on Mac OS 8.1),
`POM68K_FLOPPY` (image path), `POM68K_FLOPPY_RO`,
`POM68K_VIDEO_CARD` (`toby`, the default, or `8-24` = fit the Display
Card 8•24 in slot 9 of the Mac II, II FDHD, IIx and IIcx,
`CorePeripheralConfig::videoCard`; its 341-0868 dump is required, other
spellings refuse to start, the SE/30 ignores it with a note, and a
session's `video-card` key carries it; `POM68K_MONITOR` = `512`, `640`,
`832` or `1152` picks the card's colour monitor),
`POM68K_SE_SECOND_FLOPPY` (`1` = fit the SE / SE FDHD's second internal
mechanism on VIA1 PA4 high, `CoreStorageConfig::secondInternalFloppy`;
ignored by every other board; the relaunch argument
`--se-second-floppy=0|1` overrides it, and a session's `se-second-floppy`
key carries it. The Disks window gives the fitted drive its own live row,
drive index 2 of `MachineHost`, and stages fitting or removal with a
relaunch, since the ROM probes the line once at boot), `POM68K_FLUX_JITTER`
(`<pct>` = displace every flux edge the SWIM separators read by a
deterministic ± pct % of one nominal cell, clamped to 45 — the opt-in
jitter model of the § 1.3 flux plan; 0/unset = ideal edges, the default,
injected into each `SonyDrive`), `POM68K_DRIVE_SFX`
(`0` = silence the drive FX), `POM68K_NO_CDBAY` (`=1` = do **not** give the
machine the default empty CD drive the Disks window's CD row needs; every
platform with an `attachCdromEmpty` boots with one since 2026-08-15, which is
what makes a disc insertable live instead of staged + rebooted — set this to
compare a bus against a pre-2026-08-15 capture, `DiskBays.h ensureCdDrive`),
`POM68K_NO_AGENT_AUTOSTART` (`=1` = do **not** put « POM68K Disques » into
the boot volume's Startup Items at launch; by default the agent's MacBinary —
a fresh Retro68 build in `dev/scsiagent/build/`, else the copy shipped in
`share/` — goes into the work clone of a reference volume, never into a
user's own image unless `--guest-agent=1` or the Disks window asks,
`GuiAgentAutostart.h`, § 3.4bis),
`POM68K_SCSI_DDM_TEMPLATE`,
`POM68K_IDE` (`<path>` = the raw image, 512-byte sectors and partition map
and all, to put on the ATA port — Quadra 630, LC/Performa 580 and
PowerBook 150; ignored elsewhere, write-back on. The 150 also boots a bare
HFS System 7.5.5 volume using its ROM-resident `.ATDrvr`; F108 uses the
disk's Apple ATA driver — [§3.3](#33-scsi-ncr-5380)),
`POM68K_SCSI_INQUIRY` (`pom68k` = report the emulator's own INQUIRY strings
instead of the Apple-branded Seagate the guest's own disk tools expect —
[§3.3](#33-scsi-ncr-5380)), `POM68K_DAYNAPORT` (`<id>` = put a DaynaPort
SCSI/Link at that SCSI ID on every machine's bus; a value outside 2-6 — or a
non-numeric one — lands on the default ID 3 (ID 1 is refused too), `0` or
unset = no card (`decodeDaynaPortId`, `RuntimeConfigCore.cpp:177-181`, attached
through `configureScsiBus`; the relaunch argument `--daynaport=<id>` is read by
the same decoder and overrides the variable — `RuntimeConfigRelaunch.cpp`) —
[§3.3bis](#33bis-what-else-can-live-on-the-bus-scsitarget--daynaport)),
`POM68K_FIRMWARE_ROOT` (`<dir>` **replaces** both default search bases
`./` and `../` for every dump `FirmwareManifest::verify` looks up —
`FirmwareManifest.h:47-51`; a path that does not hold `roms/…` makes every
MCU fall back to HLE, which is the point when qualifying a packaged build).

**Product / LLE-AArch64 mode** — the `--lle-aarch64` promise, captured by
`RuntimeConfig` and passed directly to `lle::beginSession` and the JIT policy:
`POM68K_LLE_AARCH64_FULL` (`StartupOptions.h:107-108`, consumed by
`lle::beginSession`, `LleSession.h:93`; the run must be on the
AArch64 code generator with every MCU on real firmware, and any HLE
fallback disqualifies it; that generator is in no build on the current core,
so `GuiHostServices::qualify` refuses every such session today) and `POM68K_LLE_AARCH64_CHECK_ONLY`
(`--lle-aarch64-check`: run the preflight, print, exit 0 without opening a
window). Both honour `=0`. The gates that exercise them (`lle_a64_…`) are
behind the OFF-by-default CMake option POM68K\_PRODUCT\_LLE\_GATES —
[§6](#6-test-tiers-and-gates).

**Duo / PG&E** — behavioural ([§2.11](#211-msc--pge-power-manager--powerbook-duo-230-210-250)):
`POM68K_PGE_SPINUS` (host stall per /PMU_REQ edge, µs, default 80, `0` =
off). The per-edge and per-byte interrupt routes, unconditional RDRF,
charger-off and ADB-mouse routes are retired below after measured failures.
Diagnostics:
`POM68K_PGE_TRACE`, `POM68K_PGE_HSHAKE` (REQ/ACK + INT-line
transitions), `POM68K_PGE_SPIBYTES`, `POM68K_PGE_TRAP=<hexbyte>`,
`POM68K_PGE_TBTRACE` (what the firmware reads out of the trackball
counters, and how often), `POM68K_PGE_ADBTRACE`, `POM68K_PGE_PCCOUNT="hex,…"` /
`POM68K_PGE_PCWIN="lo,hi[;…]"` / `POM68K_PGE_PCHIST="lo,hi"` (MCU-side
PC counters / windowed hit log / 256-byte-bucket histogram). The
`duo_trace` harness adds `DUO_CKPT`, `DUO_PMLOG`, `DUO_PCCOUNT`,
`DUO_DUMPAT`, `DUO_KEYAT`, `DUO_PGEWATCH`, `DUO_SRAMDUMP` (its header
documents them).

**JIT**: `POM68K_CPU_ENGINE`, `POM68K_DATA_WINDOW` and the whole
`POM68K_JIT_*` family — see `src/jit/POM68K_JIT.md` § 6. **That table is
authoritative** and was itself corrected on 2026-07-31.
Use `POM68K_JIT_PROFILE=production|conservative|instrumented` for normal
operation; individual variables remain explicit attribution overrides.

**Quadra 900/950 ("Eclipse", on the Q700 board — M7 closed 2026-08-02)**:
ADB is fixed to the SWIM IOP's measured bit-banged wire;
`POM68K_Q900_IOPBRK` dumps either IOP's 65C02 PC/SP trail
at its first `BRK` — the tool that closed M7, kept for the next one;
`POM68K_Q900_IOP_TRACE` (`=<max lines>`, every host-window touch; a bare
`=1` means 600 lines, which the first firmware upload exhausts),
`POM68K_Q900_IOPWATCH` (`=<hex>`, names every writer of one IOP RAM byte —
65C02, host window or DMA; written for a SWIM IOP that returned through a
corrupted stack frame), and the test-side `POM68K_Q900_IOPDUMP`
(`q700_boot_etalon`).

**Diagnostics** (stderr traces, no behavioural change unless stated):
`POM68K_ADB_LLE_TRACE`, `POM68K_ADB_PIC_TRACE`, `POM68K_KEY_TRACE`
(machine-thread heartbeat + a one-shot spin dump), `POM68K_FPU_LOG`,
`POM68K_FREEZE_PROBE`, `POM68K_DAFB_CLOCK_TRACE`, `POM68K_SCSI_LAT`,
`POM68K_CD_TRACE`, `POM68K_SCSI_TRACE` (EVERY CDB the guest issues, with a
sequence number, LBA and count — the instrument that told the Duo's
"never wrote the catalog" apart from "never touched the disk again"),
`POM68K_SE_VIA_TRACE`, `POM68K_ATALK_DEBUG`,
`POM68K_MACIP_DEBUG`, and the IIfx trio `POM68K_IIFX_IO_TRACE` (unknown
I/O touches), `POM68K_IIFX_SCSI_TRACE` (5380/SCSIDMA registers with PC),
`POM68K_IIFX_ADB_TRACE` (ADB line-state transitions + decoded commands).
`POM68K_TURBO` = 1 starts the machine thread in the GUI's fast-forward (the
menu still toggles it), so a measurement can start every arm the same way
(2026-09-07). `POM68K_SPEED_LOG` = 1 prints the GUI menu's half-second real-time ratio;
`POM68K_SPEED_LOG_SKIP` = N discards N updates and
`POM68K_SPEED_LOG_COUNT` = N closes the GUI after N printed samples.
`POM68K_INPUT_RECORD` = `<path>` starts the session with its input journal
already recording (`src/InputJournal.h`): the machine thread snapshots the
machine to `<path>.pomss` and stamps every applied mouse/key/media command
with its machine clock, so the session replays bit-deterministically from
the snapshot (`tests/InputReplay.h`; format + determinism gated by
`input_journal_test`, the applyCmds tap and the start/stop slot by
`machinehost_test`). The same recorder is on the **Machine menu** —
Start / Stop recording (`recordingMenuItems` in
`GuiShellCommon.h`, all thirteen families): start/stop are queued like a
save-state request and performed by the machine thread between two quanta,
and the menu form derives `<state base>-YYYYMMDD-HHMMSS.journal` beside the
boot volume so successive recordings never overwrite one another. Sessions
recorded with the AppleTalk hub or the LToUDP cable active carry a
`network 1` note — outside traffic does not replay.

The v1 reader accepts LF and CRLF, with up to 65,536 bytes per record
excluding LF. Use single spaces between event fields. The path retains
all spaces after its separator. Clocks are nonnegative decimal integers
in signed 64-bit range and may repeat or increase. Event arguments are
signed 32-bit decimal integers. Only emitted keys represent a paste.
A missing `end` leaves an incomplete session ending at the last event
(or `start` for an empty session). A malformed record or any nonempty
record after `end` rejects the whole journal and clears the result.

`POM68K_AUDIO` = 0 disables the host device and its audio-clocked pacing as an
attribution arm; it is not a product-speed result. The reproducible Pi/GUI
protocol is in `docs/RASPBERRY_PI.md` § 3.
`POM68K_PERF_HOST_PROFILE` (performance-policy identity written to JIT
metrics, `src/jit/JitMetrics.h:27` — semantics in `POM68K_JIT.md` § 6).
Three legacy non-prefixed diagnostics predate the namespace and are kept
as-is: `EGRET_CMD_LOG`, `RTCDBG` and `SCCDBG`, declared with the rest in
`StartupOptions.h`. The core itself reads no environment.

**Test-only knobs** — read by a gate, never by the emulator; listed so the
next person greps once instead of twice: `POM68K_AIO_EGRET`,
`POM68K_IICX`, `POM68K_MACII_020`, `POM68K_COMPACT_MODEL`,
`POM68K_Q630_ROM`, `POM68K_DUO_MODEL` (select the MSC PowerBook model on
`duo230_boot_etalon`), `POM68K_BOXID`, `POM68K_SENSE`, `POM68K_DIAG`.
The MSC boot gate also reads `POM68K_PB150_IDE` (`1`) to boot the PowerBook 150
from IDE without a SCSI boot disk, `POM68K_PB150_FLOPPY` (`1`) to mount a
generated 1.44 MB HFS floppy through `.Sony` after Finder starts, and
`POM68K_MSC_INPUT_TRACE` (`1`) to trace PG&E ADB/trackball activity and SWIM I/O.
The 128K/512K reproducer (`tests/mac128k_boot_etalon.cpp`, built on demand,
[§2.1](#21-68000--pal-glue--mac-plus-se-se-fdhd-classic)) adds
`POM68K_MAC128K_MODEL` (pick `mac128k` / `mac512k`),
`POM68K_MAC128K_TRACE` (per-frame PC, overlay, track and the ROM's own
`MemTop`/`ScrnBase`), `POM68K_MAC128K_MEMPROBE` (RAM self-check through the
`$600000` alias), `POM68K_MAC128K_PPM` (dump the framebuffer as a PGM —
how the Sad Mac `$0F0004` was read off the screen) and
`POM68K_MAC128K_EXC` (trap the exception stubs at `$4001AA` and print the
vector, the faulting PC and the registers — what proved `$0F0004` to be
vector 5, a zero divide in the 400K spindle calibration, rather than the
RAM sub-test its encoding suggests). The beyond-boot sibling
(`tests/mac128k_mfs_etalon.cpp`: the Finder duplicates `Welcome!` on the
400 K MFS floppy and `src/MfsVolume.h` reads the copy back) shares
`POM68K_MAC128K_MODEL` and `_PPM` and adds `POM68K_MFS_ICON_X` /
`POM68K_MFS_ICON_Y` (where the desktop icon sits, default 472,105 on the
System 1.1 desktop) and `POM68K_MFS_TRACE` (the pointer's homing, one
quadrature step a frame — the 1.1 mouse driver scales a burst and a
sub-frame remainder never lands). The headless window gate
(`tests/gui_windows_test.cpp`, `tests/ImGuiHeadless.h`, § 6) reads
`POM68K_GUI_LABELS` (list every labelled ImGui item of a frame with its
rectangle — what a new click scenario is written from) and
`POM68K_GUI_TRACE` (the hovered window and ids at each step of a click).
`system_boot_etalon` (the Plus on a System floppy: the 6.0.5 cell, the
System 3.3 cells in drive A and drive B) dumps its final screen with
`POM68K_SYSTEM_BOOT_PPM` (`<path>` of a PGM); `lcii_boot_etalon` does the
same with `POM68K_LCII_BOOT_PPM`; every pixel-pinned boot etalon writes the
frame its pin hashed with `POM68K_PIN_PPM` (`<path>` of a PPM,
`tests/PixelPin.h` — look before re-pinning), `POM68K_NOFPU` (any value) boots it on a
bare 68030 without the 68882, and `POM68K_LCII_CLRFPU` holds HwCfgFlags bit
12 (`hwCbFPU`) clear once the ROM has stored it — a guest-memory poke, not
modelled hardware, which proves that bit is the only thing stopping a bare
LC II from reaching the Finder in that experiment (CHANGELOG 2026-09-17
(tenth)). The cold-start divergence was fixed on 2026-10-19: CPU-space
FC=7 accesses to an absent FPU now bus-error instead of reading RAM, so the
ROM clears the socket flag itself and elects `$CC00`. `v8_ramsize` holds
the CIR probe and MOVES fault cleanup; `lcii_nofpu_boot_etalon` holds the
unpatched Finder boot and the ROM's socket flag. The product still defaults
to a populated 68882;
these two knobs belong to the boot-gate investigation. The GUI's display knobs,
ported from NeoST on 2026-09-16 (`GuiDisplay.h`): `POM68K_KIOSK` (`1` =
start in cabinet mode — exclusive full screen on the primary monitor, no
menu bar, no window, mouse captured; Ctrl+Alt+F toggles at any time, Alt+F4 or
Ctrl+Shift+Q held ~0.7 s leaves) and `POM68K_CRT` (`off` | `light` |
`arcade` | `phosphor` — the CRT glass pass of `CrtEffectStack`, also the
« Display » menu and its « CRT settings » window; an uncompilable shader
leaves the raw screen and the menu says so).
`POM68K_MAC128K_EXC` exits 0 whether or not an
exception fires: it reports, it never judges, so it must not be registered
as a gate in that mode.
Purely test-local ones (`POM68K_MX`/`_MY`, `POM68K_TRAIL`, `POM68K_BERR`,
`POM68K_CD_BOOT`, `POM68K_BEYOND` (`sleep` also selects the Portable/PB100
Finder sleep, key wake and exact public-state replay leg),
`POM68K_BEYOND_IMG` (run a beyond-boot
gate against a volume its own list does not name — every "same machine,
other System" control needs it), `POM68K_HALT`, `POM68K_DUMP`,
`POM68K_OIDS_DUMP` (prefix for Oids native-media gate phase screenshots),
`POM68K_DUMPASM` (`lcii_sony_trace`: disassemble `addr:count` live-RAM
instructions after the run, for reverse-engineering the SuperDrive System
patch that owns the 1.44 MB MFM read path),
`POM68K_SPEEDO_FRAMES` / `POM68K_SPEEDO_TRACE`
(`lcii_speedometer_census`: move the selected family's frame cap, and print
the sampled result shape per poll — the pair that tells a slow benchmark
apart from a screen with nothing running on it, 2026-09-06),
`POM68K_SPEEDO_DISCOVER` (open, capture and cancel Speedometer's Benchmark
Mix, FPU and Color QuickDraw dialogs before the ordinary CPU phase),
`POM68K_SPEEDO_MODE` (`cpu` by default, or an individually attributable
`mix`, `fpu` or `graphics` family; graphics selects all five advertised
monochrome/2/4/8/16-bit rows),
`POM68K_RESTART_DISCOVER` (`lcii_restart_etalon`: hold the Spécial menu
open and dump it instead of restarting, to read item rows off the guest's
own screen), `POM68K_CHIME_FRAMES` (`lcii_asc_chime_etalon`: how many
boot frames of ASC output to capture, default 900),
`POM68K_TEACHTEXT_DISCOVER` (`compact_teachtext_etalon`: a `x,y;x,y` list
of Finder points to click-and-open, dumping each screen, to read a System 6
volume's window layout off the guest's own screen before scripting it),
`POM68K_KEYS_DEBUG` (`Q605ApplicationHarness.h`: print KeyMap while the
Slow Keys probe holds its key), `POM68K_CDINSTALL_DISCOVER` /
`POM68K_CDINSTALL_TRACE` (`q605_cdinstall_etalon`: after the installer's
Start, dump every 600 frames and press Return only when the screen has been
still, for N steps; and keep the CDB trace plus the last 53C96 register
accesses — the pair that read the Drive Setup stall of 2026-09-08),
`POM68K_CDINSTALL_MENU` (dump the CD Finder's Special menu held open, to read
the Restart row),
`POM68K_FRAMES`, `POM68K_MATRIX_FRAMES` (finder_boot_matrix: widen the
Plus cell's System-6 budget for a System 7 image), `POM68K_BENCH_*`,
`POM68K_PROBE*`,
`POM68K_INPUT_ANYPATH`, `POM68K_JIT_LOCKSTEP_*`, `POM68K_IIFX_SHOT`
(debug PPM out of `iifx_boot_etalon`), `POM68K_IIFX_POST_CYCLES`,
`POM68K_CD_HOT` (`q605_cdrom_etalon`: insert the disc AFTER the Finder is
up instead of at power-on), `POM68K_CDAUDIO_NOINSERT` (`q605_cdaudio_etalon`:
the control arm — the same run with an EMPTY tray, which is what tells "the
guest played the disc" from "this machine emits sectors anyway"),
`POM68K_CDAUDIO_CDB` (that gate's CDB log: what Mac OS asks the drive,
opcode by opcode), `POM68K_CDAUDIO_DUMP` (its screen, for eyeballing) and
`POM68K_IDE_NOCLICK` (`q630_ide_etalon`'s control arm: the same run with no
click on the Finder's initialize dialog, which is what tells "the guest
formatted the disk" from "something formats it anyway"), `POM68K_FLOPPY_IMG` / `POM68K_FLOPPY_SETTLE`
(`lcii_beyond_etalon`'s floppy scenario: which 800K image, and how long to
settle before judging the mount), `POM68K_AFP_PHASE` +
`POM68K_AFP_CHOOSER_Y`, `POM68K_AFP_AS_X`, `POM68K_AFP_AS_Y`,
`POM68K_AFP_SV_X`, `POM68K_AFP_SV_Y`, `POM68K_AFP_GUEST_X`,
`POM68K_AFP_GUEST_Y`, `POM68K_AFP_CLOSE_X`, `POM68K_AFP_CLOSE_Y`,
`POM68K_AFP_DATE` (`moving` | `host` | `host±N` | a Unix time: the server
date the etalon pins, for the moving-date investigation — default the
pinned 1000000000), `POM68K_AFP_RENAME` (`<name>`: rename the server live
between the two connection cycles, so the second Chooser walk mounts it
under its new name — `q605_afp_rename_etalon`)
(`q605_afp_live_etalon`: stop after phase N, and the nine mouse coordinates
its Chooser walk clicks — a scripted GUI drive fails at a pixel far more
often than at a protocol, so each click is a knob and the phase stop is how
one gets re-measured without paying for the mount again),
`POM68K_AFP_OUTAGE` = `data|resource` (`q605_afp_live_etalon`: interrupt AFP
during the selected fork's first copy, then exercise guest reconnection and
a fresh two-fork copy; unset keeps the clean-disconnect scenario),
`POM68K_AFP_IOLOG` = `<from>,<to>` (`q605_afp_live_etalon`: every guest I/O
access between two machine clocks to stderr — two engines that disagree at
a boundary are compared by their first differing access),
`POM68K_BRIDGE_SHARE` (`q605_afp_bridge_probe`: the folder the REAL server
serves — `afpd`'s own `AppleVolumes.default`, default `input` — since that
probe's proof is what appears in it) and `POM68K_BRIDGE_KEEP` = `1` (leave
what the guest created on that share; without it the probe puts someone's
real folder back as it found it),
`POM68K_TEST_AGENT` = `1` (`tests/AgentBootProbe.h`: a boot etalon installs
« POM68K Disques » into its boot volume's Startup Items in memory and, on top
of its Finder verdict, requires the agent's first mailbox poll and a blank
disk attached live mounted by name — the `<profile>_agent_boot_etalon`
variants of `cmake/Pom68kAgentGates.cmake`; unset, the etalon is the gate it
was), `POM68K_TEST_CIMAP` = a 68030 profile slug (`tests/CacheInhibitProbe.h`:
at the Finder, a boot etalon resolves every logical page through TC, CRP,
TT0/TT1 into the board's RAM, ROM, I/O, video and slot space, checks the
pinned cache-inhibit table, that no I/O page is cachable with CACR.ED set and
a VIA1 coherence read — the `<profile>_cimap_etalon` gates of
`cmake/Pom68kCacheMapGates.cmake`, `docs/CACHE_BUS_030.md` § 4.3) with
`POM68K_TEST_CIMAP_MODE` = `24` | `32` (PRAM $8A forced before the boot; the
System must come up in that mode), `POM68K_TEST_TOBY_SYNTHETIC` = `1` (`tests/iix_boot_etalon.cpp`: boot on the
synthetic Toby declaration ROM even when the 342-0008-a dump is on hand — what
proves the synthetic sResource on a System 7 volume),
`POM68K_TEST_DAYNAPORT` = `0-6` (`tests/DaynaBootProbe.h`: the
`<family>_dayna_boot_etalon` variants put a DaynaPort SCSI/Link at that ID
on a boot etalon's bus and also require the guest's SCSI traffic to have
reached it; unset, the etalon is the gate it always was),
`POM68K_SHUTDOWN_OUT`, `POM68K_SHUTDOWN_IMG`, `POM68K_SHUTDOWN_MODE`,
`POM68K_SHUTDOWN_PHASE`, `POM68K_SHUTDOWN_SPECIAL_X`,
`POM68K_SHUTDOWN_ITEM_Y`, `POM68K_SHUTDOWN_SLICED`, `POM68K_SHUTDOWN_HUB`,
`POM68K_SHUTDOWN_SHIFT`, `POM68K_SHUTDOWN_CLOSEWIN`
(`q605_shutdown_flush` / `lcii_shutdown_flush`, the dev tools that record a
reference fixture with its clean-unmount bit set by the guest's own Shut
Down: where the flushed copy lands, which image, power-key vs menu walk,
the calibration stop and click targets, two rig-difference probes, and the
LC II's Shift-held boot past GISTPERSO's racing Startup Items)) are
documented in their own file headers.

**Bring-up probes** — added to this list 2026-08-09, when `config_test`
first ran and found twelve knobs the code reads that no document mentioned.
Each belongs to an open investigation and goes when that investigation
closes. (The two Eclipse-IOP probes graduated with M7 on 2026-08-02; they
are documented with the rest of the Q900 group above.)

| knob | chantier | what it does |
|---|---|---|
| `POM68K_V8_IOHOLE` | V8 map holes | `=<n>` logs the first n reads in an unmapped V8 I/O hole with the PC. It is how the Classic II ROM's `$50F18038` dereference was traced; that block has since been ruled open bus (`TODO.md` § Fidélité) |
| `POM68K_V8_HOLEVAL` | same | `=<hex>` what a hole reads back on the Eagle's forgiving bus. MAME answers 0, but that is its `address_space` default and not a modelled decision — so this stays a knob, not a fact, until an observable separates them |
| `POM68K_PGE_TRAP` | Duo PMU (`docs/DUO_BRINGUP.md`) | `=<hexbyte>` break when the PG&E RECEIVES that byte over SPI |
| `POM68K_PGE_PCCOUNT` | same | `="hex,hex,…"` execution counts + first hits for named PMU firmware addresses |
| `POM68K_PGE_PCHIST` / `POM68K_PGE_PCWIN` | same | PMU PC histogram and its window — where the 68HC05 actually spends its time |

**Retired** — names that must NOT come back without a new decision. Listed
because a knob that vanishes silently leaves its documentation looking
current:

- `POM68K_PERIPH_BATCH` — fixed peripheral batching, replaced by event
  deadlines on eight platforms (2026-08-03/04). Of the remaining
  fixed-batch machines, the Mac II family and the MSC have the opt-in
  `*_EVENT` knobs above (`MACII`/`DUO`); the compacts and the IIfx have
  no knob at all (exact by `sync()` and refused on evidence,
  respectively).
- `POM68K_PGE_ADBRX`, `POM68K_PGE_ADBMOUSE`, `POM68K_PGE_CB1INT`,
  `POM68K_PGE_CB1BYTE`, `POM68K_PGE_CHARGER` — five Duo A/B routes retired
  after producing zero SCSI selects, a dead pointer path, an interrupt loop,
  zero selects and zero selects respectively (`docs/DUO_BRINGUP.md`).
- `POM68K_PGE_ADB` — detaching the synthetic command-level ADB bus leaves
  the locked Duo boot observables unchanged and passes the complete persist
  leg (Return, Cmd-N, trackball, Shut Down and reboot). The built-in devices
  use the matrix/counters, so the unconsumed HLE bus and its selector were
  removed; the modem cell now matches MAME's TDRE/TC-only surface.
- `POM68K_Q900_ADB` — the Egret route delivers no Eclipse input;
  `q900_input_etalon` proved the SWIM IOP wire and it is now unconditional.
- `POM68K_040_DCACHE`, `POM68K_040_CM_STATS`, `POM68K_ICACHE_MISS`,
  `POM68K_MMU040_WALK`, `NEOST_EXC_DIAG` — switches of the NeoST fork's
  core (68040 cache model, 020/030 i-cache timing overlay, 68040 walk
  selector, exception trace). Dirk Hoffmann's Moira, the base since
  2026-11-24, has none of these mechanisms, so the knobs were inert and
  were removed on 2026-11-25; `0139930a` keeps them.

### How this list stays true

`config_test` (`unit`, asset-free) checks three independent contracts. First,
every POM68K\_ string literal in the code has one exact `config_knobs.tsv` row
and no registry row is a ghost. Second, product contracts cite gates present
in the configured roster, diagnostic/test owners exist and contain the
literal, test knobs do not leak into product sources, and chantier documents
exist and name the knob. Third, the explanatory prose stays bidirectionally
in sync with the tree. **Still re-derive rather than extend by hand**; the gate
tells you when you forgot, it does not write the entry.

**The prefix rule is a loaded gun, and it went off in this very paragraph.**
`config_test` cuts § 5 at the next `## `, so a `###` subsection like this one
is *inside* it — and until 2026-08-12 the sentence above spelled the harvest
target as a backticked POM68K wildcard. That registered the empty prefix
POM68K\_, which covers every name in the tree, so direction 1 could not fail:
three knobs (`POM68K_FIRMWARE_ROOT`, `POM68K_LLE_AARCH64_FULL` and
`_CHECK_ONLY`) had never been documented and the gate was green anyway. Write
meta-references to the knob namespace **without backticks**, as above; name a
pair with the suffix notation rather than a wildcard; and keep real wildcards
narrow — the four live ones are `POM68K_JIT_*`, `POM68K_JIT_LOCKSTEP_*`,
`POM68K_BENCH_*` and `POM68K_PROBE*`.

The prose wildcard support is retained only for readability. It can no longer
hide a lifecycle decision because the registry side accepts exact names only.

---

## 6. Test tiers and gates

**Never iterate against a bare `ctest` or a bare `make`** — because of what
they cost per edit, not because they are unsafe. Choose the smallest label
that proves the change, then widen before handoff. Parallelism is primarily a
RAM budget: `gate_resource_budgets.tsv` records each gate's slots per host and
CTest reserves a slot as 256 MiB. `STATUS.md` owns measured whole-registry
runs; do not turn one workstation's elapsed time into permanent tier policy.

```bash
cmake --build build -j4 --target jitfast
ctest --test-dir build -L jit-fast
make -j4 jitdev && ctest -L smoke     # ~2.5 min end to end
```

`jit-fast` was the fork's no-asset A64/x64 CI floor, run with
`POM68K_JIT_REQUIRE_NATIVE=1`. On the current core it holds the three
source-contract checkers (`docs_test`, `config_test`,
`store_inventory_test`) and `jit_backend_test` (registry and selection),
under 45-second budgets; the asset-free lockstep and the copyback
protocols it also listed are held until their harnesses are ported
(`cmake/Pom68kJitAdmission.cmake`, `pom68k_jit_unported_targets`). No build
compiles a backend with `caps().nativeCode`, so
`POM68K_JIT_REQUIRE_NATIVE=1` makes `jit_backend_test` fail, and no CI
workflow runs the label today.

**Pixel pins.** A boot etalon judges its screen by luminance ratios — a
menu bar mostly white, a desktop in a dithered band — and that answer
survives a wrong font, a shifted icon or a scrambled CLUT, because none of
those move an average. Every catalogue profile's boot etalon also pins the
exact pixels: `tests/PixelPin.h` hashes the SETTLED screen (two captures a settle
apart must be identical, so the value does not depend on which frame an
engine landed on — measured identical under `interp` and the fork's x64 JIT
on the LC II) with the menu-bar rows MASKED, because Mac OS draws a clock there.
The expected values live in `tools/pixel_pins.tsv`, one row per gate, model
and booted volume, and a
gate with no row prints its measured value and passes: that printed line is
what gets pasted in. Changing a value is deliberate — the diff names the
profile whose screen moved. `pixel_pin_test` gates the mechanism itself
(same ratio, different pin; the mask; a moving screen refusing the pin).

**WebAssembly pin replay.** The same boot etalons, compiled by Emscripten
and run under node, check their screens against the same
`tools/pixel_pins.tsv` — the pins claim to be engine-independent, and the
WASM build has only the portable backends (`threaded`, `direct040`; never
`native040`) and the interpreter.
`cmake/Pom68kWasmPins.cmake` holds one table (gate, binary, argv,
environment, copied from the native registrations) and two halves:

```bash
emcmake cmake -S . -B build/wasm -DCMAKE_BUILD_TYPE=Release
make -C build/wasm -j4 wasmpins     # the pinned etalons as node programs
ctest --test-dir build -L wasm      # one wasm_<gate> per pinned boot gate
```

The programs link `-sNODERAWFS=1`, so `roms/`, `hdv/` and `disks35/` are
read from the host through node, relative to the source tree exactly as the
native gates read them: nothing private is embedded, preloaded or packaged.
They get the POSIX 16 MB stack (machines are built on it), and a `--pre-js`
(`tools/wasm_pin_env.js`) copies node's environment into the module's, which
`getenv()` otherwise does not see — the model selectors of shared binaries
travel that way. Under Emscripten `moira` carries `-fwasm-exceptions` as a
PUBLIC option, so the core and every program that links it agree: Moira
raises bus errors and MMU faults as C++ exceptions, and Emscripten's default
compiles every `catch` away (the GUI build included). `tools/wasm_pin_gate.sh` prints `SKIP:`
and exits 0 when node (`POM68K_NODE`) or the program
(`POM68K_WASM_BUILD_DIR`, default `build/wasm`) is missing; a missing ROM or
volume is the etalon's own `SKIP`. Label `wasm` only — the replays are a
second host for the boot gates, not more `etalon`/`m030`/`m040` members. A
WASM value that differs from the native pin is a finding about an engine or
a host, never a re-pin.

`docs_test` § 10 judges every in-tree `file:line` citation the documents
make, and since 2026-09-16 not only that the range exists: the sentence
around a citation names identifiers in backticks, and one of them must occur
inside the cited lines (three of slack). When none does but a function,
member or macro among them occurs elsewhere in the file, the code moved and
the number did not — the citation has drifted and the gate fails, naming the
anchor and the line it now lives on. A type name confirms a range but never
accuses it; a prose word in backticks counts for nothing; a citation whose
sentence names no identifier is trusted as before. `tools/refresh_citations.py`
lists the drifted citations, and `--fix` rewrites each range onto the
anchor's occurrence nearest the old line, width kept and clamped to the
file — read the diff before committing. The two implementations carry the
same rule; change them together.

**Typing into the guest.** ADB and M0110 codes name key positions; the
character a position yields is the guest's KCHR's business, and the
reference volumes run two layouts — the stock US one, and the French
(AZERTY) one GIST PERSO and the Mac OS 8.1 reference select. The harnesses
type through `src/GuestKeyboard.h`: one table per layout giving, for every
printable ASCII character, the physical key and whether Shift is held
(digits are shifted on AZERTY, `.` is Shift on the US `,` key, `-` sits on
the US `=` key, A/Q and Z/W are swapped). It is a table of the Apple French
keyboard, not the guest's KCHR read from memory (`$1B40` points into System
code on 8.1); `q605_persist_etalon` proves it against the guest by naming a
folder « Pom 1990-2.5 ok » through the keyboard and reading that exact name
back from the HFS catalog. Dead keys and characters outside ASCII are not
offered.

**Long tiers run through `tools/run_tier.py`.** A machine tier lasts hours,
and a tier that dies part-way must say so and be continued, not restarted —
on 2026-12-03 one died of a host restart after three gates, leaving no end
marker and nothing to resume. The runner
builds (bounded, `--build-jobs 4`), then runs `ctest` in its own session,
reparented to init, with the host kept awake on macOS:

```bash
tools/run_tier.py start -L 'm040|m030|etalon' -j3
tools/run_tier.py status     # state, gates finished, reds, rough remaining time
tools/run_tier.py resume     # after a death or a `stop`: only what is missing
tools/run_tier.py record --note "full machine tier"    # one STATUS.md row
tools/run_tier.py diff RUN_A RUN_B                     # the stability reading
tools/run_tier.py verdict RUN_A RUN_B                  # STABLE / NOT STABLE
tools/run_tier.py host       # is this host fit to time a tier?
```

Each run owns `<build-dir>/tier-runs/<stamp>-<commit>/` (inside the ignored
build tree): the commit that was built and whether the tree was dirty, the
roster the label selected, one console log and one per-gate log per `ctest`
segment, and an end record. A run with no end record and no live process is
reported `DEAD`. `resume` keeps the gates whose block is complete in the
saved logs, runs the others by exact name, and refuses when `HEAD` moved
since the build (`--force` records the mix in the note). The segments merge
into one `LastTest.merged.log` that `gate_execution_census.py` and
`status_md.py --record-run` read as a single run; `record` writes the label,
`-j`, commit, wall time and segment count into the note, and names the gates
of the roster that never ran. `stop` ends the worker, `ctest` and the gates `ctest` started
(each segment's `ctest` leads its own process group, because it does not
pass a signal on to its gates). `start` is refused while another tier is alive
on the same source tree — two tiers share `hdv/work/` and the scratch images
at the root — unless `--allow-concurrent` asserts disjoint labels. `diff`
names every gate whose verdict differs between two runs, the gates present
in one only, and the green gates whose time moved by more than 25 % and
10 s: two runs of one tier on one tree that differ are the instability a
stability verdict must explain. `run_tier_test` holds the log reading
(unfinished blocks, merge, exact resume selection, diff) on synthetic logs.

A run is comparable only to a run of the same thing, so each run records
what it was:

- **The tree.** The commit and a 12-digit fingerprint of the uncommitted
  changes to the build inputs (`CMakeLists.txt`, `cmake/`, `src/`, `tests/`,
  `extern/`, `tools/`, `share/`, `dev/`; tracked changes by their diff,
  untracked files by content), printed `bdddae25+f5ba471af35d`. `+dirty`
  alone could not tell the tree before a queue patch from the tree after
  it; `resume` refuses when the commit or the fingerprint moved.
- **The environment.** `start --env KEY=VALUE` (repeatable) reaches every
  gate and is part of the run's identity and of the note `record` writes.
  This is how one tier runs under another engine once a JIT stage builds:
  `--env POM68K_CPU_ENGINE=jit`, then `diff` against the interpreter run of
  the same tree reads verdict per gate and the median time ratio over the
  gates executed in both. That ratio is a whole-tier reading, not a
  performance admission (`docs/MEASURING.md` owns those).
- **The host.** Load, free memory, free disk, a running Time Machine backup
  and any foreign process holding a core, at each segment's start. The bar
  is the bench harness's (`tests/BenchHarness.h`): a 1-minute load over a
  quarter of the hardware threads is `HOST BUSY`. A busy host keeps the
  run's verdicts and loses its times: `status`, `diff`, `verdict` and the
  recorded note say so. `start --require-quiet` refuses instead; `host`
  prints the reading and, on macOS, names `build/` and `hdv/work/` when
  Time Machine follows them — gates rewrite scratch images by the gigabyte
  there (`q630_ide_boot_etalon` was reported by macOS on 2026-12-03 for
  8.6 GB written in 36 minutes).
- **The baseline.** `baseline.json` is each gate's latest green time in an
  earlier run of the same build tree under the same environment. `status`
  prints `SLOW` for a green gate that took twice that and 30 s more: the
  warning that precedes a `TIMEOUT` red with no fault of the gate's own. The
  reference is a run, never ctest's `CTestCostData.txt`: that file is a mean
  over every run the build tree ever saw, and on 2026-12-03 it still
  averaged the fork's JIT era (`q605_boot_etalon` 8.6 s over 103 runs, 56 s
  interpreted on this core). It only feeds the remaining-time estimate for
  the gates no earlier run timed. A serial `ctest -j1` moreover rewrites
  that file with `time / (runs + 1)` for each gate it ran, which misorders
  the next parallel tier; the runner restores the true mean after a `-j1`
  segment. A bare `ctest -j1` in the tree does not.

`verdict` rules on two or more runs. It answers `STABLE` only when every run
is finished, all are runs of one tree, one label and one environment, no
gate failed (a gate red twice is still red), none of the roster is missing
and no verdict moved; each refusal is a `NO` line naming its gates. "One
tree" is the content of the build inputs (`content` in `meta.json`, the Git
tree ids of the inputs as they are on disk): a run on a dirty tree and a run
on the commit that captured it are runs of one thing, which the commit and
the fingerprint cannot say. Runs recorded before `content` existed are
compared by commit and fingerprint. A gate soft-skipped in every run is
printed `OUT`: it did not move and it proved nothing, so it is named outside
the verdict and the closing line counts the gates executed. Time drifts are
listed and do not refuse. `run_tier_test` holds each of those refusals.

No tier is launched for the verdict alone (owner's ruling, 2026-12-04). A
second pass over one tree costs a whole tier per architecture and can find
only a gate whose result moves with no change of code; both architectures
gave 375 equal verdicts when it was done once (`CHANGELOG.md` 2026-12-04).
Each step of the work runs its one full tier, and `diff` against the previous
tier of that architecture names a gate that moved. `verdict` remains the tool
for runs that already exist.

**JIT gates are admitted by stage.** `cmake/pom68k_jit_gates.tsv` is the list
a `POM68K_JIT=ON` configure can register; `cmake/pom68k_jit_admitted.tsv`
names the ones a stage of the rebuild has made green (gate, stage,
evidence), and `cmake/Pom68kJitAdmission.cmake` applies it. With
`POM68K_JIT=ON` and the default `POM68K_JIT_GATES=admitted`, an unadmitted
JIT gate is held: `DISABLED` (ctest prints `Not Run (Disabled)`), out of the
roster, the manifest, `smoke`, `jit-fast` and the `jitdev`/`jitfast`
targets, and recorded in the absent roster with its labels — the union
`STATUS.md` reports is the same in every mode. `-DPOM68K_JIT_GATES=all`
registers the whole list for the stage in progress; no tier is recorded from
it. The admitted list is validated on every configure, `POM68K_JIT=OFF`
included: a row that names no gate of the list, a duplicate or a malformed
row is a configure error. The hold governs registration only — an
unadmitted gate's binary is still a target of `all`.

`jitdev` builds only the binaries selected by the smoke working loop; its
registrations re-run those binaries under several environments.

| command | use |
|---|---|
| `ctest -L smoke` | working loop: one representative machine and both engines |
| `ctest -L jit-fast` | backend registry and selection plus docs/configuration, without private assets |
| `ctest -L unit` | legacy non-etalon classification; this does not imply asset-free |
| `ctest -L asset-none` | manifest-declared asset-free daily tier |
| `ctest -L etalon-core` | one representative profile per platform |
| `ctest -L jit` | complete registered JIT family for this host |
| `ctest -L m040` | machines selected by this family label and their interpreter references |
| `ctest -L m030` | machines selected by this family label and their interpreter references |
| `ctest -L etalon` | every registered machine/system etalon for this host |
| `ctest -L wasm` | the pixel pins replayed by the Emscripten build under node (needs `build/wasm`) |
| `ctest -N` | configured roster on the current host; compare with `STATUS.md` |

Native-backend locksteps appear only on a host that can build and execute the
corresponding generator. Product LLE gates appear only under the OFF-by-default
`POM68K_PRODUCT_LLE_GATES` option, require AArch64, and hard-fail on missing
assets instead of skipping. The generated manifest and `STATUS.md` are the
only maintained rosters.

Labels are **derived from the test name** in one final policy module
(`cmake/Pom68kGatePolicy.cmake:71-127`): `^wasm_` → `wasm` and nothing
else (the WebAssembly pin replays); name ends in `etalon` → `etalon` (+
`etalon-core` if it is in the fifteen-name `POM68K_ETALON_CORE` list, whose
membership is a configure-time `FATAL_ERROR` if a name stops resolving);
the three `gui_*smoke_test` gates → `gui`; anything else → `unit`; `^jit_` → `jit`; a
substring match on the 68040 machine names → `m040`, and on the 68030
ones → `m030` (`:91-105`,
since 2026-08-18). A gate added tomorrow is classified the moment it
exists. **The loop MERGES with explicit labels since 2026-08-12**
(`:113-126` — `get_test_property` + append + de-dup): an inline
`LABELS` at `add_test` time survives; it used to be silently overwritten,
which is how `quadra_event_scheduler_test` lost `m040` for two weeks.

Asset-dependent gates soft-skip when the user-provided ROM/disk images are
absent. The whole-machine `*_trace` binaries (`sony_trace`, `lcii_sony_trace`,
`q605_trace`, `duo_trace`, `iifx_trace`, …) are
`EXCLUDE_FROM_ALL` dev tools (`cmake/Pom68kDevTools.cmake`), not gates — and the gate is the `add_test`
NAME, which is not always the binary name (`macii_mouse_trace` registers as
`macii_mouse_etalon`; `compact_boot_etalon` backs four gates under four other
names). `src/jit/POM68K_JIT.md` § 5 carries the same tiers with the
per-lockstep-flavour breakdown and the timings — the authority on the JIT
side of this loop.

### The GUI ↔ machine-thread contract (`src/MachineHost.h`)

`SaveStateSlot::request` captures the action, path and profile under the
slot mutex. Between quanta, `apply` takes the queued requests in order,
releases the mutex and performs file I/O. Requests arriving during I/O
wait for the next batch. Each result appears in the batch message, even
when a later operation succeeds. The return mask records successful
saves (bit 0) and restores (bit 1) for the host's restore callbacks.
A failed open leaves the temporary path alone. Replacement requires a
complete write and a successful close. `savestate_68k_test` checks all
100 ordered pairs in `tests/SaveSlotCases.h` on a synthetic 512Ke.

All fifteen platform kinds run on one CRTP host:
`MachineHost<Derived, Mem, Cpu, Audio>`. It owns the thread, the command
queue, the framebuffer double buffer, the status atomics, the `SaveStateSlot`
and the JIT gauge snapshot. Eight host types instantiate it: `CompactMachine`,
`MacIiMachine`, `IIfxMachine`, `LcMachine`, `SonoraStyleMachine<>`,
`DafbMachine<>`, `MscMachine` and `Pb030Machine`, each in its corresponding
`PlatformCompact.cpp`, `PlatformToby.cpp`, `PlatformV8.cpp`,
`PlatformSonora.cpp`, `PlatformDafb.cpp`, `PlatformDuo.cpp` or `PlatformPb030.cpp` unit. A platform
on the host supplies only its own half:

| hook | what it does |
|---|---|
| `int64_t frameCycles() const` | cycles in one emulated frame |
| `void emulateQuantum()` | run one frame; bump `framesRun_` |
| `bool drainAudio()` | pull samples into `samp_`; true = audible |
| `void renderFrame(out, w, h)` | fill the publish buffer |
| `void publishStatus()` | store this platform's status atomics |
| `static constexpr bool kStereo` | which `MacAudioHost` entry points to use |

Two rules the header enforces rather than documents. **`fb_` is the platform's
private raster surface** — on the row-granular decoders it persists across
frames and only the scanned rows are repainted, so `renderFrame()` fills a
separate `out` and publication is a swap; the host never takes `fb_`.
And **`cpuEngine()` follows the machine, not the click**: the menu tick reports
the engine actually running, and a swap lands one queue round-trip later.

The GUI scheduler's **Fast forward starts off** on the CRTP host and compact
inline runner. At ×8, two physical host clicks can be separated by too many
guest VBLs for the Mac's double-click threshold; turbo therefore remains a
manual CPU-window action. Normal mode targets the profile's nominal machine
clock. This is independent of each CPU's `cacheBoost`
timing overlay, whose family defaults are part of the emulated throughput
model rather than GUI pacing. `machinehost_test` pins the startup default.
When sound is active, the queued frame count becomes the pacer: its target is
100 ms at `MacAudioHost::outputSampleRate()`, not the former hard-coded 2 225
frames. `HostAudioResampler` carries a rational phase across guest quanta;
`audio_resampler_test` proves chunk identity plus 600 seconds of 22 257 →
48 000 Hz duration and pitch without requiring an audio device.
On an exact source boundary the converter forwards both channels unchanged.
Between boundaries it interpolates without overflowing on opposite finite
peaks. After a refused output it advances the phase to the next input interval.

**Drive sounds** (`FloppySound`). Motor spin-up, steady rotation, spin-down
and the final seek click can change within a single audio buffer. One-shot
sounds hold their last sample for its full duration. Muting lets playback
and timeouts advance silently. Reset drops active and queued sounds and
clears the previous step timestamp before the next gesture. A backwards
timestamp also starts a fresh gesture. `floppy_sound_test` first uses
synthetic PCM at four output rates, then checks the optional drive samples.

Per-platform variations that are not worth a hook go to
`if constexpr (requires { … })` in `applyCmds()` — the CD bay
(`insertBayMedia`), the monitor sense (`setMonitorSense`), the floppy (the Duo
230 has no drive at all), and `mouseButton(bool)` vs `(bool, int)`.

**The command queue is one direction only, and media is the place that bites.**
`Cmd::InsertFloppy`/`EjectFloppy` carry the GUI's intent down; nothing carried
the DRIVE's state back, so a guest-side eject — a Finder « Ranger », a Cmd-E,
any `.Sony` eject reaching `SonyDrive::eject()` — left the Disks window
naming a disk that was no longer there, with an « Eject » button for it.
`publish()` now mirrors `internalDrive()` (flag + backing path) every time it
runs, next to the CD-bay flags, which is the same rule those already followed:
**for media, the device is the authority and the queue is only a request.**
The compacts run inline on the GUI thread and read the drive directly, so they
only needed their relaunch-args copy of the path cleared. `machinehost_test`
covers it with the eject issued behind the queue's back.

CRTP and not a base class **on purpose**: every `self()->` resolves at compile
time, so the no-virtual-in-the-bus-path rule stays mechanical.

Gated by `machinehost_test` (`unit`, asset-free) — queue ordering, the double
buffer, both pacing branches, the thread teardown. Startup configuration and
ROM/profile routing now live in the headless `pom68k_app` layer
(`ProcessEnvironment` → `RuntimeConfig` → `MachineFactory` →
`MachineSession`) and are exercised by `docs_test`. `RuntimeConfig` separates
the ROM from the media instead of passing `argc`/`argv` along;
`MachineSession` owns the concrete runtime, and `GuiMachineRuntime` in turn
owns `GuiSessionState` and the core, host and UI objects in their dependency
order. The runners therefore keep no static machines or contexts, and the
arena guarantees stable addresses to native callbacks such as Emscripten's.
`gui_smoke_test` covers the common GUI cycle with a real hidden window:
rendering, engine switch, save, RAII close and an intercepted relaunch — but
it skips on any runner without a GL surface and looks at no window.
`gui_relaunch_smoke_test` (`--gui-smoke-relaunch=<report>`) does not
intercept it: the first generation stages the DaynaPort card the way the
AppleTalk window's « Apply and restart » does (`relaunchWithDaynaPort(3)`)
and `processRelaunch()` really re-executes the process with the relaunch
line; the second generation, recognised by the `--daynaport=3` its line
carries, attests the card the session sees (`ethernetScsiId`) and closes.
The wrapper reads the last report (generation 2) and the log for the first.
`gui_windows_test` (`tests/ImGuiHeadless.h`) draws the Peripherals,
AppleTalk / Ethernet, Disk Library, Accelerated engine, Serial ports and
Debugger windows through their real functions **without a window system**:
ImGui compiled with its test-engine hooks (each item's label and
rectangle), a CPU rasterizer for the image (`gui_<window>.ppm` captures in
the build directory, for the eye), and injected clicks (LLE/HLE radio then
« Apply and restart » down to the typed relaunch callback; the DaynaPort
selector down to `relaunchWithDaynaPort(3)`; a floppy dropped then chosen in
the SWIM picker down to `insertFloppy`; the complete AppleTalk window on a
hub attached to a ROM-less Plus board, the « Enable AppleShare » box down to
the hub, server name and shared folder typed then « Apply » down to
`reconfigure()` — the common controls must fit a 1024×768 surface).
`gui_machine_window_test` (same harness) does the same for the machine
window on a fake machine that records what the GUI pushes to it: the menu
bar through `drawShellFrame` (`GuiShellMenu.cpp`, without GLFW — Restart,
Pause, Save state, the recording pair, « Change machine » down to the
relaunched profile and the close request, the engine switch, the CRT
presets, « CRT settings », kiosk mode and its exit through Ctrl+Alt+F or
Alt+F4), the docked Dashboard, and the screen surface of `GuiScreen.h`: a
texture handed to the rasterizer under the runner's GL name, whose pixels
are read back where the window puts them (aspect kept, letterboxed in
kiosk mode), hover and click translated into `MouseMove`/`MouseButton` at
the zoom factor, capture by middle click with the fake host cursor and its
release by Delete, and the keyboard down to the Mac key code.

In windowed mode, `ScreenInput` tracks each button pressed over the screen.
ImGui can drop the active item on the release frame, so the previous drag
state keeps the final delta and button release routed to the Mac. The first
hover frame establishes a new starting point. Fractional deltas accumulate
during continuous tracking and reset on exit or a capture change.
`MouseFrameCases.h` exercises both buttons across all four edges, capture
transitions, re-entry and fractional movement at five scales.

`GuestKeyTransitions` translates the physical Command and Control keys
back from ImGui's macOS shortcut mapping. It tracks which physical presses
were forwarded and combines keys sharing one guest code before emitting
changes. A chord arriving in one frame sends modifiers down first and
releases them last. Opening a menu or editing text releases the guest keys.
A physical key held across that change must be pressed again to reach the
guest. `KeyboardFrameCases.h` checks the machine queue and diagnostic
trace on the compact, standard ADB and legacy ADB paths with both ImGui
shortcut settings. The legacy table retains Escape and omits the keypad.

The window side (`GlfwScreenHost`, the monitor switch, `relaunch.closeWindow`) stays in
`GuiShell.cpp`. The gate found two defects the day it was written: the
Dashboard placed at y = 830 in an 800 px window (a sliver of title bar — it
now docks below the Disk Library) and the kiosk chord's Ctrl read as Cmd on
macOS (ImGui swaps Ctrl and Cmd at `AddKeyEvent`; the chord accepts both).
It also checks that every non-ASCII character of the displayed strings has a
glyph in the font in use: ImGui's default font has neither an em dash nor an
arrow, which showed as « ? » — the interface strings write them in ASCII
(`-`, `->`). `POM68K_GUI_LABELS=1` lists one frame's items,
`POM68K_GUI_TRACE=1` follows each click. The machine panels (menus,
framebuffer) stay outside this gate.

**Kiosk mode and CRT effects** (`GuiDisplay.h`, `GuiDisplayWindow.cpp`,
`CrtEffectStack.*`, `OpenGLShader.*`, `GlEntryPoints.h` — ported from
NeoST). The runner draws the screen through `screenWindowBegin`: the docked
window on the desktop, a chromeless window covering the whole viewport in
kiosk mode (`ScreenInput::frame` centres the image there at its aspect
ratio, captures the mouse and hides the cursor). The shell handles
Ctrl+Alt+F, the exit chords and the GLFW monitor switch between two frames,
on a visible window only (the smoke test keeps its window hidden). The CRT
pass — NeoST's shader unchanged, POM68K's OpenGL 3 core context, a mandatory
VAO, every GL state it touches restored for the ImGui backend — renders into
an FBO at the displayed size (scanlines and mask analytically anti-aliased)
and `GuiDisplayState::shown()` returns its output or the raw texture; the
GL 2/3 entry points come from `GlEntryPoints.h` (gl3.h on macOS,
`glfwGetProcAddress` elsewhere, without glext.h). `gui_windows_test` gates
the presets and the letterbox; the shader itself is proved only on a GL
surface (`gui_smoke_test` with `POM68K_CRT=arcade`: « [CRT] CRT effect
stack ready »).
The parsing behind this facade is itself split: `StartupSnapshot` owns and
validates the captured values, while `StartupDomainView` only provides the
typed reads it allows, `StartupValueDecoding` keeps the values' historical
semantics, the `Product`, `Core` and `Machine` units decode their
aggregates, and `RuntimeConfig.cpp` knows no `POM68K_*` name at all. The
single `getenv()` read stays in `ProcessEnvironment.cpp`; every decoder
receives the same `const StartupSnapshot&`, never a public map. The 143
keys, 41 of them in the JIT domain, are declared once in the neutral
catalogue `StartupOptions.h`, each with its typed domain. The capture
iterates that single collection; the decoders and `JitStartupConfig` handle
`StartupOption`s, never a free key string. The `Domains` parameter of the
type is checked by the `ProductStartupView`, `CoreStartupView` and
`MachineStartupView` views; using an option outside its domain is a
compile error, while a shared option carries both capabilities explicitly.
The string-to-string representation is private to `StartupSnapshot`; its
constructor rejects an unknown key and is the only raw boundary used by the
process capture and the fixtures.
Each row also carries a `StartupValuePolicy`. The zero, empty-string and
first-character compatibilities stay deliberately separate; the numeric
policies fix their base and, when bounded, their range.
`StartupValueDecoding.h` is the only engine for these conversions and the
domain views expose `boolean`, `integer`, `text` or `hexadecimal` only to
an option of the right kind. Only five compound syntaxes use the `Custom`
escape hatch.
Each machine now receives `GuiHostServices&` explicitly for its network
quanta; `GuiSessionState` is split into network, audio, relaunch, CPU
panel, diagnostics and peripherals sub-states. There is therefore no global
pointer to the active session, and no back pointer from the state to the
services. `GuiWindowSession` closes the GLFW window, the ImGui context, its
backends and the OpenGL texture under RAII; the runners no longer duplicate
that teardown protocol.

The root `CMakeLists.txt` applies the same separation: it includes, in a
checked order, the component gates, the machine gates, the oracle gates, the
JIT gates, the `EXCLUDE_FROM_ALL` tools, then the label and manifest policy,
from six `cmake/Pom68k*.cmake` files (which pull in the narrower gate
modules beside them). The registry is still produced in the root
directory's scope, with no test declaration in the root itself.

### The menu bar (`src/GuiShellMenu.cpp`, `src/GuiMachineControls.*`)

The shell owns the bar; a runner contributes nothing to it. Until
2026-09-13 every runner emitted its own copy of the same twelve lines
(Restart, Save/Restore state, the recording pair) *directly into
the bar* — so the bar was a flat row of eleven items, five of which acted
the instant they were clicked — and its own copy of a "CPU" window with
Pause / Reset / Fast forward. The six copies had drifted: Toby had no
save-state menu, the compact runner said « x8 », VASP and RBV hid the panel.

A runner now binds two things once at setup, both on `GuiSessionState`:
`bindCpuMenu` (engine switch, JIT statistics, the speed sample) and
`bindMachineControls` (`GuiMachineControls`: reset, running, fast-forward,
the `SaveStateSlot`, the recorder, plus a `drawStatus` lambda for the
family's own status lines — Toby's IOP cycle counters, the LC/Sonora monitor
sense buttons, the Duo's PG&E hold flag). Every callback crosses to the
machine thread through the host's queue or atomics, and every item shown
follows the machine's own state, not the click. A capability the shell may
show for some boards only is asked of the host, never of the profile: the
lid (**Close lid** / **Open lid**) is bound only when
`MachineHost::hasClamshell()` — true when the `*Memory` exposes
`setClamshell`/`clamshellOpen`, today `MscMemory` — and travels as
`Cmd::Clamshell` (journaled like a key; `InputEventType::Clamshell`), with
`clamshellOpen()` and `asleep()` republished at the frame cadence for the
item and the Dashboard's *Asleep - press a key to wake* hint. The switch
itself is in `PgePmu`'s save-state visitor; the guest's answer to it is
`duo230_sleep_etalon`'s, the GUI path `gui_machine_window_test`'s. The bar
is then:

| Menu | Contents |
|---|---|
| Machine | control block · **Set Up a Macintosh…** · **Change machine** (one submenu per catalogue group) · Session · drive sounds |
| Peripherals | Disks… · Network: AppleTalk / Ethernet… · Serial ports… · LLE / HLE controllers… |
| CPU | speed · interpreter / accelerated engine · statistics window |
| Display | Kiosk mode · CRT effects · CRT settings |
| Windows | a checkable entry per secondary window · Reset layout |
| right edge | LLE badge (strict sessions) · speed ratio · mouse-capture hint |

The catalogue is a submenu because listing every profile with its separators
was taller than a 900 px screen: an entry appended after them landed under the
scroll (measured under Xvfb, which is why the Peripherals window used to
sit at bar level). Each window owns its own open flag and exposes a
labelled, checkable menu item (`diskBaysMenuItem`, `peripheralMenuItem`),
so Peripherals and Windows toggle the same state under different labels.
The Dashboard window (`drawMachineControlWindow`) replaces the
six "CPU" windows: `drawStatus` first, then the control block as buttons.
The default dock gives the Dashboard about 180 px, bounded by the viewport
height, so the Disk Library has room for its media list. `ScreenInput` uses
the same centered, aspect-preserving letterbox in desktop and kiosk modes.
Its capture state feeds the menu bar's release hint on the following frame;
the hint shortens and then yields speed and LLE badges when the menu bar has
little room.

`AdbKeyboard` and `CompactKeyboard` release any guest keys still held when
a menu or text field takes keyboard focus. They pause forwarding until that
UI closes, so menu navigation does not also type into the Mac and a key
released in a host field cannot remain stuck in the guest.

`GuiStartupWindow.*` owns the preparation guide, its filesystem browser and
preflight state. The shell draws it as a modal and opens it once when the
loaded-ROM path is missing or has an unsupported size; dismissing it keeps
the demo usable. It is also reachable from Machine. The model picker searches
labels, slugs and catalogue families without changing the underlying profile
selection; its bounded list keeps the rest of the guide visible. Model choices
come from `MachineCatalog.h`, ROM/profile decoding from
`MachineFactory::selectProfile` with typed configuration, and media filters
from `DiskBays`. The guide checks
files and selection, not whether the media can actually boot Mac OS. A launch
validates the files even without a prior Check setup, then uses absolute
positional paths with an explicit profile; a compact hard-disk launch reserves
the floppy slot. Relaunch is
verbatim so the previous session's arguments cannot override the new choices.
The ROM-search button refreshes signature discovery after files are added.
`gui_machine_window_test` covers the modal, browser, cancellation, validation
and launch arguments using synthetic files without booting them.

### The debugger (`src/DebugSession.*`, `src/DebugCpuTarget.h`, `src/GuiDebuggerWindow.*`)

Windows → Debugger on every desktop runner. The GUI holds no CPU or
memory pointer: it posts typed `dbg::Command`s (with ids) to the
`MachineHost::debug` session and draws the latest immutable
`dbg::Snapshot` — registers, clocks, stop reason, a disassembly window,
the requested memory range, the breakpoint list, the requested and the
effective engine. The machine thread owns every mutation, in two places:

| Where | What happens there |
|---|---|
| `atBoundary()`, between two quanta (`stepTick`) | **Pause** stops here — every quantum ends on an instruction boundary, so a CPU in `STOP` or a held bus pauses too. Breakpoint edits posted while running land here, at most one quantum later. Reset, state load and engine swaps applied while paused republish the snapshot. |
| `onCpuStop()`, inside a quantum | Moira evaluates its breakpoint list and soft stop after an instruction retires, before the next one starts; the hook **blocks the machine thread there** and serves commands until Continue/Step. The quantum is not unwound, so vblank edges and beam slices resume exactly where the CPU stopped. |

Acknowledgement is `Snapshot::acked ≥ command id`; "paused" means a
snapshot that is `stopped` *and* acknowledges the Pause. A stop held inside
a quantum delays reset, save states, engine swaps and input until it
resumes (`inQuantum` says so in the window). Continue/Step also lift the
dashboard's pause, otherwise a step could never run. `stop()` releases a
held stop before joining the thread. Emscripten has no second thread to
hold, so breakpoints and steps are refused there.

Rules the adapter (`CpuTarget<Cpu, Mem>`) keeps:

- **Memory is read only through `dataSpan(phys, len, false)`** — the JIT
  data-TLB contract that already refuses every window with a read side
  effect. VIA, SCC, IWM, SCSI and video-cell registers, a ROM window that
  would drop the overlay, and unmapped space are `NotMemory`, never read.
- **Logical vs physical is explicit.** Logical is translated without
  touching MMU state: 24 address lines on 68000/EC020, identity on the
  68020, Dirk's `MMU030::peek()` and `MMU040::peek()` on the 68030 and
  68040 (the TT registers, the ATC, then the tables;
  `MoiraDebugSeam::debugTranslate`). An invalid descriptor is
  `Untranslated`. The board's own remaps belong to physical.
- **Breakpoints are logical PCs in Moira's own list.** With any stop armed
  `flags != 0`, so `JitEngine` delegates every instruction to the
  interpreter (`!pomJitIdle()`); the snapshot reports that effective engine
  and the user's engine returns when the last stop is removed. The setting
  itself never changes.
- **Debugger state is not guest state.** `MoiraSnapshot` neither writes
  `CHECK_BP/WP/CP` and `LOGGING` into a save state nor overwrites the live
  ones on load. Breakpoints survive a reset (`Debugger::reset`) and a load.
- **Edits only at a stop, never through the bus.** `SetRegister` and
  `WriteMemory` are refused while running, and when a Continue/Step earlier
  in the same batch has released the stop. A PC edit reloads IRD/IRC from
  the side-effect-free logical read (odd or unreadable PCs are refused),
  drops the 68030's carried pipe and disarms the fetch window
  (`MoiraDebugSeam::debugSetPc`); `Debugger::jump` is not used because it
  refills through the live, timed bus. An SR edit swaps the active stack
  like the CPU does but arms neither the 68040 one-shot trace nor the
  post-RTE IRQ delay (`debugSetSr`). The adapter checks register availability
  and applies the MMU and cache rules below. The window accepts all 16
  hexadecimal digits of the 68030 CRP and SRP. Addresses take one to eight
  digits with an optional `$` or `0x` prefix. A write accepts 1–256 whole
  bytes in groups such as `5481`, `54 81` or `$54, $81`. An empty group or
  incomplete byte cancels the entire write. Memory edits are all or
  nothing through `dataSpan(phys, len, true)` — RAM and framebuffer
  only, ROM and devices refused — and drop every translated block
  (`JitEngine::flushAll`).

- **Access and exception stops are decided mid-instruction, delivered at a
  boundary.** Moira calls the adapter from its watchpoint sites (before the
  access, with width, direction and program/data space —
  `pomDidReachWatchpoint`, Moira row 35) and from its catchpoint sites
  (handler entered, frame stacked). The adapter never blocks there: it
  records the match and arms Moira's soft stop, which fires at the end of
  that same `execute()` — after the accessing instruction retired, or at
  the handler's first instruction. Watchpoints (≤ 32, 1–16 bytes,
  read/write/both) are logical, data-space only: an opcode fetch or a
  PC-relative operand never stops. Exception stops name a vector (2–255);
  vector 10 may carry an A-line word, compared without its flag bits. The
  snapshot's `detail` gives the access and its instruction, or the vector,
  the stacked PC and the trap word. Both lists belong to the adapter, and
  their Moira guards are cleared with it when the host session ends.

- **Step over/out are judged per instruction, on the stack they started
  on.** Armed, they keep Moira's soft stop re-armed at every boundary and
  stop only when their condition holds on the stack that was active
  (USP, ISP or MSP): step over a call (BSR, JSR, TRAP, A-line, F-line)
  when that stack is back at its start depth on the next instruction, or
  above it (auto-pop traps); step out after an RTS/RTD/RTR/RTE that began
  at or above the start depth. A deeper invocation of the same code
  satisfies neither. Breakpoints, watchpoints and exception stops met on
  the way stop and end the run; Pause cancels it. Ending a run consumes
  its re-armed soft stop through `softstopMatches()` — left armed, it would
  surface later, even dormant across a breakpoint list emptied and refilled,
  as a step nobody asked for.

- **Histories are opt-in rings that ride the same soft stop.** Switched on,
  the adapter allocates a 16 384-entry instruction ring and a 1 024-entry
  exception ring, keeps the soft stop re-armed and guards every vector;
  switched off, nothing is added to Moira's instruction loop. An
  instruction entry is a boundary — the instruction about to execute and
  the registers before it; an exception entry is an accepted vector, its
  stacked PC and the A-line word. Totals are kept beside the rings, so a
  drop is always counted. The snapshot carries the newest 32 of each; the
  export (`src/DebugHistory.h`, format v1) writes whole rings from the
  machine thread under the session identity the runner gave
  (`GuiHostServices::armInputRecording`). Identity keys are single tokens.
  The format reserves `model`, `instructions` and `exceptions`. Fields must
  fit on one line without NUL. The exporter closes a temporary file in
  the destination directory before replacing a regular file. It refuses
  symbolic links and preserves the previous export on failure.
  `Target::maintain()` re-asserts
  the soft stop after every command batch and at every quantum boundary,
  because a breakpoint-list edit or a reset recomputes `CHECK_BP` without
  it — which also used to strand a running step out.

- **Names come in two kinds, with two provenances.** Trap and low-memory
  names are the OS's published interface, the same on every ROM:
  `src/MacSymbols.*` looks them up in `src/MacSymbolTables.inc`, generated
  by `tools/gen_mac_symbols.py` from cxmon (Basilisk II's monitor, GPL v2
  or later; the header names the commit). An exact trap word wins (the
  table names common flag variants), then the word with its flag bits
  ignored; a low-memory global extends to the next one but never past
  `kLowMemSpan` (64 bytes). ROM-internal labels are only true of one ROM:
  `src/DebugSymbols.*` accepts a file (format v1) only if it declares the
  running ROM's checksum — the first longword, `romChecksum()` on every
  map — and its source. Give the version header, eight-digit hexadecimal
  checksum, source and nonzero size once each. Mirrors must fit in the
  32-bit address space without overlap. Each symbol line holds a hexadecimal
  offset below the declared size and a single name. A failed load preserves
  the active table. No ROM symbols ship. The session annotates each
  published disassembly and history line (`DisasmLine::label`, `comment`).

- **MMU and cache registers are edited like the instructions that write
  them.** CACR (68020+) is a MOVEC, write-only strobes included. The
  68030's TC/CRP/SRP/TT0/TT1 and the 68040's TC/URP/SRP/DTT/ITT are a
  PMOVE/MOVEC with flush: `MoiraDebugSeam::debugMapChanged` empties both
  ATCs, moves the JIT's map generation and drops the 68030's carried pipe,
  and the engine drops its blocks. A model without the register refuses
  it. The 68030's 64-bit
  root pointers travel in `Command::value`.
- **The 030 translation honours descriptor limits.** The debugger asks
  Dirk's `MMU030::peek()`, which applies the L/U/LIMIT field of long
  descriptors (the root pointer, 8-byte table entries); an earlier POM68K
  walk ignored it and answered translations the CPU faults on.
  `debug_inspection_test` pins the refusal.

- **Devices are read from their members, by kind.** Every device class
  lists the members its save-state `visit()` names in a const
  `debugFields()` (`POM_DEVICE_FIELDS`, `src/DeviceSnapshot.h`); every map
  assembles its board in `debugDevices()` under the kinds VIA, SCC,
  Floppy, SCSI, ADB and Video, naming the part (and, for Egret/Cuda,
  whether the firmware LLE or the HLE is the live one). Const all the way
  down, so a snapshot cannot clear a flag; the session publishes them only
  while the window asks (`SetDeviceView`). A board lacks a kind only where
  the hardware does (no ADB on the 128K/512K/Plus, no internal floppy on
  the Duo, video on the Mac II/IIfx only with a NuBus card).

Known limit of this service: breakpoints belong to the CPU object, so a
relaunch starts with none.

Gated by `debug_session_test` (asset-free; a real machine thread per
family — 68000, 68020, 68030 and 68040 rigs, the 030/040 also with the
accelerated engine requested; edits, including a code write the
accelerated engine had already translated; write/read watchpoints, a
watched opcode fetch that must not stop, TRAP and filtered A-line stops,
a catchpoint surviving a reset; step over/out on a recursive routine,
through TRAP and A-line handlers, interrupted by a breakpoint, cancelled
by Pause; histories recorded, overflowed, exported and parsed back;
trap/low-memory names and ROM symbol files refused or accepted by identity;
the device view through the session) and `debug_inspection_test` (030 and 040
table walks, untouched descriptors, I/O never read: whole-machine save
bytes identical before and after inspection; MMU edits retranslating;
typed device snapshots on sixteen board configurations leaving each
board's serialized state identical), plus the window in
`gui_windows_test`.

### The "Peripherals (LLE / HLE)" window (`src/PeripheralWindow.*`)

The visible half of the § 2 fallback policy of `docs/LLE_VS_HLE.md`. That
policy is *"kept, but never silent"* — every HLE entry prints a
NON-CONFORMANT notice to stderr — and it had a hole: a user who launches
from a desktop icon never sees stderr, so for them the fallback WAS silent.
The window is that notice in a form they can see, plus the manual override.

Three design points, each of which is a rule rather than a preference:

- **It renders reports; it never re-derives.** Every row comes from
  `pom68k::lle::devices()` (`src/LleSession.h`), filled by the device itself
  at construction through `pom68k::fw::select()` (`src/FirmwareChoice.h`),
  which carries mode, reason, the dump actually loaded, the override in
  force and the paths searched. A window that re-ran "is there a dump / is
  the knob set" would be a second copy of the decision, free to drift.
  Reporting HLE still calls `activateHle()`, so product mode is unchanged.
- **Which dump is a per-device choice too.** `fw::select` is the one search
  all eight firmware devices run: the path knob first (`POM68K_CUDA_FW`,
  `POM68K_ADB_FW`), then the board's ordered candidate list, then the HLE
  substitute. Before it, only `V8Memory` honoured an override at all, so on
  the other six Egret/Cuda boards "use THIS revision" did not exist. The
  window offers every dump found beside the candidates —
  `fw::discoverDumps()` scans their directories — marks the factory parts
  and the one currently loaded, and takes an arbitrary path for anything
  else. Two subtleties both gated: a dump pick is a pending change *on its
  own* (same mode, different machine), and going back to automatic is an
  explicit typed state rather than an empty inherited path.
- **It lists what THIS machine built.** A Centris has no Egret; the Mac Plus
  has neither an Egret nor an ADB transceiver. An empty list is a real
  answer ("no LLE/HLE choice exists here"), not a failure to populate.
- **Changes are staged and applied by a relaunch**, because the devices are
  built once from injected `CoreFirmwareConfig` before the first instruction
  — there is no live toggle to offer. Apply emits the complete live set as
  typed `FirmwareOverride` values (`Adb`, `Egret`, `Cuda`, `TobyDecl`);
  `GuiHostServices`
  normalizes them into `--firmware-override=<target>:<mode>:<path>` arguments
  on the process's exact launch arguments. Empty path means automatic and
  explicitly defeats an inherited legacy `POM68K_*_FW` value. Egret and Cuda
  now keep distinct injected paths, while `POM68K_CUDA_FW` seeds both only at
  the compatibility boundary.

It is reached from **Peripherals → LLE / HLE controllers…** and listed
under Windows (until 2026-09-13 it sat at bar level, because the Machine
menu then carried the whole catalogue inline — see the menu-bar section
above). The window also **opens itself once** on the first frame a machine
reports a substitute, which is what makes the stderr policy hold for a
GUI-only user; it never re-opens after being closed, and never appears on a
fully-LLE machine.

### The "Abstraction Levels (LLE / HLE)" window (`src/GuiAbstractionWindow.*`)

The master table of `docs/LLE_VS_HLE.md`, live: one row per subsystem
(CPU cores, MMU/FPU/040 cache, board logic, SCC, storage, ADB and the
microcontrollers, video, sound, host-side machinery) in that document's
five classes — Pure LLE, LLE simplified, HLE replacement, HLE hack, Host
convenience. The rows are data in `src/AbstractionCatalog.*` (no ImGui);
`abstraction_catalog_test` checks that every file a row names exists, that
every platform kind, `lle::Module` and `firmware::kManifest` entry has a
row, and that the document's table lists the same ids, classes and
sections. Edit the catalogue and the table together.

What only the window can say is the class **running now**, and it takes it
from the same sources as the rest of the shell, never from a second copy:
a firmware row (Egret/Cuda, ADB transceiver, Toby declaration ROM, M50753,
Pangola ROM) reads the device's report in the session's `lle::Registry` —
present only when the machine built the part, degraded to its fallback
class when it runs the substitute, with the dump path the device searched
as the hint; the engine row reads the CPU binding (`GuiCpuPanelState`); the
Mac II Slot Manager hack shows engaged only while the ADB fallback runs.
« This machine » filters by the profile's platform kind
(`MachineCatalog.h`); « All machines » dims what this one lacks. The window
explains and never changes anything: a firmware choice is still the
Peripherals window's. It is reached from **Peripherals → Abstraction
levels…** and from Windows; `gui_windows_test` renders it headlessly
(`gui_abstraction*.ppm`) and `gui_machine_window_test` opens it from the
menu.

### The "ROM Status" window (`src/GuiRomWindow.*`)

The ROM catalogue (§ "The ROM catalogue" below) against this host, and the
only place the GUI downloads or imports a dump. One row per `kRomDumps`
entry, grouped by kind (machine ROMs, controller firmware, declaration
ROMs): the store's state chip (Verified / Shadowed / Mismatch / Missing,
with its detail), the label, the need (Required / Substitute - the HLE
fallback runs / Optional), the profiles that use it, where it was found
and, for a missing row, what is lost (`absent`) and whether RetroBIOS also
serves it or only the POM68K archive does. « This machine » keeps the rows
of the focused profile (the running machine, or the model the Set Up
window is preparing); « All dumps » shows the catalogue with those rows
highlighted; a text filter matches label, id, path and machine. The
summary line counts verified and missing dumps and names the destination
(`writableRomsDir`), or why nothing can be installed.

**Threads.** Every action is a job on ONE worker thread the window owns
(`RomJob`): the scan (every candidate hashed), the download (`fetchRoms`)
and the import (`importRoms`). The frame reads a mutex-guarded copy of the
progress; Cancel sets the atomic the library polls and joins; the state's
destructor does the same, so quitting mid-download waits one curl poll
(30 ms), not the download. Every job ends with a scan unless cancelled, and
a cancelled download or import is followed by one. The browser build has no
threads: there the job runs inline and the download is refused
(`romFetchAvailable`).

**Network.** Opening the window only scans. A download starts on a click
in this window or on « Download ROMs for this Mac... » in **Set Up a
Macintosh**, which is offered (never started) when no ROM file was found
for the chosen model; that button opens this window on the model, and
« Back to Set Up a Macintosh » returns to the guide, which looks for the
ROM again. The result separates dumps from the POM68K archive, from
RetroBIOS and failures, and states `archiveError` on its own line.

**After an install** the window rescans and calls
`MachineFactory::forgetRomSignatures()`, so the Machine menu's greyed
profiles and the guide's discovery see the new files. A running machine
keeps the firmware and declaration ROMs it started with; the window says
so.

**Drops.** The application has one drop callback (`DiskBaysDrop.cpp`), and
`diskBaysRouteDrop` routes each path: the ROM window first
(`romDropWanted`: a folder, a `.zip`, or a file exactly the size of a
catalogued dump whose extension is not another disk image's - none is a
floppy or CD size, and dumps are often `.bin`, which the Disks window reads
as a CD), then a disk image to the Disks
window, then any other small file to the importer, which reports what it
did not recognise. Dropped ROM inputs are queued and imported on the next
free frame, and the window opens.

It is reached from **Machine → ROM Status...**, from Windows, from the Set
Up guide and from a degraded firmware row of the Abstraction Levels window.
`gui_rom_window_test` renders it headlessly with no network and no ROM
(`gui_roms-*.ppm`): an empty temporary tree with the real scanner, a fake
scan with every state, a held fake download (progress, Cancel), a mixed
finished result, the real `fetchRoms` over a fake transport whose archive
answers 404, the destructor joining mid-download, the drop router and a
dropped import. `gui_machine_window_test` opens it from the menu and drives
the guide's offer and the way back.

### The "AppleTalk / Ethernet" window (`src/NetworkWindow.*`)

Out of `GuiShell.cpp` since 2026-09-13, when the DaynaPort selector took the
shell past its size ceiling. It renders `AtalkHub::snapshot()` — a copy taken
under the hub's lock, never a device — and keeps two kinds of control apart:

- **Live**: the four AppleTalk services and the card's cable, each through
  `AtalkHub::setService`, applied on the machine thread; and the services'
  identity (names, folders, gateway/DNS) through `AtalkHub::reconfigure`,
  which restarts each service under the hub's lock — sessions, an open print
  job and MacIP leases are cut, the NBP names re-registered, the LocalTalk
  zone untouched. `GuiHostServices` applies the relaunch line's
  `--atalk-<key>=` values to the hub at startup (`applyNetworkConfig`) and
  serializes the hub's current configuration back at relaunch
  (`networkConfigOf`), so what the window applied is what the next process
  reads. « Show folder » hands a folder to `open` / `xdg-open` / `explorer`.
- **Staged + relaunch**: the card's presence and SCSI ID. Same contract as
  Disks and Peripherals — a Mac probes its SCSI bus once, at boot — and
  the same mechanism: `GuiRelaunchState::stageOwnCommandLine()` re-execs the
  session's own arguments, with the choice serialized as `--daynaport=<id>`
  by `RuntimeConfigRelaunch.cpp`. The relaunch line always carries the
  session's effective card, staged or not, so a relaunch reads the same
  whether the card came from the environment, the command line or the window.
  The bus occupancy that greys out a disk's ID is sampled once at wiring
  (`GuiHostServices::wireNetwork`, through `Ncr5380::target` /
  `Ncr53c96::target`).

The window is reachable with `POM68K_APPLETALK=0` and no card: that is where a
card gets staged on a machine that has none. `docs/APPLETALK.md` §0.3 lists
the blocks.

`peripheral_lle_test` covers the controller model —
registration, the product-mode contract, the reason on all three paths,
`dumpAvailable` against a real file, and the typed mapping including distinct
Egret/Cuda identities and explicit automatic-path restoration.
`gui_windows_test` renders the real controller and AppleTalk/Ethernet windows
headlessly and drives their controls, including staged firmware choices
and network service configuration. `gui_machine_window_test` covers the
machine frame and menus; `gui_relaunch_smoke_test` exercises relaunch in a
real process. Recorded executions belong in `STATUS.md`; remaining Windows
failures and the manual host-folder reveal check belong in `TODO.md`.

The network window shows file sharing and its editable folder first.
Printing, MacIP, protocol counters and capture controls are folded by
default; an active capture or capture error keeps its controls visible.
Window heights are constrained to the viewport so expanded sections scroll
instead of putting actions below the screen. The disk window places boot
selection and staged-change actions above the media list. Controller choices
use product labels (original firmware / software substitute), show a missing
firmware's expected path and describe restart effects without startup knobs.
The Disk Library's Add image action opens a folder browser at the top of the
window. It filters files to supported disk image extensions and also accepts
a typed path. Imported or dropped images join the existing drive pickers;
the UI confirms that step before the user selects a bay.

### What a gate prints about its own assets

Every gate that opens a user-provided file prints one `ASSET` line per file
before it boots — path, size, SHA-256, and for a disk image the HFS volume name
and `drVolAtrb` with bit 8 decoded:

```
ASSET disk   "hdv/MacOS-8.1-boot.vhd" 314621952 B sha256 ea4f068a…
             HFS "Mac-8.1-US" drVolAtrb $0100 clean
```

One call, `testasset::report({ rom, img });` from `tests/AssetFingerprint.h`
(header-only; `tests/` is on the include path for every gate). The role label is
deduced from the path, so there is nothing per-gate to keep consistent. The
volume probe walks the Apple Partition Map when block 0 is `'ER'` and falls back
to a bare MDB at offset 1024 for the flat `.dsk` images.

**Why it exists**: `roms/` and `hdv/` are user-provided and gitignored, so a
gate's fixture can change under it with nothing in the record. On 2026-08-06
that cost two wrong "code regression" diagnoses — `CHANGELOG.md` 2026-08-09.
`assets.lock` (repo root) pins the qualified reference set: machine ROMs
(and `machine-rom-variant` rows — another revision a profile accepts),
declaration ROMs, controller firmware, reference disks and reference floppies.
Its ROM rows are, row for row, the ROM catalogue described below.
The manifest itself is the source of truth for the current inventory.
Each row records role, label, size, SHA-256, path and qualified
`MachineCatalog` profile slugs. The tracked manifest contains only identities,
never copyrighted bytes.

`python3 tools/verify_assets.py` validates the manifest schema and every
present entry (size + SHA-256; `--strict` also refuses missing files). Roles are
structural: firmware and ROMs stay below `roms/`, while a `reference-disk` row
is rejected unless its path is below `hdv/ref/` and a `reference-floppy` row
(since 2026-09-16: the two 400 K MFS System floppies of the 128K/512K) unless
below `disks35/ref/`. A fixture placed there is immutable by construction:
`FixtureStore.h` treats `hdv/` and `disks35/` alike, `ScsiDisk::open` and
`SonyDrive::insert` route a writable open to the `work/` twin through
`routeWritableOpen`, and a floppy whose write-back is switched on after the
insert (the DAFB runner's order) is routed at flush time instead —
`floppy_persist_test` proves both orders leave the reference bytes intact. The verifier also cross-checks profile slugs
against `MachineCatalog.h` and requires every catalogue profile to be covered exactly
once by `machine-rom` rows. Every normal
`hdv/<name>` lookup now prefers that twin (`FixtureStore.h:23-39`) in both the
GUI (`GuiHostServices.h:48-51`) and gate search (`AssetFingerprint.h:129-138`). A
writable GUI open maps it to `hdv/work/<name>`, creates the directory and
clones once; later sessions reopen the persistent work copy. An explicit path
outside `ref/` keeps the historical direct-write behaviour. The Disks
picker lists reference media explicitly (`DiskBays.cpp:207-235`), and
`fixture_store_test` proves preference, fallback and clone isolation without
an Apple asset.

**Bit 8 clear is a tell, not a verdict.** `hdv/HD20SC.vhd` read `$0000` when
this preamble was written, and four green gates booted from it. It says where to
look first when a boot gate goes red. Cost is ~265 MB/s, 1.4 % of
`q605_boot_etalon` — no cache, no opt-out knob. The mechanism is itself gated by
`asset_fingerprint_test` (`unit`, asset-free).

**And the bit moves.** That same HD20SC reads `$0100` since 2026-08-14 — it was
cleanly unmounted by something, and nothing recorded it. The System scavenges a
dirty volume and skips a clean one, so the identical boot to the identical
desktop went from 295 SCSI commands to 178 and took three boot gates red with
it (`CHANGELOG.md` 2026-08-15). The preamble printed the change on every run of
all three; nobody read it, because a fixture is not where you look for a
regression. **Read the ASSET lines of a red gate before its diff** — that is
what they are for, and a criterion that a fixture edit can move is not a
criterion (`tests/FinderSignature.h`).

### The ROM catalogue: status, download and import

`src/RomCatalog.h` (`kRomDumps`) lists every user-provided dump POM68K opens:
machine ROMs, Egret/Cuda/PIC/PMU/PG&E firmware and declaration ROMs — 52
rows — each with its label, **canonical path** (the path a download or an
import writes, and its member name in the archive), the other paths the code
also probes, size, SHA-256, CRC-32, the profiles that use it, what its
absence costs (`Required` / `Substitute` / `Optional`) and, when RetroBIOS
carries it, where. It is held to the existing owners rather than standing
beside them: a `static_assert` against `kMachineProfiles` (one default
machine ROM per profile: the required row under its menu's identity) and `rom_catalog_test`
against `assets.lock`, `firmware::kManifest` and the literal paths the
devices open.

The library `pom68k_roms` (headless, no ImGui) has four parts:

| Header | Owns |
|---|---|
| `RomStore.h` | `RomSearch` (working dir, executable dir, firmware root), `scanRoms`/`checkRom` — the runtime's own search order, every candidate hashed — `writableRomsDir`, and `installRom`, the only writer |
| `RomFetch.h` | `fetchRoms`: the POM68K archive first, RetroBIOS at a pinned commit second |
| `RomImport.h` | `importRoms`: files, folders and zips identified by SHA-256 |
| `ZipReader.h`, `HostProcess.h` | in-process stored/deflate zip reading; one helper program run with argv, deadline and stop |

**Writes.** `installRom` checks size and SHA-256 before touching the disk,
leaves identical bytes alone, copies a different file in the way into
`roms-replaced/` (beside `roms/`, outside the signature scan) and refuses to
replace it if that copy fails, then writes beside the destination and
renames. A symlink in the way is replaced by a file; its target is never
written. `writableRomsDir` is `<cwd>/roms`, else `<cwd>/../roms`, else a new
`<cwd>/roms`; packaged builds start in their data directory, so downloads land
there, and a folder inside a macOS `.app` or a read-only one is refused.

**ZIP reader.** The ROM importer and downloader use `zip::listEntries`
to check the single-disk directory counts and byte extent before extraction.
`readEntry` bounds member data at the directory start and compares the
method, encryption and descriptor flags with the local header. CRC and
sizes must agree with the directory, either in the local header or in a
streaming data descriptor with or without its signature. DEFLATE accepts
unused bits in the last byte and rejects extra whole bytes. A failed
list, read or inflate leaves its output vector empty.

Run `ctest --test-dir build -V -R '^zip_reader_test$'` to see the 100
numbered cases. Each group of 20 covers one area in order, from the end
record through directory entries, member reads, raw DEFLATE and valid
archive variants. All fixtures are synthetic.

**Sources.** Primary: `https://archive.org/download/pom68k_firm/pom68k_firm.zip`
(one zip, members named by catalogue path). Secondary: RetroBIOS
(`github.com/Abdess/retrobios`) at the commit pinned in `RomFetch.h`; 20 rows
map to a file or a romset member there, each verified byte for byte, the
other 32 are archive-only. Any byte from either is gated by `installRom`. A
zip whose directory declares more than 96 MiB is refused before unpacking. The
transport is the system `curl` with `--proto =https --proto-redir =https`, a
size ceiling and timeouts (the argv is pinned by `rom_fetch_test`); the
browser build reports the download as unavailable.

**Archives.** `tools/build_asset_archives.py firm --out <file>` builds
`pom68k_firm.zip` from a private `roms/` tree — dumps are found by digest
whatever their local name, missing rows are listed — and
`tools/build_asset_archives.py media --out <file>` builds `pom68k_media.zip`
from the explicit list `tools/test_media.sha256` (the `assets.lock` reference
media plus the other images asset-requiring gates open; not the whole of
`hdv/`). `tools/fetch_test_media.py` installs that media into a tree, never
overwriting a file and keeping `ref/` copies read-only. Neither script uploads
anything, and the builder refuses to write inside the repository.

**Gates** (all `asset-none`): `rom_catalog_test`, `zip_reader_test`,
`rom_fetch_test` (a fake server: archive ok, 403, HTML, wrong member, wrong
RetroBIOS bytes, zip bomb, backup-before-replace, cancel, shadowed save, curl
argv, the process runner), `rom_import_test`, and the two scripts'
`--self-test`s, `asset_archives_script_test` and `fetch_test_media_test`.

Pinned CPU vector suites, which are gates in their own right:
`sst68000` (**1 000 058** accepted SingleStepTests 68000 vectors),
`sst68030` (**3 082** pinned integer/MMU/bus-fault/FPU vectors from the
WinUAE/Hatari oracle; rulings D1-D23 in `oracle/fuzz/disputes/NOTES.md`),
`sst68040` (**7 200/7 200** integer/random/MMU vectors).

The smaller public corpus in `tests/cpu_vectors/` travels with a clean
checkout: the 030+68882 and full-040 recipes and current counts live in
`tests/cpu_vectors/manifest.json`, including varied MMU trees, faults and
multi-instruction FPU sequences. `ctest -L cpu-vectors` verifies their
identities and requires every vector to execute; these `asset-none` gates
also run in CI and the nightly ASan/UBSan tier. Recipes and regeneration
instructions are in `tests/cpu_vectors/README.md`. The oracle's separate
smoke tests and exact regeneration are checked by the Linux CI job.

---

## 7. Sources

MAME `src/mame/apple/mac128.cpp`, `macii.cpp`, `maclc.cpp`, `maclc3.cpp`,
`maciivx.cpp`, `maciici.cpp`, `macquadra605.cpp`, `macquadra630.cpp`,
`macquadra700.cpp`, `macquadra800.cpp`, `maciifx.cpp`,
`macpwrbkmsc.cpp`, `machine/applepic.cpp`, `machine/msc.cpp`,
`machine/m68hc05pge.cpp`, `machine/djmemc.cpp`,
`machine/iosb.cpp`, `machine/f108.cpp`, `machine/rbv.cpp`,
`machine/v8.cpp`, `machine/vasp.cpp`, `machine/sonora.cpp`,
`machine/adbmodem.cpp`, `machine/macadb.cpp`, `machine/swim2.cpp`,
`video/dafb.cpp`, `video/mv_sonora.cpp`, `video/valkyrie.cpp`,
`machine/ncr5380.cpp`, `machine/ncr53c90.cpp`, and `cpu/pic16c5x/pic16c5x.cpp`
· WinUAE/Hatari m68k + MMU/FPU cores · Motorola MC68030UM / MC68040UM /
MC68881-882UM · pce-macplus (`macplus.c`, `mem.c`, `scsi.c`, `iwm.c`)
· Mini vMac (`GLOBGLUE.c`, `SCRNEMDV.c`, `SNDEMDEV.c`, `RTC.c`)
· GttMFH 2e (archive.org) · *Inside Macintosh* III · *Inside AppleTalk*
· netatalk 2.4.9 + macipgw · retro.co.za Mac PAL reverse-engineering
· bigmessowires.com "Plus Too" series · mcosre/gryphel ROM version lists.

(MAME sources are mirrored locally at `~/src/refs/` — the docs' "refs/mame"
paths are not repo-relative.)
