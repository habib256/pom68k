# S2b — the 68040 instruction-fetch window on Dirk's core at 6fe8598

Status: design study plus a draft queue patch (`0021-draft.patch`). Nothing
in `/home/gistarcade/src/pom68k` was modified, built or run. Everything
measured below comes from a clone of upstream Moira, under this directory.

## 0. Verdict

**Dirk's commit does not make the window pointless.** It replaced the
64-entry linear ATC scan and history bits by a 4-way set lookup with an
inline hit path, and that alone took about 30 % off a 68040 core-only loop
here. But after his commit the translation still costs about 10 ns per
instruction in the register-only loop (MMU on 32.7 against MMU off 22.8),
and the window removes it together with about 6 ns of host dispatch
(`read16()`, `dsack()`, `getFC()`: MMU off 22.8 against window 16.6). These
are differences between runs, not a profile (`perf` is not permitted on
this host):

| Core-only microbench (§ 5), ns per instruction, MMU on | mixed loop | register-only loop |
|---|---|---|
| b0c0c0f (before his commit) | 70.0 | 46.2 |
| 6fe8598 (his commit) | 46.5 (−34 %) | 32.7 (−29 %) |
| 6fe8598 + 0021, window on (in-process ABBA vs off) | 33.8 (−29 %) | 16.4 (−50 %) |
| for scale: 6fe8598, translation disabled, no window | 32.2 | 22.8 |
| 6fe8598 + 0021 built `-flto=auto -march=native` (POM68K's default), window off → on | 50.2 → 34.2 (−32 %) | 35.9 → 18.2 (−49 %) |
| same LTO build, null pair (base binary, both arms identical) | +1.9 % | −0.9 % |
| our 20 queue patches + 0021 on 6fe8598, `-O2`, window off → on | −28 % | −50 % |

Same state checksum and the same clock in every window-on/off pair. With
the window, the MMU-on loop runs as fast as the MMU-off loop (16.4 vs 16.6).

What that does and does not say:

- These are **core-only** numbers from a toy host (a two-branch array
  `read16`, the default `sync()`), g++ 15.2, POM68K's Moira defines, pinned
  to one core, with a concurrent build on the host (load average 6-10).
  The rows are `-O2` without LTO except the LTO row; LTO with
  `-march=native` gives the same deltas, so the gain is not an artefact of
  missing cross-unit inlining. The mixed loop crosses a page boundary twice
  per iteration (JSR/RTS into another page), so its −29 % already pays a
  window re-open every ~4 instructions, more often than the ~15 the fork
  measured at the idle Finder. They are not `jit_bench` figures and must not be quoted as
  POM68K speed. POM68K's per-instruction costs (`sync()`/`catchUp()`, the
  real memory map, devices, LTO) dilute the share of the fetch; the
  machine-level gain is **unknown** until the ABBA of § 6 is run.
- **Recommendation:** carry 0021 as drafted, admit it only on a `jit_bench`
  (Q605, interpreter) ABBA beyond the host floor, with an equal
  fingerprint (§ 6). If it does not pay there, keep only the epoch part
  (≈ 15 lines in `MMU040.h/.cpp`), which the JIT layer needs anyway (§ 3.4,
  SRC_PLAN § 2).
- What 6fe8598 settles **without** a patch: the **ATC-only probe** (his
  public const `atcFind()` and `testTT()`), and the **exact touch**, which is
  no longer a history bit but one step of the 2-bit `icounter` per ATC
  access (`icounter` is public; 0021 moves `atcAccess()` to public).
- What still needs the core: an **invalidation signal** (`MMU040::epoch`)
  and the **direct read** in `readInstr` (0021).
- **Inertness has a price unless compiled out.** A run-time-only first
  version cost +3.0 % on the register-only loop for a host that never
  enables the window (pinned cross-binary ABBA, 5 rounds: 32.57 → 33.56
  ns). The draft therefore gates the code with `MOIRA_FETCH_WINDOW`
  (default false): with the gate off, +1.2 % on the register-only loop
  (32.58 → 32.96, ranges overlapping) and −0.1 % on the mixed loop, i.e.
  at or below the noise of this loaded host.

