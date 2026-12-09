# S2b — changes in `src/` to arm the 68040 fetch window (draft queue patch 0021)

Line numbers are at `549b188c` (`git show 549b188c:<path>`), not the working
tree, which is mid-rebase onto upstream 6fe8598. Nothing here has been
compiled. The patch is `0021-draft.patch` in this directory; its interface:

- `Moira::setFetchWindow(bool)`, `Moira::closeFetchWindow()` (public);
- delegate `const u8 *fetchSpan(u32 physPage, u32 &len) const` (default `nullptr`);
- `MMU040::epoch` (public `u32`, not serialized), `MMU040::atcAccess(u8 fc)` now public;
- `FetchWindow fetchWindow` (protected in `Moira`), read by the layer, never written by it.

## 1. Arming: every 68040 board, both engines (interpreter first)

| File (549b188c) | Where | Change |
|---|---|---|
| `CMakeLists.txt:333-336` | `POM68K_MOIRA_DEFS` | add `MOIRA_FETCH_WINDOW=true`. The list feeds `moira` and `moira_interp` (`cmake/Pom68kInterpGates.cmake:5`), so both get the code; the option does not change the class layout (the members are always there). `moira_upstream_config` (`Pom68kInterpGates.cmake:43-45`, his configuration) stays without it. |
| `src/Moira040Cpu.h:163` | `Moira040Cpu(Memory&, const jit::ResolvedConfig&)` | after `Base(...)`: `this->setFetchWindow(jitConfig.fetchWindow);`. `fetchWindow` is the existing `POM68K_JIT_FETCH` knob (`src/StartupOptions.h:267`, `src/JitStartupConfig.h:67`, `config_knobs.tsv:128`, default on), which, from reading `src/JitStartupConfig.h` and the wrappers' constructors, is resolved in every build, including `POM68K_JIT=OFF` (the stub engine still takes a `ResolvedConfig`) — read, not built. No new knob, no `getenv` below the startup boundary. |
| `src/MoiraCpu.h` (after `read16Dasm`, ~l.157) | new override, `MoiraCpu` base | `const moira::u8* fetchSpan(moira::u32 phys, moira::u32& len) const override { return mem_.codeSpan(phys, len); }`. The four 040 maps' `codeSpan()` already have the contract the delegate asks for: plain RAM/ROM only, `nullptr` while the boot overlay is up (a read there clears it), never I/O, VRAM or a hole, span stopped at the ROM mirror seam. It is in `MoiraCpu` so the other families inherit a harmless override (the core only calls it on a 68LC040/68040). |
| `src/Moira040Cpu.h:215` | `dsack()` | unchanged. It returns `DSACK_16` for every address, so the window records `narrow = true` and charges the same +4 per word as `readInstr` (fingerprints must not move). If the [F] recalibration to `DSACK_32` ever lands, the window follows it, since it asks `dsack(phys)` when it opens. |
| `src/Moira040Cpu.h:73-82` | `setEngine()` | `pomJitDisarm()` stays (the S1 peek window); no fetch-window call: the core window is valid under both engines (`threaded` runs `execute()`). |
| `src/Q605Memory.cpp:623`, `src/CentrisMemory.cpp:446`, `src/Q700Memory.cpp:773`, `src/Q630Memory.cpp:616` | `jitMapChanged()` | add `if (cpu_) cpu_->closeFetchWindow();` next to `pomJitDtlbFlush()`. That covers the overlay flips (`read8`/`read16` of the ROM window: `Q605Memory.cpp:712,735`, `CentrisMemory.cpp:530,555`, `Q700Memory.cpp:857,879`, `Q630Memory.cpp:705,726`; the re-arm in `consumeRestart()`/reset, `Q605Memory.h:230`, `Q700Memory.h:276`, `Q630Memory.h:234`) and the ROM reload. The epoch does not see these: they move the physical map, not the translation. |
| `src/MoiraDebugSeam.h:108` and `:114-116` | `debugSetPc()`, `debugMapChanged()` | add `closeFetchWindow()` after `pomJitDisarm()`. `pomFlushAtcs()` already bumps the epoch through `atcFlush()`; the explicit close is for the physical side. |
| `src/MoiraCompat.h:202` | `pomFlushAtcs()` | no change needed (`atcFlush()` bumps the epoch). |
| `src/MoiraCompat.h:249` | `pomVisitState()` | no change: his `serialize()` closes the window on save and load (the patch), and no window/epoch value is written. Save-state format stays as the rebase leaves it (see the owner question in DESIGN.md on Dirk's own MMU040 layout change). |

Machines other than the four 040 boards: nothing. The core opens the window
only for `cpuModel >= M68EC040`; `fetchSpan()` is never called elsewhere.

## 2. The JIT layer (S1 seam) on top of the core window

| File (549b188c) | Where | Change |
|---|---|---|
| `src/jit/JitCpuSeam.h:94-127` | `PomJitWindow`, `pomJitArm`, `pomJitCovers` | add `u32 epoch` to `PomJitWindow`; `pomJitArm` stores `mmu.mmu040.epoch`; `pomJitCovers` also requires `w.epoch == mmu.mmu040.epoch`. This closes the [F] at `JitCpuSeam.h:32-36` (a descriptor rewritten without PFLUSH): on his core such a rewrite is invisible until the ATC entry is replaced, and `atcInsert()` into the instruction ATC bumps the epoch. `pomJitMmuGen` stays for the Mac layer's own map moves. |
| `src/jit/JitCpuSeam.h:140-160` | `pomJitProbeCode` | ATC-only: replace `mmu.peek()` (walks on a miss) by: MMU off → identity; `mmu.mmu040.testTT(logical, fc, false)` → identity; else `mmu.mmu040.atcFind(logical, fc)` (const, no counter step), refuse if null, not resident, or S-only seen from user mode. The engine then never arms over a translation the ATC does not hold (the fork's J3b rule). The 68030 branch keeps `peek()` (no 030 window in S2b). |
| `src/jit/JitCpuSeam.h:183` | `pomJitAtcBacked040` | implement: `mmu.mmu040.isEnabled() && !mmu.mmu040.testTT(addr, fc, write)` (the data side stays refused, Q7). |
| `src/jit/JitCpuSeam.h:196` | `pomSetInterpWindow` | becomes a forwarder: `setFetchWindow(on)`; the `codeSpan` arguments are no longer needed (the delegate is the wrapper's). Or delete it and its two callers. |
| `src/jit/JitEngine.cpp:97`, `:632` | `pomSetInterpWindow(...)` | with the forwarder: keep the window enabled in BOTH engine states (`setFetchWindow(useWindow_)`), not `!enabled_ && useWindow_`: in S1-S3 `threaded` runs `execute()`, so the core window is what makes it fast. Revisit at S4 (native code fetches nothing through `readInstr`). |
| `src/jit/JitEngine.cpp:182`, `:714`, `:1426-1429` | `blocksGen_` vs `pomJitMmuGen` | S3: key block validity on `(pomJitMmuGen, mmu.mmu040.epoch)`. An epoch change re-proves a block's (logical page, physical page) with the ATC-only probe instead of dropping the cache: instruction ATC inserts are frequent enough at the Finder that a drop on each would cost the cache its point. Not needed for S2b's admission. |
| `src/jit/backends/JitBackendThreaded.cpp:81` | `pomJitCovers(in.pc)` | unchanged, gets the epoch check through §2 row 1. |

## 3. Bench and gates

| File (549b188c) | Where | Change |
|---|---|---|
| `tests/jit_bench.cpp:112-140` | `bench::compare` arms | add `POM68K_BENCH_FETCH_WINDOW=1` (bench-local env read, like `POM68K_BENCH_DISPATCH_SLOTS`): arm 0 `armConfig.fetchWindow = false`, arm 1 `true`, `c.setEngine(0)` for both. Same for `tests/jit_bench_lcii.cpp` is NOT needed (68030). `bench::compare` already refuses a delta when the fingerprint moves: that is the machine-level exactness check of the window. |
| `cmake/pom68k_jit_admitted.tsv` | after the S2a block | stage S2b rows, see DESIGN.md § Gates. |
| `tests/jit_lockstep_board_test.cpp:76-90,186` | `capture()` / the loop | (a) a reference CPU with `fetchWindow = false` (e.g. `POM68K_JIT_LOCKSTEP_REF_WINDOW=0`, test-local env like the jitter knob) so that a board lockstep compares window off against window on; without it both CPUs run the window and the gate proves engine agreement only. (b) `capture()` calls `checksum()` every slice, which closes the window on both CPUs: acceptable, but say so in the test. |
| `extern/moira/patches/0021-*.patch`, `queue.tsv` row 21 | queue | state `local`, evidence `none` (host interface, not CPU behaviour, like 5), gates as DESIGN.md, note: MOIRA_VIRTUAL_API=false hosts must define `fetchSpan()` (the patch adds it to the Musashi adapter). |
| `extern/moira/POM68K_VENDOR.md:227-233` | seam table rows "Translation generation", "Code probe", "Fetch window", "ATC history touch" | rewrite against 6fe8598: history bits are gone (the touch is one `icounter` step, `atcAccess` made public by 0021); the probe is his public `atcFind`+`testTT`; the epoch and the window are 0021. |
| `src/jit/JitCpuSeam.h:18-36` | header comment | "no interpreter-side window" and the [F] paragraph become false; rewrite. |
| `tests/` (new, asset-free) | e.g. extend `cpu_vectors040_jit_test` or a `fetch_window040_test` | the doctest of the patch replayed through a POM68K wrapper with a real map: window vs no window, per-instruction ATC/`icounter`/clock equality, an overlay flip in the middle (closeFetchWindow from `jitMapChanged`), a save/load mid-loop. |