## 1. What 6fe8598 does

Files: `Moira/MMU/MMU040.h`, `Moira/MMU/MMU040.cpp`, a unit test
(`MMU040 ATC organization`) and one comment in the UAE comparison.

| Before (b0c0c0f) | After (6fe8598) |
|---|---|
| `iatc[64]`, `datc[64]`, fully associative, every lookup a linear scan of 64 entries (`atcFind`) | the same arrays, organised as **16 sets × 4 ways** (MC68040UM 3.3 per his comment). `atcSet(addr)` = 4 logical bits above the page offset (bit 12 or 13 by `TC.P`) × 4. A lookup compares **at most 4 entries** |
| `Atc040Entry::history` bit per entry, `atcTouch()` sets it on every hit and clears all others when all 64 are set (a 64-entry pass on the hot path) | `history` removed. One **2-bit replacement counter per ATC** (`icounter`, `dcounter`), advanced by `atcAccess(fc)` on every ATC access. Replacement: the first invalid way of the set, else the way the counter points to |
| `translate()` out of line: TT test (out-of-line `testTT`), `atcFind` with the write-M invalidation inside, insert on miss | `translate()` is **inline in `MMU040.h`**: `fc != 7`, two inline `testTT()` (a disabled register costs one bit test), `atcAccess(fc)`, `atcFind()` in the set, then a fault / first-write test; everything else (CPU space, TT match, miss, fault, first write to an unmodified page) goes to the out-of-line `translateSlow()`. A first write overwrites the hit entry in place (`atcInsert(..., line)`) |
| `peek()` scanned the ATC itself | `peek()` uses the const `atcFind()`, no counter step |
| `test()` (PTEST) inserted | `test()` counts an access and inserts |
| serialized: entries incl. `history` | serialized: registers, **`icounter`, `dcounter`**, entries without `history` — **his snapshot layout of the MMU040 changed** (§ 7, Q-A) |

No generation/epoch counter, no fast path specific to instruction fetches,
no cache of the last hit. Transparent translation and translation disabled
do not count an ATC access (`translate()` calls `atcAccess` only after both
TT tests miss; `Moira::translate()` returns before the MMU when `TC.E` is
clear). A table walk charges no cycles: `walk()` reads descriptors with
`read32()` and no `SYNC` (read, not measured).

What the fork's 040 speed-up provided and where it stands now:

| Fork (`0139930a`) | On 6fe8598 |
|---|---|
| O(1)/last-hit ATC probe instead of a 64-entry scan | **done by Dirk**: ≤ 4 compares in one set, inline |
| history touch on a window hit (`mmu040AtcAccessI += n/2`, the J3b lesson) | **becomes the counter**: one `atcAccess(FC::USER_PROG)` per windowed word if the window is ATC-backed. Public `icounter`; `atcAccess` private → made public by 0021 |
| `pomJitMmuGen` bumped at every map change, `pomJitAtcEvict` per page and space | **not provided**: needs `MMU040::epoch` (0021) |
| `pomJitFetch` serving `ird`/`irc`/extension words from a host pointer | **not provided**: `readInstr` still calls `translate()` + `read16()` + `dsack()` per word (0021) |
| interpreter arms the window itself (`pomSetInterpWindow`, 2026-11-07: "a third of the 68040 interpreter after the hot translation") | 0021 arms it inside `readInstr`, for both engines |

## 2. The 68040 fetch path at 6fe8598, call by call

All instruction words of the 020 core go through one function:
`prefetch()` (`MoiraDataflow_cpp.h:1370`), `fetchIrc()` (1386),
`fetchFirstAt()` (1426), `fullPrefetch()` (1444), `readExt()` (1468-1470),
`readExtLast()` (1483) all call `readInstr<C, F>(reg.pc)`
(`MoiraDataflow_cpp.h:868`). The 68LC040/68040 run `Core::C68020` with
`iCache.emulated == false` (`Moira.cpp:120`: emulated below the 68EC040
only), so each word takes:

1. `setFC(FC::USER_PROG)` — a byte store (`MOIRA_EMULATE_FC`).
2. `SYNC(2)` — **virtual `sync()`**; in POM68K `MoiraCpu::sync` →
   `clock += 2`, `onSyncCharge`, `catchUp()` (deadline compare, rarely a
   flush). Stays with a window: it is time.
3. `misaligned<C, Word>` — constant false on the 020 core.
4. `CHECK_WP` test on the logical address, `POLL_IPL` if `F & POLL`.
   Stay with a window (before it).
5. `translate<C, false, Word>(addr, getFC())` (`MoiraExecMMU_cpp.h:157`):
   - **`getFC()`** out of line (`Moira.cpp:404`, a switch on `fcSource`);
   - `mmu.isEnabled()` (switch on the MMU model, inline; `isActive()`
     with our patch 19);
   - `mmu.translate()` (switch, inline) → `MMU040::translate()` inline:
     `fc != 7`, `testTT(itt0)`, `testTT(itt1)`, `atcAccess` (counter),
     `atcFind` (set index from `tc`, ≤ 4 compares), fault/first-write
     test, `physical | offset`; the `std::optional` is unwrapped.
6. **`read16(phys)`** — virtual; POM68K `MoiraCpu::read16` stores
   `pomBusAddr` and calls `Memory::read16` (out of line unless LTO inlines
   it), whose decode is: `< $40000000` → overlay test → RAM bound → two byte
   loads (`CentrisMemory.cpp:544`; the other three maps alike).
7. `fill = cpuModel < M68EC040 && …` — false.
8. **`portSize(dsack(phys)) != 4`** — virtual `dsack()`; the 040 wrappers
   return `DSACK_16` (`src/Moira040Cpu.h:215`), so **+4 penalty per word**.

Cost centres the window removes: 5 (getFC + MMU switch + inline ATC hit),
6 (a virtual call into the memory map and its decode) and 8 (a virtual
call). It keeps 1-4 and the penalty itself.

## 3. The window (0021)

### 3.1 State added

In `Moira` (protected): `bool fetchWindowEnabled` and
`FetchWindow fetchWindow` (`MoiraTypes.h`). Config option
`MOIRA_FETCH_WINDOW` (`MoiraConfig.h`, default false) compiles the
`readInstr` part in; POM68K would define it true next to its other Moira
defines (`CMakeLists.txt:334-336`, `cmake/Pom68kInterpGates.cmake`).

| Field | Meaning |
|---|---|
| `host` | host bytes of the window's first byte, or `nullptr`: the page has no host memory, read it from the bus and **do not ask again** (negative cache, one `fetchSpan()` per page and epoch) |
| `base` | logical page base |
| `limit` | `pageMask` (page size − 1): offsets below it start a word inside the page; 0 = closed. The test `addr - base < limit` is one compare and never reads past the page |
| `epoch` | `MMU040::epoch` after the opening fetch's translation (a miss inserts first, then the window records) |
| `super` | `reg.sr.s` of the opening fetch |
| `atc` | the translation is an ATC hit: `mmu.isEnabled() && !testTT(addr, fc, false)` |
| `narrow` | `portSize(dsack(phys)) != 4` at opening |

In `MMU040` (public): `u32 epoch`, not serialized. `atcAccess()` moves
from private to public. Nothing else; no new virtual call on any path of a
host that does not enable the window.

### 3.2 Where it is checked (readInstr, 020 core, non-cache arm)

```
setFC; SYNC(2); [misaligned]; WP check; POLL_IPL;
if iCache.emulated → his cache path (020/030), unchanged
else:
    inWindow = addr - base < limit && epoch == mmu040.epoch
               && super == reg.sr.s && fcSource == 0
    if inWindow && host:
        if atc: mmu040.atcAccess(USER_PROG)       // the exact touch
        if narrow: budget.penalty += 4
        return host[off] << 8 | host[off+1]
    phys = translate(...); result = read16(phys); …   // his path, unchanged
    if !inWindow && fetchWindowEnabled: openFetchWindow(addr, phys)
```

`openFetchWindow` returns at once below the 68EC040 or while SFC/DFC drive
the pins, so the 020/030 paths are untouched (the window can never open for
them). The whole block is compiled only with `MOIRA_FETCH_WINDOW`
(`MoiraConfig.h`, default false; the test is `MOIRA_FETCH_WINDOW &&
inFetchWindow(addr)` and `if constexpr` around the opening). Built with the
option but never enabled, a host pays one compare per 040 fetch
(`limit == 0`); built without it, nothing in `readInstr`.

### 3.3 Why it is exact (and how the test proves it)

A windowed fetch must leave what `translate()` + `read16()` + `dsack()`
would leave. `translate()`'s ATC-hit path has exactly one side effect, the
counter step; `read16()` on a `codeSpan()` page has none (that is the
host's promise); `dsack()` is a pure function of the address. So the window
is exact as long as `translate()` would take its hit path through the same
entry, with the same result:

| What could change that | Covered by |
|---|---|
| `TC` write (E bit, page size) | `setTC()` always calls `atcFlush()` → epoch |
| `ITT0`/`ITT1` write (a TT match beats the ATC; a TT that stops matching sends fetches to the ATC) | epoch bump in `setITT0/1` |
| `DTT0`/`DTT1`, data ATC | cannot affect a fetch (`(fc & 3) == 2` → `itt*`, `iatc`); no bump, so data-side misses do not close the window (the fork's 2026-07-31 churn lesson) |
| `URP`/`SRP` (raw stores in `MoiraExec_cpp.h:3552-3553`) | **no bump needed**: a new root leaves every ATC entry valid, so `translate()` still hits the same entry; on the silicon too the ATC is what translates until PFLUSH |
| descriptor rewritten in memory without PFLUSH | invisible to `translate()` until the entry is replaced; replacement is an `atcInsert()` into the instruction ATC → epoch |
| replacement of the window's own entry (a miss in the same set, PTEST into fc 2/6, the in-place first-write rewrite through `MOVES` to program space) | `atcInsert()` bumps when `(fc & 3) == 2` |
| PFLUSH (An), PFLUSHN, PFLUSHA(N) | `atcFlushPage()`, `atcFlush(bool)` → epoch |
| reset | `MMU040::reset()` → epoch; `clearState()` closes |
| supervisor/user switch (the ATC entry is keyed by S; S-only pages fault in user mode) | `super` in the window |
| `MOVES` (FC from SFC/DFC) | `fcSource == 0` in the test; `openFetchWindow` refuses too |
| CPU model change | `setModel()` closes |
| snapshot load (ATC arrays replaced without a bump) | `serialize()` closes (also on save and `checksum()`: harmless, one re-open) |
| MOVEC to CACR, CINV/CPUSH | nothing: his core has no 040 cache; the host pointer shows every write; the JIT layer keeps its own `didChangeCACR` flush |
| host map change (boot overlay flip, ROM reload) | **host** calls `closeFetchWindow()` (`jitMapChanged()`, SRC_PLAN § 1). Not an MMU event, so the epoch cannot see it |
| host pokes the ATC arrays directly | host calls `closeFetchWindow()` (and bumps `epoch` if it wants the JIT to see it); documented on the API |

**U bits.** On 6fe8598 a U bit is written only by `walk()`. The window
never skips a walk: it serves only pages whose translation is an ATC hit,
and any insert into the instruction ATC (the only way that hit can go away)
closes it, so the next fetch of a page whose entry was evicted walks and
sets U exactly as without the window.

**M bits.** Fetches are reads; the window never applies to a write.

**Bus errors and access faults.** A window opens only after a fetch whose
`translate()` and `read16()` returned (no `BusError`). A page that faults
(invalid, S-only from user mode) is never windowed; a page whose state
changes goes through the epoch/super test. Host bus errors cannot arise
from `codeSpan()` memory by its contract. A misaligned PC: the 020 core
does not test it in `readInstr`; the window reads the same two bytes the
host's `read16` would (POM68K's maps read `ram[a] << 8 | ram[a+1]` at any
alignment) — a host whose `read16` behaves otherwise on an odd address must
not declare that span. [F] for hosts other than POM68K.

**Counter (exact touch).** One `atcAccess(FC::USER_PROG)` per windowed word
when `atc`; none for TT or E=0, as in `translate()`. Words that bypass
`readInstr` (`readStatusRefill()`'s `read<PROG>`, PC-relative operands)
still go through `translate()` and count there.

The unit test in the patch (`MMU040 fetch window`, `Tests/Unit/MmuExecTests.cpp`)
runs each program on two CPUs, window on and off, and compares after
**every instruction** the clock, the PC, `icounter` and all 64 instruction
ATC entries, and at the end the full `checksum()` and the whole RAM (U bits
included). Cases: ATC hits (4K and 8K pages), translation disabled, ITT0
match, PFLUSHA and PFLUSH (A0) in the loop, `MOVEC D2,ITT0` in the loop,
the window's ATC set flooded from outside every 100 instructions, a
supervisor→user switch mid-loop, and a snapshot restored mid-loop from a
donor CPU that maps the code page to another frame (`copyState()`, with
the donor's RAM). It also requires that the window served the fetches (window-on
`read16` count < 1/10 of window-off) where it should.

Mutation check (each mutation built and run against the test):
| Mutation | end-state test (first version) | per-instruction test (patch) |
|---|---|---|
| no counter step in the window | caught | caught (11 failures) |
| counter step also for TT / E=0 windows | — | caught |
| no epoch bump on an instruction-ATC insert | caught | caught |
| no epoch bump in `setITT0` | caught | not re-run |
| no `narrow` penalty | caught | not re-run |
| no supervisor test in `inFetchWindow` | **missed** | caught |
| no epoch bump in `atcFlush(bool)` (PFLUSHA) | **missed** | caught |
| no epoch bump in `atcFlushPage()` (PFLUSH (An)) | — | caught |
| no `closeFetchWindow()` in `serialize()` (snapshot restore) | — | caught (5 failures) |

(The mutations were run before the compile-time gate was added; the gate
does not change the window's logic, and the unit library is built with it
on.)

The first version of the test compared only the end state and let two
mutations through (the missed insert converged by the end of the loop);
the per-instruction comparison was added for that reason.

### 3.4 How the host declares a span, and the boards

Delegate `const u8 *fetchSpan(u32 physPage, u32 &len) const`, default
`nullptr`. Contract: the bytes read like `read16()`, without side effects,
one port size for the whole page, the pointer valid and showing all writes
until `closeFetchWindow()`. The window is used only if `len` covers the
whole page.

All four 68040 boards already have the right function: `codeSpan(phys,
len)` (`Q605Memory`, `CentrisMemory`, `Q700Memory`, `Q630Memory`): plain
RAM and ROM only, refused under the boot overlay (a read clears it), never
I/O, VRAM or holes, the ROM span stopped at the 1 MB mirror seam, RAM flat
(no mirror). So arming is one override in `MoiraCpu` forwarding to
`mem_.codeSpan`, `setFetchWindow(jitConfig.fetchWindow)` in the
`Moira040Cpu` constructor (the existing `POM68K_JIT_FETCH` knob, read at
the startup boundary), and `closeFetchWindow()` in the four
`jitMapChanged()`. Details and line numbers: `SRC_PLAN.md`.

`dsack()`: the 040 wrappers answer `DSACK_16` everywhere
(`Moira040Cpu.h:215`, [F] speed setting), so every window is `narrow` and
charges +4 per word, as now. Fingerprints must not move.

### 3.5 Inertness and save states

- Compile time: `MOIRA_FETCH_WINDOW` is false by default, so his default
  build's `readInstr` has no window code; what remains is the epoch
  increments (off the hot path: inserts, flushes, TT/TC writes, reset) and
  two members. Measured: § 0 (gate off: +1.2 % / −0.1 %, within noise).
- Run time: with the option on, the window is still disabled until
  `setFetchWindow(true)`. His unit library (`moiraMAME`) is built with the
  option on by the patch, so his whole unit suite runs with the code present
  and disabled, and passes (§ 5).
- `MOIRA_VIRTUAL_API=false` hosts must define the new delegate (as with
  every delegate he adds); the patch adds it to the Musashi adapter.
- Save states: no new serialized field; format v43 unaffected by 0021.
  The window and the epoch are derived; `serialize()` closes the window.

## 4. Gates that admit S2b

From `JIT_PLAN.md` § 2 (S2b) and `cmake/pom68k_jit_gates.tsv`; all but the
bench are already admitted at S1 (`pom68k_jit_admitted.tsv`), so S2b
re-runs them with the window armed (it is on by default under both
engines once SRC_PLAN § 1 lands) and adds no new JIT row except what a new
asset-free test brings:

- S1's 040 set under `POM68K_CPU_ENGINE=jit` and `interp`:
  `cpu_vectors040_jit_test`, `jit_program_fuzz_040_*` (except the
  `--dcache` six, held for S8), `jit_program_fuzz_lc040_test`,
  `jit_sst68040{,_8k,_fline,_fpu,_fpu2,_fpuh}`;
- boards: `jit_lockstep_board_q630_test`, `_q630_threaded_test`,
  `_q630_jitter_test`, `_q700_test`, `_centris650_test`;
- boot etalons: `jit_q605_boot_etalon`, `jit_q630_boot_etalon`,
  `jit_q700_boot_etalon`, `jit_centris650_boot_etalon` and their
  interpreter twins (`q605_boot_etalon`, `q630_boot_etalon`,
  `q700_boot_etalon`, `centris650_boot_etalon` — the window is on in the
  interpreter, so the interpreter's own fingerprints are the first proof);
- `savestate_040_test` on both engines (load mid-session with the window
  open);
- the whole `-L m040` tier under `POM68K_CPU_ENGINE=jit`, compared with the
  interpreted tier of the same tree (`tools/run_tier.py`), verdict for
  verdict;
- in the queue: `moira_queue_test`, `tools/dirk_moira/` replay unchanged.

A gate is evidence only if its ROM/disk assets were present (no soft-skip).

Two caveats on what these gates prove about the window:

- **The lockstep gates compare window against window.** With SRC_PLAN § 1,
  the interpreter reference and the engine both run with the window, so
  `jit_lockstep_board_*` proves the engines agree, not that the window is
  exact. The window's own machine-level proof is: the interpreter etalons'
  fingerprints unchanged against their recorded values; the `jit_bench`
  ABBA fingerprint equality (§ 6); and, to add, a lockstep mode whose
  reference CPU runs with `POM68K_JIT_FETCH=0` (window off) against a
  window-on CPU on the same engine.
- **`jit_lockstep_board_test` calls `checksum()` after every slice**
  (`tests/jit_lockstep_board_test.cpp:86`, `capture()` at :186), which goes
  through `serialize()` and closes the window on both CPUs. Exactness is
  unaffected, but no window survives a slice boundary there, so those runs
  exercise re-opening more than long-lived windows (the trap the first
  version of the unit test fell into, § 3.3).

## 5. What was built and run here

Everything here was done in clones under this directory; nothing in the
POM68K repository was built or run.

- **Patch:** `0021-draft.patch` = one commit on a clean 6fe8598 clone, 12
  files, +343/−4. Of these, 156 lines are the unit test and 1 the test
  library define; the core change is about 186 lines, most of them
  documentation (the config option 14, the delegate 22, the two public
  functions 30). Code proper: `readInstr` +18, `openFetchWindow`/
  `setFetchWindow` ~30, `inFetchWindow` 5, epoch bumps 7, `FetchWindow` 9
  fields. `git am` applies it to a fresh
  6fe8598 clone and the result is byte-identical to the tested tree.
  `0021-draft-on-queue.patch` is the same commit on top of our 20 queue
  patches (from `549b188c`, applied with `git am -3` onto 6fe8598: they all
  applied); 0021 then had one context conflict with patch 15 in `Moira.h`
  (two adjacent private declarations), resolved by keeping both. That
  composed tree compiles with POM68K's defines and `MOIRA_FETCH_WINDOW=true`
  and the window bench runs on it with an equal state and clock (−28 % /
  −50 %). Dirk's unit suite was not run on the composed tree.
- **His tests:** with the final 0021 (`MOIRA_FETCH_WINDOW=true` in
  `moiraMAME`, the library the unit tests link), `unit` runs 193 test
  cases, 6630 assertions, all passed; on clean 6fe8598, 192 / 6563, all
  passed (the difference is the new test). The Musashi adapter targets built with
  `MOIRA_VIRTUAL_API=false` (`callbacksmoira`, `sim`) compile and link.
  His whole `ctest` suite (27 tests: unit, smoke, the UAE/MAME/Musashi
  sequence, SST, exception, retry and random runners, the disassemblers,
  the Musashi callbacks) was run on the tree **one revision before the
  final one** (before the member move in `Moira.h`, the PFLUSH (An) and
  snapshot subcases): 25 of 27 passed (`RandomUAE` alone took 21 min);
  the two random disassembler runs (`DasmMot`, `DasmMit`, which do not go
  through `readInstr`) were still running after ~20 min of CPU each and
  were stopped, so they have no verdict.
- **Mutations:** § 3.3.
- **Microbench:** `bench/bench.cpp`, built by `bench/build.sh` from the
  sources of each tree with `-O2 -DNDEBUG -DMOIRA_PRECISE_TIMING=true
  -DMOIRA_EMULATE_ADDRESS_ERROR=true -DMOIRA_EMULATE_BUS_ERROR=true`
  (POM68K's `CMakeLists.txt:334-336`), g++ 15.2. A 68040, identity page
  tables (4 KB pages) for the first 256 KB, `dsack()` = `DSACK_16` as on
  the Quadra boards. Mixed loop: `MOVE.L (A0)+,D2; ADD.L; ADDQ; JSR` to
  another page `(NOP; AND.L; RTS); LSL.L; DBF`. Register-only loop: 8 ×
  `ADDQ.L` + `DBF`. In-process: a discarded warm-up pair, then 3 × ABBA of
  10 M instructions, window off/on, fresh CPU per run, checksum and clock
  compared. Cross-binary (base against patched): separate processes in
  ABBA order, 3-5 rounds, `taskset -c 14`. Raw outputs: `bench/run*.txt`,
  `bench/cross-*.txt`, `bench/old-*.txt`. `perf` is not permitted on this
  host (`perf_event_paranoid = 4`), so the cost centres of § 2 are read
  from the code, not profiled.
- **Not done:** anything in POM68K (`jit_bench`, the gates of § 4, the
  `src/` changes of `SRC_PLAN.md`); an LTO/`-march=native` build of the
  microbench (POM68K's default); an idle-host floor for the microbench.

## 6. ABBA plan on the real machine

`jit_bench` (Q605, `tests/jit_bench.cpp`) already has the in-process
interleaved harness (`POM68K_BENCH_COMPARE=N`, ABBA, discarded warm-up
pair, provenance stamps, and a refusal to print a delta if the
architectural fingerprint moved — `docs/MEASURING.md` R1). Add one arm
selector, `POM68K_BENCH_FETCH_WINDOW=1`: arm A `fetchWindow = false`, arm B
`true`, both `setEngine(0)` (interpreter). Then:

1. `POM68K_BENCH_NULL=1` first, on an idle host (MEASURING R2: the floor is
   measured, not assumed; a floor taken under load is refused);
2. `POM68K_BENCH_COMPARE=5 POM68K_BENCH_FETCH_WINDOW=1 jit_bench`, default
   3000 frames (Q605 boot to Finder + idle); the fingerprint must be equal
   (that is the machine-scale exactness check);
3. the same under `POM68K_CPU_ENGINE=jit` with `threaded` (S3's base);
4. the four boards' `*_boot_etalon` wall times as a cross-check (not a
   claim).

Admission rule (TODO § Phase 2): merge 0021 only if the median delta is
beyond the recorded host floor in the interpreter arm. If not, keep the
epoch alone (§ 0) and drop the read.

## 7. Risks and open questions for the owner

- **Q-A (independent of 0021): 6fe8598 changes Moira's own MMU040
  snapshot layout** (drops `history`, adds `icounter`/`dcounter`).
  `MoiraCompat::pomVisitState` feeds his `serialize()`, so POM68K save
  states written before the rebase will not load after it unless
  `sav::kVersion` moves (v43 → v44) or a converter is written. That is the
  rebase's question, but it collides with "format v43 unchanged".
- **Q-B: single window or several.** The fork measured the one-page window
  dying every ~15 instructions at the idle Finder (cross-page transfers,
  `JitEngine.cpp` comment of 2026-07-31). Here a re-open costs one normal
  fetch plus one `fetchSpan()` virtual call, so a miss is cheap, but a
  small direct-mapped table (e.g. 4-16 windows indexed by low page bits)
  would raise the hit rate. Not drafted: measure the single window first.
- **Q-C: who owns the window under the JIT.** The draft keeps the core
  window on under both engines (`threaded` runs `execute()`), and the S1
  seam's `pomJitWindow` stays a peek view with the epoch added. At S4,
  native code does not go through `readInstr`, so the engine needs its own
  proof again; whether it should reuse the core's `FetchWindow` (it would
  need the physical page added) is a decision for S3/S4.
- **Q-D: upstream or queue.** Ruling Q2 says queue. The epoch alone is a
  plausible upstream PR (a generation counter is generic); the window is a
  host-performance interface Dirk may not want. Show him the epoch only?
- **Q-E: `serialize()` closes the window.** That also happens on
  `checksum()`, which his header documents as not changing the instance
  ("Inspecting doesn't change the instance", `Moira.cpp`) and which now
  does change a derived cache. Harmless for exactness (the mutation shows
  the close is needed on load), but a host that checksums every slice
  (POM68K's board lockstep) never keeps a window across a slice.
  Alternative: no close in `serialize()`, and the host closes on load only
  (`pomVisitState` knows `Ar::loading`); safer default as drafted.
- **Q-F: odd PC.** See § 3.3; POM68K's maps are safe, other hosts [F].
- Risk: a host `codeSpan()` that is wrong about side effects (a future map
  whose RAM read has a side effect, e.g. a parity or refresh model) would
  make the window inexact silently. The four maps today have none.
- `pomBusAddr` (`src/MoiraCompat.h:199`) is no longer stored by a windowed
  fetch, since `MoiraCpu::read16` is not called. It is read only by
  `extBusError()`/`extBusError040()` (`MoiraCompat.h:190-191`), i.e. inside a
  host access that has just stored it; it is not in any digest or save
  state. No effect.
- Risk: the 4-way set index depends on `TC.P`; a `setTC()` that changes
  only the page size goes through `atcFlush()` → epoch. Covered.
- Not done: building or running anything in POM68K; the `jit_bench`
  measurement; an 8 KB-page Mac OS run; the 68030 (S2c, out of scope).
